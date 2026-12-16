#pragma once

#include "wx/wxprec.h"
#include "wx/aui/auibar.h"

#include "SelectMachine.hpp"
#include "DeviceManager.hpp"


using namespace Slic3r::GUI;

// ui-next: single-row application header.
// [app menu (logo)] [project name + unsaved dot]  [Home | Prepare | Preview | Device]  [search] [slice/print] [window buttons]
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

    // Builds the tab buttons, the search button, the given side tools (slice / print buttons)
    // and the window buttons. Called once by MainFrame after the notebook pages exist.
    // tabs: (notebook page index, label)
    void FinishLayout(const std::vector<std::pair<int, wxString>>& tabs, wxBoxSizer* side_tools);
    void SetActiveTab(int page);
    int  GetActiveTab() const { return m_active_tab; }
    bool IsTabItem(int tool_id) const;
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

    void SaveNormalRect();

    void UpdateTheme();
    void OnFrameResized();
    void OnBarResized(wxSizeEvent& e);

private:
    void load_bitmaps();
    void balance_title_width();
    void realize_bar();

    wxFrame* m_frame;
    wxAuiToolBarItem* m_app_menu_item { nullptr };
    wxAuiToolBarItem* m_title_item { nullptr };
    wxAuiToolBarItem* m_search_item { nullptr };
    wxAuiToolBarItem* maximize_btn { nullptr };
    wxControl*        m_side_tools_holder { nullptr };
    wxSize            m_side_tools_applied;
    wxRect m_normalRect;
    wxPoint m_delta;
    wxMenu m_top_menu;
    wxMenu* m_calib_menu { nullptr }; // owned by m_top_menu once attached

    wxString m_title_full;
    bool     m_title_dirty { false };
    int      m_active_tab { -1 };
    std::vector<int> m_tab_ids;

    wxBitmap maximize_bitmap;
    wxBitmap window_bitmap;

    int m_toolbar_h;
    bool m_skip_popup_app_menu;
    bool m_balancing { false };
};
