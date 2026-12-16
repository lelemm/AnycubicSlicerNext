#include "CloudLogin.hpp"
#include "CloudAccount.hpp"
#include "LocalHttpServer.hpp"
#include "NetPolicy.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/Widgets/WebView.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>

#include <wx/dialog.h>
#include <wx/sizer.h>
#include <wx/webview.h>

namespace Slic3r { namespace GUI { namespace Workbench {

using json = nlohmann::json;

namespace {

class LoginDialog : public wxDialog
{
public:
    LoginDialog(wxWindow *parent, const std::string &url)
        : wxDialog(parent, wxID_ANY, _L("Sign in to Anycubic"), wxDefaultPosition, wxSize(FromDIP(520), FromDIP(680)),
                   wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    {
        auto *sizer = new wxBoxSizer(wxVERTICAL);
        m_view      = WebView::CreateWebView(this, "");
        if (m_view) {
            sizer->Add(m_view, 1, wxEXPAND);
            m_view->Bind(wxEVT_WEBVIEW_NAVIGATING, &LoginDialog::on_navigating, this);
            m_view->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent &) {});
            m_view->LoadURL(wxString::FromUTF8(url));
        }
        SetSizer(sizer);
        CenterOnParent();
    }
    std::string code;

private:
    void on_navigating(wxWebViewEvent &evt)
    {
        std::string url = evt.GetURL().ToStdString();
        // The provider redirects to acnext://login?code=... (same redirect URI as the official client).
        if (boost::istarts_with(url, "acnext://")) {
            evt.Veto();
            auto q = url.find('?');
            if (q != std::string::npos)
                code = parse_query(url.substr(q + 1))["code"];
            EndModal(code.empty() ? wxID_CANCEL : wxID_OK);
            return;
        }
        // In loopback-only mode the dialog may not leave 127.0.0.1.
        if (loopback_only()) {
            auto s    = url.find("://");
            auto host = s == std::string::npos ? std::string() : url.substr(s + 3);
            host      = host.substr(0, host.find_first_of(":/"));
            if (url != "about:blank" && !host_allowed(host)) {
                BOOST_LOG_TRIVIAL(warning) << "Workbench login: navigation outside loopback refused";
                evt.Veto();
            }
        }
    }
    wxWebView *m_view{nullptr};
};

void fail(const std::string &why)
{
    BOOST_LOG_TRIVIAL(warning) << "Workbench login failed: " << why;
    wxGetApp().CallAfter([] {
        MessageDialog dlg(wxGetApp().mainframe, _L("Signing in to the Anycubic cloud failed."), _L("Sign in to Anycubic"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
    });
}

// POST <rest_base><path> with the signed headers; calls `done(data)` on success (code 1).
void post_signed(std::shared_ptr<CloudAccount> account, const std::string &path, const json &body, std::function<void(const json &)> done)
{
    auto http = Http::post(account->rest_base() + path);
    for (auto &kv : account->request_headers())
        http.header(kv.first, kv.second);
    http.header("Content-Type", "application/json").header("XX-LANGUAGE", "US");
    http.set_post_body(body.dump());
    http.timeout_connect(10).timeout_max(30);
    http.on_complete([done, path](std::string resp, unsigned) {
            json j = json::parse(resp, nullptr, false);
            if (!j.is_object() || j.value("code", 0) != 1)
                return fail(path + ": unexpected reply");
            done(j.contains("data") ? j["data"] : json());
        })
        .on_error([path](std::string, std::string err, unsigned status) { fail(path + ": " + err + " (" + std::to_string(status) + ")"); })
        .perform();
}

} // namespace

void start_cloud_login(wxWindow *parent, std::shared_ptr<CloudAccount> account)
{
    std::string url = account->login_url();
    if (url.empty())
        return;
    std::string code;
    {
        LoginDialog dlg(parent, url);
        if (dlg.ShowModal() != wxID_OK)
            return;
        code = dlg.code;
    }
    // Token exchange. The official client calls these two paths (CLOUD-NOTES.md B); the request and reply
    // fields below are a GUESS and only verified against our mock cloud.
    post_signed(account, "/v3/public/getoauthToken", json{{"code", code}, {"redirect_uri", "acnext://login"}}, [account](const json &d) {
        std::string access = d.is_object() ? d.value("access_token", std::string()) : std::string();
        if (access.empty())
            return fail("getoauthToken: no access_token");
        post_signed(account, "/v3/public/loginWithAccessToken", json{{"access_token", access}}, [account](const json &d2) {
            std::string token = d2.is_object() ? d2.value("token", std::string()) : std::string();
            json        user  = d2.is_object() && d2.contains("user") ? d2["user"] : json::object();
            if (token.empty())
                return fail("loginWithAccessToken: no token");
            wxGetApp().CallAfter([account, token, user] { account->set_login(token, user); });
        });
    });
}

}}} // namespace Slic3r::GUI::Workbench
