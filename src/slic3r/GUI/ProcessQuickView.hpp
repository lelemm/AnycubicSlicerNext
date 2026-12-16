#pragma once

// ui-next: short view of the process settings shown in the Prepare sidebar.
// Profile strip (system process presets of the selected printer), the most
// used options (real option editors bound to the edited print preset), the
// list of options changed from the selected preset with Save / Discard, and
// the validation warnings with their jump-to-setting link.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <wx/scrolwin.h>
#include <wx/panel.h>

class wxBoxSizer;
class wxStaticText;
class wxGridSizer;
class Button;
class Label;

namespace Slic3r {
namespace GUI {

class ConfigOptionsGroup;

// Painted text: unlike wxStaticText on GTK it receives enter/leave/click
// events, which the hint cards and the text links need.
class QuickText : public wxWindow
{
public:
    QuickText(wxWindow *parent, const wxString &text);
    void SetLabel(const wxString &label) override;
    bool SetFont(const wxFont &font) override;

protected:
    wxSize DoGetBestSize() const override;
};

// Two-segment "Project | <object>" switch for the settings header.
// Same interface as the SwitchButton it replaces (value false = left segment);
// sends wxEVT_TOGGLEBUTTON with its own id when the user changes it.
class ScopeSwitch : public wxWindow
{
public:
    explicit ScopeSwitch(wxWindow *parent);
    void SetLabels(const wxString &left, const wxString &right);
    void SetValue(bool value);
    bool GetValue() const { return m_value; }
    // highlight the right label (objects have their own settings)
    void SetHighlightRight(bool highlight) { m_highlight_right = highlight; Refresh(); }
    void Rescale();

protected:
    wxSize DoGetBestSize() const override;

private:
    void render(wxDC &dc);
    wxString m_labels[2];
    bool     m_value           = false;
    bool     m_highlight_right = false;
};

class ProcessQuickView : public wxScrolledWindow
{
public:
    explicit ProcessQuickView(wxWindow *parent);
    ~ProcessQuickView() override;

    // Footer lives in the sidebar below the settings (visible in short and full view):
    // validation warnings + "All settings" button.
    wxPanel *footer() { return m_footer; }

    // Coalesced refresh of everything that depends on the print preset.
    void schedule_update();
    void update_now();

    // Validation warning mirrored from Plater (empty text clears it).
    void set_validation_warning(const std::string &text, const std::string &link, std::function<bool(wxEvtHandler *)> action);

    const std::string &validation_warning_text() const { return m_warning_raw; }
    const std::string &validation_warning_link() const { return m_warning_raw_link; }
    std::function<bool(wxEvtHandler *)> validation_warning_action() const { return m_warning_action; }

    void show_all_settings_button(bool show);
    void sys_color_changed();
    void msw_rescale();

private:
    void build();
    void build_footer(wxWindow *footer_parent);
    void rebuild_profiles();
    void rebuild_changes();
    void create_most_used();
    void reload_most_used();
    void apply_colours();

    wxBoxSizer   *m_main_sizer      = nullptr;
    // profile strip
    wxWindow     *m_profile_title   = nullptr;
    wxPanel      *m_profile_panel   = nullptr;
    wxStaticText *m_profile_less    = nullptr;
    wxStaticText *m_profile_more    = nullptr;
    wxStaticText *m_profile_note    = nullptr;
    std::vector<std::pair<double, std::string>> m_profile_names; // layer height, preset name (sorted)
    // most used
    wxWindow     *m_used_title      = nullptr;
    wxPanel      *m_used_panel      = nullptr;
    std::shared_ptr<ConfigOptionsGroup> m_og;
    // changes
    wxPanel      *m_changes_header  = nullptr;
    wxWindow     *m_changes_title   = nullptr;
    wxWindow     *m_save_link       = nullptr;
    wxWindow     *m_discard_link    = nullptr;
    wxPanel      *m_changes_list    = nullptr;
    // footer
    wxPanel      *m_footer          = nullptr;
    wxPanel      *m_warning_box     = nullptr;
    wxStaticText *m_warning_text    = nullptr;
    wxWindow     *m_warning_link    = nullptr;
    std::function<bool(wxEvtHandler *)> m_warning_action;
    std::string   m_warning_raw, m_warning_raw_link;
    Button       *m_all_btn         = nullptr;

    wxColour      m_clr_modified;
    bool          m_update_pending  = false;
};

} // namespace GUI
} // namespace Slic3r
