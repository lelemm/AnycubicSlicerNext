#include "McpServer.hpp"

#include "libslic3r_version.h"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "libslic3r/AppConfig.hpp"

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <wx/stdpaths.h>

#include <algorithm>
#include <list>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace Slic3r { namespace GUI { namespace MCP {

namespace net   = boost::asio;
namespace beast = boost::beast;
namespace http  = boost::beast::http;
using tcp       = boost::asio::ip::tcp;

static const std::vector<std::string> LEGACY_VERSIONS = {"2025-11-25", "2025-06-18", "2025-03-26"};
static const char *SERVER_NAME = SERVER_ID;

static long long now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::string random_hex(size_t bytes)
{
    std::random_device rd;
    std::string        out;
    static const char *hex = "0123456789abcdef";
    for (size_t i = 0; i < bytes; ++i) {
        unsigned v = rd() & 0xFF;
        out.push_back(hex[v >> 4]);
        out.push_back(hex[v & 0xF]);
    }
    return out;
}

static bool constant_time_equal(const std::string &a, const std::string &b)
{
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= (unsigned char) (a[i] ^ b[i]);
    return diff == 0;
}

static std::string server_version() { return std::string(SLIC3R_VERSION); }

static std::string server_instructions()
{
    return "This server controls the " ACNEXT_PRODUCT_NAME " 3D-printing slicer running on the user's computer. "
           "Typical loop: get_project -> list_objects / get_object (+ render_view to look at a part) -> read settings with "
           "get_settings / search_options -> change them with set_settings or edit the scene -> slice -> get_slice_result -> "
           "compare -> export_gcode. Every change appears in the app's undo history or as a modified setting the user can revert, "
           "and in the MCP activity log. Files can only be read or written inside the folders the user allowed "
           "(see get_project.exchange_dirs). This server cannot start prints or talk to printers.";
}

// ---------------------------------------------------------------------------------------------
// HTTP listener: one acceptor thread, one thread per connection, blocking I/O.

class Server::Listener
{
public:
    Listener(Server &owner, int port) : m_owner(owner), m_port(port), m_acceptor(m_ioc)
    {
        tcp::endpoint ep(net::ip::make_address("127.0.0.1"), (unsigned short) port);
        // The sockets must not be inherited by the processes the app starts (WebKit helpers, the cloud-camera
        // helper, shell commands): a child holding the listening socket keeps the port busy after the server
        // stopped or the app closed, and connections to it hang. Boost.Asio creates sockets inheritable.
#if defined(_WIN32)
        m_acceptor.open(ep.protocol());
        ::SetHandleInformation(reinterpret_cast<HANDLE>(static_cast<SOCKET>(m_acceptor.native_handle())), HANDLE_FLAG_INHERIT, 0);
        // SO_REUSEADDR on Windows lets another program bind the same port; ask for exclusive use instead.
        BOOL exclusive = TRUE;
        ::setsockopt(static_cast<SOCKET>(m_acceptor.native_handle()), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof(exclusive));
#else
#ifdef SOCK_CLOEXEC
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
        if (fd < 0) throw boost::system::system_error(errno, boost::system::system_category(), "socket");
        set_cloexec(fd);
        m_acceptor.assign(tcp::v4(), fd);
        // Rebinding right after a stop must not fail because of connections in TIME_WAIT. (On POSIX this does
        // not allow two listeners on the same port.)
        m_acceptor.set_option(net::socket_base::reuse_address(true));
#endif
        m_acceptor.bind(ep);
        m_acceptor.listen(16);
        m_thread = std::thread([this]() { accept_loop(); });
    }

#ifndef _WIN32
    static void set_cloexec(int fd)
    {
        int flags = ::fcntl(fd, F_GETFD);
        if (flags >= 0 && !(flags & FD_CLOEXEC)) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
#endif

    // Accepts one connection into `s` with the socket marked non-inheritable from the start (Linux: accept4).
    void accept_one(tcp::socket &s, beast::error_code &ec)
    {
#if defined(_WIN32)
        m_acceptor.accept(s, ec);
        if (!ec) ::SetHandleInformation(reinterpret_cast<HANDLE>(static_cast<SOCKET>(s.native_handle())), HANDLE_FLAG_INHERIT, 0);
#elif defined(__linux__)
        int fd;
        do fd = ::accept4(m_acceptor.native_handle(), nullptr, nullptr, SOCK_CLOEXEC);
        while (fd < 0 && errno == EINTR);
        if (fd < 0) {
            ec.assign(errno, boost::system::system_category());
            return;
        }
        s.assign(tcp::v4(), fd, ec);
        if (ec) ::close(fd);
#else
        m_acceptor.accept(s, ec);
        if (!ec) set_cloexec(s.native_handle());
#endif
    }

    ~Listener() { stop(); }

    void stop()
    {
        if (m_stopping.exchange(true)) return;
        // Wake the blocking accept() with a dummy connection, then close.
        try {
            net::io_context ioc;
            tcp::socket     s(ioc);
            beast::error_code ec;
            s.connect(tcp::endpoint(net::ip::make_address("127.0.0.1"), (unsigned short) m_port), ec);
            s.close(ec);
        } catch (...) {}
        if (m_thread.joinable()) m_thread.join();
        beast::error_code ec;
        m_acceptor.close(ec);

        std::list<std::shared_ptr<Conn>> conns;
        {
            std::lock_guard<std::mutex> lk(m_conns_mtx);
            conns = m_conns;
        }
        for (auto &c : conns) {
            beast::error_code ec2;
            c->socket.shutdown(tcp::socket::shutdown_both, ec2);
        }
        for (auto &c : conns)
            if (c->thread.joinable()) c->thread.join();
        std::lock_guard<std::mutex> lk(m_conns_mtx);
        m_conns.clear();
    }

private:
    struct Conn
    {
        explicit Conn(net::io_context &ioc) : socket(ioc) {}
        tcp::socket       socket;
        std::thread       thread;
        std::atomic<bool> done{false};
    };

    class Writer : public ResponseWriter
    {
    public:
        Writer(tcp::socket &s, bool keep_alive) : m_socket(s), m_keep_alive(keep_alive) {}
        void send(int status, const std::map<std::string, std::string> &headers, const std::string &body) override
        {
            http::response<http::string_body> res{http::status(status), 11};
            res.set(http::field::server, SERVER_NAME);
            for (auto &h : headers) res.set(h.first, h.second);
            res.body() = body;
            res.keep_alive(m_keep_alive);
            res.prepare_payload();
            beast::error_code ec;
            http::write(m_socket, res, ec);
            if (ec) m_failed = true;
            m_sent = true;
        }
        bool begin_stream(const std::map<std::string, std::string> &headers) override
        {
            http::response<http::empty_body> res{http::status::ok, 11};
            res.set(http::field::server, SERVER_NAME);
            res.set(http::field::content_type, "text/event-stream");
            res.set(http::field::cache_control, "no-cache");
            res.set("X-Accel-Buffering", "no");
            for (auto &h : headers) res.set(h.first, h.second);
            res.keep_alive(m_keep_alive);
            res.chunked(true);
            http::response_serializer<http::empty_body> sr{res};
            beast::error_code                           ec;
            http::write_header(m_socket, sr, ec);
            m_sent = true;
            m_streaming = !ec;
            if (ec) m_failed = true;
            return !ec;
        }
        bool stream_write(const std::string &data, bool comment) override
        {
            if (!m_streaming || m_failed) return false;
            std::string ev;
            if (comment)
                ev = ": " + data + "\n\n";
            else
                ev = "event: message\ndata: " + data + "\n\n";
            beast::error_code ec;
            net::write(m_socket, http::make_chunk(net::buffer(ev)), ec);
            if (ec) m_failed = true;
            return !ec;
        }
        void end_stream() override
        {
            if (!m_streaming) return;
            beast::error_code ec;
            net::write(m_socket, http::make_chunk_last(), ec);
            if (ec) m_failed = true;
            m_streaming = false;
        }
        bool ok_to_continue() const { return m_keep_alive && !m_failed && m_sent; }

    private:
        tcp::socket &m_socket;
        bool         m_keep_alive;
        bool         m_streaming = false;
        bool         m_failed    = false;
        bool         m_sent      = false;
    };

    void accept_loop()
    {
        while (!m_stopping) {
            auto              conn = std::make_shared<Conn>(m_ioc);
            beast::error_code ec;
            accept_one(conn->socket, ec);
            if (m_stopping) break;
            if (ec) continue;
            reap();
            std::lock_guard<std::mutex> lk(m_conns_mtx);
            if (m_conns.size() >= 32) { // plenty for local clients; refuse floods
                beast::error_code ec2;
                conn->socket.close(ec2);
                continue;
            }
            m_conns.push_back(conn);
            conn->thread = std::thread([this, conn]() {
                serve(*conn);
                conn->done = true;
            });
        }
    }

    void reap()
    {
        std::lock_guard<std::mutex> lk(m_conns_mtx);
        for (auto it = m_conns.begin(); it != m_conns.end();) {
            if ((*it)->done) {
                if ((*it)->thread.joinable()) (*it)->thread.join();
                it = m_conns.erase(it);
            } else
                ++it;
        }
    }

    static void set_recv_timeout(tcp::socket &s, int seconds)
    {
#ifdef _WIN32
        DWORD tv = seconds * 1000;
        setsockopt(static_cast<SOCKET>(s.native_handle()), SOL_SOCKET, SO_RCVTIMEO, (const char *) &tv, sizeof(tv));
#else
        struct timeval tv;
        tv.tv_sec  = seconds;
        tv.tv_usec = 0;
        setsockopt(s.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
    }

    void serve(Conn &conn)
    {
        set_recv_timeout(conn.socket, 300);
        beast::flat_buffer buffer;
        while (!m_stopping) {
            http::request_parser<http::string_body> parser;
            parser.body_limit(16 * 1024 * 1024);
            parser.header_limit(64 * 1024);
            beast::error_code ec;
            http::read(conn.socket, buffer, parser, ec);
            if (ec) {
                if (ec == http::error::body_limit) {
                    Writer w(conn.socket, false);
                    w.send(413, {{"Content-Type", "text/plain"}}, "Request too large");
                }
                break;
            }
            auto       &msg = parser.get();
            HttpRequest req;
            req.method = std::string(msg.method_string());
            req.target = std::string(msg.target());
            for (auto &f : msg) req.headers[boost::algorithm::to_lower_copy(std::string(f.name_string()))] = std::string(f.value());
            req.body = std::move(msg.body());
            Writer w(conn.socket, msg.keep_alive());
            try {
                m_owner.handle(req, w);
            } catch (const std::exception &e) {
                BOOST_LOG_TRIVIAL(error) << "MCP: request handler failed: " << e.what();
                break;
            }
            if (!w.ok_to_continue()) break;
        }
        beast::error_code ec;
        conn.socket.shutdown(tcp::socket::shutdown_both, ec);
        conn.socket.close(ec);
    }

    Server                           &m_owner;
    int                               m_port;
    net::io_context                   m_ioc;
    tcp::acceptor                     m_acceptor;
    std::thread                       m_thread;
    std::atomic<bool>                 m_stopping{false};
    std::mutex                        m_conns_mtx;
    std::list<std::shared_ptr<Conn>>  m_conns;
};

// ---------------------------------------------------------------------------------------------

Server &Server::instance()
{
    static Server s;
    return s;
}

Server::~Server() { stop(); }

static AppConfig *cfg() { return wxGetApp().app_config; }

bool Server::config_enabled() { return cfg() && cfg()->get("mcp_server_enabled") == "true"; }

int Server::config_port()
{
    if (!cfg()) return DEFAULT_PORT;
    std::string p = cfg()->get("mcp_server_port");
    try {
        int v = p.empty() ? DEFAULT_PORT : std::stoi(p);
        if (v >= 1024 && v <= 65535) return v;
    } catch (...) {}
    return DEFAULT_PORT;
}

std::string Server::config_token()
{
    if (!cfg()) return {};
    std::string t = cfg()->get("mcp_server_token");
    if (t.size() < 32) {
        t = random_hex(32);
        cfg()->set("mcp_server_token", t);
        cfg()->save();
    }
    return t;
}

std::string Server::regenerate_token()
{
    std::string t = random_hex(32);
    cfg()->set("mcp_server_token", t);
    cfg()->save();
    return t;
}

std::string Server::default_exchange_dir()
{
    boost::filesystem::path p(into_u8(wxStandardPaths::Get().GetDocumentsDir()));
    if (p.empty()) p = boost::filesystem::path(data_dir());
    return (p / (ACNEXT_PRODUCT_KEY "-MCP")).string();
}

static std::mutex               s_dirs_mtx;
static std::vector<std::string> s_dirs_cache;

static std::vector<std::string> read_allowed_dirs_from_config()
{
    std::vector<std::string> out;
    std::string              raw = cfg() ? cfg()->get("mcp_allowed_dirs") : std::string();
    if (raw.empty()) raw = Server::default_exchange_dir();
    std::vector<std::string> parts;
    boost::split(parts, raw, boost::is_any_of("|"));
    for (std::string p : parts) {
        boost::trim(p);
        if (p.empty()) continue;
        boost::system::error_code ec;
        boost::filesystem::create_directories(p, ec);
        auto canon = boost::filesystem::weakly_canonical(p, ec);
        out.push_back(ec ? p : canon.string());
    }
    return out;
}

std::vector<std::string> Server::allowed_dirs()
{
    std::lock_guard<std::mutex> lk(s_dirs_mtx);
    return s_dirs_cache;
}

std::string Server::client_config_json()
{
    json http_entry;
    http_entry["type"]                     = "http";
    http_entry["url"]                      = "http://127.0.0.1:" + std::to_string(config_port()) + ENDPOINT_PATH;
    http_entry["headers"]["Authorization"] = "Bearer " + config_token();
    json root;
    root["mcpServers"][CLIENT_ENTRY] = http_entry;
    return root.dump(2);
}

void Server::apply_config()
{
    {
        auto dirs = read_allowed_dirs_from_config();
        std::lock_guard<std::mutex> lk(s_dirs_mtx);
        s_dirs_cache = dirs;
    }
    const bool        enabled = config_enabled();
    const int         port    = config_port();
    const std::string token   = enabled ? config_token() : std::string();
    if (!enabled) {
        stop();
        return;
    }
    if (m_listener && port == m_port && token == m_token) return;
    stop();
    start(port, token);
}

void Server::start(int port, const std::string &token)
{
    ui_shutting_down() = false;
    m_token            = token;
    m_port             = port;
    try {
        m_listener = std::make_unique<Listener>(*this, port);
        std::lock_guard<std::mutex> lk(m_mutex);
        m_status.running = true;
        m_status.port    = port;
        m_status.error.clear();
        m_status.port_in_use = false;
        BOOST_LOG_TRIVIAL(info) << "MCP: server listening on 127.0.0.1:" << port;
    } catch (const std::exception &e) {
        m_listener.reset();
        std::lock_guard<std::mutex> lk(m_mutex);
        m_status.running = false;
        m_status.port    = port;
        m_status.error   = e.what();
        auto *se = dynamic_cast<const boost::system::system_error *>(&e);
        m_status.port_in_use = se && (se->code() == net::error::address_in_use || se->code() == net::error::access_denied);
        BOOST_LOG_TRIVIAL(error) << "MCP: cannot listen on 127.0.0.1:" << port << ": " << e.what();
    }
}

void Server::stop()
{
    if (!m_listener) return;
    ui_shutting_down() = true;
    m_listener->stop();
    m_listener.reset();
    std::lock_guard<std::mutex> lk(m_mutex);
    m_status.running = false;
    m_status.active_requests = 0;
    m_sessions.clear();
    BOOST_LOG_TRIVIAL(info) << "MCP: server stopped";
}

ServerStatus Server::status() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_status;
}

bool Server::client_recently_active(int window_ms) const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_status.running) return false;
    if (m_status.active_requests > 0) return true;
    return m_status.last_activity_ms != 0 && now_ms() - m_status.last_activity_ms < window_ms;
}

// ---------------------------------------------------------------------------------------------
// Protocol

static json rpc_error(const json &id, int code, const std::string &message, const json &data = json())
{
    json e;
    e["jsonrpc"]          = "2.0";
    e["id"]               = id;
    e["error"]["code"]    = code;
    e["error"]["message"] = message;
    if (!data.is_null()) e["error"]["data"] = data;
    return e;
}

static const std::map<std::string, std::string> JSON_CT = {{"Content-Type", "application/json"}};

static std::string decode_header_value(const std::string &v)
{
    // "=?base64?...?=" sentinel for non-ASCII values (2026-07-28 Streamable HTTP).
    if (v.size() > 12 && boost::starts_with(v, "=?base64?") && boost::ends_with(v, "?=")) {
        std::string enc = v.substr(9, v.size() - 11);
        std::string out(beast::detail::base64::decoded_size(enc.size()), '\0');
        auto        r = beast::detail::base64::decode(&out[0], enc.data(), enc.size());
        out.resize(r.first);
        return out;
    }
    return v;
}

void Server::handle(const HttpRequest &req, ResponseWriter &out)
{
    const std::string port_s = std::to_string(m_port);

    // DNS-rebinding protection: the Host must be the loopback address we listen on.
    const std::string host = boost::algorithm::to_lower_copy(req.header("host"));
    if (host != "127.0.0.1:" + port_s && host != "localhost:" + port_s) {
        out.send(403, JSON_CT, rpc_error(nullptr, -32600, "Forbidden: invalid Host header").dump());
        return;
    }
    // Origin validation (MUST): only same-origin requests are allowed. Browsers always send Origin, so this
    // rejects every web page; command-line clients do not send it.
    if (req.has_header("origin")) {
        const std::string origin = boost::algorithm::to_lower_copy(req.header("origin"));
        if (origin != "http://127.0.0.1:" + port_s && origin != "http://localhost:" + port_s) {
            out.send(403, JSON_CT, rpc_error(nullptr, -32600, "Forbidden: invalid Origin").dump());
            return;
        }
    }
    std::string path = req.target.substr(0, req.target.find('?'));
    if (path != ENDPOINT_PATH) {
        out.send(404, {{"Content-Type", "text/plain"}}, "Not found. The MCP endpoint is /mcp");
        return;
    }
    // Bearer token. Tokens in the query string are not accepted.
    const std::string auth = req.header("authorization");
    if (!boost::istarts_with(auth, "Bearer ") || !constant_time_equal(boost::trim_copy(auth.substr(7)), m_token)) {
        out.send(401, {{"Content-Type", "application/json"}, {"WWW-Authenticate", "Bearer realm=\"" ACNEXT_PRODUCT_KEY " MCP\""}},
                 rpc_error(nullptr, -32600, "Unauthorized: send 'Authorization: Bearer <token>' with the token shown in "
                                             "the slicer's Preferences > AI assistant (MCP).")
                     .dump());
        return;
    }
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_status.last_activity_ms = now_ms();
    }

    if (req.method == "POST") {
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            ++m_status.active_requests;
        }
        try {
            handle_post(req, out);
        } catch (...) {
            std::lock_guard<std::mutex> lk(m_mutex);
            --m_status.active_requests;
            throw;
        }
        std::lock_guard<std::mutex> lk(m_mutex);
        --m_status.active_requests;
        m_status.last_activity_ms = now_ms();
        return;
    }
    if (req.method == "DELETE") {
        // Legacy session termination.
        const std::string sid = req.header("mcp-session-id");
        std::lock_guard<std::mutex> lk(m_mutex);
        if (!sid.empty() && m_sessions.erase(sid)) {
            out.send(200, JSON_CT, "{}");
            return;
        }
        if (!sid.empty()) {
            out.send(404, JSON_CT, rpc_error(nullptr, -32600, "Unknown session").dump());
            return;
        }
        out.send(405, {{"Allow", "POST, DELETE"}, {"Content-Type", "text/plain"}}, "Method not allowed");
        return;
    }
    // No standalone GET stream (no server-initiated messages are sent).
    out.send(405, {{"Allow", "POST, DELETE"}, {"Content-Type", "text/plain"}}, "Method not allowed");
}

void Server::handle_post(const HttpRequest &req, ResponseWriter &out)
{
    json msg;
    try {
        msg = json::parse(req.body);
    } catch (const std::exception &e) {
        out.send(400, JSON_CT, rpc_error(nullptr, -32700, std::string("Parse error: ") + e.what()).dump());
        return;
    }
    if (msg.is_array()) {
        out.send(400, JSON_CT, rpc_error(nullptr, -32600, "JSON-RPC batches are not supported").dump());
        return;
    }
    if (!msg.is_object() || msg.value("jsonrpc", "") != "2.0") {
        out.send(400, JSON_CT, rpc_error(nullptr, -32600, "Invalid Request: expected a JSON-RPC 2.0 object").dump());
        return;
    }
    if (!msg.contains("method")) {
        // A response from the client; this server never sends requests, accept and ignore.
        out.send(202, {}, "");
        return;
    }
    if (!msg["method"].is_string()) {
        out.send(400, JSON_CT, rpc_error(msg.value("id", json()), -32600, "Invalid Request: method must be a string").dump());
        return;
    }
    const std::string method  = msg["method"].get<std::string>();
    const bool        is_note = !msg.contains("id");
    const json        id      = is_note ? json() : msg["id"];
    json              params  = msg.contains("params") && msg["params"].is_object() ? msg["params"] : json::object();
    const std::string sid     = req.header("mcp-session-id");

    if (is_note) {
        if (method == "notifications/cancelled" && !sid.empty()) {
            std::lock_guard<std::mutex> lk(m_mutex);
            auto                        it = m_sessions.find(sid);
            if (it != m_sessions.end() && params.contains("requestId")) {
                auto f = it->second.inflight.find(params["requestId"].dump());
                if (f != it->second.inflight.end()) f->second->store(true);
            }
        }
        out.send(202, {}, "");
        return;
    }

    // ---- Legacy handshake.
    if (method == "initialize") {
        std::string requested = params.value("protocolVersion", "");
        std::string version   = LEGACY_VERSIONS.front();
        for (const auto &v : LEGACY_VERSIONS)
            if (v == requested) version = v;
        std::string client = params.contains("clientInfo") && params["clientInfo"].is_object() ? params["clientInfo"].value("name", "") : "";
        std::string new_sid = random_hex(16);
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            // Keep the table small: drop sessions idle for more than a day.
            for (auto it = m_sessions.begin(); it != m_sessions.end();)
                it = (now_ms() - it->second.last_seen_ms > 24LL * 3600 * 1000) ? m_sessions.erase(it) : std::next(it);
            Session &s     = m_sessions[new_sid];
            s.version      = version;
            s.client_name  = client;
            s.last_seen_ms = now_ms();
            m_status.last_client = client;
        }
        json result;
        result["protocolVersion"]          = version;
        result["capabilities"]["tools"]    = json{{"listChanged", false}};
        result["capabilities"]["resources"] = json{{"subscribe", false}, {"listChanged", false}};
        result["capabilities"]["prompts"]  = json{{"listChanged", false}};
        result["serverInfo"]               = json{{"name", SERVER_NAME}, {"title", ACNEXT_PRODUCT_KEY}, {"version", server_version()}};
        result["instructions"]             = server_instructions();
        json resp{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
        out.send(200, {{"Content-Type", "application/json"}, {"Mcp-Session-Id", new_sid}}, resp.dump());
        return;
    }

    // ---- Modern (stateless) request?
    const json *meta = params.contains("_meta") && params["_meta"].is_object() ? &params["_meta"] : nullptr;
    if (meta && meta->contains("io.modelcontextprotocol/protocolVersion")) {
        const json &pv = (*meta)["io.modelcontextprotocol/protocolVersion"];
        std::string version = pv.is_string() ? pv.get<std::string>() : std::string();
        if (version != MODERN_VERSION) {
            json supported = json::array({MODERN_VERSION});
            for (auto &v : LEGACY_VERSIONS) supported.push_back(v);
            out.send(400, JSON_CT, rpc_error(id, -32022, "Unsupported protocol version", json{{"supported", supported}, {"requested", version}}).dump());
            return;
        }
        // Header / body consistency (HeaderMismatch).
        const std::string hv = req.header("mcp-protocol-version");
        if (hv != version) {
            out.send(400, JSON_CT, rpc_error(id, -32020, "Header mismatch: MCP-Protocol-Version header must be present and equal to _meta protocolVersion").dump());
            return;
        }
        if (decode_header_value(req.header("mcp-method")) != method) {
            out.send(400, JSON_CT, rpc_error(id, -32020, "Header mismatch: Mcp-Method header must be present and equal to the request method").dump());
            return;
        }
        std::string name_field;
        if (method == "tools/call" || method == "prompts/get") name_field = params.value("name", "");
        if (method == "resources/read") name_field = params.value("uri", "");
        if ((method == "tools/call" || method == "prompts/get" || method == "resources/read") &&
            decode_header_value(req.header("mcp-name")) != name_field) {
            out.send(400, JSON_CT, rpc_error(id, -32020, "Header mismatch: Mcp-Name header must be present and equal to the tool/prompt name or resource URI").dump());
            return;
        }
        if (!meta->contains("io.modelcontextprotocol/clientCapabilities") || !(*meta)["io.modelcontextprotocol/clientCapabilities"].is_object()) {
            out.send(400, JSON_CT, rpc_error(id, -32602, "Missing required _meta field io.modelcontextprotocol/clientCapabilities").dump());
            return;
        }
        std::string client;
        if (meta->contains("io.modelcontextprotocol/clientInfo") && (*meta)["io.modelcontextprotocol/clientInfo"].is_object())
            client = (*meta)["io.modelcontextprotocol/clientInfo"].value("name", "");
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            if (!client.empty()) m_status.last_client = client;
        }
        dispatch(msg, version, true, nullptr, "", client, out);
        return;
    }

    // ---- Legacy request inside a session.
    if (sid.empty()) {
        out.send(400, JSON_CT,
                 rpc_error(id, -32602,
                           std::string("Missing protocol metadata. Send params._meta[\"io.modelcontextprotocol/protocolVersion\"] = \"") +
                               MODERN_VERSION + "\" with each request, or start a legacy session with 'initialize'.")
                     .dump());
        return;
    }
    std::string version, client;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_sessions.find(sid);
        if (it == m_sessions.end()) {
            out.send(404, JSON_CT, rpc_error(id, -32600, "Unknown or expired session; send 'initialize' again").dump());
            return;
        }
        it->second.last_seen_ms = now_ms();
        version                 = it->second.version;
        client                  = it->second.client_name;
    }
    const std::string hv = req.header("mcp-protocol-version");
    if (!hv.empty() && std::find(LEGACY_VERSIONS.begin(), LEGACY_VERSIONS.end(), hv) == LEGACY_VERSIONS.end()) {
        out.send(400, JSON_CT, rpc_error(id, -32600, "Unsupported MCP-Protocol-Version header: " + hv).dump());
        return;
    }
    dispatch(msg, version, false, nullptr, sid, client, out);
}

static json page(const json &items_all, const json &params, size_t page_size, json &next_cursor_out)
{
    size_t offset = 0;
    if (params.contains("cursor") && !params["cursor"].is_null()) {
        if (!params["cursor"].is_string()) throw std::invalid_argument("Invalid cursor");
        const std::string c = params["cursor"].get<std::string>();
        try {
            offset = c.empty() ? 0 : std::stoul(c);
        } catch (...) {
            throw std::invalid_argument("Invalid cursor");
        }
        if (offset > items_all.size()) throw std::invalid_argument("Invalid cursor");
    }
    json items = json::array();
    for (size_t i = offset; i < items_all.size() && items.size() < page_size; ++i) items.push_back(items_all[i]);
    if (offset + items.size() < items_all.size()) next_cursor_out = std::to_string(offset + items.size());
    return items;
}

json Server::result_tools_list(const json &params, bool modern)
{
    json all = json::array();
    for (const ToolDef &t : Registry::instance().tools()) all.push_back(Registry::instance().tool_json(t));
    json next;
    json r;
    r["tools"] = page(all, params, 100, next);
    if (!next.is_null()) r["nextCursor"] = next;
    return r;
}

json Server::result_resources_list(const json &params, bool modern)
{
    json all = json::array();
    for (const ResourceDef &d : Registry::instance().resources())
        all.push_back(json{{"uri", d.uri}, {"name", d.name}, {"title", d.title}, {"description", d.description}, {"mimeType", d.mime_type}});
    json next;
    json r;
    r["resources"] = page(all, params, 100, next);
    if (!next.is_null()) r["nextCursor"] = next;
    return r;
}

json Server::result_prompts_list(const json &params, bool modern)
{
    json all = json::array();
    for (const PromptDef &p : Registry::instance().prompts()) {
        json pj{{"name", p.name}, {"title", p.title}, {"description", p.description}};
        json args = json::array();
        for (auto &a : p.arguments) args.push_back(json{{"name", a.name}, {"description", a.description}, {"required", a.required}});
        pj["arguments"] = args;
        all.push_back(pj);
    }
    json next;
    json r;
    r["prompts"] = page(all, params, 100, next);
    if (!next.is_null()) r["nextCursor"] = next;
    return r;
}

static std::string summarize_args(const json &args)
{
    std::string s = args.dump();
    if (s.size() > 300) s = s.substr(0, 297) + "...";
    return s;
}

void Server::dispatch(const json &msg, const std::string &version, bool modern, Session *, const std::string &sid,
                      const std::string &client_name, ResponseWriter &out)
{
    const json        id     = msg["id"];
    const std::string method = msg["method"].get<std::string>();
    const json        params = msg.contains("params") && msg["params"].is_object() ? msg["params"] : json::object();

    auto finish_result = [&](json result, bool cacheable) {
        if (modern) {
            result["resultType"] = "complete";
            result["_meta"]["io.modelcontextprotocol/serverInfo"] = json{{"name", SERVER_NAME}, {"version", server_version()}};
            if (cacheable) {
                if (!result.contains("ttlMs")) result["ttlMs"] = 0;
                result["cacheScope"] = "private";
            }
        }
        return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
    };
    auto send_error = [&](int code, const std::string &message, const json &data = json()) {
        int status = 200;
        if (modern) status = code == -32601 ? 404 : (code == -32603 ? 500 : 400);
        out.send(status, JSON_CT, rpc_error(id, code, message, data).dump());
    };

    try {
        if (method == "ping" && !modern) {
            out.send(200, JSON_CT, finish_result(json::object(), false).dump());
            return;
        }
        if (method == "server/discover") {
            json r;
            json versions = json::array({MODERN_VERSION});
            for (auto &v : LEGACY_VERSIONS) versions.push_back(v);
            r["supportedVersions"]           = versions;
            r["capabilities"]["tools"]       = json{{"listChanged", false}};
            r["capabilities"]["resources"]   = json{{"subscribe", false}, {"listChanged", false}};
            r["capabilities"]["prompts"]     = json{{"listChanged", false}};
            r["instructions"]                = server_instructions();
            r["ttlMs"]                       = 3600000;
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "tools/list") {
            json r = result_tools_list(params, modern);
            r["ttlMs"] = 3600000;
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "resources/list") {
            json r = result_resources_list(params, modern);
            r["ttlMs"] = 3600000;
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "resources/templates/list") {
            json r{{"resourceTemplates", json::array()}};
            r["ttlMs"] = 3600000;
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "prompts/list") {
            json r = result_prompts_list(params, modern);
            r["ttlMs"] = 3600000;
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "resources/read") {
            const std::string  uri = params.value("uri", "");
            const ResourceDef *d   = Registry::instance().find_resource(uri);
            if (!d) {
                send_error(modern ? -32602 : -32002, "Resource not found", json{{"uri", uri}});
                return;
            }
            std::string text;
            try {
                text = d->read();
            } catch (const std::exception &e) {
                send_error(-32603, std::string("Could not read resource: ") + e.what(), json{{"uri", uri}});
                return;
            }
            json r{{"contents", json::array({json{{"uri", uri}, {"mimeType", d->mime_type}, {"text", text}}})}};
            out.send(200, JSON_CT, finish_result(r, true).dump());
            return;
        }
        if (method == "prompts/get") {
            const std::string name = params.value("name", "");
            const PromptDef  *p    = Registry::instance().find_prompt(name);
            if (!p) {
                send_error(-32602, "Unknown prompt: " + name);
                return;
            }
            json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
            for (auto &a : p->arguments)
                if (a.required && !args.contains(a.name)) {
                    send_error(-32602, "Missing required prompt argument '" + a.name + "'");
                    return;
                }
            json r{{"description", p->description}, {"messages", p->get(args)}};
            out.send(200, JSON_CT, finish_result(r, false).dump());
            return;
        }
        if (method == "tools/call") {
            const std::string name = params.value("name", "");
            const ToolDef    *t    = Registry::instance().find_tool(name);
            if (!t) {
                std::vector<std::string> names;
                for (auto &tt : Registry::instance().tools()) names.push_back(tt.name);
                auto        sugg = closest_matches(name, names);
                std::string m    = "Unknown tool: " + name;
                if (!sugg.empty()) m += ". Did you mean '" + sugg.front() + "'?";
                send_error(-32602, m);
                return;
            }
            json args = params.contains("arguments") && !params["arguments"].is_null() ? params["arguments"] : json::object();
            if (!args.is_object()) {
                send_error(-32602, "tools/call arguments must be an object");
                return;
            }
            json progress_token;
            if (params.contains("_meta") && params["_meta"].is_object() && params["_meta"].contains("progressToken"))
                progress_token = params["_meta"]["progressToken"];

            const bool stream = t->long_running || !progress_token.is_null();
            CallContext ctx;
            ctx.cancelled   = std::make_shared<std::atomic<bool>>(false);
            ctx.client_name = client_name.empty() ? std::string("MCP client") : client_name;
            if (!modern && !sid.empty()) {
                std::lock_guard<std::mutex> lk(m_mutex);
                auto                        it = m_sessions.find(sid);
                if (it != m_sessions.end()) it->second.inflight[id.dump()] = ctx.cancelled;
            }
            if (stream) {
                if (!out.begin_stream({})) return;
                auto last_beat = std::make_shared<long long>(now_ms());
                ctx.heartbeat  = [&out, last_beat]() {
                    if (now_ms() - *last_beat < 1000) return true;
                    *last_beat = now_ms();
                    return out.stream_write("keep-alive", true);
                };
                if (!progress_token.is_null()) {
                    auto last = std::make_shared<double>(-1.0);
                    ctx.progress = [&out, progress_token, last](double p, double total, const std::string &message) {
                        if (p <= *last) return; // progress MUST increase
                        *last = p;
                        json n{{"jsonrpc", "2.0"}, {"method", "notifications/progress"}};
                        n["params"]["progressToken"] = progress_token;
                        n["params"]["progress"]      = p;
                        if (total > 0) n["params"]["total"] = total;
                        if (!message.empty()) n["params"]["message"] = message;
                        out.stream_write(n.dump());
                    };
                }
            }

            // Unknown argument names: actionable error before running anything.
            json result;
            bool is_error = false;
            std::string log_summary;
            try {
                const json &props = t->input_schema["properties"];
                for (auto it = args.begin(); it != args.end(); ++it) {
                    if (!props.contains(it.key())) {
                        std::vector<std::string> names;
                        for (auto p = props.begin(); p != props.end(); ++p) names.push_back(p.key());
                        auto        sugg = closest_matches(it.key(), names);
                        std::string m    = "Unknown argument '" + it.key() + "' for tool " + t->name + ".";
                        if (!sugg.empty()) m += " Did you mean '" + sugg.front() + "'?";
                        m += " Valid arguments: ";
                        for (size_t i = 0; i < names.size(); ++i) m += (i ? ", " : "") + names[i];
                        throw ToolError(m);
                    }
                }
                std::unique_lock<std::mutex> tool_lock(m_tool_mutex, std::defer_lock);
                if (!t->read_only) tool_lock.lock();
                ToolOutput o = t->run(args, ctx);
                json content = json::array();
                std::string text = o.text.empty() ? std::string() : o.text + "\n";
                text += o.structured.dump(1);
                content.push_back(json{{"type", "text"}, {"text", text}});
                for (auto &c : o.content) content.push_back(c);
                result["content"]           = content;
                result["structuredContent"] = o.structured;
                result["isError"]           = false;
                log_summary = o.text.empty() ? summarize_args(args) : o.text;
            } catch (const ToolError &e) {
                is_error = true;
                json content = json::array();
                std::string text = std::string("Error: ") + e.what();
                if (!e.details.is_null()) text += "\n" + e.details.dump(1);
                content.push_back(json{{"type", "text"}, {"text", text}});
                result["content"] = content;
                result["isError"] = true;
                log_summary       = e.what();
            } catch (const Cancelled &) {
                is_error = true;
                result["content"] = json::array({json{{"type", "text"}, {"text", "Cancelled by the client."}}});
                result["isError"] = true;
                log_summary       = "cancelled";
            } catch (const std::exception &e) {
                is_error = true;
                result["content"] = json::array({json{{"type", "text"}, {"text", std::string("Internal error: ") + e.what()}}});
                result["isError"] = true;
                log_summary       = e.what();
            }
            if (!modern && !sid.empty()) {
                std::lock_guard<std::mutex> lk(m_mutex);
                auto                        it = m_sessions.find(sid);
                if (it != m_sessions.end()) it->second.inflight.erase(id.dump());
            }
            if (t->changes_project) log_activity(ctx.client_name, t->name, log_summary, !is_error);

            json resp = finish_result(result, false);
            if (stream) {
                out.stream_write(resp.dump());
                out.end_stream();
            } else
                out.send(200, JSON_CT, resp.dump());
            return;
        }
        send_error(-32601, "Method not found: " + method);
    } catch (const std::invalid_argument &e) {
        send_error(-32602, e.what());
    } catch (const std::exception &e) {
        send_error(-32603, std::string("Internal error: ") + e.what());
    }
}

}}} // namespace Slic3r::GUI::MCP
