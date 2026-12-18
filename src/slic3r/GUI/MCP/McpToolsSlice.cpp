// MCP tools: slicing, slicing results, G-code export.

#include "McpCore.hpp"
#include "McpHooks.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/Event.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

#include <boost/filesystem.hpp>
#include <map>
#include <thread>

namespace Slic3r { namespace GUI { namespace MCP {

namespace {
struct CompletionState
{
    std::mutex  mtx;
    long        generation = 0;
    int         plate      = -1;
    bool        success    = false;
    bool        cancelled  = false;
    std::string error;
};
CompletionState &completion()
{
    static CompletionState s;
    return s;
}
} // namespace

void on_process_completed(int plate_index, bool success, bool cancelled, const std::string &error_message)
{
    auto &s = completion();
    std::lock_guard<std::mutex> lk(s.mtx);
    ++s.generation;
    s.plate     = plate_index;
    s.success   = success;
    s.cancelled = cancelled;
    s.error     = error_message;
}

static const char *move_type_name(EMoveType t)
{
    switch (t) {
    case EMoveType::Retract: return "retract";
    case EMoveType::Unretract: return "unretract";
    case EMoveType::Seam: return "seam";
    case EMoveType::Tool_change: return "tool_change";
    case EMoveType::Color_change: return "color_change";
    case EMoveType::Pause_Print: return "pause";
    case EMoveType::Custom_GCode: return "custom_gcode";
    case EMoveType::Travel: return "travel";
    case EMoveType::Wipe: return "wipe";
    case EMoveType::Extrude: return "extrude";
    default: return "other";
    }
}

static json print_warnings(const Print &print)
{
    json list = json::array();
    auto add  = [&](const PrintStateBase::StateWithWarnings &st, const std::string &object) {
        for (const auto &w : st.warnings) {
            json e{{"level", w.level == PrintStateBase::WarningLevel::CRITICAL ? "critical" : "warning"}, {"message", w.message}};
            if (!object.empty()) e["object"] = object;
            list.push_back(e);
        }
    };
    for (int s = 0; s < (int) psCount; ++s) add(print.step_state_with_warnings(static_cast<PrintStep>(s)), "");
    for (const PrintObject *po : print.objects())
        for (int s = 0; s < (int) posCount; ++s)
            add(po->step_state_with_warnings(static_cast<PrintObjectStep>(s)), po->model_object() ? po->model_object()->name : "");
    return list;
}

// Builds the report of a sliced plate from the app's own results (GCodeProcessorResult and Print statistics).
json slice_report(int plate_idx, const std::set<std::string> &include, int layer_offset, int layer_limit)
{
    PartPlate *plate = plater().get_partplate_list().get_plate(plate_idx);
    if (!plate->is_slice_result_valid())
        throw ToolError("Plate " + std::to_string(plate_idx) + " has no valid slicing result (not sliced yet, or changed since). Call slice first.");
    GCodeProcessorResult *res   = plate->get_slice_result();
    Print                *print = plate->fff_print();
    if (!res || !print) throw ToolError("No slicing result available for plate " + std::to_string(plate_idx) + ".");
    std::lock_guard<std::mutex> lk(res->result_mutex);

    const auto &ps   = res->print_statistics;
    const auto &mode = ps.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)];
    // 2.5 keeps per-role / per-move / per-layer times only in the moves (each move carries its own time),
    // the preview (libvgcode) sums them the same way.
    const size_t                                 tm = static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal);
    std::map<ExtrusionRole, double>              roles_times;
    std::map<EMoveType, double>                  moves_times;
    std::map<unsigned int, double>               layer_time;
    std::map<unsigned int, float>                layer_z;
    for (const auto &m : res->moves) {
        const double t = m.time[tm];
        moves_times[m.type] += t;
        if (m.type == EMoveType::Extrude) {
            roles_times[m.extrusion_role] += t;
            auto z = layer_z.find(m.layer_id);
            if (z == layer_z.end() || m.position.z() > z->second) layer_z[m.layer_id] = m.position.z();
        }
        layer_time[m.layer_id] += t;
    }
    // layers = the ones with extrusions (as the preview's layer slider)
    std::vector<std::pair<unsigned int, float>> layers_z(layer_z.begin(), layer_z.end());
    json        r;
    r["plate"]                 = plate_idx;
    r["estimated_time_s"]      = round_to(mode.time, 1);
    r["estimated_time"]        = get_time_dhms(mode.time);
    r["prepare_time_s"]        = round_to(mode.prepare_time, 1);
    r["layer_count"]           = layers_z.size();
    const PrintStatistics &pst = print->print_statistics();
    r["totals"] = json{{"filament_m", round_to(pst.total_used_filament / 1000.0, 3)},
                       {"filament_g", round_to(pst.total_weight, 2)},
                       {"cost", round_to(pst.total_cost, 2)},
                       {"filament_changes", pst.total_toolchanges},
                       {"wipe_tower_filament_m", round_to(pst.total_wipe_tower_filament / 1000.0, 3)},
                       {"note", "As computed by the app's G-code export; cost uses the filament presets' price per kg (0 if not set)."}};

    json fil = json::array();
    for (const auto &kv : ps.total_volumes_per_extruder) {
        const size_t id = kv.first;
        const double d  = id < res->filament_diameters.size() ? res->filament_diameters[id] : 1.75;
        const double rho = id < res->filament_densities.size() ? res->filament_densities[id] : 0.0;
        const double cost_kg = id < res->filament_costs.size() ? res->filament_costs[id] : 0.0;
        auto split = [&](const std::map<size_t, double> &m) {
            auto it = m.find(id);
            const double v = it == m.end() ? 0.0 : it->second;
            return json{{"m", round_to(v / (M_PI * 0.25 * d * d) / 1000.0, 3)}, {"g", round_to(v * rho * 0.001, 2)}};
        };
        const double weight = kv.second * rho * 0.001;
        json e;
        e["filament"]   = id + 1;
        e["total"]      = split(ps.total_volumes_per_extruder);
        e["model"]      = split(ps.model_volumes_per_extruder);
        e["support"]    = split(ps.support_volumes_per_extruder);
        e["wipe_tower"] = split(ps.wipe_tower_volumes_per_extruder);
        e["flush"]      = split(ps.flush_per_filament);
        e["cost"]       = round_to(weight * cost_kg * 0.001, 2);
        e["diameter_mm"] = d;
        e["density_g_cm3"] = rho;
        fil.push_back(e);
    }
    r["filaments"] = fil;

    if (include.count("time_by_feature")) {
        json roles = json::array();
        for (const auto &rt : roles_times) {
            json e{{"feature", ExtrusionEntity::role_to_string(rt.first)}, {"time_s", round_to(rt.second, 1)},
                   {"percent", mode.time > 0 ? round_to(100.0 * rt.second / mode.time, 1) : 0.0}};
            auto u = ps.used_filaments_per_role.find(rt.first);
            if (u != ps.used_filaments_per_role.end()) {
                e["filament_m"] = round_to(u->second.first, 3);
                e["filament_g"] = round_to(u->second.second, 2);
            }
            roles.push_back(e);
        }
        r["time_by_feature"] = roles;
    }
    if (include.count("time_by_move")) {
        json moves = json::array();
        for (const auto &mt : moves_times)
            moves.push_back(json{{"move", move_type_name(mt.first)}, {"time_s", round_to(mt.second, 1)}});
        r["time_by_move"] = moves;
    }
    if (include.count("objects")) {
        json objs = json::array();
        for (const PrintObject *po : print->objects())
            objs.push_back(json{{"object", po->model_object() ? po->model_object()->name : ""},
                                {"object_id", po->model_object() ? (int) po->model_object()->id().id : -1},
                                {"layers", po->layer_count()},
                                {"support_layers", po->support_layer_count()}});
        r["objects"] = objs;
    }
    if (include.count("layers")) {
        // Layers with extrusions, in order; time = every move of that layer (travels included), from the estimator.
        const int   n       = (int) layers_z.size();
        json        layers  = json::array();
        for (int i = std::max(0, layer_offset); i < n && (int) layers.size() < layer_limit; ++i) {
            json e{{"layer", i + 1}, {"time_s", round_to(layer_time[layers_z[i].first], 2)}, {"z_mm", round_to(layers_z[i].second, 3)}};
            layers.push_back(e);
        }
        r["layers"] = layers;
        if (layer_offset + (int) layers.size() < n) r["layers_next_offset"] = layer_offset + (int) layers.size();
    }
    // Warnings and errors the app reported for this plate.
    json warnings = json::array();
    for (const auto &w : res->warnings) {
        json e{{"level", w.level >= 2 ? "error" : (w.level == 1 ? "warning" : "tip")}, {"code", w.msg}};
        if (!w.error_code.empty()) e["error_code"] = w.error_code;
        if (!w.params.empty()) e["params"] = w.params;
        warnings.push_back(e);
    }
    for (auto &w : print_warnings(*print)) warnings.push_back(w);
    if (res->conflict_result)
        warnings.push_back(json{{"level", "error"},
                                {"message", "Toolpath conflict between '" + res->conflict_result->_objName1 + "' and '" + res->conflict_result->_objName2 + "'"},
                                {"height_mm", res->conflict_result->_height}});
    if (res->toolpath_outside) warnings.push_back(json{{"level", "error"}, {"message", "Toolpaths go outside the printable area."}});
    r["warnings"] = warnings;
    return r;
}

static std::set<std::string> include_arg(const json &args)
{
    std::set<std::string> inc;
    if (args.contains("include") && args["include"].is_array())
        for (auto &v : args["include"])
            if (v.is_string()) inc.insert(v.get<std::string>());
    static const std::set<std::string> valid = {"time_by_feature", "time_by_move", "objects", "layers"};
    for (auto &s : inc)
        if (!valid.count(s)) throw ToolError("Unknown include '" + s + "'. Valid: time_by_feature, time_by_move, objects, layers.");
    return inc;
}

// ---------------------------------------------------------------------------------------------

static ToolOutput slice(const json &args, CallContext &ctx)
{
    const bool all       = arg_bool(args, "all_plates", false);
    const int  timeout_s = std::clamp(arg_int(args, "timeout_s", 900), 10, 7200);
    std::set<std::string> include = include_arg(args);

    long gen0;
    {
        std::lock_guard<std::mutex> lk(completion().mtx);
        gen0 = completion().generation;
    }
    std::vector<int> targets = run_on_ui([&]() {
        Plater &p = plater();
        if (p.model().objects.empty()) throw ToolError("The project has no objects to slice.");
        PartPlateList   &list = p.get_partplate_list();
        std::vector<int> t;
        if (all) {
            for (int i = 0; i < list.get_plate_count(); ++i)
                if (list.get_plate(i)->has_printable_instances()) t.push_back(i);
            if (t.empty()) throw ToolError("No plate has printable objects.");
        } else {
            int idx = resolve_plate(args);
            if (!list.get_plate(idx)->has_printable_instances()) throw ToolError("Plate " + std::to_string(idx) + " has no printable objects.");
            t.push_back(idx);
            if (idx != list.get_curr_plate_index()) p.select_plate(idx);
        }
        // Same as the Slice button (MainFrame: exit gizmo, update, post the slice event, show Preview).
        p.exit_gizmo();
        p.update(true, true);
        wxPostEvent(&p, SimpleEvent(all ? EVT_GLTOOLBAR_SLICE_ALL : EVT_GLTOOLBAR_SLICE_PLATE));
        if (MainFrame *mf = wxGetApp().mainframe; mf && mf->m_tabpanel) mf->m_tabpanel->SelectPageByName(TAB_ID_PREVIEW);
        return t;
    });

    const auto start    = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::seconds(timeout_s);
    auto       idle_since = std::chrono::steady_clock::time_point();
    ctx.report(0, 100, "Slicing started");
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        ctx.check_cancelled();
        {
            std::lock_guard<std::mutex> lk(completion().mtx);
            auto &c = completion();
            if (c.generation > gen0 && !c.success) {
                if (c.cancelled) throw ToolError("Slicing was cancelled in the app.");
                throw ToolError("Slicing failed: " + (c.error.empty() ? std::string("unknown error") : c.error), json{{"plate", c.plate}});
            }
        }
        struct Poll { bool slicing; int valid; double percent; std::string validation; };
        Poll st = run_on_ui([&]() {
            Poll           s{plater().is_background_process_slicing(), 0, 0, {}};
            PartPlateList &list = plater().get_partplate_list();
            double         sum  = 0;
            for (int t : targets) {
                PartPlate *pl = list.get_plate(t);
                if (pl->is_slice_result_valid()) {
                    ++s.valid;
                    sum += 100;
                } else
                    sum += std::clamp<double>(pl->get_slicing_percent(), 0, 99);
            }
            s.percent = sum / targets.size();
            if (!s.slicing && s.valid < (int) targets.size()) {
                // Not slicing and not done: ask the app's validation why (objects outside the bed, ...).
                StringObjectException e = list.get_current_fff_print().validate();
                s.validation            = e.string;
            }
            return s;
        });
        ctx.report(std::floor(st.percent), 100, "Slicing");
        const auto now = std::chrono::steady_clock::now();
        if (!st.slicing && st.valid == (int) targets.size() && now - start > std::chrono::milliseconds(600)) break;
        if (!st.slicing && st.valid < (int) targets.size()) {
            if (idle_since == std::chrono::steady_clock::time_point()) idle_since = now;
            if (!st.validation.empty() && now - idle_since > std::chrono::seconds(2))
                throw ToolError("Slicing did not run. The app reports: " + st.validation);
            if (now - idle_since > std::chrono::seconds(all ? 20 : 8))
                throw ToolError("Slicing did not start or stopped without a result. Check the app window for a message.");
        } else
            idle_since = std::chrono::steady_clock::time_point();
        if (now > deadline) throw ToolError("Slicing is still running after " + std::to_string(timeout_s) + " s; call get_slice_result later.");
    }
    ctx.report(100, 100, "Sliced");

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        json r;
        json plates = json::array();
        for (int t : targets) plates.push_back(slice_report(t, include, 0, 200));
        r["plates"]  = plates;
        r["elapsed_s"] = round_to(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 1);
        return r;
    }, 60000);
    return o;
}

static ToolOutput get_slice_result(const json &args, CallContext &)
{
    std::set<std::string> include = include_arg(args);
    const int offset = std::max(0, arg_int(args, "layer_offset", 0));
    const int limit  = std::clamp(arg_int(args, "layer_limit", 200), 1, 2000);
    ToolOutput o;
    o.structured = run_on_ui([&]() { return slice_report(resolve_plate(args), include, offset, limit); }, 60000);
    return o;
}

static ToolOutput export_gcode(const json &args, CallContext &ctx)
{
    const bool        overwrite = arg_bool(args, "overwrite", false);
    const std::string path      = resolve_allowed_path(arg_string(args, "path"), true, overwrite, {".gcode"});
    namespace fs                = boost::filesystem;
    run_on_ui([&]() {
        int        idx   = resolve_plate(args);
        PartPlate *plate = plater().get_partplate_list().get_plate(idx);
        if (!plate->is_slice_result_valid()) throw ToolError("Plate " + std::to_string(idx) + " is not sliced (or changed since). Call slice first.");
        if (plater().is_export_gcode_scheduled()) throw ToolError("Another export is running in the app.");
        if (idx != plater().get_partplate_list().get_curr_plate_index()) plater().select_plate(idx);
        boost::system::error_code ec;
        if (overwrite) fs::remove(path, ec);
        plater().mcp_export_gcode(path);
    });
    // The app copies the sliced G-code (running post-processing scripts, if configured) in the background.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(300);
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        ctx.check_cancelled();
        bool scheduled = run_on_ui([]() { return plater().is_export_gcode_scheduled(); });
        if (!scheduled && fs::exists(path)) break;
        if (!scheduled && !fs::exists(path)) {
            std::lock_guard<std::mutex> lk(completion().mtx);
            if (!completion().success && !completion().error.empty()) throw ToolError("Export failed: " + completion().error);
        }
        if (std::chrono::steady_clock::now() > deadline) throw ToolError("The export did not finish within 300 s.");
    }
    ToolOutput o;
    o.structured = json{{"path", path}, {"size_bytes", (long long) fs::file_size(path)}};
    o.text       = "G-code written to " + path;
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_slice_tools(Registry &r)
{
    {
        ToolDef t;
        t.name        = "slice";
        t.title       = "Slice";
        t.category    = "Slice and results";
        t.description = "Slices the current (or given) plate, or all plates, exactly like the Slice button, waits for the result "
                        "(sending progress notifications if you pass a progressToken) and returns the report: estimated print "
                        "time, layer count, filament use per filament in m and g (model / support / wipe tower / flush), cost, "
                        "and the app's warnings and errors. Use include for more detail. The app switches to the Preview tab.";
        t.input_schema = schema_object(
            json{{"plate", prop_int("Plate to slice (0-based, -1 = current; default current).", -1)},
                 {"all_plates", prop_bool("Slice every plate with printable objects.")},
                 {"include", prop_array("Extra report sections.", json{{"type", "string"}, {"enum", {"time_by_feature", "time_by_move", "objects", "layers"}}})},
                 {"timeout_s", prop_int("Give up waiting after this many seconds (default 900; slicing continues in the app).", 10, 7200)}});
        t.read_only    = false;
        t.idempotent   = true;
        t.long_running = true;
        t.changes_project = true;
        t.run          = slice;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_slice_result";
        t.title       = "Slicing result";
        t.category    = "Slice and results";
        t.description = "Report of the last valid slicing of a plate (see slice). Sections: always time, layers, filaments, totals "
                        "and warnings; optionally time_by_feature (outer wall, sparse infill, support, ...: time, %, m, g), "
                        "time_by_move (travel, retract, ...), objects (layer counts per object) and layers (per-layer time and "
                        "height, paginated). Fails if the plate is not sliced or was changed after slicing.";
        t.input_schema = schema_object(
            json{{"plate", prop_int("Plate (0-based, -1 = current).", -1)},
                 {"include", prop_array("Extra report sections.", json{{"type", "string"}, {"enum", {"time_by_feature", "time_by_move", "objects", "layers"}}})},
                 {"layer_offset", prop_int("First layer (0-based) for the layers section.", 0)},
                 {"layer_limit", prop_int("Maximum layers in the layers section (default 200).", 1, 2000)}});
        t.run = get_slice_result;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "export_gcode";
        t.title       = "Export G-code";
        t.category    = "Slice and results";
        t.description = "Writes the G-code of a sliced plate to a file in an exchange folder, like Export G-code (post-processing "
                        "scripts configured in the process preset run as usual). Nothing is sent to a printer.";
        t.input_schema = schema_object(json{{"path", prop_string("Output .gcode file inside an exchange folder (or a plain file name).")},
                                            {"plate", prop_int("Plate (0-based, -1 = current).", -1)},
                                            {"overwrite", prop_bool("Replace an existing file.")}},
                                       {"path"});
        t.read_only       = false;
        t.idempotent      = true;
        t.long_running    = true;
        t.changes_project = true;
        t.run             = export_gcode;
        r.add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
