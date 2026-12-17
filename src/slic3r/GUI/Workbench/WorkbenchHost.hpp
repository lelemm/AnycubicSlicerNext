#pragma once
// Native side of the Workbench host contract (web/workbench/HOST-CONTRACT.md).
//
// One network thread runs an io_context with:
//  - a loopback HTTP server that serves the page (resources/web/workbench) and the bridge under a per-session
//    random token: http://127.0.0.1:<port>/<token>/index.html, bridge at /<token>/api/v1/<module>/<resource>;
//  - the MQTT clients (one per LAN printer, one for the cloud) and SSDP discovery.
// Callbacks into the page (window.<name>(...)) are handed to a ScriptRunner, which the panel implements by
// running the script on the UI thread.
//
// Protection of the local endpoint: bound to 127.0.0.1 only; every path must start with the session token
// (128 random bits, never written to disk); the Host header must be 127.0.0.1:<port> (no DNS rebinding);
// a present Origin must be our own origin; no CORS headers are ever sent, so other pages cannot read replies
// nor send JSON bodies (preflight fails).

#include <boost/asio.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace Slic3r { namespace GUI { namespace Workbench {

class LocalHttpServer;
class MqttClient;
class SsdpSearch;
class CloudAccount;
class CloudPrint;
class CloudCamera;
struct CloudJob;
struct HttpRequest;
struct HttpResponse;
using HttpResponderFn = std::function<void(HttpResponse)>;

class WorkbenchHost : public std::enable_shared_from_this<WorkbenchHost>
{
public:
    using ScriptRunner = std::function<void(const std::string &script)>;

    static std::shared_ptr<WorkbenchHost> create();
    ~WorkbenchHost();

    // Starts the network thread and the HTTP server. False if the server cannot listen.
    bool start();
    // Stops everything: disconnects printers, stops the server and joins the network thread. Idempotent.
    void shutdown();
    // Disconnects all printers and the cloud (used when the Workbench leaves the Device tab).
    void disconnect_all();

    void set_script_runner(ScriptRunner fn);
    // URL of the page with the bridge base and language for the page.
    std::string page_url(const std::string &language) const;
    std::string origin() const;
    // Replaces the session token in `s` (for anything that may reach a log).
    std::string mask(std::string s) const;
    // Values the page reads with app/config_read that come from the app rather than from our store.
    void set_app_value(const std::string &key, const std::string &value);

    std::shared_ptr<CloudAccount> account() { return m_account; }
    // UI actions the page can request ("login", "logout"); run by the panel on the UI thread.
    void set_ui_action_handler(std::function<void(const std::string &)> fn);

    // ui-next print: a sliced plate to send to a cloud printer (UI thread). False while a send is running.
    bool set_print_job(std::shared_ptr<CloudJob> job);
    bool print_busy() const;
    // Called (on any thread) after the cloud sign-in state changed or a send ended; the panel refreshes the Print button.
    void set_login_observer(std::function<void()> fn);

    // Calls window.<callback registered under `slot`>(args...) in the page.
    void call_page(const std::string &slot, const nlohmann::json &args);

private:
    WorkbenchHost();
    void handle_http(const HttpRequest &req, HttpResponderFn respond);
    void handle_api(const std::string &module, const std::string &resource, const HttpRequest &req, HttpResponderFn respond);
    void handle_static(const std::string &rel, HttpResponderFn respond);
    void handle_lan_proxy(const std::string &rest, const HttpRequest &req, HttpResponderFn respond);
    void handle_cloud_proxy(const std::string &rest, const HttpRequest &req, HttpResponderFn respond);

    nlohmann::json api_app(const std::string &res, const nlohmann::json &args, int &code);
    nlohmann::json api_mach(const std::string &res, const nlohmann::json &args, int &code);
    nlohmann::json api_cloud_mqtt(const std::string &res, const nlohmann::json &args, int &code);
    nlohmann::json api_ssdp(const std::string &res, const nlohmann::json &args, int &code);
    nlohmann::json api_account(const std::string &res, const nlohmann::json &args, int &code);

    bool        register_callback(const std::string &slot, const nlohmann::json &args);
    void        cloud_mqtt_connect();

    // Workbench config store (<data_dir>/workbench/config.json, owner-only permissions).
    void        load_store();
    void        save_store_locked();
    std::string config_get(const std::string &key);

    std::shared_ptr<boost::asio::io_context> m_io;
    std::unique_ptr<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> m_work;
    std::thread                              m_thread;
    std::unique_ptr<LocalHttpServer>         m_server;
    std::string                              m_token;
    uint16_t                                 m_port{0};
    std::atomic<bool>                        m_running{false};

    mutable std::mutex                       m_mutex; // guards everything below
    ScriptRunner                             m_runner;
    std::map<std::string, std::string>       m_callbacks; // slot -> "window.name"
    nlohmann::json                           m_store;
    std::map<std::string, std::string>       m_app_values;
    std::map<long long, std::shared_ptr<MqttClient>> m_mach;
    std::shared_ptr<MqttClient>              m_cloud;
    std::shared_ptr<SsdpSearch>              m_ssdp;
    std::shared_ptr<CloudAccount>            m_account;
    std::function<void(const std::string &)> m_ui_action;
    std::function<void()>                    m_login_observer;
    std::shared_ptr<CloudPrint>              m_print;
    std::shared_ptr<CloudCamera>             m_camera; // ui-next camera: cloud video through the helper
};

}}} // namespace Slic3r::GUI::Workbench
