#pragma once

#include "wx/wxprec.h"
#include "wx/aui/auibar.h"

#include "SelectMachine.hpp"

#include <wx/control.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevDefs.h"

#include <functional>
#include <vector>

class wxFrame;
class wxMenuEvent;
class wxMenuItem;
class wxMouseCaptureLostEvent;
class wxMouseEvent;
class wxWindow;

// ui-next: single-row application header.
// [app menu (logo)] [project name + unsaved dot]  [Home | Prepare | Preview | Device | ...]  [search] [slice/print] [window buttons]
// The tabs mirror the main notebook's pages (by page name), except Project and Calibration, which are reached from
// the application menu.
class BBLTopbar : public wxAuiToolBar
{
public:
    BBLTopbar(wxWindow* pwin, wxFrame* parent);
    BBLTopbar(wxFrame* parent);
    void Init(wxFrame *parent);
    ~BBLTopbar();
    void UpdateToolbarWidth(int width);
    void Rescale();
    void OnIconize(wxAuiToolBarEvent& event);
    void OnFullScreen(wxAuiToolBarEvent& event);
    void OnCloseFrame(wxAuiToolBarEvent& event);
    void OnAppMenuItem(wxAuiToolBarEvent& evt);
    void OnTabItem(wxAuiToolBarEvent& evt);
    void OnSearchItem(wxAuiToolBarEvent& evt);
    void OnMouseLeftDClock(wxMouseEvent& mouse);
    void OnMouseLeftDown(wxMouseEvent& event);
    void OnMouseLeftUp(wxMouseEvent& event);
    void OnMouseMotion(wxMouseEvent& event);
    void OnMouseCaptureLost(wxMouseCaptureLostEvent& event);
    void OnMenuClose(wxMenuEvent& event);

    wxAuiToolBarItem* FindToolByCurrentPosition();

    // Builds the search button, the given side tools (slice / print buttons) and the window buttons.
    // Called once by MainFrame after the side tools exist; the tabs follow the notebook from then on.
    void FinishLayout(wxBoxSizer* side_tools);
    // Name of the notebook page whose tab is drawn as selected.
    const wxString& GetActiveTab() const { return m_active_tab; }
    bool IsTabItem(int tool_id) const;
    const wxString& TabName(int tool_id) const;
    bool IsTitleItem(int tool_id) const;
    bool IsTitleDirty() const { return m_title_dirty; }
    wxColour BgColour() const;
    wxColour FgColour() const;

    // The single application menu (File, Edit, View, Calibration, Preferences, Help, Quit).
    wxMenu *GetTopMenu();
    wxMenu *GetCalibMenu();
    // A leading '*' marks unsaved changes; it is drawn as a dot after the name.
    void SetTitle(wxString title);
    void SetMaximizedSize();
    void SetWindowSize();

    // Kept for compatibility; undo/redo/calibration are no longer loose icons.
    void EnableUndoRedoItems() {}
    void DisableUndoRedoItems() {}
    void EnableUndoRedo(bool, bool) {}

    void SaveNormalRect();

    void UpdateTheme();
    void OnFrameResized();
    void OnBarResized(wxSizeEvent& e);

protected:
#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

private:
    // (page name, label) of the notebook pages that get a tab
    std::vector<std::pair<wxString, wxString>> notebook_tabs() const;
    void sync_tabs();
    void rebuild();
    void load_bitmaps();
    // the slice / print panels and button corners take the bar's colour (2.5 paints them #3B4446 for its dark tab row)
    void apply_side_tools_colours();
    void balance_title_width();
    void realize_bar();
    void add_window_buttons();

    wxFrame* m_frame;
    wxAuiToolBarItem* m_app_menu_item { nullptr };
    wxAuiToolBarItem* m_title_item { nullptr };
    wxAuiToolBarItem* m_search_item { nullptr };
    wxAuiToolBarItem* maximize_btn { nullptr };
    wxControl*        m_side_tools_holder { nullptr };
    wxSize            m_side_tools_applied;
    wxRect m_normalRect;
    wxPoint m_delta;
    // Last mouse position seen by the bar (client coordinates): wxGetMousePosition() is (0,0) on Wayland.
    wxPoint m_last_mouse_position { wxDefaultPosition };
    wxMenu m_top_menu;
    wxMenu* m_calib_menu { nullptr }; // owned by m_top_menu once attached

    wxString m_title_full;
    int      m_title_width { 0 };
    bool     m_title_dirty { false };
    bool     m_layout_finished { false };
    bool     m_window_btns_on_left { false };
    wxString m_active_tab;
    std::vector<std::pair<wxString, wxString>> m_tabs; // (page name, label); tool id = ID_TAB_BASE + index

    wxBitmap maximize_bitmap;
    wxBitmap window_bitmap;

    int m_toolbar_h;
    bool m_skip_popup_app_menu;
    bool m_balancing { false };
};
