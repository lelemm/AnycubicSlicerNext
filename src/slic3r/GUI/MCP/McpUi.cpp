#include "McpUi.hpp"
#include "McpHooks.hpp"
#include "McpServer.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/CheckBox.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/clipbrd.h>
#include <wx/dcbuffer.h>
#include <wx/dialog.h>
#include <wx/dirdlg.h>
#include <wx/listctrl.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/scrolwin.h>
#include <wx/valtext.h>

#include <mutex>

#include <deque>
#include <ctime>

namespace Slic3r { namespace GUI { namespace MCP {

// ---------------------------------------------------------------------------------------------
// Activity log

namespace {
struct ActivityEntry
{
    std::string time;
    std::string client;
    std::string tool;
    std::string summary;
    bool        ok;
};
std::mutex                &log_mutex() { static std::mutex m; return m; }
std::deque<ActivityEntry> &log_entries() { static std::deque<ActivityEntry> d; return d; }
long                      &log_version() { static long v = 0; return v; }
} // namespace

static boost::filesystem::path activity_file() { return boost::filesystem::path(data_dir()) / "log" / "mcp-activity.log"; }

void log_activity(const std::string &client, const std::string &tool, const std::string &summary, bool ok)
{
    char        buf[32];
    std::time_t t = std::time(nullptr);
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    std::string clean = summary;
    for (char &c : clean)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    ActivityEntry e{buf, client, tool, clean, ok};
    {
        std::lock_guard<std::mutex> lk(log_mutex());
        log_entries().push_back(e);
        while (log_entries().size() > 1000) log_entries().pop_front();
        ++log_version();
    }
    try {
        boost::filesystem::create_directories(activity_file().parent_path());
        boost::nowide::ofstream f(activity_file().string(), std::ios::app);
        f << e.time << "\t" << e.client << "\t" << e.tool << "\t" << (ok ? "ok" : "failed") << "\t" << e.summary << "\n";
    } catch (...) {}
}

// Earlier sessions are kept in <data dir>/log/mcp-activity.log; show them too (oldest first in the deque).
static void load_history_once()
{
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    std::deque<ActivityEntry> old;
    try {
        boost::nowide::ifstream f(activity_file().string());
        std::string               line;
        while (std::getline(f, line)) {
            std::vector<std::string> parts;
            boost::split(parts, line, boost::is_any_of("\t"));
            if (parts.size() < 5) continue;
            std::string summary = parts[4];
            for (size_t i = 5; i < parts.size(); ++i) summary += " " + parts[i];
            old.push_back(ActivityEntry{parts[0], parts[1], parts[2], summary, parts[3] == "ok"});
            if (old.size() > 1000) old.pop_front();
        }
    } catch (...) {}
    std::lock_guard<std::mutex> lk(log_mutex());
    // Entries of this session were appended to the file too: keep the file's order and drop duplicates.
    const size_t in_memory = log_entries().size();
    if (old.size() >= in_memory) old.resize(old.size() - in_memory);
    for (auto it = old.rbegin(); it != old.rend(); ++it) log_entries().push_front(*it);
    while (log_entries().size() > 1000) log_entries().pop_front();
    ++log_version();
}

class ActivityDialog : public wxDialog
{
public:
    explicit ActivityDialog(wxWindow *parent)
        : wxDialog(parent, wxID_ANY, _L("AI assistant activity"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        SetBackgroundColour(*wxWHITE);
        auto *sizer = new wxBoxSizer(wxVERTICAL);
        auto *intro = new wxStaticText(this, wxID_ANY,
                                       _L("Changes made by AI assistants through the MCP connection. Changes to objects can be undone with "
                                          "Undo (Ctrl+Z); changed settings show a revert arrow in the settings tabs."));
        intro->SetFont(::Label::Body_13);
        intro->Wrap(FromDIP(800));
        sizer->Add(intro, 0, wxALL | wxEXPAND, FromDIP(12));

        m_list = new wxListCtrl(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(820), FromDIP(360)), wxLC_REPORT | wxLC_SINGLE_SEL);
        // Column widths from the texts they hold, so translations are not cut.
        auto width = [this](const wxString &sample, int min_dip) {
            return std::max(FromDIP(min_dip), GetTextExtent(sample).x + FromDIP(24));
        };
        m_list->AppendColumn(_L("Time"), wxLIST_FORMAT_LEFT, width("2026-12-31 23:59:59", 150));
        m_list->AppendColumn(_L("Assistant"), wxLIST_FORMAT_LEFT, width(_L("Assistant"), 110));
        m_list->AppendColumn(_L("Action"), wxLIST_FORMAT_LEFT, FromDIP(150));
        m_list->AppendColumn(_L("Result"), wxLIST_FORMAT_LEFT, std::max({width(_L("Result"), 70), width(_L("Done"), 70), width(_L("Failed"), 70)}));
        m_list->AppendColumn(_L("Details"), wxLIST_FORMAT_LEFT, FromDIP(380));
        sizer->Add(m_list, 1, wxLEFT | wxRIGHT | wxEXPAND, FromDIP(12));

        auto *buttons = new wxBoxSizer(wxHORIZONTAL);
        buttons->AddStretchSpacer(1);
        auto *close = new Button(this, _L("Close"));
        close->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
        close->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { Hide(); });
        buttons->Add(close, 0, wxALL, FromDIP(12));
        sizer->Add(buttons, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();

        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent &) { refresh(); });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { Hide(); });
        m_timer.Start(1500);
        wxGetApp().UpdateDlgDarkUI(this);
        refresh();
    }

    void refresh()
    {
        if (!IsShown()) return;
        std::vector<ActivityEntry> copy;
        load_history_once();
        {
            std::lock_guard<std::mutex> lk(log_mutex());
            if (log_version() == m_version) return;
            m_version = log_version();
            copy.assign(log_entries().begin(), log_entries().end());
        }
        m_list->DeleteAllItems();
        long row = 0;
        for (auto it = copy.rbegin(); it != copy.rend(); ++it, ++row) { // newest first
            m_list->InsertItem(row, from_u8(it->time));
            m_list->SetItem(row, 1, from_u8(it->client));
            m_list->SetItem(row, 2, from_u8(it->tool));
            m_list->SetItem(row, 3, it->ok ? _L("Done") : _L("Failed"));
            m_list->SetItem(row, 4, from_u8(it->summary));
        }
    }

    void force_refresh()
    {
        m_version = -1;
        refresh();
    }

private:
    wxListCtrl *m_list{nullptr};
    wxTimer     m_timer;
    long        m_version{-1};
};

static ActivityDialog *s_activity_dialog = nullptr;

void show_activity_log(wxWindow *parent)
{
    if (!s_activity_dialog) {
        s_activity_dialog = new ActivityDialog(wxGetApp().mainframe ? (wxWindow *) wxGetApp().mainframe : parent);
        s_activity_dialog->Bind(wxEVT_DESTROY, [](wxWindowDestroyEvent &e) {
            if (e.GetEventObject() == s_activity_dialog) s_activity_dialog = nullptr;
            e.Skip();
        });
    }
    s_activity_dialog->Show();
    s_activity_dialog->Raise();
    s_activity_dialog->force_refresh();
}

// ---------------------------------------------------------------------------------------------
// Status indicator

class StatusIndicator : public wxWindow
{
public:
    explicit StatusIndicator(wxWindow *parent) : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetFont(::Label::Body_12);
        SetCursor(wxCursor(wxCURSOR_HAND));
        Bind(wxEVT_PAINT, &StatusIndicator::on_paint, this);
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &) { show_activity_log(this); });
        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent &) { update_state(); });
        m_timer.Start(1000);
        update_state(true);
    }

    wxSize DoGetBestSize() const override
    {
        wxClientDC dc(const_cast<StatusIndicator *>(this));
        dc.SetFont(GetFont());
        wxSize t = dc.GetTextExtent(label());
        if (!m_show_label) return wxSize(FromDIP(14), std::max(t.y, FromDIP(16)) + FromDIP(4));
        return wxSize(t.x + FromDIP(20), std::max(t.y, FromDIP(16)) + FromDIP(4));
    }

private:
    enum class State { Hidden, Idle, Active, Error };

    // Kept to two letters: the top bar is tight on narrow windows (and in Portuguese); the tooltip explains.
    wxString label() const { return _L("AI"); }

    void update_state(bool force = false)
    {
        ServerStatus st = Server::instance().status();
        State        s;
        if (!Server::config_enabled())
            s = State::Hidden;
        else if (!st.running)
            s = State::Error;
        else if (Server::instance().client_recently_active())
            s = State::Active;
        else
            s = State::Idle;
        // The top bar has no spare room on narrow windows: show only the dot there (the tooltip explains it).
        const wxWindow *frame       = wxGetApp().mainframe;
        const bool      show_label  = frame && frame->GetClientSize().GetWidth() >= FromDIP(1400);
        if (show_label != m_show_label) {
            m_show_label = show_label;
            InvalidateBestSize();
            SetMinSize(GetBestSize());
            if (GetParent() && GetParent()->GetSizer()) GetParent()->GetSizer()->Layout();
            force = true;
        }
        wxString tip;
        switch (s) {
        case State::Idle: tip = wxString::Format(_L("AI assistant connection (MCP) is on: 127.0.0.1:%d. No assistant is active. Click to see the activity log."), st.port); break;
        case State::Active:
            tip = wxString::Format(_L("An AI assistant is connected through MCP (%s). Click to see what it changed."),
                                   st.last_client.empty() ? _L("unknown client") : from_u8(st.last_client));
            break;
        case State::Error:
            tip = st.port_in_use ? wxString::Format(_L("The AI assistant connection (MCP) could not start: port %d is already in use by another program. "
                                                       "Choose another port in Preferences."), st.port)
                                 : _L("The AI assistant connection (MCP) is enabled but could not start:") + " " + from_u8(st.error);
            break;
        default: break;
        }
        // The text can change while the state stays the same (e.g. the error is known only after the first start attempt).
        if (s == m_state && tip == m_tip && !force) return;
        m_state = s;
        m_tip   = tip;
        if (!tip.empty()) SetToolTip(tip);
        const bool show = s != State::Hidden;
        if (IsShown() != show) {
            Show(show);
            InvalidateBestSize();
            if (GetParent()) {
                if (GetParent()->GetSizer()) GetParent()->GetSizer()->Layout();
                GetParent()->Layout();
            }
        }
        Refresh();
    }

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        wxColour bg = GetParent() ? GetParent()->GetBackgroundColour() : GetBackgroundColour();
        dc.SetBackground(wxBrush(bg));
        dc.Clear();
        const bool dark_bg = (bg.Red() * 299 + bg.Green() * 587 + bg.Blue() * 114) / 1000 < 128;
        wxColour   fg      = dark_bg ? wxColour(230, 230, 230) : wxColour(50, 58, 61);
        wxColour   dot;
        switch (m_state) {
        case State::Active: dot = wxColour(0, 174, 66); break;
        case State::Error: dot = wxColour(225, 71, 71); break;
        default: dot = dark_bg ? wxColour(150, 150, 150) : wxColour(144, 144, 144); break;
        }
        const wxSize sz = GetClientSize();
        const int    r  = FromDIP(4);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(dot));
        dc.DrawCircle(FromDIP(6), sz.y / 2, r);
        dc.SetFont(GetFont());
        dc.SetTextForeground(fg);
        wxSize t = dc.GetTextExtent(label());
        if (m_show_label) dc.DrawText(label(), FromDIP(15), (sz.y - t.y) / 2);
    }

    wxTimer m_timer;
    State   m_state{State::Hidden};
    wxString m_tip;
    bool    m_show_label{false};
};

wxWindow *create_status_indicator(wxWindow *parent)
{
    auto *w = new StatusIndicator(parent);
    if (!Server::config_enabled()) w->Hide();
    return w;
}

// ---------------------------------------------------------------------------------------------
// Preferences section

static void copy_to_clipboard(const std::string &text)
{
    if (wxTheClipboard->Open()) {
        wxTheClipboard->SetData(new wxTextDataObject(from_u8(text)));
        wxTheClipboard->Flush();
        wxTheClipboard->Close();
    }
}

static wxStaticText *body_text(wxWindow *parent, const wxString &text, const wxColour &colour = wxColour(38, 46, 48))
{
    auto *t = new wxStaticText(parent, wxID_ANY, text);
    t->SetFont(::Label::Body_13);
    t->SetForegroundColour(colour);
    return t;
}

static Button *small_button(wxWindow *parent, const wxString &text)
{
    auto *b = new Button(parent, text);
    b->SetStyle(ButtonStyle::Regular, ButtonType::Window);
    return b;
}

static std::string desktop_bridge_config()
{
    // Claude Desktop launches local servers as commands: use the bundled stdio bridge.
    boost::filesystem::path bridge = boost::filesystem::path(resources_dir()) / "mcp" / "mcp_stdio_bridge.py";
    nlohmann::ordered_json  j;
    j["mcpServers"]["anycubic-slicer"]["command"] = "python3";
    j["mcpServers"]["anycubic-slicer"]["args"]    = {bridge.string()};
    j["mcpServers"]["anycubic-slicer"]["env"]     = {{"ACNEXT_MCP_URL", "http://127.0.0.1:" + std::to_string(Server::config_port()) + "/mcp"},
                                                     {"ACNEXT_MCP_TOKEN", Server::config_token()}};
    return j.dump(2);
}

wxSizer *create_preferences_section(wxWindow *page)
{
    AppConfig *cfg   = wxGetApp().app_config;
    auto      *outer = new wxBoxSizer(wxVERTICAL);
    const int  left  = page->FromDIP(23);

    // Switch
    auto *row_switch = new wxBoxSizer(wxHORIZONTAL);
    auto *check      = new ::CheckBox(page);
    check->SetValue(Server::config_enabled());
    row_switch->Add(check, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, left);
    row_switch->Add(body_text(page, _L("Allow AI assistants to connect (MCP server)")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    outer->Add(row_switch, 0, wxTOP, page->FromDIP(3));

    auto *explain = body_text(page,
                              _L("Lets AI apps on this computer (for example Claude Desktop or Claude Code) read the project, change settings and "
                                 "objects, and slice. They cannot start prints or control printers. Only programs that know the access token "
                                 "below can connect."),
                              wxColour(144, 144, 144));
    explain->Wrap(page->FromDIP(560));
    outer->Add(explain, 0, wxLEFT | wxTOP, left);

    // Details panel (shown only when enabled).
    auto *details = new wxBoxSizer(wxVERTICAL);
    auto *row_status = new wxBoxSizer(wxHORIZONTAL);
    auto *status     = body_text(page, "", wxColour(144, 144, 144));
    row_status->Add(status, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, left);
    auto *btn_retry = small_button(page, _L("Try again"));
    btn_retry->SetToolTip(_L("Start the connection again on the same port, for example after closing the program that used it."));
    row_status->Add(btn_retry, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    details->Add(row_status, 0, wxTOP, page->FromDIP(3));

    auto *row_port = new wxBoxSizer(wxHORIZONTAL);
    row_port->Add(body_text(page, _L("Port")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, left);
    auto *port = new ::TextInput(page, from_u8(std::to_string(Server::config_port())), wxEmptyString, wxEmptyString, wxDefaultPosition,
                                 wxSize(page->FromDIP(80), -1), wxTE_PROCESS_ENTER);
    port->GetTextCtrl()->SetValidator(wxTextValidator(wxFILTER_DIGITS));
    row_port->Add(port, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    details->Add(row_port, 0, wxTOP, page->FromDIP(6));

    auto *row_token = new wxBoxSizer(wxHORIZONTAL);
    row_token->Add(body_text(page, _L("Access token")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, left);
    auto *token_text = body_text(page, "", wxColour(144, 144, 144));
    row_token->Add(token_text, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    auto *btn_new_token = small_button(page, _L("New token"));
    btn_new_token->SetToolTip(_L("Create a new token; assistants configured with the old one can no longer connect."));
    row_token->Add(btn_new_token, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    details->Add(row_token, 0, wxTOP, page->FromDIP(6));

    auto *row_copy = new wxBoxSizer(wxHORIZONTAL);
    auto *btn_copy_code = small_button(page, _L("Copy configuration"));
    btn_copy_code->SetToolTip(_L("Copies the connection settings (address and token) for MCP clients that connect over HTTP, such as Claude Code."));
    auto *btn_copy_desktop = small_button(page, _L("Copy for Claude Desktop"));
    btn_copy_desktop->SetToolTip(_L("Copies a configuration that starts the bundled bridge script (needs Python 3), for clients that only launch commands."));
    auto *btn_log = small_button(page, _L("Activity log"));
    row_copy->Add(btn_copy_code, 0, wxLEFT, left);
    row_copy->Add(btn_copy_desktop, 0, wxLEFT, page->FromDIP(8));
    row_copy->Add(btn_log, 0, wxLEFT, page->FromDIP(8));
    details->Add(row_copy, 0, wxTOP, page->FromDIP(6));
    auto *copied = body_text(page, "", wxColour(0, 150, 60));
    details->Add(copied, 0, wxLEFT | wxTOP, left);
    copied->Hide();

    auto *row_dirs = new wxBoxSizer(wxHORIZONTAL);
    row_dirs->Add(body_text(page, _L("Exchange folders")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, left);
    auto *dirs_text = new wxStaticText(page, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_MIDDLE);
    dirs_text->SetFont(::Label::Body_13);
    dirs_text->SetForegroundColour(wxColour(144, 144, 144));
    dirs_text->SetMaxSize(wxSize(page->FromDIP(460), -1));
    row_dirs->Add(dirs_text, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, page->FromDIP(8));
    details->Add(row_dirs, 0, wxTOP | wxEXPAND, page->FromDIP(6));
    auto *dirs_hint = body_text(page, _L("Assistants can read and write files only inside these folders (models to import, exported meshes and G-code)."),
                                wxColour(144, 144, 144));
    dirs_hint->Wrap(page->FromDIP(560));
    details->Add(dirs_hint, 0, wxLEFT | wxTOP, left);
    auto *row_dir_btns = new wxBoxSizer(wxHORIZONTAL);
    auto *btn_add_dir  = small_button(page, _L("Add folder"));
    auto *btn_reset    = small_button(page, _L("Reset to default"));
    row_dir_btns->Add(btn_add_dir, 0, wxLEFT, left);
    row_dir_btns->Add(btn_reset, 0, wxLEFT, page->FromDIP(8));
    details->Add(row_dir_btns, 0, wxTOP, page->FromDIP(6));
    outer->Add(details, 0, wxEXPAND);

    auto refresh = [=]() {
        const bool enabled = Server::config_enabled();
        ServerStatus st    = Server::instance().status();
        const bool failed = enabled && !st.running;
        if (enabled && st.running)
            status->SetLabel(wxString::Format(_L("On: listening on 127.0.0.1:%d"), st.port));
        else if (failed && st.port_in_use)
            status->SetLabel(wxString::Format(_L("Could not start: port %d is already in use by another program. Choose another port below."), st.port));
        else if (failed)
            status->SetLabel(_L("Could not start:") + " " + from_u8(st.error));
        else
            status->SetLabel(_L("Off"));
        status->SetForegroundColour(failed ? wxColour(225, 71, 71) : wxColour(144, 144, 144));
        status->Wrap(page->FromDIP(460));
        std::string tok = cfg->get("mcp_server_token");
        token_text->SetLabel(tok.size() > 8 ? from_u8(tok.substr(0, 4) + "..." + tok.substr(tok.size() - 4)) : wxString());
        std::vector<std::string> dirs = Server::allowed_dirs();
        wxString                 d;
        for (auto &s : dirs) d += (d.empty() ? "" : "; ") + from_u8(s);
        dirs_text->SetLabel(d);
        dirs_text->SetToolTip(d);
        outer->Show(details, enabled, true);
        if (copied->GetLabel().empty()) copied->Hide(); // showing the sizer shows every item in it
        btn_retry->Show(failed);
        // The Preferences page is a fixed-size window inside a scrolled window: refit both so the section is
        // reachable when it grows or shrinks.
        page->Layout();
        if (page->GetSizer()) page->GetSizer()->Fit(page);
        for (wxWindow *w = page->GetParent(); w; w = w->GetParent()) {
            if (auto *sw = dynamic_cast<wxScrolledWindow *>(w)) {
                if (sw->GetSizer()) sw->GetSizer()->Layout();
                sw->FitInside();
                break;
            }
            if (w->IsTopLevel()) break;
        }
    };

    check->Bind(wxEVT_TOGGLEBUTTON, [=](wxCommandEvent &e) {
        cfg->set_bool("mcp_server_enabled", check->GetValue());
        if (check->GetValue()) Server::config_token(); // generate on first enable
        cfg->save();
        apply_server_config();
        refresh();
        e.Skip();
    });
    auto apply_port = [=]() {
        std::string v = into_u8(port->GetTextCtrl()->GetValue());
        int         p = 0;
        try { p = std::stoi(v); } catch (...) {}
        if (p < 1024 || p > 65535) {
            port->GetTextCtrl()->SetValue(from_u8(std::to_string(Server::config_port())));
            return;
        }
        if (p == Server::config_port()) return;
        cfg->set("mcp_server_port", std::to_string(p));
        cfg->save();
        apply_server_config();
        refresh();
    };
    port->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, [=](wxCommandEvent &) { apply_port(); });
    port->GetTextCtrl()->Bind(wxEVT_KILL_FOCUS, [=](wxFocusEvent &e) { apply_port(); e.Skip(); });
    btn_new_token->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        Server::regenerate_token();
        apply_server_config();
        copied->SetLabel(_L("New token created. Copy the configuration again into your AI apps."));
        copied->Show();
        refresh();
    });
    btn_copy_code->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        copy_to_clipboard(Server::client_config_json());
        copied->SetLabel(_L("Copied. It contains the access token: paste it only into AI apps you trust."));
        copied->Show();
        refresh();
    });
    btn_copy_desktop->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        copy_to_clipboard(desktop_bridge_config());
        copied->SetLabel(_L("Copied. It contains the access token: paste it only into AI apps you trust."));
        copied->Show();
        refresh();
    });
    btn_log->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) { show_activity_log(page); });
    btn_retry->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        apply_server_config(); // not running -> starts again with the configured port
        refresh();
    });
    btn_add_dir->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        wxDirDialog dlg(page, _L("Choose a folder AI assistants may use"), wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dlg.ShowModal() != wxID_OK) return;
        std::string chosen = into_u8(dlg.GetPath());
        if (chosen.find('|') != std::string::npos) return;
        std::vector<std::string> dirs = Server::allowed_dirs();
        if (std::find(dirs.begin(), dirs.end(), chosen) == dirs.end()) dirs.push_back(chosen);
        cfg->set("mcp_allowed_dirs", boost::algorithm::join(dirs, "|"));
        cfg->save();
        apply_server_config();
        refresh();
    });
    btn_reset->Bind(wxEVT_BUTTON, [=](wxCommandEvent &) {
        cfg->set("mcp_allowed_dirs", "");
        cfg->save();
        apply_server_config();
        refresh();
    });
    page->CallAfter(refresh);
    return outer;
}

// ---------------------------------------------------------------------------------------------

void apply_server_config() { Server::instance().apply_config(); }
void shutdown_server() { Server::instance().stop(); }

}}} // namespace Slic3r::GUI::MCP
