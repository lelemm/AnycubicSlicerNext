#include "ProcessQuickView.hpp"
#include "GUI.hpp"

#include <algorithm>
#include <cstdio>

#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/statbmp.h>
#include <wx/numformatter.h>
#include <wx/dcclient.h>
#include <wx/control.h>
#include <wx/dcgraph.h>

#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "ParamsPanel.hpp"
#include "OptionsGroup.hpp"
#include "Field.hpp"
#include "SettingsHints.hpp"
#include "wxExtensions.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"

namespace Slic3r {
namespace GUI {

static const std::vector<std::string> s_most_used_keys = {
    "wall_loops", "sparse_infill_density", "sparse_infill_pattern", "enable_support", "brim_type"};

static const int s_max_change_rows = 8;

static wxColour accent_colour() { return wxGetApp().dark_mode() ? wxColour("#4C94FF") : wxColour("#0B6BFF"); }

QuickText::QuickText(wxWindow *parent, const wxString &text) : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    wxWindow::SetLabel(text);
    Bind(wxEVT_PAINT, [this](wxPaintEvent &) {
        wxPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        dc.SetFont(GetFont());
        dc.SetTextForeground(GetForegroundColour());
        wxString txt = GetLabel();
        const int w = GetClientSize().x;
        if (dc.GetTextExtent(txt).x > w)
            txt = wxControl::Ellipsize(txt, dc, wxELLIPSIZE_END, w);
        dc.DrawText(txt, 0, (GetClientSize().y - dc.GetTextExtent(txt).y) / 2);
    });
}

void QuickText::SetLabel(const wxString &label)
{
    if (label == GetLabel()) return;
    wxWindow::SetLabel(label);
    InvalidateBestSize();
    Refresh();
}

bool QuickText::SetFont(const wxFont &font)
{
    bool r = wxWindow::SetFont(font);
    InvalidateBestSize();
    return r;
}

wxSize QuickText::DoGetBestSize() const
{
    wxClientDC dc(const_cast<QuickText *>(this));
    dc.SetFont(GetFont());
    wxSize sz = dc.GetTextExtent(GetLabel().empty() ? wxString("Ag") : GetLabel());
    sz.y += FromDIP(2);
    return sz;
}

ScopeSwitch::ScopeSwitch(wxWindow *parent) : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetFont(Label::Body_12);
    SetCursor(wxCURSOR_HAND);
    Bind(wxEVT_PAINT, [this](wxPaintEvent &) {
        wxPaintDC dc(this);
        wxGCDC    gdc(dc);
        render(gdc);
    });
    Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &e) {
        const bool right = e.GetPosition().x >= GetClientSize().x / 2;
        if (right == m_value) return;
        m_value = right;
        Refresh();
        wxCommandEvent evt(wxEVT_TOGGLEBUTTON, GetId());
        evt.SetEventObject(this);
        evt.SetInt(m_value ? 1 : 0);
        GetEventHandler()->ProcessEvent(evt);
    });
}

void ScopeSwitch::SetLabels(const wxString &left, const wxString &right)
{
    m_labels[0] = left;
    m_labels[1] = right;
    Rescale();
}

void ScopeSwitch::SetValue(bool value)
{
    if (m_value == value) return;
    m_value = value;
    Refresh();
}

void ScopeSwitch::Rescale()
{
    InvalidateBestSize();
    SetMinSize(GetBestSize());
    SetSize(GetBestSize());
    if (GetParent()) GetParent()->Layout();
    Refresh();
}

wxSize ScopeSwitch::DoGetBestSize() const
{
    wxClientDC dc(const_cast<ScopeSwitch *>(this));
    dc.SetFont(GetFont().Bold());
    const int pad = FromDIP(12);
    int seg = std::max(dc.GetTextExtent(m_labels[0]).x, dc.GetTextExtent(m_labels[1]).x) + 2 * pad;
    int max_w = GetMaxWidth();
    int w = 2 * seg + FromDIP(4);
    if (max_w > 0 && w > max_w) w = max_w;
    return wxSize(w, dc.GetTextExtent("Ag").y + FromDIP(12));
}

void ScopeSwitch::render(wxDC &dc)
{
    const bool dark  = wxGetApp().dark_mode();
    const wxSize sz  = GetClientSize();
    const wxColour bg     = GetParent()->GetBackgroundColour();
    const wxColour track  = dark ? wxColour("#3E3E45") : wxColour("#EEEEEE");
    const wxColour thumb  = dark ? wxColour("#5A5A63") : wxColour("#FFFFFF");
    const wxColour border = dark ? wxColour("#5A5A63") : wxColour("#DBDBDB");
    const wxColour text   = dark ? wxColour("#EFEFF0") : wxColour("#262E30");
    const wxColour muted  = dark ? wxColour("#A0A0A6") : wxColour("#6B6B6B");
    const int r = FromDIP(6), inset = FromDIP(2);

    dc.SetBackground(wxBrush(bg));
    dc.Clear();
    dc.SetPen(wxPen(track));
    dc.SetBrush(wxBrush(track));
    dc.DrawRoundedRectangle(0, 0, sz.x, sz.y, r);

    const int half = sz.x / 2;
    wxRect sel(m_value ? half : inset, inset, half - inset, sz.y - 2 * inset);
    dc.SetPen(wxPen(border));
    dc.SetBrush(wxBrush(thumb));
    dc.DrawRoundedRectangle(sel, r - inset);

    for (int i = 0; i < 2; ++i) {
        const bool active = (i == 1) == m_value;
        wxFont f = GetFont();
        if (active) f = f.Bold();
        dc.SetFont(f);
        wxColour c = active ? text : muted;
        if (i == 1 && m_highlight_right && !active) c = wxGetApp().get_label_clr_modified();
        dc.SetTextForeground(c);
        wxRect seg(i == 0 ? 0 : half, 0, half, sz.y);
        wxString lbl = wxControl::Ellipsize(m_labels[i], dc, wxELLIPSIZE_END, seg.width - FromDIP(8));
        wxSize ts = dc.GetTextExtent(lbl);
        dc.DrawText(lbl, seg.x + (seg.width - ts.x) / 2, (sz.y - ts.y) / 2);
    }
}

static wxWindow *make_link(wxWindow *parent, const wxString &text, std::function<void()> on_click)
{
    auto *link = new QuickText(parent, text);
    link->SetFont(Label::Head_12);
    link->SetForegroundColour(accent_colour());
    link->SetCursor(wxCURSOR_HAND);
    link->Bind(wxEVT_LEFT_UP, [on_click](wxMouseEvent &e) {
        e.Skip();
        if (on_click) on_click();
    });
    return link;
}

static wxWindow *make_section_title(wxWindow *parent, const wxString &text)
{
    auto *st = new QuickText(parent, text);
    st->SetFont(Label::Head_13);
    st->SetForegroundColour(wxColour("#363636"));
    return st;
}

static Tab *print_tab() { return wxGetApp().get_tab(Preset::TYPE_PRINT); }

ProcessQuickView::ProcessQuickView(wxWindow *parent)
    : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL)
{
    SetBackgroundColour(*wxWHITE);
    SetScrollRate(0, FromDIP(10));
    build();
    build_footer(parent);
}

ProcessQuickView::~ProcessQuickView() = default;

void ProcessQuickView::build()
{
    const int margin = FromDIP(SidebarProps::ContentMargin());
    const int section_gap = FromDIP(18); // between sections
    const int title_gap   = FromDIP(6);  // between a section title and its content
    m_main_sizer = new wxBoxSizer(wxVERTICAL);

    // ---- Profile strip
    m_profile_title = make_section_title(this, _L("Profile"));
    SettingsHints::get().bind_hover(m_profile_title, "section:profile", [this]() {
        if (m_profile_names.empty() || !wxGetApp().preset_bundle) return wxString();
        const Preset &printer = wxGetApp().preset_bundle->printers.get_selected_preset();
        wxString      name    = from_u8(printer.label(false));
        auto fmt = [](double v) { return wxNumberFormatter::ToString(v, 2); };
        if (m_profile_names.size() == 1)
            return name + ": " + fmt(m_profile_names.front().first) + " mm";
        return wxString::Format(_L("%s: %s to %s mm"), name, fmt(m_profile_names.front().first), fmt(m_profile_names.back().first));
    });
    m_main_sizer->AddSpacer(FromDIP(8));
    m_main_sizer->Add(m_profile_title, 0, wxLEFT | wxRIGHT, margin);

    m_profile_panel = new wxPanel(this);
    m_profile_panel->SetBackgroundColour(*wxWHITE);
    m_profile_panel->SetSizer(new wxBoxSizer(wxVERTICAL));
    m_main_sizer->AddSpacer(title_gap);
    m_main_sizer->Add(m_profile_panel, 0, wxEXPAND | wxLEFT | wxRIGHT, margin);

    auto *captions = new wxBoxSizer(wxHORIZONTAL);
    m_profile_less = new wxStaticText(this, wxID_ANY, _L("More detail"));
    m_profile_more = new wxStaticText(this, wxID_ANY, _L("Faster"));
    for (auto *st : {m_profile_less, m_profile_more}) {
        st->SetFont(Label::Body_10);
        st->SetForegroundColour(wxColour("#6B6B6B"));
    }
    captions->Add(m_profile_less, 0);
    captions->AddStretchSpacer(1);
    captions->Add(m_profile_more, 0);
    m_main_sizer->Add(captions, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    m_main_sizer->GetItem(captions)->SetBorder(FromDIP(3));
    m_main_sizer->GetItem(captions)->SetFlag(wxEXPAND | wxTOP);
    captions->Insert(0, margin, 0);
    captions->Add(margin, 0);

    m_profile_note = new wxStaticText(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    m_profile_note->SetFont(Label::Body_12);
    m_profile_note->SetForegroundColour(wxColour("#6B6B6B"));
    m_main_sizer->Add(m_profile_note, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    m_main_sizer->GetItem(m_profile_note)->SetBorder(margin);

    // ---- Most used
    m_used_title = make_section_title(this, _L("Most used"));
    SettingsHints::get().bind_hover(m_used_title, "section:most_used");
    m_main_sizer->AddSpacer(section_gap);
    m_main_sizer->Add(m_used_title, 0, wxLEFT | wxRIGHT, margin);
    m_main_sizer->AddSpacer(title_gap - FromDIP(4));

    m_used_panel = new wxPanel(this);
    m_used_panel->SetBackgroundColour(*wxWHITE);
    auto *used_sizer = new wxBoxSizer(wxVERTICAL);
    m_used_panel->SetSizer(used_sizer);

    m_main_sizer->Add(m_used_panel, 0, wxEXPAND | wxRIGHT, margin);

    // ---- Changed in profile
    m_changes_header = new wxPanel(this);
    m_changes_header->SetBackgroundColour(*wxWHITE);
    auto *hdr = new wxBoxSizer(wxHORIZONTAL);
    m_changes_title = make_section_title(m_changes_header, wxEmptyString);
    SettingsHints::get().bind_hover(m_changes_title, "section:changed");
    m_save_link = make_link(m_changes_header, _L("Save"), []() {
        if (Tab *tab = print_tab()) tab->save_preset();
    });
    m_discard_link = make_link(m_changes_header, _L("Discard"), []() {
        if (Tab *tab = print_tab()) tab->on_roll_back_value(false);
    });
    hdr->Add(m_changes_title, 1, wxALIGN_CENTER_VERTICAL);
    hdr->Add(m_save_link, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
    hdr->Add(m_discard_link, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(12));
    m_changes_header->SetSizer(hdr);
    m_main_sizer->Add(m_changes_header, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    m_main_sizer->GetItem(m_changes_header)->SetBorder(margin);
    m_main_sizer->GetItem(m_changes_header)->SetFlag(wxEXPAND | wxLEFT | wxRIGHT);
    m_main_sizer->Insert(m_main_sizer->GetItemCount() - 1, 0, section_gap);

    m_changes_list = new wxPanel(this);
    m_changes_list->SetBackgroundColour(*wxWHITE);
    m_changes_list->SetSizer(new wxBoxSizer(wxVERTICAL));
    m_main_sizer->Add(m_changes_list, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);
    m_main_sizer->GetItem(m_changes_list)->SetBorder(margin);
    m_main_sizer->Insert(m_main_sizer->GetItemCount() - 1, 0, title_gap);
    m_main_sizer->GetItem(m_changes_list)->SetFlag(wxEXPAND | wxLEFT | wxRIGHT);
    m_main_sizer->AddSpacer(margin);

    SetSizer(m_main_sizer);
}

void ProcessQuickView::build_footer(wxWindow *footer_parent)
{
    const int margin = FromDIP(SidebarProps::ContentMargin());
    m_footer = new wxPanel(footer_parent);
    m_footer->SetBackgroundColour(*wxWHITE);
    auto *sizer = new wxBoxSizer(wxVERTICAL);

    m_warning_box = new wxPanel(m_footer);
    auto *wsizer  = new wxBoxSizer(wxHORIZONTAL);
    auto *icon    = new wxStaticBitmap(m_warning_box, wxID_ANY, create_scaled_bitmap("obj_warning", m_warning_box, 16));
    m_warning_text = new wxStaticText(m_warning_box, wxID_ANY, wxEmptyString);
    m_warning_text->SetFont(Label::Body_12);
    m_warning_link = make_link(m_warning_box, _L("Show setting"), [this]() {
        if (m_warning_action) m_warning_action(nullptr);
    });
    wsizer->Add(icon, 0, wxALIGN_TOP | wxALL, FromDIP(8));
    wsizer->Add(m_warning_text, 1, wxALIGN_TOP | wxTOP | wxBOTTOM, FromDIP(8));
    wsizer->Add(m_warning_link, 0, wxALIGN_TOP | wxALL, FromDIP(8));
    m_warning_box->SetSizer(wsizer);
    m_warning_box->Bind(wxEVT_SIZE, [this](wxSizeEvent &e) {
        e.Skip();
        const int w = m_warning_box->GetClientSize().x - m_warning_link->GetSize().x - FromDIP(16 + 16 + 24);
        if (w > 50 && m_warning_text->GetLabel() != wxString()) {
            wxString txt = m_warning_text->GetLabel();
            txt.Replace("\n", " ");
            m_warning_text->SetLabel(txt);
            m_warning_text->Wrap(w);
        }
    });
    m_warning_box->Hide();
    sizer->Add(m_warning_box, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, margin);

    m_all_btn = new Button(m_footer, _L("All settings"), "", 0, 0);
    m_all_btn->SetStyle(ButtonStyle::Regular, ButtonType::Expanded);
    m_all_btn->SetToolTip(_L("Show every process setting, grouped by category, with search"));
    m_all_btn->Bind(wxEVT_BUTTON, [](wxCommandEvent &) {
        if (ParamsPanel *pp = wxGetApp().params_panel()) pp->show_all_settings(true);
    });
    sizer->Add(m_all_btn, 0, wxEXPAND | wxALL, margin);
    m_footer->SetSizer(sizer);
    apply_colours();
}

void ProcessQuickView::create_most_used()
{
    // Created on first update: ConfigOptionsGroup::get_option() needs the Sidebar to exist.
    DynamicPrintConfig *cfg = &wxGetApp().preset_bundle->prints.get_edited_preset().config;
    m_og = std::make_shared<ConfigOptionsGroup>(m_used_panel, wxEmptyString, cfg, true);
    m_og->label_width       = 25; // label column takes the free width; fields form one column on the right
    m_og->label_single_line = true;
    m_og->show_modified_dot = true;
    m_og->set_config_category_and_type(wxEmptyString, Preset::TYPE_PRINT);
    for (const std::string &key : s_most_used_keys)
        m_og->append_single_option_line(key);
    m_og->m_on_change = [](const t_config_option_key &opt_key, const boost::any &value) {
        // Same path as the optgroups of the full Process tab.
        if (Tab *tab = print_tab()) {
            tab->update_dirty();
            tab->on_value_change(opt_key, value);
            tab->reload_config();
        }
    };
    m_og->m_get_initial_config = []() { return wxGetApp().preset_bundle->prints.get_selected_preset().config; };
    m_og->m_get_sys_config     = []() {
        const Preset *parent = wxGetApp().preset_bundle->prints.get_selected_preset_parent();
        return parent ? parent->config : wxGetApp().preset_bundle->prints.get_selected_preset().config;
    };
    m_og->have_sys_config = []() { return wxGetApp().preset_bundle->prints.get_selected_preset_parent() != nullptr; };
    m_og->activate();
    m_og->update_visibility(comDevelop); // all five lines always visible
    m_used_panel->GetSizer()->Add(m_og->sizer, 0, wxEXPAND);
    m_used_panel->Layout();
}

void ProcessQuickView::apply_colours()
{
    const bool dark = wxGetApp().dark_mode();
    m_clr_modified  = wxGetApp().get_label_clr_modified();
    if (m_warning_box) {
        m_warning_box->SetBackgroundColour(dark ? wxColour("#3D3322") : wxColour("#FFF4DE"));
        m_warning_text->SetBackgroundColour(m_warning_box->GetBackgroundColour());
        m_warning_text->SetForegroundColour(dark ? wxColour("#EFEFF0") : wxColour("#262E30"));
        m_warning_link->SetBackgroundColour(m_warning_box->GetBackgroundColour());
        m_warning_link->SetForegroundColour(accent_colour());
    }
    for (auto *link : {m_save_link, m_discard_link})
        if (link) link->SetForegroundColour(accent_colour());
}

void ProcessQuickView::schedule_update()
{
    if (m_update_pending) return;
    m_update_pending = true;
    CallAfter([this]() {
        m_update_pending = false;
        update_now();
    });
}

void ProcessQuickView::update_now()
{
    if (!wxGetApp().preset_bundle) return;
    wxWindowUpdateLocker lock(this);
    if (!m_og)
        create_most_used();
    rebuild_profiles();
    reload_most_used();
    rebuild_changes();
    Layout();
    FitInside();
    if (m_footer) m_footer->Layout();
}

void ProcessQuickView::rebuild_profiles()
{
    PresetCollection &prints = wxGetApp().preset_bundle->prints;
    m_profile_names.clear();
    for (const Preset &p : prints()) {
        if (!p.is_system || !p.is_visible || !p.is_compatible) continue;
        const ConfigOptionFloat *lh = p.config.option<ConfigOptionFloat>("layer_height");
        m_profile_names.emplace_back(lh ? lh->value : 0., p.name);
    }
    std::stable_sort(m_profile_names.begin(), m_profile_names.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });

    const Preset &selected   = prints.get_selected_preset();
    const Preset *parent     = prints.get_selected_preset_parent();
    std::string   active_sys = selected.is_system ? selected.name : (parent ? parent->name : std::string());

    m_profile_panel->DestroyChildren();
    wxSizer *outer = m_profile_panel->GetSizer();
    outer->Clear(false);

    const size_t n    = m_profile_names.size();
    // Up to 8 buttons on one row (never wider than a sixth of the panel); more wrap to a second row.
    const int    cols = int(std::max<size_t>(6, std::min<size_t>(n, 8)));
    const int    gap  = FromDIP(4);
    auto        *grid = new wxGridSizer(cols, gap, gap);

    // Several presets can share a layer height: then the label also carries the preset's short name.
    auto count_same = [this](double lh) {
        return std::count_if(m_profile_names.begin(), m_profile_names.end(), [lh](const auto &x) { return std::abs(x.first - lh) < 1e-6; });
    };

    for (const auto &entry : m_profile_names) {
        wxString label = wxNumberFormatter::ToString(entry.first, 2);
        if (count_same(entry.first) > 1) {
            // Same layer height: add the initials of the preset's variant ("0.20mm High Quality @..." -> "0.20 HQ").
            std::string nm = entry.second;
            size_t at = nm.find(" @");
            if (at != std::string::npos) nm = nm.substr(0, at);
            size_t sp = nm.find(' ');
            std::string variant = sp == std::string::npos ? std::string() : nm.substr(sp + 1);
            if (!variant.empty() && variant != "Standard") {
                std::string initials;
                bool start = true;
                for (char c : variant) {
                    if (c == ' ') { start = true; continue; }
                    if (start) initials += char(std::toupper((unsigned char) c));
                    start = false;
                }
                label += " " + from_u8(initials);
            }
        }
        const bool active = entry.second == active_sys;
        auto *btn = new Button(m_profile_panel, label);
        btn->SetFont(active ? Label::Head_12 : Label::Body_12);
        btn->SetCornerRadius(FromDIP(4));
        btn->SetBorderWidth(FromDIP(1));
        btn->SetPaddingSize(FromDIP(wxSize(2, 4)));
        btn->SetMinSize(wxSize(FromDIP(30), FromDIP(28)));
        btn->SetCanFocus(false);
        if (active) {
            btn->SetBackgroundColor(StateColor(std::pair(wxColour("#E8F1FF"), (int) StateColor::Normal)));
            btn->SetBorderColor(StateColor(std::pair(accent_colour(), (int) StateColor::Normal)));
            btn->SetTextColor(StateColor(std::pair(accent_colour(), (int) StateColor::Normal)));
        } else {
            btn->SetBackgroundColor(StateColor(std::pair(wxColour("#F4F4F4"), (int) StateColor::Hovered),
                                               std::pair(wxColour("#FFFFFF"), (int) StateColor::Normal)));
            btn->SetBorderColor(StateColor(std::pair(wxColour("#0B6BFF"), (int) StateColor::Hovered),
                                           std::pair(wxColour("#DBDBDB"), (int) StateColor::Normal)));
            btn->SetTextColor(StateColor(std::pair(wxColour("#262E30"), (int) StateColor::Normal)));
        }
        btn->SetToolTip(from_u8(entry.second));
        const std::string name = entry.second;
        btn->Bind(wxEVT_BUTTON, [name](wxCommandEvent &) {
            // Existing preset selection path (asks about unsaved changes, updates the plater).
            if (Tab *tab = print_tab()) tab->select_preset(name);
        });
        grid->Add(btn, 0, wxEXPAND);
    }
    outer->Add(grid, 0, wxEXPAND);
    wxGetApp().UpdateDarkUIWin(m_profile_panel);
    m_profile_panel->Layout();

    const bool show_strip = n > 0;
    m_profile_panel->Show(show_strip);
    m_profile_less->Show(n > 1);
    m_profile_more->Show(n > 1);

    wxString note;
    if (!show_strip)
        note = _L("No system profiles for this printer.");
    else if (!selected.is_system)
        note = wxString::Format(_L("Using: %s"), from_u8(selected.label(false)));
    m_profile_note->SetLabel(note);
    m_profile_note->SetToolTip(note);
    m_profile_note->Show(!note.empty());
}

void ProcessQuickView::reload_most_used()
{
    if (!m_og) return;
    PresetCollection &prints = wxGetApp().preset_bundle->prints;
    m_og->set_config(&prints.get_edited_preset().config);
    m_og->reload_config();

    const std::vector<std::string> dirty = prints.current_dirty_options();
    static wxColour default_clr;
    default_clr = wxGetApp().get_label_clr_default();
    m_clr_modified = wxGetApp().get_label_clr_modified();
    for (const std::string &key : s_most_used_keys) {
        Field *field = m_og->get_field(key);
        if (!field) continue;
        const bool is_dirty = std::find(dirty.begin(), dirty.end(), key) != dirty.end();
        // calm label; the modified state is the dot drawn by OG_CustomCtrl
        field->m_is_modified_value = is_dirty;
        field->set_label_colour(&default_clr);
    }
    m_og->refresh();
}

void ProcessQuickView::rebuild_changes()
{
    PresetCollection         &prints   = wxGetApp().preset_bundle->prints;
    const DynamicPrintConfig &old_cfg  = prints.get_selected_preset().config;
    const DynamicPrintConfig &new_cfg  = prints.get_edited_preset().config;
    std::vector<std::string>  keys;
    for (std::string key : prints.current_dirty_options()) {
        size_t hash = key.find('#');
        if (hash != std::string::npos) key = key.substr(0, hash);
        if (key == "inherits" || key == "compatible_printers" || key == "compatible_prints" || key == "print_settings_id") continue;
        if (!print_config_def.get(key) || !old_cfg.has(key) || !new_cfg.has(key)) continue;
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    }

    m_changes_list->DestroyChildren();
    wxSizer *sizer = m_changes_list->GetSizer();
    sizer->Clear(false);

    const bool any = !keys.empty();
    m_changes_header->Show(any);
    m_changes_list->Show(any);
    if (!any) return;

    m_changes_title->SetLabel(wxString::Format(_L("Changed in profile · %d"), int(keys.size())));
    m_changes_header->Layout();

    const wxColour muted("#6B6B6B");
    size_t shown = 0;
    for (const std::string &key : keys) {
        if (shown == size_t(s_max_change_rows)) break;
        ++shown;
        auto *row   = new wxPanel(m_changes_list);
        row->SetBackgroundColour(*wxWHITE);
        auto *rs    = new wxBoxSizer(wxHORIZONTAL);
        auto *name  = new wxStaticText(row, wxID_ANY, SettingsHints::option_label_unambiguous(key), wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
        name->SetFont(Label::Body_12);
        name->SetForegroundColour(wxColour("#262E30"));
        // fixed columns: old value right-aligned, arrow, new value left-aligned
        const wxSize val_size(FromDIP(84), -1);
        auto *oldv  = new wxStaticText(row, wxID_ANY, SettingsHints::format_value(old_cfg, key), wxDefaultPosition, val_size, wxST_ELLIPSIZE_END | wxALIGN_RIGHT | wxST_NO_AUTORESIZE);
        wxFont strike = Label::Body_12;
        strike.MakeStrikethrough();
        oldv->SetFont(strike);
        oldv->SetForegroundColour(muted);
        auto *arrow = new wxStaticText(row, wxID_ANY, wxString::FromUTF8("→"));
        arrow->SetFont(Label::Body_12);
        arrow->SetForegroundColour(muted);
        auto *newv  = new wxStaticText(row, wxID_ANY, SettingsHints::format_value(new_cfg, key), wxDefaultPosition, val_size, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
        newv->SetFont(Label::Head_12);
        newv->SetForegroundColour(wxColour("#262E30"));
        oldv->SetMinSize(val_size);
        newv->SetMinSize(val_size);
        oldv->SetToolTip(oldv->GetLabel());
        rs->Add(name, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
        rs->Add(oldv, 0, wxALIGN_CENTER_VERTICAL);
        rs->Add(arrow, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));
        rs->Add(newv, 0, wxALIGN_CENTER_VERTICAL);
        row->SetSizer(rs);
        const wxString tip = wxString::Format(_L("%s: click to show this setting"), SettingsHints::option_label(key));
        auto jump = [key](wxMouseEvent &e) {
            e.Skip();
            wxGetApp().sidebar().jump_to_option(key, Preset::TYPE_PRINT, L"");
        };
        for (wxWindow *w : std::initializer_list<wxWindow *>{row, name, oldv, arrow, newv}) {
            w->SetToolTip(tip);
            w->SetCursor(wxCURSOR_HAND);
            w->Bind(wxEVT_LEFT_UP, jump);
        }
        sizer->Add(row, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(3));
    }
    if (keys.size() > shown) {
        auto *more = make_link(m_changes_list, wxString::Format(_L("+%d more in All settings"), int(keys.size() - shown)), []() {
            if (ParamsPanel *pp = wxGetApp().params_panel()) pp->show_all_settings(true);
        });
        more->SetForegroundColour(accent_colour());
        sizer->Add(more, 0, wxTOP, FromDIP(4));
    }
    // Rows are created after the app's dark-mode pass: map their colours now.
    for (wxWindow *child : m_changes_list->GetChildren())
        if (dynamic_cast<wxPanel *>(child))
            wxGetApp().UpdateDarkUIWin(child);
    m_changes_list->Layout();
}

void ProcessQuickView::set_validation_warning(const std::string &text, const std::string &link, std::function<bool(wxEvtHandler *)> action)
{
    if (!m_warning_box) return;
    m_warning_action   = action;
    m_warning_raw      = text;
    m_warning_raw_link = link;
    if (text.empty()) {
        if (!m_warning_box->IsShown()) return;
        m_warning_box->Hide();
    } else {
        wxString txt = from_u8(text);
        txt.Trim().Trim(false);
        m_warning_text->SetLabel(txt);
        m_warning_link->Show(bool(action) && !link.empty());
        m_warning_box->Show();
        const int w = m_warning_box->GetClientSize().x - FromDIP(120);
        m_warning_text->Wrap(w > 50 ? w : FromDIP(220));
    }
    m_footer->Layout();
    if (wxWindow *p = m_footer->GetParent()) p->Layout();
}

void ProcessQuickView::show_all_settings_button(bool show)
{
    if (m_all_btn && m_all_btn->IsShown() != show) {
        m_all_btn->Show(show);
        m_footer->Layout();
    }
}

void ProcessQuickView::sys_color_changed()
{
    if (m_og) m_og->sys_color_changed();
    apply_colours();
    if (m_all_btn) m_all_btn->SetStyle(ButtonStyle::Regular, ButtonType::Expanded);
    update_now();
}

void ProcessQuickView::msw_rescale()
{
    if (m_og) m_og->msw_rescale();
    if (m_all_btn) m_all_btn->Rescale();
    update_now();
}

} // namespace GUI
} // namespace Slic3r
