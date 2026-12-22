#include "LocalHttpServer.hpp"

#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>

#include <array>
#include <cstdio>
#include <atomic>
#include <sstream>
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
    ~Session()
    {
        // The io context stopped while streaming from a local producer: still tell its owner.
        if (m_source && !m_source_done && m_source->on_close)
            m_source->on_close();
    }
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
        if (resp.pipe)
            return start_pipe(resp.pipe);
        if (resp.source)
            return start_source(resp.source);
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


    // ---- streaming pass-through ----------------------------------------------------------------------------------
    void pipe_fail(int status)
    {
        if (m_pipe_started)
            return close_all();
        HttpResponse r;
        r.status = status;
        r.content_type = "text/plain";
        r.body = "upstream unavailable";
        m_keep_alive = false;
        m_pipe.reset();
        write(std::move(r));
    }
    void close_all()
    {
        beast::error_code ec;
        if (m_up) {
            m_up->shutdown(tcp::socket::shutdown_both, ec);
            m_up->close(ec);
        }
        m_stream.socket().shutdown(tcp::socket::shutdown_both, ec);
        m_stream.socket().close(ec);
    }
    void start_pipe(std::shared_ptr<HttpPipe> pipe)
    {
        m_pipe = pipe;
        m_stream.expires_never();
        auto &io = *m_io;
        m_up       = std::make_shared<tcp::socket>(io);
        m_resolver = std::make_shared<tcp::resolver>(io);
        auto self  = shared_from_this();
        m_resolver->async_resolve(pipe->host, std::to_string(pipe->port), [self](beast::error_code ec, tcp::resolver::results_type res) {
            if (ec)
                return self->pipe_fail(502);
            for (auto &e : res)
                if (!self->m_pipe->allow || !self->m_pipe->allow(e.endpoint().address().to_string()))
                    return self->pipe_fail(403);
            asio::async_connect(*self->m_up, res, [self](beast::error_code ec, const tcp::endpoint &) {
                if (ec)
                    return self->pipe_fail(502);
                asio::async_write(*self->m_up, asio::buffer(self->m_pipe->request), [self](beast::error_code ec, size_t) {
                    if (ec)
                        return self->pipe_fail(502);
                    asio::async_read_until(*self->m_up, self->m_upbuf, "\r\n\r\n", [self](beast::error_code ec, size_t n) {
                        if (ec)
                            return self->pipe_fail(502);
                        self->send_pipe_head(n);
                    });
                });
            });
        });
    }
    void send_pipe_head(size_t head_len)
    {
        std::string head(asio::buffers_begin(m_upbuf.data()), asio::buffers_begin(m_upbuf.data()) + head_len);
        m_upbuf.consume(head_len);
        std::istringstream in(head);
        std::string        line;
        std::getline(in, line);
        int status = 502;
        {
            std::istringstream sl(line);
            std::string        ver;
            sl >> ver >> status;
            if (status < 100 || status > 599)
                status = 502;
        }
        std::string ctype = "application/octet-stream", clen, tenc;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            auto c = line.find(':');
            if (c == std::string::npos)
                continue;
            std::string k = boost::algorithm::to_lower_copy(line.substr(0, c));
            std::string v = line.substr(c + 1);
            while (!v.empty() && v.front() == ' ')
                v.erase(0, 1);
            if (k == "content-type") {
                std::string lv = boost::algorithm::to_lower_copy(v);
                for (const char *ok : {"video/", "application/json", "application/octet-stream", "text/plain"})
                    if (lv.rfind(ok, 0) == 0) {
                        ctype = v;
                        break;
                    }
            } else if (k == "content-length" && v.find_first_not_of("0123456789") == std::string::npos)
                clen = v;
            else if (k == "transfer-encoding" && boost::algorithm::to_lower_copy(v) == "chunked")
                tenc = "chunked";
        }
        std::ostringstream h;
        h << "HTTP/1.1 " << status << " X\r\nContent-Type: " << ctype << "\r\nX-Content-Type-Options: nosniff\r\n"
          << "Content-Security-Policy: sandbox\r\nCache-Control: no-store\r\nConnection: close\r\n";
        if (!tenc.empty())
            h << "Transfer-Encoding: chunked\r\n";
        else if (!clen.empty())
            h << "Content-Length: " << clen << "\r\n";
        h << "\r\n";
        m_pipe_started = true;
        auto out  = std::make_shared<std::string>(h.str());
        // Bytes already read past the header belong to the body.
        out->append(asio::buffers_begin(m_upbuf.data()), asio::buffers_end(m_upbuf.data()));
        m_upbuf.consume(m_upbuf.size());
        auto self = shared_from_this();
        asio::async_write(m_stream.socket(), asio::buffer(*out), [self, out](beast::error_code ec, size_t) {
            if (ec)
                return self->close_all();
            self->relay();
        });
    }
    void relay()
    {
        auto self = shared_from_this();
        m_up->async_read_some(asio::buffer(m_chunk), [self](beast::error_code ec, size_t n) {
            if (n > 0) {
                asio::async_write(self->m_stream.socket(), asio::buffer(self->m_chunk.data(), n), [self, ec](beast::error_code wec, size_t) {
                    if (wec || ec)
                        return self->close_all();
                    self->relay();
                });
                return;
            }
            self->close_all();
        });
    }

    // ---- streaming from a local producer (pipe) ------------------------------------------------------------------
    void start_source(std::shared_ptr<HttpSource> src)
    {
        m_source = src;
#ifdef _WIN32
        HttpResponse r;
        r.status       = 501;
        r.content_type = "text/plain";
        r.body         = "not available";
        m_keep_alive   = false;
        m_source_done  = true;
        if (src->on_close)
            src->on_close();
        m_source.reset();
        write(std::move(r));
#else
        m_stream.expires_never();
        m_src   = std::make_shared<asio::posix::stream_descriptor>(*m_io, src->fd); // owns the fd from here
        src->fd = -1;
        auto out = std::make_shared<std::string>("HTTP/1.1 200 OK\r\nContent-Type: " + src->content_type +
                                                 "\r\nX-Content-Type-Options: nosniff\r\nContent-Security-Policy: sandbox\r\n"
                                                 "Cache-Control: no-store\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n");
        auto self = shared_from_this();
        asio::async_write(m_stream.socket(), asio::buffer(*out), [self, out](beast::error_code ec, size_t) {
            if (ec)
                return self->source_end();
            self->watch_client();
            self->source_relay();
        });
#endif
    }
#ifndef _WIN32
    // The client sends nothing after its request: end of file or an error means it went away.
    void watch_client()
    {
        auto self = shared_from_this();
        m_stream.socket().async_read_some(asio::buffer(m_client_buf), [self](beast::error_code ec, size_t) {
            if (ec)
                return self->source_end();
            self->watch_client();
        });
    }
    void source_relay()
    {
        if (m_source_done)
            return;
        auto self = shared_from_this();
        m_src->async_read_some(asio::buffer(m_chunk), [self](beast::error_code, size_t n) {
            if (self->m_source_done)
                return;
            if (n == 0) { // producer finished (or failed): end the chunked body
                auto fin = std::make_shared<std::string>("0\r\n\r\n");
                asio::async_write(self->m_stream.socket(), asio::buffer(*fin), [self, fin](beast::error_code, size_t) { self->source_end(); });
                return;
            }
            char hex[20];
            std::snprintf(hex, sizeof hex, "%zx\r\n", n);
            auto out = std::make_shared<std::string>(hex);
            out->append(self->m_chunk.data(), n);
            out->append("\r\n");
            asio::async_write(self->m_stream.socket(), asio::buffer(*out), [self, out](beast::error_code wec, size_t) {
                if (wec)
                    return self->source_end();
                self->source_relay();
            });
        });
    }
#endif
    void source_end()
    {
        if (m_source_done)
            return;
        m_source_done = true;
        beast::error_code ec;
#ifndef _WIN32
        if (m_src)
            m_src->close(ec);
#endif
        m_stream.socket().shutdown(tcp::socket::shutdown_both, ec);
        m_stream.socket().close(ec);
        std::function<void()> cb;
        if (m_source)
            cb = std::move(m_source->on_close);
        if (cb)
            cb();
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
    std::shared_ptr<HttpPipe>                                      m_pipe;
    std::shared_ptr<tcp::socket>                                   m_up;
    std::shared_ptr<tcp::resolver>                                 m_resolver;
    asio::streambuf                                                m_upbuf;
    std::array<char, 16384>                                        m_chunk{};
    bool                                                           m_pipe_started{false};
    std::shared_ptr<HttpSource>                                    m_source;
    bool                                                           m_source_done{false};
#ifndef _WIN32
    std::shared_ptr<asio::posix::stream_descriptor>                m_src;
    std::array<char, 256>                                          m_client_buf{}; // only read on the POSIX path
#endif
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
