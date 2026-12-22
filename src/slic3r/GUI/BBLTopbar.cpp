#include "BBLTopbar.hpp"
#include "wx/artprov.h"
#include "wx/aui/framemanager.h"
#include "wx/display.h"
#include "I18N.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "wxExtensions.hpp"
#include "Plater.hpp"
#include "MainFrame.hpp"
#include "WebViewDialog.hpp"
#include "PartPlate.hpp"
#include "Notebook.hpp"
#include "Tab.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/SideButton.hpp"
#ifdef __WXGTK__
#include "LinuxDisplayBackend.hpp"
#endif
#include "libslic3r/AppConfig.hpp"

#include <boost/log/trivial.hpp>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#define TOPBAR_ICON_SIZE  18
#define TOPBAR_TITLE_WIDTH  240

using namespace Slic3r;
using namespace Slic3r::GUI;

enum CUSTOM_ID
{
    ID_TOP_MENU_TOOL = 3100,
    ID_LOGO,
    ID_TOP_FILE_MENU,
    ID_TOP_DROPDOWN_MENU,
    ID_TITLE,
    ID_MODEL_STORE,
    ID_PUBLISH,
    ID_CALIB,
    ID_SEARCH,
    ID_TOOL_BAR = 3200,
    ID_AMS_NOTEBOOK,
    ID_TAB_BASE = 3300, // + index in m_tabs
    ID_TAB_LAST = 3340,
};

#define TOPBAR_HEIGHT       40
#define TOPBAR_TAB_PADDING  14
#define TOPBAR_TAB_HEIGHT   30
#define TOPBAR_BTN_SIZE     32

static bool topbar_dark() { return wxGetApp().dark_mode(); }

wxColour BBLTopbar::BgColour() const { return topbar_dark() ? wxColour("#2D2D31") : wxColour("#FFFFFF"); }
wxColour BBLTopbar::FgColour() const { return topbar_dark() ? wxColour("#EFEFF0") : wxColour("#262E30"); }
static wxColour topbar_muted()   { return topbar_dark() ? wxColour("#A0A0A6") : wxColour("#6B6B6B"); }
static wxColour topbar_border()  { return topbar_dark() ? wxColour("#4C4C55") : wxColour("#E4E6E8"); }
static wxColour topbar_active()  { return topbar_dark() ? wxColour("#45454D") : wxColour("#ECEEF1"); }
static wxColour topbar_hover()   { return topbar_dark() ? wxColour("#38383E") : wxColour("#F4F5F7"); }
static wxColour topbar_dirty()   { return wxColour("#F08A24"); }

class BBLTopbarArt : public wxAuiDefaultToolBarArt
{
public:
    virtual void DrawLabel(wxDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item, const wxRect& rect) wxOVERRIDE;
    virtual void DrawBackground(wxDC& dc, wxWindow* wnd, const wxRect& rect) wxOVERRIDE;
    virtual void DrawPlainBackground(wxDC& dc, wxWindow* wnd, const wxRect& rect) wxOVERRIDE { DrawBackground(dc, wnd, rect); }
    virtual void DrawButton(wxDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item, const wxRect& rect) wxOVERRIDE;
    virtual wxSize GetToolSize(wxReadOnlyDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item) wxOVERRIDE;
    virtual void DrawSeparator(wxDC& dc, wxWindow* wnd, const wxRect& rect) wxOVERRIDE {}
};

void BBLTopbarArt::DrawLabel(wxDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item, const wxRect& rect)
{
    BBLTopbar* bar = dynamic_cast<BBLTopbar*>(wnd);
    dc.SetFont(Label::Body_14);
    dc.SetTextForeground(bar ? bar->FgColour() : *wxWHITE);

    const bool dirty = bar && bar->IsTitleDirty();
    const int  dot   = wnd->FromDIP(7);
    const int  gap   = wnd->FromDIP(8);
    int avail = rect.width - (dirty ? dot + gap : 0);
    wxString label = wxControl::Ellipsize(item.GetLabel(), dc, wxELLIPSIZE_END, std::max(avail, 10));

    int textWidth = 0, textHeight = 0;
    dc.GetTextExtent(label, &textWidth, &textHeight);

    wxRect clipRect = rect;
    clipRect.width -= 1;
    dc.SetClippingRegion(clipRect);
    int textX = rect.x + 1;
    int textY = rect.y + (rect.height - textHeight) / 2;
    dc.DrawText(label, textX, textY);
    if (dirty) {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(topbar_dirty()));
        dc.DrawEllipse(textX + textWidth + gap, rect.y + (rect.height - dot) / 2, dot, dot);
    }
    dc.DestroyClippingRegion();
}

void BBLTopbarArt::DrawBackground(wxDC& dc, wxWindow* wnd, const wxRect& rect)
{
    BBLTopbar* bar = dynamic_cast<BBLTopbar*>(wnd);
    wxColour bg = bar ? bar->BgColour() : wxColour(38, 46, 48);
    dc.SetPen(wxPen(bg));
    dc.SetBrush(wxBrush(bg));
    wxRect clipRect = rect;
    clipRect.y -= 8;
    clipRect.height += 8;
    dc.SetClippingRegion(clipRect);
    dc.DrawRectangle(rect.x, rect.y - 8, rect.width, rect.height + 8);
    // bottom hairline separating the header from the page
    dc.SetPen(wxPen(topbar_border()));
    dc.DrawLine(rect.x, rect.GetBottom(), rect.GetRight() + 1, rect.GetBottom());
    dc.DestroyClippingRegion();
}

wxSize BBLTopbarArt::GetToolSize(wxReadOnlyDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item)
{
    BBLTopbar* bar = dynamic_cast<BBLTopbar*>(wnd);
    if (bar && bar->IsTabItem(item.GetId())) {
        dc.SetFont(Label::Head_14); // measure with the bold font so the selection does not shift the layout
        int w = 0, h = 0;
        dc.GetTextExtent(item.GetLabel(), &w, &h);
        return wxSize(w + 2 * wnd->FromDIP(TOPBAR_TAB_PADDING), wnd->FromDIP(TOPBAR_TAB_HEIGHT));
    }
    if (item.GetKind() == wxITEM_NORMAL && item.GetLabel().empty())
        return wxSize(wnd->FromDIP(TOPBAR_BTN_SIZE), wnd->FromDIP(TOPBAR_BTN_SIZE));
    return wxAuiDefaultToolBarArt::GetToolSize(dc, wnd, item);
}

void BBLTopbarArt::DrawButton(wxDC& dc, wxWindow* wnd, const wxAuiToolBarItem& item, const wxRect& rect)
{
    BBLTopbar* bar      = dynamic_cast<BBLTopbar*>(wnd);
    const bool disabled = item.GetState() & wxAUI_BUTTON_STATE_DISABLED;
    const bool hover    = !disabled && ((item.GetState() & (wxAUI_BUTTON_STATE_HOVER | wxAUI_BUTTON_STATE_PRESSED)) || item.IsSticky());
    const int  radius   = wnd->FromDIP(6);

    if (bar && bar->IsTabItem(item.GetId())) {
        const bool active = !bar->GetActiveTab().empty() && bar->GetActiveTab() == bar->TabName(item.GetId());
        if (active || hover) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(active ? topbar_active() : topbar_hover()));
            dc.DrawRoundedRectangle(rect, radius);
        }
        dc.SetFont(active ? Label::Head_14 : Label::Body_14);
        dc.SetTextForeground(active ? bar->FgColour() : topbar_muted());
        int w = 0, h = 0;
        dc.GetTextExtent(item.GetLabel(), &w, &h);
        dc.DrawText(item.GetLabel(), rect.x + (rect.width - w) / 2, rect.y + (rect.height - h) / 2);
        return;
    }

    // ORCA resolves the item bitmap with the DPI context used for painting (the item's own window pointer
    // was set before the final DPI was known).
    const wxBitmap bmp = item.GetCurrentBitmapFor(wnd);
    if (hover) {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(item.GetId() == wxID_CLOSE_FRAME ? wxColour("#E81123") : topbar_hover()));
        dc.DrawRoundedRectangle(rect, radius);
    }
    if (bmp.IsOk()) {
        const wxSize bmpSize = bmp.GetScaledSize();
        dc.DrawBitmap(bmp, rect.x + (rect.width - bmpSize.x) / 2, rect.y + (rect.height - bmpSize.y) / 2, true);
    }
}

BBLTopbar::BBLTopbar(wxFrame* parent) 
    : wxAuiToolBar(parent, ID_TOOL_BAR, wxDefaultPosition, wxDefaultSize, wxAUI_TB_TEXT | wxAUI_TB_HORZ_TEXT)
{ 
    Init(parent);
}

BBLTopbar::BBLTopbar(wxWindow* pwin, wxFrame* parent)
    : wxAuiToolBar(pwin, ID_TOOL_BAR, wxDefaultPosition, wxDefaultSize, wxAUI_TB_TEXT | wxAUI_TB_HORZ_TEXT) 
{ 
    Init(parent);
}

static wxBitmap topbar_logo_bitmap(wxWindow* win)
{
    wxImage img;
#if ACNEXT_EDITION_ANYCUBIC
    const char* logo = "AnycubicSlicer.png";
#else
    const char* logo = "OrcaSlicer_192px.png"; // generic edition: no Anycubic branding
#endif
    if (img.LoadFile(Slic3r::var(logo), wxBITMAP_TYPE_PNG)) {
        int sz = win->FromDIP(24);
        img.Rescale(sz, sz, wxIMAGE_QUALITY_HIGH);
        return wxBitmap(img);
    }
    return create_scaled_bitmap("topbar_dropdown", win, TOPBAR_ICON_SIZE);
}

void BBLTopbar::load_bitmaps()
{
    if (m_app_menu_item)
        m_app_menu_item->SetBitmap(topbar_logo_bitmap(this));
    if (m_search_item)
        m_search_item->SetBitmap(create_scaled_bitmap("topbar_ui_search", this, TOPBAR_ICON_SIZE));
    maximize_bitmap = create_scaled_bitmap("topbar_ui_max", this, TOPBAR_ICON_SIZE);
    window_bitmap   = create_scaled_bitmap("topbar_ui_win", this, TOPBAR_ICON_SIZE);
    if (wxAuiToolBarItem* item = FindTool(wxID_ICONIZE_FRAME))
        item->SetBitmap(create_scaled_bitmap("topbar_ui_min", this, TOPBAR_ICON_SIZE));
    if (maximize_btn)
        maximize_btn->SetBitmap(m_frame->IsMaximized() ? window_bitmap : maximize_bitmap);
    if (wxAuiToolBarItem* item = FindTool(wxID_CLOSE_FRAME))
        item->SetBitmap(create_scaled_bitmap("topbar_ui_close", this, TOPBAR_ICON_SIZE));
}

void BBLTopbar::Init(wxFrame* parent) 
{
    SetArtProvider(new BBLTopbarArt());
    // the frame sizer decides our width; Realize() must not shrink the bar to its content
    SetWindowStyleFlag(GetWindowStyleFlag() | wxAUI_TB_NO_AUTORESIZE);
    GetArtProvider()->SetFont(Label::Body_14);
    m_frame = parent;
    m_skip_popup_app_menu = false;
    m_calib_menu = new wxMenu();
#ifdef __linux__
    // upstream option: window buttons at the left edge (GNOME-like desktops configured that way)
    m_window_btns_on_left = wxGetApp().app_config->get("window_buttons_on_left") == "true";
#endif

    wxInitAllImageHandlers();
    SetBackgroundColour(BgColour());

    m_toolbar_h = FromDIP(TOPBAR_HEIGHT);
    m_title_width = FromDIP(TOPBAR_TITLE_WIDTH);

    int client_w = parent->GetClientSize().GetWidth();
    this->SetSize(client_w, m_toolbar_h);
    this->SetMinSize(wxSize(-1, m_toolbar_h));

    // Application menu (logo), title and window buttons; FinishLayout() adds the tabs, the search button
    // and the side tools.
    rebuild();

    this->Bind(wxEVT_MOTION, &BBLTopbar::OnMouseMotion, this);
    this->Bind(wxEVT_MOUSE_CAPTURE_LOST, &BBLTopbar::OnMouseCaptureLost, this);
    this->Bind(wxEVT_MENU_CLOSE, &BBLTopbar::OnMenuClose, this);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnAppMenuItem, this, ID_LOGO);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnTabItem, this, ID_TAB_BASE, ID_TAB_LAST);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnSearchItem, this, ID_SEARCH);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnIconize, this, wxID_ICONIZE_FRAME);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnFullScreen, this, wxID_MAXIMIZE_FRAME);
    this->Bind(wxEVT_AUITOOLBAR_TOOL_DROPDOWN, &BBLTopbar::OnCloseFrame, this, wxID_CLOSE_FRAME);
    this->Bind(wxEVT_LEFT_DCLICK, &BBLTopbar::OnMouseLeftDClock, this);
    this->Bind(wxEVT_LEFT_DOWN, &BBLTopbar::OnMouseLeftDown, this);
    this->Bind(wxEVT_LEFT_UP, &BBLTopbar::OnMouseLeftUp, this);
    this->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& event) {
        m_last_mouse_position = wxDefaultPosition;
        event.Skip();
    });
}

void BBLTopbar::add_window_buttons()
{
    if (m_window_btns_on_left) {
        this->AddTool(wxID_CLOSE_FRAME, "", create_scaled_bitmap("topbar_ui_close", this, TOPBAR_ICON_SIZE));
        this->AddSpacer(FromDIP(2));
        maximize_btn = this->AddTool(wxID_MAXIMIZE_FRAME, "", wxNullBitmap);
        this->AddSpacer(FromDIP(2));
        this->AddTool(wxID_ICONIZE_FRAME, "", create_scaled_bitmap("topbar_ui_min", this, TOPBAR_ICON_SIZE));
    } else {
        this->AddTool(wxID_ICONIZE_FRAME, "", create_scaled_bitmap("topbar_ui_min", this, TOPBAR_ICON_SIZE));
        this->AddSpacer(FromDIP(2));
        maximize_btn = this->AddTool(wxID_MAXIMIZE_FRAME, "", wxNullBitmap);
        this->AddSpacer(FromDIP(2));
        this->AddTool(wxID_CLOSE_FRAME, "", create_scaled_bitmap("topbar_ui_close", this, TOPBAR_ICON_SIZE));
    }
}

// Lays the whole bar out again from m_tabs / m_side_tools_holder. wxAuiToolBar cannot insert items, and the
// notebook's pages change at run time (Device for the selected printer, plug-in tabs, Design), so the tab
// row is rebuilt when they do.
void BBLTopbar::rebuild()
{
    const wxString title_label = m_title_item ? m_title_item->GetLabel() : m_title_full;
    if (m_title_item)
        m_title_width = m_title_item->GetMinSize().GetWidth();
    // wxAuiToolBar keeps raw pointers to the hovered / pressed item; Clear() deletes the items.
    SetHoverItem(nullptr);
    SetPressedItem(nullptr);
    m_actionItem = nullptr;
    m_tipItem    = nullptr;
    Clear(); // items only: the side tools holder is a child window and survives
    m_app_menu_item = m_title_item = m_search_item = maximize_btn = nullptr;

    if (m_window_btns_on_left) {
        this->AddSpacer(FromDIP(6));
        add_window_buttons();
        this->AddSpacer(FromDIP(12));
    } else
        this->AddSpacer(FromDIP(8));

    // Application menu: one menu with everything that used to be split between "File",
    // the hamburger menu and the calibration menu.
    m_app_menu_item = this->AddTool(ID_LOGO, "", topbar_logo_bitmap(this));
    m_app_menu_item->SetShortHelp(_L("Menu"));

    this->AddSpacer(FromDIP(8));
    m_title_item = this->AddLabel(ID_TITLE, title_label, m_title_width > 0 ? m_title_width : FromDIP(TOPBAR_TITLE_WIDTH));
    m_title_item->SetShortHelp(m_title_full);

    this->AddStretchSpacer(1);
    if (m_layout_finished) {
        for (size_t i = 0; i < m_tabs.size() && ID_TAB_BASE + int(i) <= ID_TAB_LAST; ++i) {
            this->AddTool(ID_TAB_BASE + int(i), m_tabs[i].second, wxNullBitmap, wxEmptyString, wxITEM_NORMAL);
            this->AddSpacer(FromDIP(2));
        }
        this->AddStretchSpacer(1);

        m_search_item = this->AddTool(ID_SEARCH, "", create_scaled_bitmap("topbar_ui_search", this, TOPBAR_ICON_SIZE));
        m_search_item->SetShortHelp(_L("Search in settings") + " (" + _L("Ctrl+") + "F)");
        this->AddSpacer(FromDIP(8));

        if (m_side_tools_holder)
            this->AddControl(m_side_tools_holder);
        this->AddSpacer(FromDIP(4));
    }

    if (!m_window_btns_on_left) {
        add_window_buttons();
        this->AddSpacer(FromDIP(6));
    }

    load_bitmaps();
    realize_bar();
    balance_title_width();
}

void BBLTopbar::FinishLayout(wxBoxSizer* side_tools)
{
    if (side_tools) {
        // wxAuiToolBar only hosts wxControls; the slice / print buttons are plain windows, so they
        // go into one container control that keeps their original sizer.
        m_side_tools_holder = new wxControl(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        m_side_tools_holder->SetBackgroundColour(BgColour());
        for (size_t idx = 0; idx < side_tools->GetItemCount(); idx++) {
            if (wxWindow* item_win = side_tools->GetItem(idx)->GetWindow())
                item_win->Reparent(m_side_tools_holder);
            else if (wxSizer* item_sizer = side_tools->GetItem(idx)->GetSizer()) {
                for (size_t j = 0; j < item_sizer->GetItemCount(); j++)
                    if (wxWindow* w = item_sizer->GetItem(j)->GetWindow())
                        w->Reparent(m_side_tools_holder);
            }
        }
        m_side_tools_holder->SetSizer(side_tools);
        side_tools->Layout();
        m_side_tools_applied = side_tools->CalcMin();
        m_side_tools_holder->SetMinSize(m_side_tools_applied);
        m_side_tools_holder->Fit();
        apply_side_tools_colours();
    }
    m_layout_finished = true;
    m_tabs = notebook_tabs();
    rebuild();
    this->SetSize(m_frame->GetClientSize().GetWidth(), m_toolbar_h);

    Bind(wxEVT_SIZE, &BBLTopbar::OnBarResized, this);

    Bind(wxEVT_IDLE, [this](wxIdleEvent& e) {
        e.Skip();
        // The notebook's pages change with the selected printer, plug-ins and features: keep the tabs in sync.
        sync_tabs();
        // The slice / print buttons change their labels (and widths) with the slicing state; keep the toolbar in sync.
        if (!m_side_tools_holder || !m_side_tools_holder->GetSizer())
            return;
        // When the buttons are hidden (Home / Project pages) the sizer reports 0: keep the last size then,
        // a zero-width control breaks wxAuiToolBar's layout.
        const wxSize wanted = m_side_tools_holder->GetSizer()->CalcMin();
        if (wanted.x > 0 && wanted.y > 0 && wanted != m_side_tools_applied) {
            m_side_tools_applied = wanted;
            m_side_tools_holder->SetMinSize(wanted);
            m_side_tools_holder->SetSize(wanted);
            // wxAuiToolBar keeps its own copy of the control size
            if (wxAuiToolBarItem* item = FindTool(m_side_tools_holder->GetId()))
                item->SetMinSize(wanted);
            m_side_tools_holder->Layout();
            realize_bar();
            balance_title_width();
            Refresh();
        }
    });
}

std::vector<std::pair<wxString, wxString>> BBLTopbar::notebook_tabs() const
{
    std::vector<std::pair<wxString, wxString>> tabs;
    MainFrame* main_frame = dynamic_cast<MainFrame*>(m_frame);
    if (!main_frame || !main_frame->m_tabpanel || !wxGetApp().is_editor())
        return tabs;
    Notebook* book = main_frame->m_tabpanel;
    for (size_t i = 0; i < book->GetPageCount(); ++i) {
        const wxString name = book->GetPageName(i);
        // Project and Calibration are opened from the application menu
        if (name.empty() || name == TAB_ID_PROJECT || name == TAB_ID_CALIBRATION)
            continue;
        // Home is an icon-only tab in the notebook
        wxString label = name == TAB_ID_HOME ? _L("Home") : book->GetPageLabel(i);
        if (label.empty())
            label = name;
        tabs.emplace_back(name, label);
    }
    return tabs;
}

void BBLTopbar::sync_tabs()
{
    if (!m_layout_finished)
        return;
    MainFrame* main_frame = dynamic_cast<MainFrame*>(m_frame);
    if (main_frame && main_frame->m_tabpanel) {
        const wxString sel = main_frame->m_tabpanel->GetSelectedPageName();
        if (sel != m_active_tab) {
            m_active_tab = sel;
            Refresh();
        }
    }
    auto tabs = notebook_tabs();
    if (tabs != m_tabs) {
        m_tabs = std::move(tabs);
        rebuild();
        Refresh();
    }
}

// Realize() sets the bar's minimum width to its content; keep only the height so the bar never
// stops the main frame from shrinking (items that do not fit go to the overflow instead).
void BBLTopbar::realize_bar()
{
    Realize();
    SetMinSize(wxSize(-1, m_toolbar_h));
    // the bar spans the frame; give it back the full width
    if (m_frame && m_frame->GetClientSize().GetWidth() > 0 && GetSize().GetWidth() != m_frame->GetClientSize().GetWidth())
        SetSize(m_frame->GetClientSize().GetWidth(), m_toolbar_h);
    // wxAuiToolBar lays its items out (and decides which fit) only in its size handler; run it for the current size
    const bool was_balancing = m_balancing;
    m_balancing = true;
    wxSizeEvent size_evt(GetSize(), GetId());
    size_evt.SetEventObject(this);
    GetEventHandler()->ProcessEvent(size_evt);
    m_balancing = was_balancing;
    Refresh();
}

void BBLTopbar::OnFrameResized()
{
    CallAfter([this]() { balance_title_width(); });
}

void BBLTopbar::OnBarResized(wxSizeEvent& e)
{
    e.Skip();
    if (!m_balancing)
        CallAfter([this]() { balance_title_width(); });
}

// Make the block left of the tabs as wide as the block right of them, so the tabs sit in the middle of the bar,
// and shrink the title when the window is too narrow, so the window buttons never fall into the overflow.
void BBLTopbar::balance_title_width()
{
    if (!m_title_item || !m_sizer || m_balancing)
        return;
    const int bar_w = GetClientSize().GetWidth();
    if (bar_w <= 0)
        return;
    m_balancing = true;
    const int min_title = FromDIP(80);
    const int cur_title = m_title_item->GetMinSize().GetWidth();
    // width of everything except the title
    const int others = m_sizer->GetMinSize().GetWidth() - cur_title;
    // centring: left block (logo + title) as wide as the right block (search, side tools, window buttons)
    const int holder_w    = m_side_tools_holder ? m_side_tools_holder->GetMinSize().GetWidth() : 0;
    const int right_block = holder_w + FromDIP(TOPBAR_BTN_SIZE * 4 + 8 + 4 + 2 + 2 + 6);
    const int left_fixed  = FromDIP(8 + TOPBAR_BTN_SIZE + 8);
    int wanted = std::max(right_block - left_fixed, FromDIP(TOPBAR_TITLE_WIDTH));
    // ...but never more than what is left on this bar
    const int available = bar_w - others - FromDIP(8);
    wanted = std::max(min_title, std::min(wanted, available));
    // ui-next (integration): last resort on very narrow windows (e.g. Portuguese at 1200 px with the MCP
    // indicator): let the file name give up its width so the window buttons never leave the bar.
    // The name stays in the window title.
    if (available < min_title)
        wanted = std::max(FromDIP(1), available);
    if (wanted != cur_title) {
        m_title_item->SetMinSize(wxSize(wanted, -1));
        realize_bar();
    }
    m_balancing = false;
}

bool BBLTopbar::IsTabItem(int tool_id) const
{
    return tool_id >= ID_TAB_BASE && tool_id < ID_TAB_BASE + int(m_tabs.size());
}

const wxString& BBLTopbar::TabName(int tool_id) const
{
    static const wxString none;
    return IsTabItem(tool_id) ? m_tabs[size_t(tool_id - ID_TAB_BASE)].first : none;
}

bool BBLTopbar::IsTitleItem(int tool_id) const { return tool_id == ID_TITLE; }

void BBLTopbar::OnTabItem(wxAuiToolBarEvent& evt)
{
    MainFrame* main_frame = dynamic_cast<MainFrame*>(m_frame);
    if (!main_frame || !main_frame->m_tabpanel || !IsTabItem(evt.GetId()))
        return;
    const int page = main_frame->m_tabpanel->FindPageByName(TabName(evt.GetId()));
    if (page == wxNOT_FOUND)
        return;
    // Same path as the notebook's own tab buttons, so the "preview only" checks still apply.
    wxCommandEvent sel_evt(wxCUSTOMEVT_NOTEBOOK_SEL_CHANGED);
    sel_evt.SetId(page);
    wxPostEvent(main_frame->m_tabpanel, sel_evt);
}

void BBLTopbar::OnSearchItem(wxAuiToolBarEvent& evt)
{
    MainFrame* main_frame = dynamic_cast<MainFrame*>(m_frame);
    if (!main_frame || !main_frame->plater())
        return;
    // The settings search lives in the Prepare view; switch there first if needed.
    if (main_frame->m_tabpanel->GetSelectedPageName() != TAB_ID_PREPARE)
        main_frame->select_tab(wxString(TAB_ID_PREPARE));
    main_frame->CallAfter([main_frame]() {
        if (main_frame->plater() && main_frame->m_tabpanel->GetSelectedPageName() == TAB_ID_PREPARE)
            if (Tab* tab = wxGetApp().get_tab(Preset::TYPE_PRINT))
                tab->start_search();
    });
}

BBLTopbar::~BBLTopbar()
{
    m_app_menu_item = nullptr;
}

void BBLTopbar::apply_side_tools_colours()
{
    if (!m_side_tools_holder)
        return;
    const wxColour bg = BgColour();
    m_side_tools_holder->SetBackgroundColour(bg);
    std::function<void(wxWindow*)> walk = [&](wxWindow* w) {
        for (wxWindow* c : w->GetChildren()) {
            if (auto* btn = dynamic_cast<SideButton*>(c))
                btn->SetBottomColour(bg);
            else if (dynamic_cast<wxPanel*>(c))
                c->SetBackgroundColour(bg);
            walk(c);
            c->Refresh();
        }
    };
    walk(m_side_tools_holder);
}

void BBLTopbar::UpdateTheme()
{
    SetBackgroundColour(BgColour());
    apply_side_tools_colours();
    load_bitmaps();
    Refresh();
}

void BBLTopbar::SaveNormalRect()
{
    m_normalRect = m_frame->GetRect();
}

wxMenu* BBLTopbar::GetTopMenu()
{
    return &m_top_menu;
}

wxMenu* BBLTopbar::GetCalibMenu()
{
    return m_calib_menu;
}

void BBLTopbar::SetTitle(wxString title)
{
    m_title_dirty = title.StartsWith("*");
    if (m_title_dirty)
        title.Remove(0, 1);
    m_title_full = title;
    if (m_title_item) {
        m_title_item->SetLabel(title);
        m_title_item->SetShortHelp(title);
    }
    this->Refresh();
}

void BBLTopbar::SetMaximizedSize()
{
    if (maximize_btn)
        maximize_btn->SetBitmap(maximize_bitmap);
}

void BBLTopbar::SetWindowSize()
{
    if (maximize_btn)
        maximize_btn->SetBitmap(window_bitmap);
}

void BBLTopbar::UpdateToolbarWidth(int width)
{
    this->SetSize(width, m_toolbar_h);
}

void BBLTopbar::Rescale() {
    apply_side_tools_colours();
    GetArtProvider()->SetFont(Label::Body_14);
    m_toolbar_h = FromDIP(TOPBAR_HEIGHT);
    SetMinSize(wxSize(-1, m_toolbar_h));
    load_bitmaps();
    if (m_side_tools_holder && m_side_tools_holder->GetSizer()) {
        m_side_tools_holder->SetMinSize(m_side_tools_holder->GetSizer()->GetMinSize());
        m_side_tools_holder->Layout();
    }
    realize_bar();
}

void BBLTopbar::OnIconize(wxAuiToolBarEvent& event)
{
    m_frame->Iconize();
}

void BBLTopbar::OnFullScreen(wxAuiToolBarEvent& event)
{
#ifdef __WXGTK__
    GtkWindow* gtk_window = GTK_WINDOW(m_frame->m_widget);
    if (gtk_window_is_maximized(gtk_window)) {
        gtk_window_unmaximize(gtk_window);
    }
    else {
        m_normalRect = m_frame->GetRect();
        gtk_window_maximize(gtk_window);
    }
    return;
#endif
    if (m_frame->IsMaximized()) {
        m_frame->Restore();
    }
    else {
        m_normalRect = m_frame->GetRect();
        m_frame->Maximize();
    }
}

void BBLTopbar::OnCloseFrame(wxAuiToolBarEvent& event)
{
    m_frame->Close();
}

void BBLTopbar::OnMouseLeftDClock(wxMouseEvent& mouse)
{
    m_last_mouse_position = mouse.GetPosition();
    wxAuiToolBarItem* item = this->FindToolByPosition(mouse.GetX(), mouse.GetY());
    // check whether mouse is not on any tool item
    if (item != NULL && item != m_title_item) {
        mouse.Skip();
        return;
    }

    wxAuiToolBarEvent evt;
    OnFullScreen(evt);
}

void BBLTopbar::OnAppMenuItem(wxAuiToolBarEvent& evt)
{
    wxAuiToolBar* tb = static_cast<wxAuiToolBar*>(evt.GetEventObject());

    tb->SetToolSticky(evt.GetId(), true);

    if (!m_skip_popup_app_menu) {
        auto rec = this->GetToolRect(ID_LOGO);
        GetParent()->PopupMenu(&m_top_menu, wxPoint(rec.GetLeft(), this->GetSize().GetHeight() - 2));
    }
    else {
        m_skip_popup_app_menu = false;
    }

    // make sure the button is "un-stuck"
    tb->SetToolSticky(evt.GetId(), false);
}

void BBLTopbar::OnMouseLeftDown(wxMouseEvent& event)
{
    m_last_mouse_position = event.GetPosition();
    // Event-relative coordinates converted to screen: wxGetMousePosition() returns (0,0) on Wayland.
    wxPoint mouse_pos = this->ClientToScreen(event.GetPosition());
    wxPoint frame_pos = m_frame->GetScreenPosition();
    wxAuiToolBarItem* item = this->FindToolByPosition(event.GetX(), event.GetY());
    m_delta = mouse_pos - frame_pos;

    if (item == NULL || item == m_title_item)
    {
#ifdef __WXMSW__
        CaptureMouse();
        ReleaseMouse();
        ::PostMessage((HWND) m_frame->GetHandle(), WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(mouse_pos.x, mouse_pos.y));
        return;
#elif defined(__WXGTK__)
        // window-manager drag: smoother, and the only way to move a window on Wayland
        gtk_window_begin_move_drag(GTK_WINDOW(m_frame->m_widget), 1, mouse_pos.x, mouse_pos.y, gtk_get_current_event_time());
        return;
#else
        CaptureMouse();
#endif
    }

    event.Skip();
}

void BBLTopbar::OnMouseLeftUp(wxMouseEvent& event)
{
    m_last_mouse_position = event.GetPosition();
    if (HasCapture())
    {
        ReleaseMouse();
    }

    event.Skip();
}

void BBLTopbar::OnMouseMotion(wxMouseEvent& event)
{
    m_last_mouse_position = event.GetPosition();
    wxPoint mouse_pos = this->ClientToScreen(event.GetPosition());

    if (!HasCapture()) {
        event.Skip();
        return;
    }

    if (event.Dragging() && event.LeftIsDown())
    {
        // leave max state and adjust position 
        if (m_frame->IsMaximized()) {
            wxRect rect = m_frame->GetRect();
            // Filter unexcept mouse move
            if (m_delta + rect.GetLeftTop() != mouse_pos) {
                m_delta = mouse_pos - rect.GetLeftTop();
                m_delta.x = m_delta.x * m_normalRect.width / rect.width;
                m_delta.y = m_delta.y * m_normalRect.height / rect.height;
                m_frame->Restore();
            }
        }
        m_frame->Move(mouse_pos - m_delta);
    }
    event.Skip();
}

void BBLTopbar::OnMouseCaptureLost(wxMouseCaptureLostEvent& event)
{
}

void BBLTopbar::OnMenuClose(wxMenuEvent& event)
{
    wxAuiToolBarItem* item = this->FindToolByCurrentPosition();
    if (item == m_app_menu_item)
        m_skip_popup_app_menu = true;
}

wxAuiToolBarItem* BBLTopbar::FindToolByCurrentPosition()
{
    if (m_last_mouse_position != wxDefaultPosition && GetClientRect().Contains(m_last_mouse_position))
        return this->FindToolByPosition(m_last_mouse_position.x, m_last_mouse_position.y);

#ifdef __WXGTK__
    if (Slic3r::GUI::is_running_on_wayland())
        return nullptr;
#endif

    wxPoint mouse_pos = ::wxGetMousePosition();
    wxPoint client_pos = this->ScreenToClient(mouse_pos);
    return this->FindToolByPosition(client_pos.x, client_pos.y);
}

#ifdef __WXMSW__
#include <windowsx.h>

WXLRESULT BBLTopbar::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    switch (nMsg) {
    case WM_NCHITTEST: {
        m_last_mouse_position = ScreenToClient({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});

        wxAuiToolBarItem* item = this->FindToolByCurrentPosition();
        if (item != NULL && item != m_title_item)
            break;

        // Pass the event to the main window if the mouse is on the bar and not on any of the buttons
        return HTTRANSPARENT;
    }
    }

    return wxAuiToolBar::MSWWindowProc(nMsg, wParam, lParam);
}
#endif
