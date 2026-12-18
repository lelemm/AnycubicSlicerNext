#include "WorkbenchHost.hpp"
#include "CloudAccount.hpp"
#include "CloudCamera.hpp"
#include "CloudPrint.hpp"
#include "LocalHttpServer.hpp"
#include "MqttClient.hpp"
#include "NetPolicy.hpp"
#include "SsdpSearch.hpp"

#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <openssl/rand.h>

#include <random>
#include <cstdio>
#include <regex>
#include <sstream>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace Slic3r { namespace GUI { namespace Workbench {

namespace asio = boost::asio;
namespace fs   = boost::filesystem;
using json     = nlohmann::json;

static std::string random_hex(size_t bytes)
{
    std::vector<unsigned char> b(bytes);
    if (RAND_bytes(b.data(), int(bytes)) != 1) {
        std::random_device rd;
        for (auto &c : b)
            c = (unsigned char) rd();
    }
    static const char *hex = "0123456789abcdef";
    std::string        s;
    for (auto c : b) {
        s.push_back(hex[c >> 4]);
        s.push_back(hex[c & 15]);
    }
    return s;
}

static fs::path store_path() { return fs::path(Slic3r::data_dir()) / "workbench" / "config.json"; }

static bool valid_script_name(const std::string &s)
{
    static const std::regex re(R"(^window\.[A-Za-z_$][A-Za-z0-9_$]{0,120}$)");
    return std::regex_match(s, re);
}

static json reply(int code, json data) { return json{{"code", code}, {"data", std::move(data)}}; }

static HttpResponse json_response(const json &j, int status = 200)
{
    HttpResponse r;
    r.status = status;
    r.body   = j.dump(-1, ' ', false, json::error_handler_t::replace);
    return r;
}

static HttpResponse text_response(int status, const std::string &t)
{
    HttpResponse r;
    r.status       = status;
    r.content_type = "text/plain; charset=utf-8";
    r.body         = t;
    return r;
}

// ---------------------------------------------------------------------------------------------------------------

std::shared_ptr<WorkbenchHost> WorkbenchHost::create() { return std::shared_ptr<WorkbenchHost>(new WorkbenchHost()); }

WorkbenchHost::WorkbenchHost() : m_account(std::make_shared<CloudAccount>()) {}

WorkbenchHost::~WorkbenchHost() { shutdown(); }

bool WorkbenchHost::start()
{
    if (m_running)
        return true;
    load_store();
    m_account->load();
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_account->set_pc_id(m_store.value("pc_device_id", std::string()));
    }
    m_token = random_hex(16);
    // Tests only: a fixed token so the endpoint can be exercised with curl. Honoured only in loopback-only mode.
    if (loopback_only()) {
        std::string t = env_or("ACNEXT_WORKBENCH_TEST_TOKEN", "");
        if (t.size() == 32 && t.find_first_not_of("0123456789abcdef") == std::string::npos)
            m_token = t;
    }
    m_io    = std::make_shared<asio::io_context>();
    m_work  = std::make_unique<asio::executor_work_guard<asio::io_context::executor_type>>(m_io->get_executor());
    std::weak_ptr<WorkbenchHost> weak = shared_from_this();
    m_server = std::make_unique<LocalHttpServer>(m_io, [weak](const HttpRequest &req, HttpResponder respond) {
        if (auto self = weak.lock())
            self->handle_http(req, respond);
        else
            respond(text_response(503, "gone"));
    });
    m_port = m_server->start();
    if (m_port == 0)
        return false;
    // ui-next print: the native cloud send (progress and new jobs go to the page's registered callbacks).
    m_print = std::make_shared<CloudPrint>(m_account,
        [weak](const json &j) {
            auto self = weak.lock();
            if (!self)
                return;
            self->call_page("print_progress", json::array({j}));
            if (j.value("state", std::string()) != "running") { // a send ended: the Print button may be enabled again
                std::function<void()> obs;
                {
                    std::lock_guard<std::mutex> lk(self->m_mutex);
                    obs = self->m_login_observer;
                }
                if (obs)
                    obs();
            }
        },
        [weak] { if (auto self = weak.lock()) self->call_page("print_job", json::array()); });
    m_camera = std::make_shared<CloudCamera>(m_account);
    m_account->set_listener([weak] {
        auto self = weak.lock();
        if (!self)
            return;
        std::function<void()> obs;
        {
            std::lock_guard<std::mutex> lk(self->m_mutex);
            obs = self->m_login_observer;
        }
        if (obs)
            obs();
        json r = self->m_account->logged_reply();
        self->call_page("status_notify", json::array({r.value("status", 0), r.value("user_info", std::string())}));
        if (!self->m_account->logged_in()) {
            std::shared_ptr<MqttClient> c;
            {
                std::lock_guard<std::mutex> lk(self->m_mutex);
                c = std::move(self->m_cloud);
            }
            if (c)
                c->disconnect();
        }
    });
    m_ssdp    = std::make_shared<SsdpSearch>(*m_io);
    m_running = true;
    m_thread  = std::thread([io = m_io] {
        try {
            io->run();
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(error) << "Workbench network thread: " << e.what();
        }
    });
    BOOST_LOG_TRIVIAL(info) << "Workbench host listening on 127.0.0.1:" << m_port << (loopback_only() ? " (loopback-only network mode)" : "");
    return true;
}

void WorkbenchHost::shutdown()
{
    if (!m_running.exchange(false))
        return;
    m_account->set_listener(nullptr);
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_runner    = nullptr;
        m_ui_action = nullptr;
        // Polite MQTT DISCONNECT; whatever is still open after the grace period below is closed hard.
        for (auto &kv : m_mach)
            kv.second->disconnect();
        if (m_cloud)
            m_cloud->disconnect();
    }
    asio::post(*m_io, [this] {
        m_server->stop();
        if (m_ssdp)
            m_ssdp->cancel();
    });
    m_work.reset();
    // Let the posted shutdowns run, then stop whatever is left (pending timers, keep-alive connections).
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (!m_io->stopped() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto &kv : m_mach)
            kv.second->shutdown();
        if (m_cloud)
            m_cloud->shutdown();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    m_io->stop();
    if (m_thread.joinable())
        m_thread.join();
    std::shared_ptr<CloudPrint> print;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        print = std::move(m_print);
    }
    print.reset(); // stops and joins a running send (outside the lock: its progress callback takes the lock)
    std::shared_ptr<CloudCamera> camera;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        camera = std::move(m_camera);
    }
    if (camera)
        camera->shutdown(); // camera helpers leave their channels
    std::lock_guard<std::mutex> lk(m_mutex);
    m_mach.clear();
    m_cloud.reset();
    m_ssdp.reset();
    m_server.reset();
    m_login_observer = nullptr;
    BOOST_LOG_TRIVIAL(info) << "Workbench host stopped";
}

void WorkbenchHost::disconnect_all()
{
    std::map<long long, std::shared_ptr<MqttClient>> mach;
    std::shared_ptr<MqttClient>                      cloud;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        mach.swap(m_mach);
        cloud = std::move(m_cloud);
        m_callbacks.clear();
    }
    for (auto &kv : mach)
        kv.second->disconnect();
    if (cloud)
        cloud->disconnect();
}

void WorkbenchHost::set_ui_action_handler(std::function<void(const std::string &)> fn)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_ui_action = std::move(fn);
}

void WorkbenchHost::set_login_observer(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_login_observer = std::move(fn);
}

bool WorkbenchHost::set_print_job(std::shared_ptr<CloudJob> job)
{
    std::shared_ptr<CloudPrint> p;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        p = m_print;
    }
    return p && p->set_job(std::move(job));
}

bool WorkbenchHost::print_busy() const
{
    std::shared_ptr<CloudPrint> p;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        p = m_print;
    }
    return p && p->busy();
}

void WorkbenchHost::set_script_runner(ScriptRunner fn)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_runner = std::move(fn);
}

std::string WorkbenchHost::mask(std::string s) const
{
    if (m_token.empty())
        return s;
    for (size_t p = s.find(m_token); p != std::string::npos; p = s.find(m_token, p))
        s.replace(p, m_token.size(), "<token>");
    return s;
}

std::string WorkbenchHost::origin() const { return "http://127.0.0.1:" + std::to_string(m_port); }

std::string WorkbenchHost::page_url(const std::string &language) const
{
    std::string base = origin() + "/" + m_token + "/";
    return base + "index.html?api=" + Http::url_encode(base + "api/v1/") + "&lan=" + Http::url_encode(base + "lan/") +
           "&language=" + Http::url_encode(language);
}

void WorkbenchHost::set_app_value(const std::string &key, const std::string &value)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_app_values[key] = value;
}

void WorkbenchHost::call_page(const std::string &slot, const json &args)
{
    ScriptRunner runner;
    std::string  fn;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_callbacks.find(slot);
        if (it == m_callbacks.end() || !m_runner)
            return;
        fn     = it->second;
        runner = m_runner;
    }
    std::string a = args.dump(-1, ' ', false, json::error_handler_t::replace);
    a             = a.substr(1, a.size() - 2); // strip [ ] -> argument list
    runner("try{if(typeof " + fn + "==='function')" + fn + "(" + a + ");}catch(e){console.error(e);}");
}

bool WorkbenchHost::register_callback(const std::string &slot, const json &args)
{
    std::string s = args.value("script", std::string());
    if (!valid_script_name(s)) {
        BOOST_LOG_TRIVIAL(warning) << "Workbench: rejected callback name for " << slot;
        return false;
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    m_callbacks[slot] = s;
    return true;
}

// ---- config store -------------------------------------------------------------------------------------------------

void WorkbenchHost::load_store()
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_store = json::object();
    try {
        boost::nowide::ifstream f(store_path().string());
        if (f) {
            json j = json::parse(f, nullptr, false);
            if (j.is_object())
                m_store = j;
        }
    } catch (...) {}
    if (!m_store.contains("pc_device_id") || !m_store["pc_device_id"].is_string() || m_store["pc_device_id"].get<std::string>().empty()) {
        m_store["pc_device_id"] = random_hex(16);
        save_store_locked();
    }
}

void WorkbenchHost::save_store_locked()
{
    try {
        fs::path p = store_path();
        fs::create_directories(p.parent_path());
        fs::path tmp = p;
        tmp += ".tmp";
        {
            boost::nowide::ofstream f(tmp.string(), std::ios::binary | std::ios::trunc);
            f << m_store.dump(1, '\t', false, json::error_handler_t::replace);
        }
#ifndef _WIN32
        ::chmod(tmp.string().c_str(), 0600); // printer credentials live here
#endif
        fs::rename(tmp, p);
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "Workbench: cannot save config: " << e.what();
    }
}

std::string WorkbenchHost::config_get(const std::string &key)
{
    if (key == "Workbench_App_Base_Api")
        return m_account->available() ? origin() + "/" + m_token + "/cloud" : std::string();
    if (key == "has_proxies") {
        for (const char *v : {"http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"})
            if (!env_or(v, "").empty())
                return "1";
        return "0";
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    auto                        it = m_app_values.find(key);
    if (it != m_app_values.end())
        return it->second;
    if (m_store.contains(key)) {
        const json &v = m_store[key];
        return v.is_string() ? v.get<std::string>() : v.dump();
    }
    return std::string();
}

// ---- HTTP entry ---------------------------------------------------------------------------------------------------

static bool equal_ct(const std::string &a, const std::string &b)
{
    if (a.size() != b.size())
        return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i)
        d |= (unsigned char) (a[i] ^ b[i]);
    return d == 0;
}

void WorkbenchHost::handle_http(const HttpRequest &req, HttpResponderFn respond)
{
    // 1. Host header: only our own address (blocks DNS rebinding).
    if (req.header("host") != "127.0.0.1:" + std::to_string(m_port))
        return respond(text_response(403, "forbidden"));
    // 2. Origin, when present, must be ours. Fetch metadata, when present, must not be cross-site.
    std::string origin_h = req.header("origin");
    if (!origin_h.empty() && origin_h != origin())
        return respond(text_response(403, "forbidden"));
    std::string site = req.header("sec-fetch-site");
    if (!site.empty() && site != "same-origin" && site != "none")
        return respond(text_response(403, "forbidden"));
    // 3. Session token as first path segment.
    if (req.path.size() < m_token.size() + 2 || req.path[0] != '/' || !equal_ct(req.path.substr(1, m_token.size()), m_token) ||
        req.path[m_token.size() + 1] != '/')
        return respond(text_response(404, "not found"));
    std::string rest = req.path.substr(m_token.size() + 2);

    if (boost::starts_with(rest, "api/v1/")) {
        std::string mr = rest.substr(7);
        auto        sl = mr.find('/');
        if (sl == std::string::npos)
            return respond(json_response(reply(-1, nullptr), 404));
        return handle_api(mr.substr(0, sl), mr.substr(sl + 1), req, respond);
    }
    if (boost::starts_with(rest, "lan/"))
        return handle_lan_proxy(rest.substr(4), req, respond);
    if (boost::starts_with(rest, "cloudcam/")) {
        // ui-next camera: live FLV from the cloud camera helper (one-time id from camera/cloud_open).
        std::shared_ptr<CloudCamera> cam;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            cam = m_camera;
        }
        if (req.method != "GET" || !cam)
            return respond(text_response(405, "method not allowed"));
        HttpResponse r;
        cam->stream(rest.substr(9), r);
        return respond(std::move(r));
    }
    if (rest == "cloud" || boost::starts_with(rest, "cloud/"))
        return handle_cloud_proxy(rest.size() > 5 ? rest.substr(5) : std::string("/"), req, respond);
    if (req.method != "GET")
        return respond(text_response(405, "method not allowed"));
    handle_static(rest.empty() ? "index.html" : rest, respond);
}

// Diagnostics (ACNEXT_WEBVIEW_CONSOLE=1): a small script added to index.html posts the page's console messages and
// errors to app/log, which writes them to the app log with the session token masked.
static const char *DIAG_JS = R"JS((function(){
  var api=new URLSearchParams(location.search).get('api'); if(!api) return;
  var post=function(l,a){try{fetch(api+'app/log',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({level:l,text:
    Array.prototype.map.call(a,function(x){try{return typeof x==='string'?x:(x&&x.stack)||JSON.stringify(x)}catch(e){return String(x)}}).join(' ')})});}catch(e){}};
  ['log','info','warn','error'].forEach(function(l){var o=console[l];console[l]=function(){post(l,arguments);return o.apply(console,arguments)}});
  window.addEventListener('error',function(e){post('error',[e.message+' @'+e.filename+':'+e.lineno])});
  window.addEventListener('unhandledrejection',function(e){var r=e.reason;post('error',['unhandled rejection: '+(r&&(r.stack||r.message)||r)])});
  var ms=window.MediaSource; post('info',['diagnostics on; MSE '+(!!ms)+'; H.264 in MSE '+(!!ms&&ms.isTypeSupported('video/mp4; codecs="avc1.42E01E"'))]);
})();)JS";

void WorkbenchHost::handle_static(const std::string &rel, HttpResponderFn respond)
{
    const bool diag = !env_or("ACNEXT_WEBVIEW_CONSOLE", "").empty();
    if (diag && rel == "__diag.js") {
        HttpResponse r;
        r.content_type = "text/javascript; charset=utf-8";
        r.body         = DIAG_JS;
        return respond(std::move(r));
    }
    for (auto &part : fs::path(rel))
        if (part == ".." || part == ".")
            return respond(text_response(404, "not found"));
    fs::path p = fs::path(Slic3r::resources_dir()) / "web" / "workbench" / rel;
    boost::nowide::ifstream f(p.string(), std::ios::binary);
    if (!f || fs::is_directory(p))
        return respond(text_response(404, "not found"));
    std::ostringstream ss;
    ss << f.rdbuf();
    static const std::map<std::string, std::string> types = {
        {".html", "text/html; charset=utf-8"}, {".js", "text/javascript; charset=utf-8"}, {".mjs", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"},   {".json", "application/json"},              {".svg", "image/svg+xml"},
        {".png", "image/png"},                 {".jpg", "image/jpeg"},                     {".webp", "image/webp"},
        {".ico", "image/x-icon"},              {".woff2", "font/woff2"},                   {".woff", "font/woff"}};
    HttpResponse r;
    auto         it = types.find(boost::algorithm::to_lower_copy(p.extension().string()));
    r.content_type  = it == types.end() ? "application/octet-stream" : it->second;
    r.body          = ss.str();
    if (diag && rel == "index.html") {
        auto pos = r.body.find("<script");
        if (pos != std::string::npos)
            r.body.insert(pos, "<script src=\"./__diag.js\"></script>\n");
    }
    // The page may only talk to ourselves, the LAN (pairing, camera) and nothing else is loaded from outside.
    r.headers.emplace_back("Content-Security-Policy",
                           "default-src 'self'; img-src 'self' data: blob: http: https:; media-src 'self' blob: http:; "
                           "connect-src 'self' http: https:; style-src 'self' 'unsafe-inline'; script-src 'self'; frame-ancestors 'none'");
    respond(std::move(r));
}

// ---- API dispatch ------------------------------------------------------------------------------------------------

void WorkbenchHost::handle_api(const std::string &module, const std::string &resource, const HttpRequest &req, HttpResponderFn respond)
{
    json args = json::object();
    if (req.method == "GET") {
        for (auto &kv : parse_query(req.query))
            args[kv.first] = kv.second;
    } else if (!req.body.empty()) {
        if (!boost::algorithm::istarts_with(req.header("content-type"), "application/json"))
            return respond(json_response(reply(-1, nullptr), 415));
        args = json::parse(req.body, nullptr, false);
        if (args.is_discarded() || !args.is_object())
            return respond(json_response(reply(-1, nullptr), 400));
    }
    int  code = 0;
    json data;
    if (module == "app")
        data = api_app(resource, args, code);
    else if (module == "mach_mqtt")
        data = api_mach(resource, args, code);
    else if (module == "cloud_mqtt")
        data = api_cloud_mqtt(resource, args, code);
    else if (module == "ssdp")
        data = api_ssdp(resource, args, code);
    else if (module == "account")
        data = api_account(resource, args, code);
    else if (module == "print") {
        // ui-next print: send a sliced plate to a cloud printer (CloudPrint.hpp). The page never sees the token.
        if (resource == "job_call")
            data = register_callback("print_job", args) ? 0 : -1;
        else if (resource == "progress_call")
            data = register_callback("print_progress", args) ? 0 : -1;
        else {
            std::shared_ptr<CloudPrint> p;
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                p = m_print;
            }
            if (p)
                data = p->api(resource, args, code);
            else
                code = -1;
        }
    }
    else if (module == "camera") {
        std::shared_ptr<CloudCamera> cam;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            cam = m_camera;
        }
        if (cam && resource == "cloud_open") {
            // Sends order 1001 (a blocking cloud request): off the network thread, answered when done.
            std::thread([cam, args, respond] {
                int  c = 0;
                json d = cam->api("cloud_open", args, c);
                respond(json_response(reply(c, d)));
            }).detach();
            return;
        }
        if (cam)
            data = cam->api(resource, args, code);
        else
            code = -1;
    }
    else {
        code = -1;
        BOOST_LOG_TRIVIAL(info) << "Workbench: unknown host module " << module << "/" << resource;
    }
    respond(json_response(reply(code, data)));
}

static std::string arg_str(const json &a, const char *k)
{
    if (!a.contains(k))
        return {};
    const json &v = a[k];
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_null())
        return {};
    return v.dump();
}
static long long arg_ll(const json &a, const char *k)
{
    if (!a.contains(k))
        return 0;
    const json &v = a[k];
    if (v.is_number_integer())
        return v.get<long long>();
    if (v.is_string())
        return std::atoll(v.get<std::string>().c_str());
    if (v.is_number())
        return (long long) v.get<double>();
    return 0;
}

json WorkbenchHost::api_app(const std::string &res, const json &args, int &code)
{
    if (res == "config_read")
        return config_get(arg_str(args, "key"));
    if (res == "config_write" || res == "config_remove") {
        std::string key = arg_str(args, "key");
        if (key.empty() || key == "pc_device_id" || key == "language" || key == "Workbench_App_Base_Api" || key == "has_proxies") {
            code = -1;
            return -1;
        }
        std::lock_guard<std::mutex> lk(m_mutex);
        if (res == "config_write")
            m_store[key] = arg_str(args, "value");
        else
            m_store.erase(key);
        save_store_locked();
        return 0;
    }
    if (res == "log") {
        // Page console, only in diagnostics mode; the session token is masked before anything is written.
        if (env_or("ACNEXT_WEBVIEW_CONSOLE", "").empty())
            return 0;
        std::string line = mask("Workbench page console [" + arg_str(args, "level") + "] " + arg_str(args, "text").substr(0, 2000));
        BOOST_LOG_TRIVIAL(warning) << line;
        std::fprintf(stderr, "%s\n", line.c_str());
        return 0;
    }
    code = -1;
    BOOST_LOG_TRIVIAL(info) << "Workbench: app/" << res << " not implemented";
    return nullptr;
}

json WorkbenchHost::api_account(const std::string &res, const json &args, int &code)
{
    if (res == "logged")
        return m_account->logged_reply();
    if (res == "headers") {
        // The page copies these onto cloud requests. Our proxy adds the real auth headers itself, so the page
        // never holds credentials; it only needs to know whether it is signed in.
        if (!m_account->logged_in())
            return json{{"status", 0}};
        return json{{"status", 1}, {"host", nullptr}, {"headers", json::object()}};
    }
    if (res == "status_notify")
        return register_callback("status_notify", args) ? 0 : -1;
    if (res == "login" || res == "logout") {
        // Opens the sign-in dialog / signs out, on the UI thread. Requested by a click in the page.
        std::function<void(const std::string &)> fn;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            fn = m_ui_action;
        }
        if (!fn || (res == "login" && m_account->login_url().empty())) {
            code = -1;
            return -1;
        }
        fn(res);
        return 0;
    }
    code = -1;
    return nullptr;
}

json WorkbenchHost::api_ssdp(const std::string &res, const json &args, int &code)
{
    if (res == "device_notify")
        return register_callback("ssdp_notify", args) ? 0 : -1;
    if (res == "search_device") {
        std::string st = arg_str(args, "st");
        // Same search target as the official client: "ac:3dprinter:<st>" (the page asks for st "fdm").
        if (st.empty() || st.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
            st = "fdm";
        std::string target  = "ac:3dprinter:" + st;
        int         count   = int(arg_ll(args, "count"));
        int         timeout = int(arg_ll(args, "timeout"));
        std::weak_ptr<WorkbenchHost> weak = shared_from_this();
        m_ssdp->start(target, count > 0 ? count : 2, timeout > 0 ? timeout : 5000,
            [weak](const SsdpResponse &r) {
                auto self = weak.lock();
                if (!self)
                    return;
                auto        h   = r.headers;
                std::string url = h["location"];
                // The page reads deviceName, modelName, cn, ctrlType and ip from the URL's query.
                if (url.empty())
                    return;
                // The official client strips the "ac:3dprinter:" prefix from the USN; model = modelId of the URL.
                std::string usn = h["usn"];
                auto        pre = usn.find("ac:3dprinter:");
                if (pre != std::string::npos)
                    usn.erase(pre, 13);
                std::string model;
                auto        qpos = url.find('?');
                if (qpos != std::string::npos) {
                    auto q = parse_query(url.substr(qpos + 1));
                    model  = !q["modelId"].empty() ? q["modelId"] : q["modelName"];
                }
                self->call_page("ssdp_notify", json::array({usn, model, url, 0}));
            },
            [weak] {
                if (auto self = weak.lock())
                    self->call_page("ssdp_notify", json::array({"", "", "", 1}));
            });
        return 0;
    }
    code = -1;
    return nullptr;
}

json WorkbenchHost::api_mach(const std::string &res, const json &args, int &code)
{
    long long   id   = arg_ll(args, "identity");
    std::string slot = std::to_string(id);
    if (res == "create")
        return 0;
    if (res == "event_call")
        return register_callback("mach_event:" + slot, args) ? 0 : -1;
    if (res == "data_call")
        return register_callback("mach_data:" + slot, args) ? 0 : -1;

    std::shared_ptr<MqttClient> client;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_mach.find(id);
        if (it != m_mach.end())
            client = it->second;
    }
    if (res == "connected") {
        if (!client)
            return 0;
        if (client->credentials_refused())
            return -1;
        return client->is_connected() ? 1 : 0;
    }
    if (res == "connect") {
        MqttOptions opt;
        if (!parse_broker_url(arg_str(args, "url"), opt)) {
            code = -1;
            return -1;
        }
        if (!host_allowed(opt.host)) {
            BOOST_LOG_TRIVIAL(warning) << "Workbench: LAN connect to " << opt.host << " refused (loopback-only mode)";
            call_page("mach_event:" + slot, json::array({1, -2, "refused by loopback-only mode"}));
            return -1;
        }
        opt.username  = arg_str(args, "username");
        opt.password  = arg_str(args, "password");
        opt.client_id = arg_str(args, "clientid");
        if (opt.client_id.empty())
            opt.client_id = "acnext-" + random_hex(8);
        opt.cert_pem    = arg_str(args, "Certificate");
        opt.key_pem     = arg_str(args, "PrivateKey");
        // As the official client: TLS for mqtts/ssl URLs, the printer-issued client certificate, no server
        // certificate verification (printers present device certificates), keep-alive 10 s, clean session.
        opt.verify_peer = false;
        opt.keepalive_s = 10;
        if (client)
            client->shutdown();
        std::weak_ptr<WorkbenchHost> weak = shared_from_this();
        client = std::make_shared<MqttClient>(*m_io,
            [weak, slot](MqttClient::Event e, int c, const std::string &msg) {
                auto self = weak.lock();
                if (!self)
                    return;
                switch (e) {
                case MqttClient::Event::Connected: self->call_page("mach_event:" + slot, json::array({1, 0, ""})); break;
                case MqttClient::Event::ConnectFailed: self->call_page("mach_event:" + slot, json::array({1, c == 0 ? -1 : c, msg})); break;
                case MqttClient::Event::Lost: self->call_page("mach_event:" + slot, json::array({2, c, msg})); break;
                default: break;
                }
            },
            [weak, slot](const std::string &topic, const std::string &payload) {
                if (auto self = weak.lock())
                    self->call_page("mach_data:" + slot, json::array({topic, payload}));
            });
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            m_mach[id] = client;
        }
        BOOST_LOG_TRIVIAL(info) << "Workbench: LAN printer " << slot << " connecting to " << opt.host << ":" << opt.port << (opt.tls ? " (TLS)" : "");
        client->connect(opt);
        return 0;
    }
    if (res == "subscribe") {
        if (!client) {
            code = -1;
            return -1;
        }
        client->subscribe(arg_str(args, "topic"));
        return 0;
    }
    if (res == "publish") {
        std::string topic = arg_str(args, "topic"), payload = arg_str(args, "payload");
        bool        ok    = client && client->publish(topic, payload);
        BOOST_LOG_TRIVIAL(info) << "Workbench: LAN publish " << (ok ? "" : "(not connected) ") << topic << " " << payload.substr(0, 400);
        return ok ? 0 : -1;
    }
    if (res == "disconnect") {
        if (client) {
            client->disconnect();
            std::lock_guard<std::mutex> lk(m_mutex);
            m_mach.erase(id);
            m_callbacks.erase("mach_event:" + slot);
            m_callbacks.erase("mach_data:" + slot);
        }
        return 0;
    }
    code = -1;
    return nullptr;
}

json WorkbenchHost::api_cloud_mqtt(const std::string &res, const json &args, int &code)
{
    if (res == "event_call")
        return register_callback("cloud_event", args) ? 0 : -1;
    if (res == "data_call")
        return register_callback("cloud_data", args) ? 0 : -1;
    std::shared_ptr<MqttClient> client;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        client = m_cloud;
    }
    if (res == "connected")
        return client && client->is_connected() ? 1 : 0;
    if (res == "connect") {
        cloud_mqtt_connect();
        return 0;
    }
    if (res == "subscribe") {
        if (!client) {
            code = -1;
            return -1;
        }
        client->subscribe(arg_str(args, "topic"));
        return 0;
    }
    if (res == "disconnect") {
        if (client)
            client->disconnect();
        std::lock_guard<std::mutex> lk(m_mutex);
        m_cloud.reset();
        return 0;
    }
    code = -1;
    return nullptr;
}

void WorkbenchHost::cloud_mqtt_connect()
{
    MqttOptions opt;
    std::string why;
    if (!m_account->mqtt_options(opt, why)) {
        BOOST_LOG_TRIVIAL(info) << "Workbench cloud MQTT: not connecting: " << why;
        call_page("cloud_event", json::array({500, -1, why}));
        return;
    }
    if (!host_allowed(opt.host)) {
        call_page("cloud_event", json::array({500, -2, "refused by loopback-only mode"}));
        return;
    }
    std::shared_ptr<MqttClient> old;
    std::weak_ptr<WorkbenchHost> weak = shared_from_this();
    auto client = std::make_shared<MqttClient>(*m_io,
        [weak](MqttClient::Event e, int c, const std::string &msg) {
            auto self = weak.lock();
            if (!self)
                return;
            switch (e) {
            case MqttClient::Event::Connected: self->call_page("cloud_event", json::array({500, 0, ""})); break;
            case MqttClient::Event::ConnectFailed: self->call_page("cloud_event", json::array({500, c == 0 ? -1 : c, msg})); break;
            case MqttClient::Event::Lost: self->call_page("cloud_event", json::array({501, -1, msg})); break;
            case MqttClient::Event::SubAck: self->call_page("cloud_event", json::array({502, c, ""})); break;
            default: break;
            }
        },
        [weak](const std::string &topic, const std::string &payload) {
            if (auto self = weak.lock())
                self->call_page("cloud_data", json::array({topic, payload}));
        });
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        old     = std::move(m_cloud);
        m_cloud = client;
    }
    if (old)
        old->shutdown();
    client->connect(opt);
}

// ---- LAN pairing proxy ---------------------------------------------------------------------------------------------
// /<token>/lan/<host>/<port>/<path>?<query>  ->  http://<host>:<port>/<path>?<query>
// Only GET and POST without body, only to LAN printer addresses (private IPv4; loopback in test mode).

void WorkbenchHost::handle_lan_proxy(const std::string &rest, const HttpRequest &req, HttpResponderFn respond)
{
    if (req.method != "GET" && req.method != "POST")
        return respond(text_response(405, "method not allowed"));
    std::vector<std::string> parts;
    boost::split(parts, rest, boost::is_any_of("/"));
    if (parts.size() < 2)
        return respond(text_response(400, "bad request"));
    std::string host = parts[0];
    int         port = std::atoi(parts[1].c_str());
    if (!is_lan_printer_address(host) || port <= 0 || port > 65535) {
        BOOST_LOG_TRIVIAL(warning) << "Workbench: LAN request to " << host << " refused";
        return respond(text_response(403, "forbidden"));
    }
    std::string path;
    for (size_t i = 2; i < parts.size(); ++i)
        path += "/" + Http::url_encode(parts[i]);
    std::string target = (path.empty() ? std::string("/") : path) + (req.query.empty() ? "" : "?" + req.query);
    if (req.method == "GET") {
        // GET (description URL, /info, the camera's HTTP-FLV stream): streamed through as it arrives.
        HttpResponse r;
        r.pipe          = std::make_shared<HttpPipe>();
        r.pipe->host    = host;
        r.pipe->port    = uint16_t(port);
        r.pipe->request = "GET " + target + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                          "\r\nUser-Agent: AnycubicSlicerNext\r\nAccept: */*\r\nConnection: close\r\n\r\n";
        r.pipe->allow   = [](const std::string &addr) { return is_lan_printer_address(addr); };
        return respond(std::move(r));
    }
    // POST (pairing): plain HTTP/1.1 client on the network thread (exact empty POST, never a system proxy).
    namespace beast = boost::beast;
    namespace bhttp = boost::beast::http;
    struct Op
    {
        asio::ip::tcp::resolver                 resolver;
        beast::tcp_stream                       stream;
        bhttp::request<bhttp::string_body>      rq;
        beast::flat_buffer                      buf;
        bhttp::response<bhttp::string_body>     rs;
        HttpResponderFn                         respond;
        Op(asio::io_context &io) : resolver(io), stream(io) {}
        void fail(const std::string &why)
        {
            HttpResponse r;
            r.status = 502;
            r.body   = json{{"code", -1}, {"msg", why}}.dump();
            respond(std::move(r));
        }
    };
    auto op = std::make_shared<Op>(*m_io);
    op->respond = respond;
    op->rq      = bhttp::request<bhttp::string_body>(req.method == "GET" ? bhttp::verb::get : bhttp::verb::post, target, 11);
    op->rq.set(bhttp::field::host, host + ":" + std::to_string(port));
    op->rq.set(bhttp::field::user_agent, "AnycubicSlicerNext");
    op->rq.set(bhttp::field::accept, "application/json");
    op->rq.prepare_payload(); // Content-Length: 0 for the body-less POST
    op->stream.expires_after(std::chrono::seconds(20));
    op->resolver.async_resolve(host, std::to_string(port), [op](beast::error_code ec, asio::ip::tcp::resolver::results_type res) {
        if (ec)
            return op->fail("resolve: " + ec.message());
        for (auto &e : res)
            if (!is_lan_printer_address(e.endpoint().address().to_string()))
                return op->fail("refused");
        op->stream.async_connect(res, [op](beast::error_code ec, const asio::ip::tcp::endpoint &) {
            if (ec)
                return op->fail("connect: " + ec.message());
            bhttp::async_write(op->stream, op->rq, [op](beast::error_code ec, size_t) {
                if (ec)
                    return op->fail("write: " + ec.message());
                bhttp::async_read(op->stream, op->buf, op->rs, [op](beast::error_code ec, size_t) {
                    if (ec && ec != bhttp::error::end_of_stream)
                        return op->fail("read: " + ec.message());
                    HttpResponse r;
                    r.status = int(op->rs.result_int());
                    r.body   = op->rs.body();
                    beast::error_code ignore;
                    op->stream.socket().shutdown(asio::ip::tcp::socket::shutdown_both, ignore);
                    op->respond(std::move(r));
                });
            });
        });
    });
}

// ---- cloud REST proxy -------------------------------------------------------------------------------------------
// /<token>/cloud/<path>  ->  <cloud base>/<path>, with the account's auth headers added here.

void WorkbenchHost::handle_cloud_proxy(const std::string &rest, const HttpRequest &req, HttpResponderFn respond)
{
    std::string base = m_account->rest_base();
    if (base.empty())
        return respond(json_response(json{{"code", -1}, {"msg", "cloud not available"}}, 503));
    std::string path_q = rest + (req.query.empty() ? "" : "?" + req.query);
    std::string url    = base + path_q;
    if (req.method != "GET" && req.method != "POST" && req.method != "DELETE")
        return respond(text_response(405, "method not allowed"));
    Http http = req.method == "GET" ? Http::get(url) : req.method == "POST" ? Http::post(url) : Http::del(url);
    if (req.header("xx-language").empty())
        http.header("XX-LANGUAGE", "US");
    for (const char *h : {"xx-language", "content-type"}) {
        std::string v = req.header(h);
        if (!v.empty())
            http.header(h == std::string("xx-language") ? "XX-LANGUAGE" : "Content-Type", v);
    }
    for (auto &kv : m_account->request_headers())
        http.header(kv.first, kv.second);
    if (req.method == "POST")
        http.set_post_body(req.body);
    else if (req.method == "DELETE" && !req.body.empty())
        http.set_del_body(req.body);
    http.timeout_connect(10).timeout_max(60).size_limit(16 * 1024 * 1024);
    http.on_complete([respond](std::string body, unsigned) {
            HttpResponse r;
            r.body = std::move(body);
            respond(std::move(r));
        })
        .on_error([respond](std::string body, std::string err, unsigned status) {
            HttpResponse r;
            r.status = 200; // the page reads `code` from the body
            r.body   = !body.empty() ? body : json{{"code", -1}, {"msg", err}, {"data", nullptr}}.dump();
            (void) status;
            respond(std::move(r));
        })
        .perform();
}

}}} // namespace Slic3r::GUI::Workbench
