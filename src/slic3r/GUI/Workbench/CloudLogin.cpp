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
    // 1. Code -> Casdoor tokens. Response data is an AccessTokenResponse (cloud_sdk_cpp.dll):
    //    access_token, id_token, refresh_token, expires, scope, token_type. The request body is built by
    //    reflection in the official SDK and could not be read; {"code": ...} is our best reading (unverified).
    post_signed(account, "/v3/public/getoauthToken", json{{"code", code}}, [account](const json &d) {
        std::string access = d.is_object() ? d.value("access_token", std::string()) : std::string();
        if (access.empty())
            return fail("getoauthToken: no access_token in the reply");
        // 2. Casdoor access token -> Anycubic session. Body exactly as the official format string
        //    {"device_type":"{}","access_token":"{}","pc_id":"{}"} (cloud_sdk_cpp.dll).
        json body = json{{"device_type", account->device_type()}, {"access_token", access}, {"pc_id", account->pc_id()}};
        post_signed(account, "/v3/public/loginWithAccessToken", body, [account](const json &d2) {
            // The name of the session-token field is not confirmed: take the first present of these.
            std::string token;
            json        user = json::object();
            if (d2.is_object()) {
                for (const char *k : {"token", "login_token", "access_token"})
                    if (d2.contains(k) && d2[k].is_string() && !d2[k].get<std::string>().empty()) {
                        token = d2[k].get<std::string>();
                        break;
                    }
                user = d2.contains("user") && d2["user"].is_object() ? d2["user"] : d2;
            }
            if (token.empty())
                return fail("loginWithAccessToken: no session token in the reply");
            // Keep only the public profile; never keep tokens in the user record handed to the page.
            json pub = json::object();
            for (const char *k : {"id", "user_nickname", "user_email", "avatar", "casdoor_user_id", "nickname", "email", "name"})
                if (user.contains(k))
                    pub[k] = user[k];
            if (!pub.contains("nickname") && pub.contains("user_nickname"))
                pub["nickname"] = pub["user_nickname"];
            if (!pub.contains("email") && pub.contains("user_email"))
                pub["email"] = pub["user_email"];
            wxGetApp().CallAfter([account, token, pub] { account->set_login(token, pub); });
        });
    });
}

}}} // namespace Slic3r::GUI::Workbench
