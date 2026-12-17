#include "PrintAction.hpp"
#include "CloudAccount.hpp"
#include "CloudPrint.hpp"
#include "WorkbenchHost.hpp"
#include "WorkbenchPanel.hpp"

#include "libslic3r/GCode/PostProcessor.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <wx/utils.h>

#include <array>
#include <cstdlib>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

static std::shared_ptr<WorkbenchHost> workbench_host()
{
    MainFrame *mf = wxGetApp().mainframe;
    if (!mf || !mf->workbench_panel())
        return nullptr;
    return mf->workbench_panel()->host();
}

bool print_action_applies() { return use_workbench_for_selected_printer(); }

bool print_action_ready(wxString *why)
{
    auto host = workbench_host();
    if (!host || !host->account() || !host->account()->logged_in()) {
        if (why)
            *why = _L("Sign in to your Anycubic account in the Device tab to print on a cloud printer. "
                      "Sending to LAN printers is not available yet.");
        return false;
    }
    if (host->print_busy()) {
        if (why)
            *why = _L("A print job is being sent. Wait until it has been sent.");
        return false;
    }
    if (why)
        why->clear();
    return true;
}

static std::array<int, 3> parse_rgb(const std::string &c)
{
    std::array<int, 3> out{0, 0, 0};
    std::string        h = c;
    if (!h.empty() && h[0] == '#')
        h.erase(0, 1);
    if (h.size() >= 6)
        for (int i = 0; i < 3; ++i)
            out[i] = int(std::strtol(h.substr(i * 2, 2).c_str(), nullptr, 16));
    return out;
}

void run_print_action()
{
    MainFrame *mf     = wxGetApp().mainframe;
    Plater    *plater = wxGetApp().plater();
    auto       host   = workbench_host();
    wxString   why;
    if (!mf || !plater || !host)
        return;
    if (!print_action_ready(&why)) {
        MessageDialog(mf, why, _L("Print"), wxOK | wxICON_INFORMATION).ShowModal();
        return;
    }
    PartPlateList &plates = plater->get_partplate_list();
    PartPlate     *plate  = plates.get_curr_plate();
    if (!plate || !plate->is_slice_result_ready_for_print())
        return;
    const Print &print = plates.get_current_fff_print();
    auto fail = [mf](const std::string &log) {
        BOOST_LOG_TRIVIAL(error) << "Cloud print: " << log;
        // Official texts: "G-code export failed. Please check your model and print settings"
        MessageDialog(mf, _L("G-code export failed. Please check your model and print settings"), _L("Print"), wxOK | wxICON_WARNING).ShowModal();
    };

    wxBusyCursor busy;
    auto job = std::make_shared<CloudJob>();
    boost::system::error_code ec;
    fs::path dir = fs::temp_directory_path(ec) / fs::unique_path(".acnext-print-%%%%-%%%%-%%%%");
    fs::create_directories(dir, ec);
    if (ec)
        return fail("cannot create a temporary folder: " + ec.message());
    job->temp_dir = dir.string();

    // 1. Plain G-code: the plate's finished G-code, with the user's post-processing scripts applied as for any
    //    other upload (BackgroundSlicingProcess::prepare_upload).
    std::string src = plate->get_tmp_gcode_path();
    std::string dst = (dir / "plate.gcode").string();
    std::string err;
    if (src.empty() || !fs::exists(src) || copy_file(src, dst, err, false) != CopyFileResult::SUCCESS) {
        fs::remove_all(dir, ec);
        return fail("copying the plate G-code failed: " + err);
    }
    try {
        std::string out_name = "plate.gcode";
        run_post_process_scripts(dst, false, "AnycubicCloud", out_name, print.full_print_config());
    } catch (const std::exception &e) {
        fs::remove_all(dir, ec);
        return fail(std::string("post-processing failed: ") + e.what());
    }
    job->gcode = dst;

    // 2. Packaged .gcode.3mf, written by the same call as "Export plate sliced file" (Plater::export_gcode_3mf:
    //    export_3mf with Silence | SplitModel | WithGcode | SkipModel, current plate), without its file dialog.
    //    Uploaded to printers that report gcode_3mf_support (PRINT-SEND-FLOW.md §3).
    {
        fs::path packaged = dir / "plate.gcode.3mf";
        if (plater->export_3mf(packaged, SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::WithGcode | SaveStrategy::SkipModel,
                               plates.get_curr_plate_index()) >= 0 &&
            fs::exists(packaged))
            job->gcode_3mf = packaged;
    }
    if (job->gcode_3mf.empty())
        BOOST_LOG_TRIVIAL(warning) << "Cloud print: no .gcode.3mf package (printers with gcode_3mf_support cannot receive this job)";

    // Task name: the plate name, else the project name (the official dialog's "Printing task:" field).
    std::string name = plate->get_plate_name();
    if (name.empty())
        name = into_u8(plater->get_project_name());
    if (name.empty())
        name = "plate";
    if (plates.get_plate_count() > 1 && plate->get_plate_name().empty())
        name += "_plate_" + std::to_string(plates.get_curr_plate_index() + 1);
    job->task_name = name;

    const DynamicPrintConfig &cfg = print.full_print_config();
    job->printer_model            = cfg.opt_string("printer_model");
    // Filaments of the sliced job: index (0-based, as the slicer's filament list), colour, type.
    const auto *colours = cfg.option<ConfigOptionStrings>("filament_colour");
    const auto *types   = cfg.option<ConfigOptionStrings>("filament_type");
    for (int ext : plate->get_used_extruders()) {
        int i = ext - 1;
        if (i < 0)
            continue;
        json f = {{"index", i}};
        auto rgb = parse_rgb(colours && size_t(i) < colours->values.size() ? colours->values[i] : std::string());
        f["color"] = {rgb[0], rgb[1], rgb[2]};
        f["type"]  = types && size_t(i) < types->values.size() ? types->values[i] : std::string();
        job->filaments.push_back(f);
    }

    if (!host->set_print_job(job)) {
        fs::remove_all(dir, ec);
        MessageDialog(mf, _L("A print job is being sent. Wait until it has been sent."), _L("Print"), wxOK | wxICON_INFORMATION).ShowModal();
        return;
    }
    BOOST_LOG_TRIVIAL(info) << "Cloud print: plate ready (" << job->filaments.size() << " filament(s)"
                            << (job->gcode_3mf.empty() ? "" : ", with .gcode.3mf") << "), opening the send sheet";
    mf->request_select_tab(MainFrame::tpMonitor);
}

}}} // namespace Slic3r::GUI::Workbench
