#pragma once
// Anycubic cloud account state for the Workbench: login state, token storage, the headers added to cloud REST
// requests, and the cloud MQTT connection parameters. See web/workbench/CLOUD-NOTES.md for what is known.

#include <nlohmann/json.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace Slic3r { namespace GUI { namespace Workbench {

struct MqttOptions;

class CloudAccount
{
public:
    CloudAccount();

    // REST base of the cloud the page talks to through our proxy; empty = cloud not available.
    std::string rest_base() const;
    bool        available() const { return !rest_base().empty(); }

    bool           logged_in() const;
    // Reply of account/logged: {status:1, user_info:"<json>", access_token:"", login_token:""} or {status:0}.
    // The real token is never handed to the page.
    nlohmann::json logged_reply() const;
    // Headers added by our proxy to a cloud REST request (auth, signature).
    std::map<std::string, std::string> request_headers(const std::string &method, const std::string &path_and_query) const;
    // Cloud MQTT connection parameters; false when not logged in or not available.
    bool mqtt_options(MqttOptions &opt) const;

    // Login result from the login dialog. Persists the token through the secure store.
    void set_login(const std::string &access_token, const nlohmann::json &user_info);
    void logout();
    // Loads a stored token (at start-up).
    void load();

    // Called (on any thread) when the login state changes.
    void set_listener(std::function<void()> fn);

private:
    void notify();

    mutable std::mutex    m_mutex;
    std::string           m_token;
    nlohmann::json        m_user;
    std::function<void()> m_listener;
};

}}} // namespace Slic3r::GUI::Workbench
