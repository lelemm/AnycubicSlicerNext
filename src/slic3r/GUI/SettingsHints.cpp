#include "SettingsHints.hpp"

#include <cfloat>
#include <cstdio>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <wx/popupwin.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/display.h>

#include "libslic3r/Utils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "MarkdownTip.hpp"
#include "MainFrame.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StaticBox.hpp"

namespace Slic3r {
namespace GUI {

namespace {

wxString num_to_str(double v)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "%.4g", v);
    return wxString::FromUTF8(buf);
}

wxString from_json_str(const nlohmann::json &j, const char *key)
{
    auto it = j.find(key);
    if (it == j.end() || !it->is_string())
        return wxEmptyString;
    return wxString::FromUTF8(it->get<std::string>());
}

struct Palette
{
    wxColour bg, text, muted, box, border;
};

Palette palette()
{
    if (wxGetApp().dark_mode())
        return {wxColour("#2D2D31"), wxColour("#EFEFF0"), wxColour("#A0A0A6"), wxColour("#36363D"), wxColour("#4A4A51")};
    return {wxColour("#FFFFFF"), wxColour("#262E30"), wxColour("#6B6B6B"), wxColour("#F4F4F4"), wxColour("#DBDBDB")};
}

const DynamicPrintConfig *edited_print_config()
{
    if (!wxGetApp().preset_bundle) return nullptr;
    return &wxGetApp().preset_bundle->prints.get_edited_preset().config;
}

const DynamicPrintConfig *selected_print_config()
{
    if (!wxGetApp().preset_bundle) return nullptr;
    return &wxGetApp().preset_bundle->prints.get_selected_preset().config;
}

} // namespace

SettingsHints &SettingsHints::get()
{
    static SettingsHints instance;
    return instance;
}

void SettingsHints::reload()
{
    m_loaded = false;
    m_entries.clear();
}

void SettingsHints::load()
{
    std::string lang = wxGetApp().app_config ? wxGetApp().app_config->get("language") : std::string();
    lang = boost::algorithm::starts_with(lang, "pt") ? "pt_BR" : "en";
    if (m_loaded && lang == m_lang)
        return;
    m_loaded = true;
    m_lang   = lang;
    m_entries.clear();

    boost::filesystem::path path = boost::filesystem::path(resources_dir()) / "hints" / ("settings_" + lang + ".json");
    if (!boost::filesystem::exists(path))
        path = boost::filesystem::path(resources_dir()) / "hints" / "settings_en.json";
    try {
        boost::nowide::ifstream ifs(path.string());
        nlohmann::json          root = nlohmann::json::parse(ifs);
        for (auto it = root.begin(); it != root.end(); ++it) {
            if (!it.value().is_object())
                continue;
            const nlohmann::json &j = it.value();
            Entry e;
            e.title = from_json_str(j, "title");
            e.text  = from_json_str(j, "text");
            if (auto l = j.find("less"); l != j.end() && l->is_object()) {
                e.less_label = from_json_str(*l, "label");
                e.less_text  = from_json_str(*l, "text");
            }
            if (auto m = j.find("more"); m != j.end() && m->is_object()) {
                e.more_label = from_json_str(*m, "label");
                e.more_text  = from_json_str(*m, "text");
            }
            if (auto o = j.find("options"); o != j.end() && o->is_array()) {
                for (const auto &item : *o)
                    if (item.is_array() && item.size() == 2 && item[0].is_string() && item[1].is_string())
                        e.options.emplace_back(item[0].get<std::string>(), wxString::FromUTF8(item[1].get<std::string>()));
            }
            if (auto u = j.find("usual"); u != j.end() && u->is_array() && u->size() == 2 && (*u)[0].is_number() && (*u)[1].is_number()) {
                e.has_usual = true;
                e.usual_min = (*u)[0].get<double>();
                e.usual_max = (*u)[1].get<double>();
            }
            m_entries.emplace(it.key(), std::move(e));
        }
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(error) << "SettingsHints: cannot load " << path.string() << ": " << ex.what();
    }
}

const SettingsHints::Entry *SettingsHints::find(const std::string &key)
{
    load();
    auto it = m_entries.find(key);
    return it == m_entries.end() ? nullptr : &it->second;
}

bool SettingsHints::has(const std::string &key) { return find(key) != nullptr; }

wxString SettingsHints::option_label(const std::string &opt_key)
{
    const ConfigOptionDef *def = print_config_def.get(opt_key);
    if (!def) return from_u8(opt_key);
    return _(from_u8(def->full_label.empty() ? def->label : def->full_label));
}

wxString SettingsHints::option_label_unambiguous(const std::string &opt_key)
{
    const ConfigOptionDef *def = print_config_def.get(opt_key);
    if (!def || !def->full_label.empty() || def->category.empty())
        return option_label(opt_key);
    static std::map<std::string, int> label_count;
    if (label_count.empty())
        for (const std::string &key : Preset::print_options())
            if (const ConfigOptionDef *d = print_config_def.get(key); d && d->full_label.empty())
                ++label_count[d->label];
    auto it = label_count.find(def->label);
    if (it == label_count.end() || it->second < 2)
        return option_label(opt_key);
    return wxString::Format("%s (%s)", option_label(opt_key), _(from_u8(def->category)));
}

wxString SettingsHints::format_value(const DynamicPrintConfig &config, const std::string &opt_key)
{
    const ConfigOption    *opt = config.option(opt_key);
    const ConfigOptionDef *def = print_config_def.get(opt_key);
    if (!opt || !def) return wxEmptyString;

    auto with_unit = [def](const wxString &v) {
        if (def->sidetext.empty()) return v;
        if (def->sidetext == "%") return v + "%";
        return v + " " + _(from_u8(def->sidetext));
    };

    try {
    switch (def->type) {
    case coBool: return opt->getBool() ? _L("On") : _L("Off");
    case coBools: {
        auto *v = dynamic_cast<const ConfigOptionBools *>(opt);
        return (v && !v->values.empty() && v->values.front()) ? _L("On") : _L("Off");
    }
    case coEnum: {
        int value = opt->getInt();
        if (def->enum_keys_map)
            for (const auto &kv : *def->enum_keys_map)
                if (kv.second == value)
                    for (size_t i = 0; i < def->enum_values.size(); ++i)
                        if (def->enum_values[i] == kv.first)
                            return i < def->enum_labels.size() ? _(from_u8(def->enum_labels[i])) : from_u8(kv.first);
        return from_u8(opt->serialize());
    }
    case coPercent: return num_to_str(opt->getFloat()) + "%";
    case coInt: return with_unit(wxString::Format("%d", opt->getInt()));
    case coFloat: return with_unit(num_to_str(opt->getFloat()));
    case coString: {
        wxString s = from_u8(config.opt_string(opt_key));
        return s.Length() > 40 ? s.Left(38) + wxString::FromUTF8("…") : s;
    }
    default: {
        wxString s = from_u8(opt->serialize());
        return s.Length() > 40 ? s.Left(38) + wxString::FromUTF8("…") : s;
    }
    }
    } catch (const std::exception &) {
    }
    return from_u8(opt->serialize());
}

bool SettingsHints::is_shown_for(const std::string &key) const
{
    return m_popup && m_popup->IsShown() && m_shown_key == key;
}

bool SettingsHints::show_for_option(const std::string &opt_key, const wxRect &anchor)
{
    const Entry *entry = find(opt_key);
    if (!entry) return false;
    if (is_shown_for(opt_key)) return true;

    std::vector<wxString>   footer;
    const ConfigOptionDef  *def = print_config_def.get(opt_key);
    const DynamicPrintConfig *edited   = edited_print_config();
    const DynamicPrintConfig *selected = selected_print_config();
    wxString line;
    auto add = [&line](const wxString &part) {
        if (!line.empty()) line += wxString::FromUTF8("  ·  ");
        line += part;
    };
    if (def && entry->has_usual) {
        wxString unit = def->sidetext.empty() ? wxString() : (def->sidetext == "%" ? wxString("%") : " " + _(from_u8(def->sidetext)));
        add(wxString::Format(_L("Usual: %s to %s"), num_to_str(entry->usual_min), num_to_str(entry->usual_max) + unit));
    }
    if (opt_key == "layer_height" && wxGetApp().preset_bundle) {
        // Real limits of the selected printer/nozzle.
        const DynamicPrintConfig &printer = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        auto *mn = printer.option<ConfigOptionFloats>("min_layer_height");
        auto *mx = printer.option<ConfigOptionFloats>("max_layer_height");
        if (mn && mx && !mn->values.empty() && !mx->values.empty())
            add(wxString::Format(_L("Printer: %s to %s"), num_to_str(mn->values.front()), num_to_str(mx->values.front()) + " mm"));
    } else if (def && (def->type == coPercent || def->type == coInt || def->type == coFloat) && def->min > -FLT_MAX && def->max < 1000.) {
        add(wxString::Format(_L("Limits: %s to %s"), num_to_str(def->min), num_to_str(def->max) + (def->sidetext == "%" ? "%" : "")));
    }
    if (!line.empty()) { footer.push_back(line); line.clear(); }
    if (selected && selected->has(opt_key))
        add(wxString::Format(_L("Profile: %s"), format_value(*selected, opt_key)));
    if (edited && edited->has(opt_key))
        add(wxString::Format(_L("Now: %s"), format_value(*edited, opt_key)));
    if (!line.empty()) footer.push_back(line);

    // The card title is the option's full name: short-view labels may be elided.
    Entry card = *entry;
    if (def) card.title = option_label(opt_key);
    show_card(opt_key, card, anchor, footer);
    return true;
}

bool SettingsHints::show_for_key(const std::string &key, const wxRect &anchor, const wxString &extra_footer)
{
    const Entry *entry = find(key);
    if (!entry) return false;
    if (is_shown_for(key)) return true;
    std::vector<wxString> footer;
    if (!extra_footer.empty()) footer.push_back(extra_footer);
    show_card(key, *entry, anchor, footer);
    return true;
}

void SettingsHints::hide()
{
    m_shown_key.clear();
    if (m_popup && m_popup->IsShown())
        m_popup->Hide();
}

void SettingsHints::bind_hover(wxWindow *win, const std::string &key, std::function<wxString()> footer)
{
    win->Bind(wxEVT_ENTER_WINDOW, [this, win, key, footer](wxMouseEvent &e) {
        e.Skip();
        const wxRect rect = win->GetScreenRect();
        if (key.find(':') == std::string::npos)
            show_for_option(key, rect);
        else
            show_for_key(key, rect, footer ? footer() : wxString());
    });
    win->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &e) {
        e.Skip();
        hide();
    });
}

void SettingsHints::show_card(const std::string &key, const Entry &entry, const wxRect &anchor, const std::vector<wxString> &footer)
{
    MarkdownTip::ExitTip();
    wxWindow *top = wxGetApp().mainframe;
    if (!top) return;
    if (!m_popup) {
        m_popup = new wxPopupWindow(top, wxBORDER_SIMPLE);
    }
    m_popup->Hide();
    m_popup->DestroyChildren();

    const Palette pal   = palette();
    const int     width = top->FromDIP(320);
    const int     pad   = top->FromDIP(12);
    const int     inner = width - 2 * pad;

    wxPanel *panel = new wxPanel(m_popup);
    panel->SetBackgroundColour(pal.bg);
    m_popup->SetBackgroundColour(pal.border);
    auto *sizer = new wxBoxSizer(wxVERTICAL);

    auto make_text = [&](wxWindow *parent, const wxString &txt, const wxFont &font, const wxColour &clr, int wrap) {
        auto *st = new wxStaticText(parent, wxID_ANY, txt);
        st->SetFont(font);
        st->SetForegroundColour(clr);
        st->SetBackgroundColour(parent->GetBackgroundColour());
        st->Wrap(wrap);
        return st;
    };

    sizer->Add(make_text(panel, entry.title, Label::Head_13, pal.text, inner), 0, wxLEFT | wxRIGHT | wxTOP, pad);
    if (!entry.text.empty())
    {
        sizer->Add(make_text(panel, entry.text, Label::Body_12, pal.text, inner), 0, wxLEFT | wxRIGHT, pad);
        sizer->Insert(sizer->GetItemCount() - 1, 0, top->FromDIP(4));
    }

    if (!entry.less_label.empty() || !entry.more_label.empty()) {
        auto *row  = new wxBoxSizer(wxHORIZONTAL);
        const int gap   = top->FromDIP(8);
        const int box_w = (inner - gap) / 2;
        auto make_box = [&](const wxString &label, const wxString &text) {
            auto *box = new wxPanel(panel);
            box->SetBackgroundColour(pal.box);
            auto *bs = new wxBoxSizer(wxVERTICAL);
            bs->Add(make_text(box, label, Label::Head_12, pal.text, box_w - 2 * top->FromDIP(8)), 0, wxALL, top->FromDIP(8));
            bs->Add(make_text(box, text, Label::Body_12, pal.muted, box_w - 2 * top->FromDIP(8)), 0, wxLEFT | wxRIGHT | wxBOTTOM, top->FromDIP(8));
            box->SetSizer(bs);
            box->SetMinSize(wxSize(box_w, -1));
            return box;
        };
        row->Add(make_box(wxString::FromUTF8("← ") + entry.less_label, entry.less_text), 1, wxEXPAND);
        row->AddSpacer(gap);
        row->Add(make_box(entry.more_label + wxString::FromUTF8(" →"), entry.more_text), 1, wxEXPAND);
        sizer->Add(row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, pad);
    }

    if (!entry.options.empty()) {
        const ConfigOptionDef *def = print_config_def.get(key);
        for (const auto &opt : entry.options) {
            wxString label = from_u8(opt.first);
            if (def)
                for (size_t i = 0; i < def->enum_values.size() && i < def->enum_labels.size(); ++i)
                    if (def->enum_values[i] == opt.first) { label = _(from_u8(def->enum_labels[i])); break; }
            auto *row = new wxBoxSizer(wxVERTICAL);
            row->Add(make_text(panel, label, Label::Head_12, pal.text, inner), 0);
            row->Add(make_text(panel, opt.second, Label::Body_12, pal.muted, inner), 0);
            sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        }
    }

    for (const wxString &line : footer)
        sizer->Add(make_text(panel, line, Label::Body_12, pal.muted, inner), 0, wxLEFT | wxRIGHT | wxTOP, pad);
    sizer->AddSpacer(pad);

    panel->SetSizer(sizer);
    panel->SetMinSize(wxSize(width, -1));
    sizer->SetSizeHints(panel);
    auto *outer = new wxBoxSizer(wxVERTICAL);
    outer->Add(panel, 1, wxEXPAND | wxALL, 1);
    m_popup->SetSizer(outer);
    outer->Fit(m_popup);
    m_popup->Layout();

    // Place it to the right of the sidebar, level with the hovered label.
    wxRect side = wxGetApp().plater() ? wxGetApp().sidebar().GetScreenRect() : wxRect();
    int    x    = anchor.GetRight() + top->FromDIP(8);
    if (side.Contains(anchor.GetTopLeft()))
        x = side.GetRight() + top->FromDIP(8);
    int y = anchor.GetTop() - top->FromDIP(10);
    const wxSize sz = m_popup->GetSize();
    int display_idx = wxDisplay::GetFromWindow(top);
    wxRect area = wxDisplay(display_idx == wxNOT_FOUND ? 0u : (unsigned) display_idx).GetClientArea();
    if (y + sz.y > area.GetBottom()) y = area.GetBottom() - sz.y - top->FromDIP(4);
    if (y < area.GetTop()) y = area.GetTop();
    if (x + sz.x > area.GetRight()) x = anchor.GetLeft() - sz.x - top->FromDIP(8);
    m_popup->Position(wxPoint(x, y), wxSize(0, 0));
    m_popup->Show();
    m_shown_key = key;
}

} // namespace GUI
} // namespace Slic3r
