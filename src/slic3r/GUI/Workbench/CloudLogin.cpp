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

#include <cctype>
#include <cstdio>

namespace Slic3r { namespace GUI { namespace Workbench {

using json = nlohmann::json;

namespace {

void fail(const std::string &why)
{
    BOOST_LOG_TRIVIAL(warning) << "Workbench login failed: " << why;
    wxGetApp().CallAfter([] {
        MessageDialog dlg(wxGetApp().mainframe, _L("Signing in to the Anycubic cloud failed."), _L("Sign in to Anycubic"), wxOK | wxICON_WARNING);
        dlg.ShowModal();
    });
}

// One signed cloud request. `method` is "GET" or "POST"; the signed XX-* headers come from the account.
// On an envelope with code==1 it calls done(data); anything else fails. The official client sends
// getoauthToken as a GET with Content-Type application/x-www-form-urlencoded and an empty body, and
// loginWithAccessToken as a POST with Content-Type application/json; charset=UTF-8.
void signed_request(std::shared_ptr<CloudAccount> account, const std::string &method, const std::string &path,
                    const std::string &content_type, const json &body, std::function<void(const json &)> done)
{
    std::string url  = account->rest_base() + path;
    auto        http = (method == "GET") ? Http::get(url) : Http::post(url);
    for (auto &kv : account->request_headers())
        http.header(kv.first, kv.second);
    http.header("Content-Type", content_type);
    if (method != "GET")
        http.set_post_body(body.dump());
    http.timeout_connect(10).timeout_max(30);
    http.on_complete([done, path](std::string resp, unsigned http_status) {
            json j = json::parse(resp, nullptr, false);
            if (!j.is_object() || j.value("code", 0) != 1)
                return fail(path + ": " + (j.is_object() && j.contains("msg") ? j["msg"].dump() : "unexpected reply") +
                            " (http " + std::to_string(http_status) + ")");
            done(j.contains("data") ? j["data"] : json());
        })
        .on_error([path](std::string, std::string err, unsigned status) {
            fail(path + ": " + err + " (http " + std::to_string(status) + ")");
        })
        .perform();
}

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
            // Pop-ups of the provider (e.g. third-party sign-in) open in the same view.
            m_view->Bind(wxEVT_WEBVIEW_NEWWINDOW, [this](wxWebViewEvent &e) { m_view->LoadURL(e.GetURL()); });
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
    // Percent-encode the code for the query string (Casdoor codes are URL-safe; encode defensively).
    std::string enc;
    for (unsigned char c : code) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') enc += char(c);
        else { char b[4]; std::snprintf(b, sizeof(b), "%%%02X", c); enc += b; }
    }
    // 1. Code -> access token. GET /v3/public/getoauthToken?code=<code>, form-urlencoded, no body
    //    (official CloudClient::accessToken, cloud_sdk_cpp.dll 0x180336bf0).
    signed_request(account, "GET", "/v3/public/getoauthToken?code=" + enc, "application/x-www-form-urlencoded",
                   json::object(), [account](const json &d) {
        std::string access = d.is_object() ? d.value("access_token", std::string()) : std::string();
        if (access.empty())
            return fail("getoauthToken: no access_token in the reply");
        // 2. Access token -> Anycubic session. POST /v3/public/loginWithAccessToken, JSON body exactly as
        //    the official format string {"device_type":"{}","access_token":"{}","pc_id":"{}"}.
        json body = json{{"device_type", account->device_type()}, {"access_token", access}, {"pc_id", account->pc_id()}};
        signed_request(account, "POST", "/v3/public/loginWithAccessToken", "application/json; charset=UTF-8", body,
                       [account](const json &d2) {
            // The final session token is data.token (official loginImpl callback reads data.token into XX-Token).
            std::string token = d2.is_object() && d2.contains("token") && d2["token"].is_string()
                                    ? d2["token"].get<std::string>() : std::string();
            if (token.empty())
                return fail("loginWithAccessToken: no session token in the reply");
            json user = d2.is_object() && d2.contains("user") && d2["user"].is_object() ? d2["user"] : json::object();
            // Keep only the public profile; never keep tokens in the user record handed to the page.
            json pub = json::object();
            for (const char *k : {"id", "user_nickname", "user_email", "avatar", "casdoor_user_id"})
                if (user.contains(k))
                    pub[k] = user[k];
            if (pub.contains("user_nickname")) pub["nickname"] = pub["user_nickname"];
            if (pub.contains("user_email"))    pub["email"]    = pub["user_email"];
            wxGetApp().CallAfter([account, token, pub] { account->set_login(token, pub); });
        });
    });
}

}}} // namespace Slic3r::GUI::Workbench
