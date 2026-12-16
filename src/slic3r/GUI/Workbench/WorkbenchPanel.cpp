#include "WorkbenchPanel.hpp"
#include "WorkbenchHost.hpp"
#include "CloudAccount.hpp"
#include "CloudLogin.hpp"
#include "NetPolicy.hpp"

#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>

#include <nlohmann/json.hpp>
#include <cstdio>

#include <wx/sizer.h>
#include <wx/utils.h>


namespace Slic3r { namespace GUI { namespace Workbench {

bool use_workbench_for_selected_printer()
{
    PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return false;
    const auto &cfg = bundle->printers.get_edited_preset().config;
    // A printer with a print host configured keeps the print host's web UI (e.g. a Klipper-modded Kobra).
    if (!cfg.opt_string("print_host").empty() || !cfg.opt_string("print_host_webui").empty())
        return false;
    const std::string model = cfg.opt_string("printer_model");
    for (const auto &vendor : bundle->vendors)
        for (const auto &m : vendor.second.models)
            if (m.name == model)
                return vendor.first == "Anycubic";
    return false;
}

WorkbenchPanel::WorkbenchPanel(wxWindow *parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize), m_alive(std::make_shared<bool>(true))
{
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    m_browser   = WebView::CreateWebView(this, "");
    if (m_browser == nullptr) {
        BOOST_LOG_TRIVIAL(error) << "Workbench: could not create the web view";
        SetSizer(sizer);
        return;
    }
    sizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));
    SetSizer(sizer);
    m_browser->EnableAccessToDevTools(wxGetApp().app_config->get_bool("developer_mode"));
    // Diagnostics (ACNEXT_WEBVIEW_CONSOLE=1): the page's console messages and errors are sent over the app's
    // script-message channel and written to the app log with the session token masked. WebKit's own console
    // output (which prints full URLs, token included) is not used.
    if (!env_or("ACNEXT_WEBVIEW_CONSOLE", "").empty()) {
        m_browser->AddUserScript(R"JS((function(){
  var post=function(l,a){try{window.wx.postMessage(JSON.stringify({wbconsole:l,text:Array.prototype.map.call(a,function(x){
    try{return typeof x==='string'?x:(x&&x.stack)||JSON.stringify(x)}catch(e){return String(x)}}).join(' ')}))}catch(e){}};
  ['log','info','warn','error'].forEach(function(l){var o=console[l];console[l]=function(){post(l,arguments);return o.apply(console,arguments)}});
  window.addEventListener('error',function(e){post('error',[e.message+' @'+e.filename+':'+e.lineno])});
  window.addEventListener('unhandledrejection',function(e){var r=e.reason;post('error',['unhandled rejection: '+(r&&(r.stack||r.message)||r)])});
})();)JS");
        m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, [this](wxWebViewEvent &evt) {
            nlohmann::json j = nlohmann::json::parse(evt.GetString().ToUTF8().data(), nullptr, false);
            if (!j.is_object() || !j.contains("wbconsole") || !m_host)
                return evt.Skip();
            std::string line = m_host->mask("Workbench page console [" + j.value("wbconsole", std::string()) + "] " + j.value("text", std::string()));
            BOOST_LOG_TRIVIAL(warning) << line;
            std::fprintf(stderr, "%s\n", line.c_str());
        });
    }
    m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &WorkbenchPanel::on_navigating, this);
    m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &WorkbenchPanel::on_new_window, this);

    m_host = WorkbenchHost::create();
    if (!m_host->start()) {
        BOOST_LOG_TRIVIAL(error) << "Workbench: host bridge did not start";
        return;
    }
    std::weak_ptr<bool> alive   = m_alive;
    wxWebView          *browser = m_browser;
    std::weak_ptr<WorkbenchHost> weak_host = m_host;
    m_host->set_ui_action_handler([alive_ = std::weak_ptr<bool>(m_alive), weak_host](const std::string &action) {
        wxTheApp->CallAfter([alive_, weak_host, action] {
            auto a = alive_.lock();
            auto h = weak_host.lock();
            if (!a || !*a || !h)
                return;
            if (action == "login")
                start_cloud_login(wxGetApp().mainframe, h->account());
            else if (action == "logout")
                h->account()->logout();
        });
    });
    m_host->set_script_runner([alive, browser](const std::string &script) {
        // Called on the network thread: run the script on the UI thread, if the panel still exists.
        wxTheApp->CallAfter([alive, browser, script] {
            auto a = alive.lock();
            if (a && *a)
                WebView::RunScript(browser, wxString::FromUTF8(script));
        });
    });
}

WorkbenchPanel::~WorkbenchPanel()
{
    *m_alive = false;
    if (m_host)
        m_host->shutdown();
}

void WorkbenchPanel::load_page()
{
    if (!m_browser || !m_host)
        return;
    std::string lang = wxGetApp().app_config->get("language");
    m_host->set_app_value("language", lang);
    m_loaded = true;
    m_browser->LoadURL(wxString::FromUTF8(m_host->page_url(lang)));
}

bool WorkbenchPanel::Show(bool show)
{
    if (show && !m_loaded)
        load_page();
    return wxPanel::Show(show);
}

void WorkbenchPanel::on_removed()
{
    if (m_host)
        m_host->disconnect_all();
    m_loaded = false;
    if (m_browser)
        m_browser->LoadURL("about:blank");
}

void WorkbenchPanel::reload()
{
    if (IsShown())
        load_page();
    else
        m_loaded = false;
}

void WorkbenchPanel::on_navigating(wxWebViewEvent &evt)
{
    // The page may only navigate within our own origin. Anything else opens in the system browser.
    std::string url = evt.GetURL().ToStdString();
    if (!m_host || url == "about:blank" || boost::starts_with(url, m_host->origin() + "/"))
        return;
    evt.Veto();
    if (boost::istarts_with(url, "https://") || boost::istarts_with(url, "http://"))
        wxLaunchDefaultBrowser(evt.GetURL());
}

void WorkbenchPanel::on_new_window(wxWebViewEvent &evt)
{
    std::string url = evt.GetURL().ToStdString();
    if (boost::istarts_with(url, "https://") || boost::istarts_with(url, "http://"))
        wxLaunchDefaultBrowser(evt.GetURL());
}

}}} // namespace Slic3r::GUI::Workbench
