#pragma once

// The MCP server: a Streamable HTTP endpoint on 127.0.0.1 served by the application itself.
//
// Protocol revisions:
//   * 2026-07-28 (current): stateless; every request carries its version and client capabilities in
//     params._meta, servers answer server/discover, HTTP requests carry MCP-Protocol-Version,
//     Mcp-Method and Mcp-Name headers, cancellation = closing the response stream.
//   * 2025-11-25, 2025-06-18, 2025-03-26 (legacy): initialize handshake, Mcp-Session-Id sessions,
//     notifications/cancelled. Served for clients that have not moved to the stateless revision.
//
// Security: off by default, loopback only, bearer token, Origin and Host validation.

#include "McpCore.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace Slic3r { namespace GUI { namespace MCP {

constexpr const char *MODERN_VERSION = "2026-07-28";
constexpr const char *ENDPOINT_PATH  = "/mcp";
constexpr int         DEFAULT_PORT   = 13680;
// Names the server and its entry in client configurations; per edition (CMake ACNEXT_EDITION).
#if ACNEXT_EDITION_ANYCUBIC
constexpr const char *CLIENT_ENTRY   = "anycubic-slicer";
constexpr const char *SERVER_ID      = "anycubic-slicer-next";
#else
constexpr const char *CLIENT_ENTRY   = "orca-slicer-next";
constexpr const char *SERVER_ID      = "orca-slicer-next";
#endif

struct HttpRequest
{
    std::string                        method; // GET, POST, ...
    std::string                        target;
    std::map<std::string, std::string> headers; // lower-case names
    std::string                        body;
    std::string header(const std::string &lower_name) const
    {
        auto it = headers.find(lower_name);
        return it == headers.end() ? std::string() : it->second;
    }
    bool has_header(const std::string &lower_name) const { return headers.count(lower_name) > 0; }
};

// Implemented by the HTTP connection; lets the protocol layer answer with one JSON body or an SSE stream.
class ResponseWriter
{
public:
    virtual ~ResponseWriter() = default;
    virtual void send(int status, const std::map<std::string, std::string> &headers, const std::string &body) = 0;
    virtual bool begin_stream(const std::map<std::string, std::string> &headers) = 0;
    // Writes one SSE event (data line(s) of a JSON message) or an SSE comment when `comment` is true.
    virtual bool stream_write(const std::string &data, bool comment = false) = 0;
    virtual void end_stream() = 0;
};

struct ServerStatus
{
    bool        running = false;
    int         port    = 0;
    std::string error;           // last start error (port in use, ...)
    bool        port_in_use = false; // the start failed because another program holds the port
    int         active_requests = 0;
    std::string last_client;     // name from clientInfo
    long long   last_activity_ms = 0; // steady clock ms of the last authenticated request
};

class Server
{
public:
    static Server &instance();

    // Reads the configuration (enabled flag, port, token) from AppConfig and starts or stops accordingly.
    // Call on the UI thread.
    void apply_config();
    void stop();

    ServerStatus status() const;
    // True if an authenticated request arrived in the last `window_ms`.
    bool client_recently_active(int window_ms = 15000) const;

    // Protocol entry point (called from connection threads).
    void handle(const HttpRequest &req, ResponseWriter &out);

    // Configuration helpers (AppConfig keys).
    static bool        config_enabled();
    static int         config_port();
    static std::string config_token(); // generates and stores one if missing
    static std::string regenerate_token();
    static std::vector<std::string> allowed_dirs();       // absolute, existing or created
    static std::string default_exchange_dir();
    static std::string client_config_json();              // snippet for MCP clients

private:
    Server() = default;
    ~Server();
    Server(const Server &) = delete;

    void start(int port, const std::string &token);

    struct Session
    {
        std::string version;
        std::string client_name;
        long long   last_seen_ms = 0;
        std::map<std::string, std::shared_ptr<std::atomic<bool>>> inflight; // request id (dumped) -> cancel flag
    };

    void handle_post(const HttpRequest &req, ResponseWriter &out);
    void dispatch(const json &msg, const std::string &era_version, bool modern, Session *session, const std::string &session_id,
                  const std::string &client_name, ResponseWriter &out);

    json result_tools_list(const json &params, bool modern);
    json result_resources_list(const json &params, bool modern);
    json result_prompts_list(const json &params, bool modern);

    std::string m_token;
    int         m_port = 0;

    mutable std::mutex m_mutex;
    ServerStatus       m_status;
    std::map<std::string, Session> m_sessions;
    std::mutex         m_tool_mutex; // one project-changing tool at a time

    class Listener;
    std::unique_ptr<Listener> m_listener;
};

}}} // namespace Slic3r::GUI::MCP
