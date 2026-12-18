#pragma once
// Minimal asynchronous HTTP/1.1 server (Boost.Beast) bound to 127.0.0.1 on an ephemeral port.
// Used to serve the Workbench page and its host bridge from one origin, so the page's ES modules load and its
// bridge calls are same-origin. Access control (path token, Host and Origin checks) is done by the handler.

#include <boost/asio.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI { namespace Workbench {

struct HttpRequest
{
    std::string                        method;
    std::string                        path;  // decoded path, without query
    std::string                        query; // raw query string (no '?')
    std::map<std::string, std::string> headers; // lower-case names
    std::string                        body;
    std::string header(const std::string &lower_name) const
    {
        auto it = headers.find(lower_name);
        return it == headers.end() ? std::string() : it->second;
    }
};

// Streaming pass-through: instead of a body, the session connects to host:port, sends `request`, and relays the
// upstream response to the client as it arrives (used for the LAN camera's HTTP-FLV stream). Upstream headers are
// not copied: only the status, an allow-listed Content-Type and the framing headers are passed on.
struct HttpPipe
{
    std::string                                   host;
    uint16_t                                      port{0};
    std::string                                   request;
    std::function<bool(const std::string &addr)>  allow; // checked for every resolved address
};

// Streaming from a local producer (the cloud camera helper): the session answers 200 with `content_type`, sends what
// is read from `fd` (a pipe; the session takes ownership) as a chunked body, and calls `on_close` exactly once when
// the stream ends for any reason (producer finished, client went away, server stopped). POSIX only.
struct HttpSource
{
    int                   fd{-1};
    std::string           content_type{"application/octet-stream"};
    std::function<void()> on_close;
};

struct HttpResponse
{
    int                                              status{200};
    std::string                                      content_type{"application/json"};
    std::string                                      body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::shared_ptr<HttpPipe>                        pipe;
    std::shared_ptr<HttpSource>                      source;
};

// Must be called exactly once; may be called from any thread.
using HttpResponder = std::function<void(HttpResponse)>;
using HttpHandler   = std::function<void(const HttpRequest &, HttpResponder)>;

class LocalHttpServer
{
public:
    LocalHttpServer(std::shared_ptr<boost::asio::io_context> io, HttpHandler handler);
    ~LocalHttpServer();
    // Binds 127.0.0.1:0 and starts accepting. Returns the port, 0 on failure.
    uint16_t start();
    void     stop();
    uint16_t port() const { return m_port; }

private:
    void do_accept();

    std::shared_ptr<boost::asio::io_context> m_io;
    std::shared_ptr<HttpHandler>    m_handler;
    boost::asio::ip::tcp::acceptor  m_acceptor;
    uint16_t                        m_port{0};
    std::shared_ptr<bool>           m_alive;
};

std::string url_decode(const std::string &s);
std::map<std::string, std::string> parse_query(const std::string &q);

}}} // namespace Slic3r::GUI::Workbench
