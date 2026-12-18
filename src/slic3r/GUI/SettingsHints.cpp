#include "SettingsHints.hpp"
#include "GUI.hpp"

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <memory>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <wx/popupwin.h>
#include <wx/dcclient.h>
#include <wx/graphics.h>
#include <wx/timer.h>
#include <wx/display.h>
#include <wx/utils.h>

#include "libslic3r/Utils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "MarkdownTip.hpp"
#include "MainFrame.hpp"
#include "Widgets/Label.hpp"
#include "wxExtensions.hpp"

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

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
    wxColour bg, border, text, text2, muted, box, track, accent;
};

Palette palette()
{
    if (wxGetApp().dark_mode())
        return {wxColour("#2D2D31"), wxColour("#4A4A51"), wxColour("#EFEFF0"), wxColour("#C6C6CC"), wxColour("#9A9AA2"),
                wxColour("#36363D"), wxColour("#45454D"), wxColour("#4DB6AC")};
    return {wxColour("#FFFFFF"), wxColour("#DDE1E7"), wxColour("#1F2629"), wxColour("#465063"), wxColour("#7A8496"),
            wxColour("#F6F7F9"), wxColour("#E9ECF0"), wxColour("#009688")};
}

// Value of a numeric option, for the scale on the card.
bool numeric_value(const DynamicPrintConfig &config, const std::string &key, double &out)
{
    const ConfigOption *opt = config.option(key);
    if (!opt) return false;
    switch (opt->type()) {
    case coInt:     out = double(opt->getInt()); return true;
    case coFloat:
    case coPercent: out = opt->getFloat(); return true;
    default:        return false;
    }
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

// ---------------------------------------------------------------------------------------------------------
// The card: one custom-drawn popup, rounded, with a border.

class HintCard : public wxPopupWindow
{
public:
    struct Seg { wxString text; bool bold; };
    struct Data
    {
        wxString title, text;
        wxString less_label, less_text, more_label, more_text;
        std::vector<std::pair<wxString, wxString>> options; // label, explanation
        bool   has_scale = false, has_band = false;
        double band_from = 0., band_to = 0.; // fractions of the track
        double tick = -1., dot = -1.;        // profile value, current value; < 0 = not shown
        std::vector<std::vector<Seg>> meta;  // lines of "label: value" parts
        std::vector<wxString>         notes; // small muted lines at the bottom
    };

    explicit HintCard(wxWindow *parent)
    {
        // Opaque window cut to a rounded shape. A window with an alpha channel (for a soft shadow) was tried:
        // on XWayland under Hyprland it is never shown.
        Create(parent, wxBORDER_NONE);
        SetBackgroundStyle(wxBG_STYLE_PAINT);
#ifdef __WXGTK__
        // wxPopupWindow declares no window type. Compositors then treat it as a window that wants the
        // keyboard focus (Hyprland does): the main window loses focus, the mouse "leaves" the setting, the
        // card is closed, and it starts over. Declared as a tooltip it is shown without taking focus.
        if (GtkWidget *w = static_cast<GtkWidget *>(GetHandle())) {
            gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_TOOLTIP);
            gtk_window_set_accept_focus(GTK_WINDOW(w), FALSE);
            gtk_window_set_focus_on_map(GTK_WINDOW(w), FALSE);
        }
#endif
        Bind(wxEVT_PAINT, &HintCard::on_paint, this);
        m_delay.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { present(); });
        m_watch.Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
            // Leave events are not reliable across child windows and scrolling: close when the mouse is gone.
            if (!m_keep.Contains(wxGetMousePosition()))
                dismiss();
        });
    }

    // Show `data` next to `anchor`. A first card waits a moment, so that crossing the panel does not flash cards;
    // while one is up, the next replaces it at once.
    void request(const Data &data, const wxRect &anchor)
    {
        m_data   = data;
        m_anchor = anchor;
        m_keep   = anchor;
        m_keep.Inflate(FromDIP(3));
        if (IsShown())
            present();
        else
            m_delay.StartOnce(350);
    }

    void dismiss()
    {
        m_delay.Stop();
        m_watch.Stop();
        if (IsShown())
            Hide();
    }

    bool active() const { return IsShown() || m_delay.IsRunning(); }

    // Same card, hovered from another place (the option's name, then its field): follow the mouse there.
    void keep(const wxRect &anchor)
    {
        m_keep = anchor;
        m_keep.Inflate(FromDIP(3));
    }

private:
    struct Op
    {
        enum Kind { Text, Box, Track, Band, Tick, Dot } kind;
        wxRect   r;
        wxString s;
        wxFont   font;
        wxColour colour;
    };

    // Word-wraps `text`; the first line is `first_indent` narrower (something else is already on it).
    static std::vector<wxString> wrap(wxDC &dc, const wxFont &font, const wxString &text, int width, int first_indent = 0)
    {
        std::vector<wxString> out;
        dc.SetFont(font);
        for (const wxString &para : wxSplit(text, '\n', '\0')) {
            wxString line;
            for (const wxString &word : wxSplit(para, ' ', '\0')) {
                if (word.empty()) continue;
                wxString cand = line.empty() ? word : line + " " + word;
                const int room = out.empty() ? width - first_indent : width;
                if (dc.GetTextExtent(cand).x > room && (!line.empty() || (out.empty() && first_indent > 0))) {
                    out.push_back(line); // may be empty: the first word does not fit beside the label
                    line = word;
                } else
                    line = cand;
            }
            if (!line.empty()) out.push_back(line);
        }
        return out;
    }

    // Adds wrapped text at (x, y); returns the y below it.
    int add_text(wxDC &dc, const wxString &text, const wxFont &font, const wxColour &clr, int x, int y, int width)
    {
        dc.SetFont(font);
        const int lh = dc.GetCharHeight() + FromDIP(2);
        for (const wxString &line : wrap(dc, font, text, width)) {
            m_ops.push_back({Op::Text, wxRect(x, y, width, lh), line, font, clr});
            y += lh;
        }
        return y;
    }

    void layout()
    {
        const Palette pal = palette();
        wxClientDC    dc(this);
        m_ops.clear();
        const int W = FromDIP(316), pad = FromDIP(14), inner = W - 2 * pad;
        const int x0 = pad;
        int       y  = pad;

        const wxFont f_title = Label::Head_14, f_body = Label::Body_12, f_bold = Label::Head_12, f_small = Label::Body_11;
        wxFont f_small_bold = f_small.Bold();

        y = add_text(dc, m_data.title, f_title, pal.text, x0, y, inner);
        if (!m_data.text.empty())
            y = add_text(dc, m_data.text, f_body, pal.text2, x0, y + FromDIP(4), inner);

        if (!m_data.less_label.empty() || !m_data.more_label.empty()) {
            y += FromDIP(12);
            const int gap = FromDIP(8), bpad = FromDIP(9), bw = (inner - gap) / 2;
            const size_t box_at = m_ops.size();
            m_ops.push_back({Op::Box, wxRect(), "", wxFont(), pal.box});
            m_ops.push_back({Op::Box, wxRect(), "", wxFont(), pal.box});
            int bottom = y;
            for (int side = 0; side < 2; ++side) {
                const int bx = x0 + side * (bw + gap);
                int by = y + bpad;
                const wxString label = side == 0 ? wxString::FromUTF8("\xE2\x86\x90  ") + m_data.less_label
                                                 : m_data.more_label + wxString::FromUTF8("  \xE2\x86\x92");
                by = add_text(dc, label, f_bold, pal.text, bx + bpad, by, bw - 2 * bpad);
                by = add_text(dc, side == 0 ? m_data.less_text : m_data.more_text, f_body, pal.text2, bx + bpad, by + FromDIP(3), bw - 2 * bpad);
                bottom = std::max(bottom, by + bpad);
            }
            m_ops[box_at].r     = wxRect(x0, y, bw, bottom - y);
            m_ops[box_at + 1].r = wxRect(x0 + bw + gap, y, bw, bottom - y);
            y = bottom;
        }

        if (!m_data.options.empty()) {
            y += FromDIP(6);
            // "Label: explanation", the explanation continuing on the label's line
            for (const auto &opt : m_data.options) {
                y += FromDIP(5);
                const wxString label = opt.first + ":";
                dc.SetFont(f_bold);
                const int lw = dc.GetTextExtent(label).x + FromDIP(5);
                dc.SetFont(f_body);
                const int lh = dc.GetCharHeight() + FromDIP(2);
                m_ops.push_back({Op::Text, wxRect(x0, y, lw, lh), label, f_bold, pal.text});
                const std::vector<wxString> lines = wrap(dc, f_body, opt.second, inner, lw);
                for (size_t i = 0; i < lines.size(); ++i) {
                    if (!lines[i].empty())
                        m_ops.push_back({Op::Text, wxRect(i == 0 ? x0 + lw : x0, y, inner, lh), lines[i], f_body, pal.text2});
                    y += lh;
                }
                if (lines.empty()) y += lh;
            }
        }

        if (m_data.has_scale) {
            y += FromDIP(18);
            const int tx = x0 + FromDIP(5), tw = inner - FromDIP(10), th = FromDIP(4);
            m_ops.push_back({Op::Track, wxRect(tx, y, tw, th), "", wxFont(), pal.track});
            if (m_data.has_band)
                m_ops.push_back({Op::Band, wxRect(tx + int(m_data.band_from * tw), y, std::max(th, int((m_data.band_to - m_data.band_from) * tw)), th), "", wxFont(), pal.accent});
            if (m_data.tick >= 0.)
                m_ops.push_back({Op::Tick, wxRect(tx + int(m_data.tick * tw) - FromDIP(1), y - FromDIP(4), FromDIP(2), FromDIP(12)), "", wxFont(), pal.muted});
            if (m_data.dot >= 0.) {
                const int d = FromDIP(12);
                m_ops.push_back({Op::Dot, wxRect(tx + int(m_data.dot * tw) - d / 2, y + th / 2 - d / 2, d, d), "", wxFont(), pal.accent});
            }
            y += th + FromDIP(4);
        }

        // "Usual: 2 to 4 · Profile: 2 · Now: 3", values in bold, wrapped by part.
        dc.SetFont(f_small);
        const int      slh = dc.GetCharHeight() + FromDIP(3);
        const wxString sep = wxString::FromUTF8("  \xC2\xB7  ");
        for (const auto &line : m_data.meta) {
            y += FromDIP(m_data.has_scale ? 6 : 10);
            int x = x0;
            for (size_t i = 0; i < line.size();) {
                // one part = a plain label followed by its bold value
                int part_w = 0;
                size_t k = i;
                do {
                    dc.SetFont(line[k].bold ? f_small_bold : f_small);
                    part_w += dc.GetTextExtent(line[k].text).x;
                } while (!line[k++].bold && k < line.size());
                dc.SetFont(f_small);
                const int sep_w = dc.GetTextExtent(sep).x;
                if (x > x0 && x + sep_w + part_w > x0 + inner) { x = x0; y += slh; }
                if (x > x0) {
                    m_ops.push_back({Op::Text, wxRect(x, y, sep_w, slh), sep, f_small, pal.muted});
                    x += sep_w;
                }
                for (; i < k; ++i) {
                    const wxFont &f = line[i].bold ? f_small_bold : f_small;
                    dc.SetFont(f);
                    const int w = dc.GetTextExtent(line[i].text).x;
                    m_ops.push_back({Op::Text, wxRect(x, y, w, slh), line[i].text, f, line[i].bold ? pal.text : pal.muted});
                    x += w;
                }
            }
            y += slh;
        }

        if (!m_data.notes.empty()) {
            y += FromDIP(8);
            for (const wxString &note : m_data.notes)
                y = add_text(dc, note, f_small, pal.muted, x0, y, inner);
        }

        y += pad;
        m_card = wxRect(0, 0, W, y);
        SetSize(m_card.GetSize());
        wxGraphicsPath path = wxGraphicsRenderer::GetDefaultRenderer()->CreatePath();
        path.AddRoundedRectangle(0, 0, m_card.width, m_card.height, FromDIP(12));
        SetShape(path);
    }

    void present()
    {
        wxWindow *top = wxGetApp().mainframe;
        if (!top || !m_keep.Contains(wxGetMousePosition())) { // the mouse left during the delay
            dismiss();
            return;
        }
        MarkdownTip::ExitTip();
        layout();

        // To the right of the sidebar, level with the hovered row; on the other side when there is no room.
        const wxRect side = wxGetApp().plater() ? wxGetApp().sidebar().GetScreenRect() : wxRect();
        const int    gap  = FromDIP(8);
        int x = (side.Contains(m_anchor.GetTopLeft()) ? side.GetRight() : m_anchor.GetRight()) + gap;
        int y = m_anchor.GetTop() - FromDIP(14);
        const int idx  = wxDisplay::GetFromWindow(top);
        const wxRect area = wxDisplay(idx == wxNOT_FOUND ? 0u : (unsigned) idx).GetClientArea();
        if (x + m_card.width > area.GetRight())
            x = (side.Contains(m_anchor.GetTopLeft()) ? side.GetLeft() : m_anchor.GetLeft()) - m_card.width - gap;
        if (y + m_card.height > area.GetBottom()) y = area.GetBottom() - m_card.height - FromDIP(4);
        if (y < area.GetTop()) y = area.GetTop();
        Move(x, y);
        if (!IsShown())
            Show();
        Refresh();
        m_watch.Start(200);
    }

    void on_paint(wxPaintEvent &)
    {
        wxPaintDC dc(this);
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const Palette pal = palette();
        const double  r   = FromDIP(12);

        // The window is rectangular under its rounded shape: paint all of it, then the border.
        gc->SetBrush(wxBrush(pal.bg));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRectangle(0, 0, m_card.width, m_card.height);
        gc->SetBrush(wxBrush(pal.bg));
        gc->SetPen(wxPen(pal.border, 1));
        gc->DrawRoundedRectangle(m_card.x + .5, m_card.y + .5, m_card.width - 1, m_card.height - 1, r);

        for (const Op &op : m_ops) {
            switch (op.kind) {
            case Op::Text:
                gc->SetFont(op.font, op.colour);
                gc->DrawText(op.s, op.r.x, op.r.y);
                break;
            case Op::Box:
                gc->SetBrush(wxBrush(op.colour));
                gc->SetPen(wxPen(pal.border, 1));
                gc->DrawRoundedRectangle(op.r.x + .5, op.r.y + .5, op.r.width - 1, op.r.height - 1, FromDIP(8));
                break;
            case Op::Track:
            case Op::Band:
            case Op::Tick: {
                wxColour c = op.colour;
                if (op.kind == Op::Band) c = wxColour(c.Red(), c.Green(), c.Blue(), 110);
                gc->SetBrush(wxBrush(c));
                gc->SetPen(*wxTRANSPARENT_PEN);
                gc->DrawRoundedRectangle(op.r.x, op.r.y, op.r.width, op.r.height, std::min(op.r.width, op.r.height) / 2.);
                break;
            }
            case Op::Dot:
                gc->SetBrush(wxBrush(op.colour));
                gc->SetPen(wxPen(pal.bg, FromDIP(2)));
                gc->DrawEllipse(op.r.x, op.r.y, op.r.width, op.r.height);
                break;
            }
        }
    }

    Data            m_data;
    wxRect          m_anchor, m_keep, m_card;
    std::vector<Op> m_ops;
    wxTimer         m_delay, m_watch;
};

HintCard *SettingsHints::card()
{
    if (!m_popup && wxGetApp().mainframe)
        m_popup = new HintCard(wxGetApp().mainframe);
    return m_popup;
}

bool SettingsHints::is_shown_for(const std::string &key) const
{
    return m_popup && m_popup->active() && m_shown_key == key;
}

bool SettingsHints::covers(const std::string &opt_key)
{
    if (find(opt_key)) return true;
    const ConfigOptionDef *def = print_config_def.get(opt_key);
    return def && !def->tooltip.empty();
}

namespace {

// "Usual: 2 to 4" -> plain "Usual: " + bold "2 to 4"
void add_part(std::vector<HintCard::Seg> &line, const wxString &formatted)
{
    const int pos = formatted.Find(": ");
    if (pos == wxNOT_FOUND) {
        line.push_back({formatted, true});
        return;
    }
    line.push_back({formatted.Left(pos + 2), false});
    line.push_back({formatted.Mid(pos + 2), true});
}

} // namespace

bool SettingsHints::show_for_option(const std::string &opt_key, const wxRect &anchor, bool with_wiki)
{
    const Entry           *entry = find(opt_key);
    const ConfigOptionDef *def   = print_config_def.get(opt_key);
    if (!entry && !(def && !def->tooltip.empty())) return false;
    if (is_shown_for(opt_key)) {
        m_popup->keep(anchor);
        return true;
    }
    HintCard *popup = card();
    if (!popup) return false;

    HintCard::Data data;
    int            hidden_options = 0;
    data.title = def ? option_label(opt_key) : entry->title;
    if (entry) {
        data.text       = entry->text;
        data.less_label = entry->less_label;
        data.less_text  = entry->less_text;
        data.more_label = entry->more_label;
        data.more_text  = entry->more_text;
        // Long lists (the infill pattern has 26 choices) would not fit: the current choice first, then the
        // others in the option's own order up to a limit, and a line saying how many were left out.
        const size_t max_options = 7;
        std::string  current;
        if (const DynamicPrintConfig *cfg = edited_print_config(); cfg && def && def->enum_keys_map)
            if (const ConfigOption *o = cfg->option(opt_key); o && o->type() == coEnum) {
                const int v = o->getInt();
                for (const auto &kv : *def->enum_keys_map)
                    if (kv.second == v) { current = kv.first; break; }
            }
        auto add_option = [&](const std::pair<std::string, wxString> &opt) {
            wxString label = from_u8(opt.first);
            if (def)
                for (size_t i = 0; i < def->enum_values.size() && i < def->enum_labels.size(); ++i)
                    if (def->enum_values[i] == opt.first) { label = _(from_u8(def->enum_labels[i])); break; }
            data.options.emplace_back(label, opt.second);
        };
        const bool capped = entry->options.size() > max_options;
        if (capped)
            for (const auto &opt : entry->options)
                if (opt.first == current) add_option(opt);
        for (const auto &opt : entry->options) {
            if (capped && opt.first == current) continue;
            if (data.options.size() >= max_options) break;
            add_option(opt);
        }
        hidden_options = int(entry->options.size() - data.options.size());
    }
    if (data.text.empty() && def) { // no written entry: the option's own description
        data.text = _(from_u8(def->tooltip));
        edit_tooltip(data.text);
    }

    const DynamicPrintConfig *edited   = edited_print_config();
    const DynamicPrintConfig *selected = selected_print_config();
    const bool   numeric = def && (def->type == coPercent || def->type == coInt || def->type == coFloat);
    const bool   limited = numeric && def->min > -FLT_MAX && def->max < 1000.;
    const wxString pct   = def && def->sidetext == "%" ? wxString("%") : wxString();
    const wxString unit  = !def || def->sidetext.empty() ? wxString() : (def->sidetext == "%" ? pct : " " + _(from_u8(def->sidetext)));

    double printer_lo = 0., printer_hi = 0.; // limits that come from the printer instead of the option
    std::vector<HintCard::Seg> line;
    if (entry && entry->has_usual)
        add_part(line, wxString::Format(_L("Usual: %s to %s"), num_to_str(entry->usual_min), num_to_str(entry->usual_max) + unit));
    if (selected && selected->has(opt_key))
        add_part(line, wxString::Format(_L("Profile: %s"), format_value(*selected, opt_key)));
    if (edited && edited->has(opt_key))
        add_part(line, wxString::Format(_L("Now: %s"), format_value(*edited, opt_key)));
    if (!line.empty()) data.meta.push_back(line);
    line.clear();
    if (opt_key == "layer_height" && wxGetApp().preset_bundle) {
        // Real limits of the selected printer/nozzle.
        const DynamicPrintConfig &printer = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        auto *mn = printer.option<ConfigOptionFloats>("min_layer_height");
        auto *mx = printer.option<ConfigOptionFloats>("max_layer_height");
        if (mn && mx && !mn->values.empty() && !mx->values.empty()) {
            add_part(line, wxString::Format(_L("Printer: %s to %s"), num_to_str(mn->values.front()), num_to_str(mx->values.front()) + " mm"));
            printer_lo = mn->values.front();
            printer_hi = mx->values.front();
        }
    } else if (limited)
        add_part(line, wxString::Format(_L("Limits: %s to %s"), num_to_str(def->min), num_to_str(def->max) + pct));
    if (!line.empty()) data.meta.push_back(line);

    // The scale: the option's range (or, when it has no real upper limit, a range around the usual values),
    // the usual band, a tick at the profile value and a dot at the current one.
    double cur = 0., prof = 0.;
    const bool has_cur  = numeric && edited && numeric_value(*edited, opt_key, cur);
    const bool has_prof = numeric && selected && numeric_value(*selected, opt_key, prof);
    const bool by_printer = printer_hi > printer_lo;
    if (numeric && (limited || by_printer || (entry && entry->has_usual)) && (has_cur || has_prof)) {
        double lo = by_printer ? printer_lo : (def->min > -FLT_MAX ? double(def->min) : 0.);
        double hi = by_printer ? printer_hi : (limited ? double(def->max) : 0.);
        if (entry && entry->has_usual) {
            lo = std::min(lo, entry->usual_min);
            if (!by_printer && (!limited || hi > entry->usual_max * 4.)) hi = entry->usual_max * 2.5;
        }
        if (has_cur)  { lo = std::min(lo, cur);  hi = std::max(hi, cur); }
        if (has_prof) { lo = std::min(lo, prof); hi = std::max(hi, prof); }
        if (hi > lo) {
            auto frac = [lo, hi](double v) { return std::min(1., std::max(0., (v - lo) / (hi - lo))); };
            data.has_scale = true;
            if (entry && entry->has_usual) {
                data.has_band  = true;
                data.band_from = frac(entry->usual_min);
                data.band_to   = frac(entry->usual_max);
            }
            if (has_prof) data.tick = frac(prof);
            if (has_cur)  data.dot  = frac(cur);
        }
    }

    if (hidden_options > 0)
        data.notes.push_back(wxString::Format(_L("%d more options in the list."), hidden_options));
    data.notes.push_back(_L("parameter name") + ": " + from_u8(opt_key));
    if (with_wiki)
        data.notes.push_back(_L("Click the name to open its wiki page."));

    m_shown_key = opt_key;
    popup->request(data, anchor);
    return true;
}

bool SettingsHints::show_for_key(const std::string &key, const wxRect &anchor, const wxString &extra_footer)
{
    const Entry *entry = find(key);
    if (!entry) return false;
    if (is_shown_for(key)) {
        m_popup->keep(anchor);
        return true;
    }
    HintCard *popup = card();
    if (!popup) return false;

    HintCard::Data data;
    data.title      = entry->title;
    data.text       = entry->text;
    data.less_label = entry->less_label;
    data.less_text  = entry->less_text;
    data.more_label = entry->more_label;
    data.more_text  = entry->more_text;
    for (const auto &opt : entry->options)
        data.options.emplace_back(from_u8(opt.first), opt.second);
    if (!extra_footer.empty()) {
        std::vector<HintCard::Seg> line;
        add_part(line, extra_footer);
        data.meta.push_back(line);
    }
    m_shown_key = key;
    popup->request(data, anchor);
    return true;
}

void SettingsHints::hide()
{
    m_shown_key.clear();
    if (m_popup)
        m_popup->dismiss();
}

void SettingsHints::bind_hover(wxWindow *win, const std::string &key, std::function<wxString()> footer)
{
    // Composite controls (a text box with its inner entry, a spin control) get the events on their children.
    std::function<void(wxWindow *)> bind = [&](wxWindow *w) {
        w->Bind(wxEVT_ENTER_WINDOW, [this, win, key, footer](wxMouseEvent &e) {
            e.Skip();
            const wxRect rect = win->GetScreenRect();
            if (key.find(':') == std::string::npos)
                show_for_option(key, rect);
            else
                show_for_key(key, rect, footer ? footer() : wxString());
        });
        w->Bind(wxEVT_LEAVE_WINDOW, [this, win](wxMouseEvent &e) {
            e.Skip();
            if (!win->GetScreenRect().Contains(wxGetMousePosition())) // not when it only moved onto a child
                hide();
        });
        for (wxWindow *child : w->GetChildren())
            bind(child);
    };
    bind(win);
}

} // namespace GUI
} // namespace Slic3r
