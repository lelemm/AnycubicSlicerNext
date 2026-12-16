#include "LocalHttpServer.hpp"

#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>

#include <atomic>
#include <optional>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace asio  = boost::asio;
namespace beast = boost::beast;
namespace http  = beast::http;
using tcp       = asio::ip::tcp;

std::string url_decode(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char) s[i + 1]) && isxdigit((unsigned char) s[i + 2])) {
            out.push_back(char(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
            i += 2;
        } else if (s[i] == '+')
            out.push_back(' ');
        else
            out.push_back(s[i]);
    }
    return out;
}

std::map<std::string, std::string> parse_query(const std::string &q)
{
    std::map<std::string, std::string> out;
    size_t                             pos = 0;
    while (pos <= q.size()) {
        size_t amp = q.find('&', pos);
        if (amp == std::string::npos)
            amp = q.size();
        std::string kv = q.substr(pos, amp - pos);
        if (!kv.empty()) {
            size_t eq = kv.find('=');
            if (eq == std::string::npos)
                out[url_decode(kv)] = "";
            else
                out[url_decode(kv.substr(0, eq))] = url_decode(kv.substr(eq + 1));
        }
        pos = amp + 1;
    }
    return out;
}

namespace {

class Session : public std::enable_shared_from_this<Session>
{
public:
    Session(tcp::socket s, std::shared_ptr<HttpHandler> h, std::shared_ptr<asio::io_context> io)
        : m_stream(std::move(s)), m_handler(std::move(h)), m_io(std::move(io))
    {}
    void start() { read(); }

private:
    void read()
    {
        m_parser.emplace();
        m_parser->body_limit(64 * 1024 * 1024);
        m_stream.expires_after(std::chrono::seconds(120));
        http::async_read(m_stream, m_buffer, *m_parser, [self = shared_from_this()](beast::error_code ec, size_t) {
            if (ec)
                return self->close();
            self->dispatch(self->m_parser->release());
        });
    }

    void dispatch(http::request<http::string_body> req)
    {
        HttpRequest r;
        r.method          = std::string(req.method_string());
        std::string tgt   = std::string(req.target());
        auto        q     = tgt.find('?');
        r.path            = url_decode(tgt.substr(0, q));
        r.query           = q == std::string::npos ? std::string() : tgt.substr(q + 1);
        for (auto &f : req)
            r.headers[boost::algorithm::to_lower_copy(std::string(f.name_string()))] = std::string(f.value());
        r.body       = std::move(req.body());
        m_keep_alive = req.keep_alive();
        m_version    = req.version();
        auto self    = shared_from_this();
        auto once    = std::make_shared<std::atomic<bool>>(false);
        HttpResponder responder = [self, once](HttpResponse resp) {
            if (once->exchange(true))
                return;
            asio::post(self->m_stream.get_executor(), [self, resp = std::move(resp)]() mutable { self->write(std::move(resp)); });
        };
        try {
            (*m_handler)(r, responder);
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(error) << "Workbench HTTP handler: " << e.what();
            responder(HttpResponse{500, "text/plain", "internal error", {}});
        }
    }

    void write(HttpResponse resp)
    {
        auto res = std::make_shared<http::response<http::string_body>>(http::status(resp.status), m_version);
        res->set(http::field::server, "acnext-workbench");
        res->set(http::field::content_type, resp.content_type);
        res->set(http::field::cache_control, "no-store");
        res->set("X-Content-Type-Options", "nosniff");
        for (auto &h : resp.headers)
            res->set(h.first, h.second);
        res->keep_alive(m_keep_alive);
        res->body() = std::move(resp.body);
        res->prepare_payload();
        http::async_write(m_stream, *res, [self = shared_from_this(), res](beast::error_code ec, size_t) {
            if (ec || !res->keep_alive())
                return self->close();
            self->read();
        });
    }

    void close()
    {
        beast::error_code ec;
        m_stream.socket().shutdown(tcp::socket::shutdown_send, ec);
    }

    beast::tcp_stream                                              m_stream;
    beast::flat_buffer                                             m_buffer;
    std::optional<http::request_parser<http::string_body>>         m_parser;
    std::shared_ptr<HttpHandler>                                   m_handler;
    std::shared_ptr<asio::io_context>                              m_io; // keeps the context alive for late responders
    bool                                                           m_keep_alive{false};
    unsigned                                                       m_version{11};
};

} // namespace

LocalHttpServer::LocalHttpServer(std::shared_ptr<asio::io_context> io, HttpHandler handler)
    : m_io(io), m_handler(std::make_shared<HttpHandler>(std::move(handler))), m_acceptor(*io), m_alive(std::make_shared<bool>(true))
{}

LocalHttpServer::~LocalHttpServer() { *m_alive = false; }

uint16_t LocalHttpServer::start()
{
    boost::system::error_code ec;
    tcp::endpoint             ep(asio::ip::make_address_v4("127.0.0.1"), 0);
    m_acceptor.open(ep.protocol(), ec);
    if (!ec)
        m_acceptor.bind(ep, ec);
    if (!ec)
        m_acceptor.listen(asio::socket_base::max_listen_connections, ec);
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "Workbench HTTP: cannot listen on 127.0.0.1: " << ec.message();
        return 0;
    }
    m_port = m_acceptor.local_endpoint().port();
    asio::post(*m_io, [this, alive = m_alive] {
        if (*alive)
            do_accept();
    });
    return m_port;
}

void LocalHttpServer::stop()
{
    boost::system::error_code ec;
    m_acceptor.close(ec);
}

void LocalHttpServer::do_accept()
{
    m_acceptor.async_accept([this, alive = m_alive](boost::system::error_code ec, tcp::socket s) {
        if (!*alive || !m_acceptor.is_open())
            return;
        if (!ec) {
            // Only loopback peers (the acceptor is bound to 127.0.0.1, this is a second check).
            boost::system::error_code e2;
            auto                      peer = s.remote_endpoint(e2);
            if (!e2 && peer.address().is_loopback())
                std::make_shared<Session>(std::move(s), m_handler, m_io)->start();
        }
        do_accept();
    });
}

}}} // namespace Slic3r::GUI::Workbench
