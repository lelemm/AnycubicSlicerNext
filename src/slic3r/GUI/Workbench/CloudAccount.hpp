#pragma once
// Anycubic cloud account state for the Workbench: login state, token storage, the headers added to cloud REST
// requests, and the cloud MQTT connection parameters. What is known about the protocol, and what is a guess, is
// in web/workbench/CLOUD-NOTES.md.
//
// Vendor material. The cloud needs values that belong to Anycubic (an app id / app secret pair for the request
// signature, an app-wide TLS client certificate + key for the cloud MQTT broker, and the CA whose public key
// encrypts the MQTT password). None of it is in our repository. It is read at run time from a folder the user
// chooses: env ACNEXT_VENDOR_DIR, else app config "workbench_vendor_dir", else <base>/.secrets/anycubic-cloud
// (<base> = the folder holding resources/, i.e. the repository root or the install folder; git-ignored):
//   cloud.json        {"app_id": "...", "app_secret": "...", "login_url": "<authorize URL with client_id,
//                     redirect_uri=acnext://login>", optional "rest_base", "mqtt_broker", "device_type"}
//   mqtt_client.crt   PEM client certificate      mqtt_client.key   PEM private key
//   mqtt_ca.crt       PEM CA certificate (its public key encrypts the MQTT password)
// Without that folder the cloud is reported as unavailable and only LAN printers work.

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace Slic3r { namespace GUI { namespace Workbench {

struct MqttOptions;

struct CloudVendor
{
    std::string app_id, app_secret;
    std::string client_crt, client_key, ca_crt;
    std::string rest_base, mqtt_broker, device_type, login_url;
    bool        complete_for_rest() const { return !app_id.empty() && !app_secret.empty() && !rest_base.empty(); }
    bool        complete_for_mqtt() const { return !client_crt.empty() && !client_key.empty() && !ca_crt.empty() && !mqtt_broker.empty(); }
};

class CloudAccount
{
public:
    CloudAccount();

    // Reads the vendor folder and the stored token. UI thread (uses the app config and the secret store).
    void load();

    // REST base the page talks to through our proxy; empty = cloud not available.
    std::string rest_base() const;
    bool        available() const { return !rest_base().empty(); }
    // Authorize URL of the login page (cloud.json "login_url"; ACNEXT_CLOUD_LOGIN in loopback mode).
    std::string login_url() const;
    // Why the cloud is unavailable (for the log / UI), empty when available.
    std::string unavailable_reason() const;

    bool           logged_in() const;
    // Reply of account/logged: {status:1, user_info:"<json>", access_token:"", login_token:""} or {status:0}.
    // The real token is never handed to the page.
    nlohmann::json logged_reply() const;
    // Headers added by our proxy to a cloud REST request: XX-Nonce, XX-Timestamp, XX-Signature, XX-Version,
    // XX-Device-Type, XX-IS-CN, XX-Token.
    std::map<std::string, std::string> request_headers() const;
    // Cloud MQTT connection parameters; false when not logged in or vendor material is missing.
    bool mqtt_options(MqttOptions &opt, std::string &why) const;

    // Login result (from the login dialog). Persists through the secure store. UI thread.
    void set_login(const std::string &access_token, const nlohmann::json &user_info);
    // UI thread.
    void logout();

    // Stable per-install id sent as pc_id at sign-in (the Workbench's pc_device_id).
    void        set_pc_id(const std::string &id);
    std::string pc_id() const;
    // XX-Device-Type / device_type at sign-in: cloud.json "device_type", default "pc" (as the official client).
    std::string device_type() const;

    // Called (on any thread) when the login state changes.
    void set_listener(std::function<void()> fn);

    // Exposed for tests: the signature formula and the MQTT credential derivation.
    static std::string sign(const std::string &app_id, const std::string &app_secret, const std::string &ts, const std::string &nonce);
    static bool        mqtt_credentials(const std::string &user, const std::string &token, const std::string &ca_pem,
                                        std::string &client_id, std::string &username, std::string &password);

private:
    void notify();

    mutable std::mutex    m_mutex;
    CloudVendor           m_vendor;
    std::string           m_reason;
    std::string           m_token;
    std::string           m_pc_id;
    nlohmann::json        m_user;
    std::function<void()> m_listener;
};

}}} // namespace Slic3r::GUI::Workbench
