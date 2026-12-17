#include "MqttClient.hpp"
#include "NetPolicy.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>

#include <openssl/ssl.h>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace asio = boost::asio;
namespace ssl  = boost::asio::ssl;

bool parse_broker_url(const std::string &url_in, MqttOptions &opt)
{
    std::string url = url_in;
    auto q = url.find('?');
    if (q != std::string::npos)
        url.resize(q);
    bool tls = false;
    static const std::pair<const char *, bool> schemes[] = {{"ssl://", true},  {"mqtts://", true}, {"tls://", true},
                                                             {"tcp://", false}, {"mqtt://", false}};
    for (auto &s : schemes)
        if (boost::algorithm::istarts_with(url, s.first)) {
            url = url.substr(strlen(s.first));
            tls = s.second;
            break;
        }
    while (!url.empty() && url.back() == '/')
        url.pop_back();
    std::string host = url;
    int         port = 0;
    if (!url.empty() && url.front() == '[') { // [v6]:port
        auto e = url.find(']');
        if (e == std::string::npos)
            return false;
        host = url.substr(1, e - 1);
        if (e + 1 < url.size() && url[e + 1] == ':')
            port = std::atoi(url.c_str() + e + 2);
    } else {
        auto c = url.rfind(':');
        if (c != std::string::npos) {
            host = url.substr(0, c);
            port = std::atoi(url.c_str() + c + 1);
        }
    }
    if (host.empty())
        return false;
    opt.host = host;
    opt.tls  = tls;
    opt.port = uint16_t(port > 0 && port < 65536 ? port : (tls ? 8883 : 1883));
    return true;
}

// ---- packet encoding -------------------------------------------------------------------------------------------

static void put_u16(std::string &s, uint16_t v)
{
    s.push_back(char(v >> 8));
    s.push_back(char(v & 0xFF));
}
static void put_str(std::string &s, const std::string &v)
{
    put_u16(s, uint16_t(std::min<size_t>(v.size(), 0xFFFF)));
    s.append(v, 0, std::min<size_t>(v.size(), 0xFFFF));
}
static std::string packet(uint8_t header, const std::string &body)
{
    std::string out;
    out.push_back(char(header));
    size_t len = body.size();
    do {
        uint8_t b = len % 128;
        len /= 128;
        if (len > 0)
            b |= 0x80;
        out.push_back(char(b));
    } while (len > 0);
    out += body;
    return out;
}

// ---- client ------------------------------------------------------------------------------------------------------

MqttClient::MqttClient(asio::io_context &io, EventFn on_event, MessageFn on_message)
    : m_io(io), m_on_event(std::move(on_event)), m_on_message(std::move(on_message)), m_resolver(io), m_timer(io), m_retry(io)
{}

MqttClient::~MqttClient() = default;

template<class Buf, class Fn> void MqttClient::async_write_any(const Buf &b, Fn &&fn)
{
    if (m_opt.tls)
        asio::async_write(*m_stream, b, std::forward<Fn>(fn));
    else
        asio::async_write(m_stream->next_layer(), b, std::forward<Fn>(fn));
}
template<class Buf, class Fn> void MqttClient::async_read_any(const Buf &b, Fn &&fn)
{
    if (m_opt.tls)
        m_stream->async_read_some(b, std::forward<Fn>(fn));
    else
        m_stream->next_layer().async_read_some(b, std::forward<Fn>(fn));
}

void MqttClient::emit(Event e, int code, const std::string &msg)
{
    if (m_on_event)
        m_on_event(e, code, msg);
}

void MqttClient::connect(const MqttOptions &opt)
{
    asio::post(m_io, [self = shared_from_this(), opt] {
        self->m_opt       = opt;
        self->m_stopped   = false;
        self->m_backoff_s = 2;
        self->m_retry.cancel();
        self->close_transport();
        self->start_attempt();
    });
}

void MqttClient::start_attempt()
{
    if (m_stopped)
        return;
    unsigned gen = ++m_gen;
    m_session_up = false;
    m_rx.clear();
    m_txq.clear();
    m_writing = false;

    if (!host_allowed(m_opt.host)) {
        BOOST_LOG_TRIVIAL(warning) << "Workbench MQTT: refused connection to " << m_opt.host << " (loopback-only mode)";
        emit(Event::ConnectFailed, -2, "refused by loopback-only policy");
        return; // no retry: the policy will not change
    }

    try {
        m_ssl_ctx = std::make_unique<ssl::context>(ssl::context::tls_client);
        if (m_opt.tls) {
            if (m_opt.verify_peer) {
                m_ssl_ctx->set_verify_mode(ssl::verify_peer);
                if (!m_opt.ca_pem.empty())
                    m_ssl_ctx->add_certificate_authority(asio::buffer(m_opt.ca_pem));
                else
                    m_ssl_ctx->set_default_verify_paths();
            } else
                m_ssl_ctx->set_verify_mode(ssl::verify_none);
            if (!m_opt.cert_pem.empty())
                m_ssl_ctx->use_certificate_chain(asio::buffer(m_opt.cert_pem));
            if (!m_opt.key_pem.empty())
                m_ssl_ctx->use_private_key(asio::buffer(m_opt.key_pem), ssl::context::pem);
        }
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "Workbench MQTT: TLS setup failed: " << e.what();
        emit(Event::ConnectFailed, -1, std::string("TLS setup failed: ") + e.what());
        return;
    }
    m_stream = std::make_unique<ssl::stream<tcp::socket>>(m_io, *m_ssl_ctx);

    m_timer.expires_after(std::chrono::seconds(10));
    m_timer.async_wait([self = shared_from_this(), gen](boost::system::error_code ec) {
        if (!ec && gen == self->m_gen && !self->m_session_up)
            self->fail(gen, "connect timeout");
    });

    m_resolver.async_resolve(m_opt.host, std::to_string(m_opt.port),
        [self = shared_from_this(), gen](boost::system::error_code ec, tcp::resolver::results_type res) {
            if (gen != self->m_gen || self->m_stopped)
                return;
            if (ec)
                return self->fail(gen, "resolve: " + ec.message());
            // Re-check every resolved address against the policy (a name could resolve elsewhere).
            for (auto &r : res)
                if (!host_allowed(r.endpoint().address().to_string()))
                    return self->fail(gen, "resolved address refused by policy");
            asio::async_connect(self->m_stream->next_layer(), res, [self, gen](boost::system::error_code ec, const tcp::endpoint &) {
                if (gen != self->m_gen || self->m_stopped)
                    return;
                if (ec)
                    return self->fail(gen, "connect: " + ec.message());
                if (!self->m_opt.tls)
                    return self->on_transport_ready(gen);
                boost::system::error_code ignored;
                auto addr = asio::ip::make_address(self->m_opt.host, ignored);
                if (ignored) // SNI only for host names
                    SSL_set_tlsext_host_name(self->m_stream->native_handle(), self->m_opt.host.c_str());
                self->m_stream->async_handshake(ssl::stream_base::client, [self, gen](boost::system::error_code ec) {
                    if (gen != self->m_gen || self->m_stopped)
                        return;
                    if (ec)
                        return self->fail(gen, "TLS handshake: " + ec.message());
                    self->on_transport_ready(gen);
                });
            });
        });
}

void MqttClient::on_transport_ready(unsigned gen)
{
    std::string body;
    put_str(body, "MQTT");
    body.push_back(4); // protocol level 3.1.1
    uint8_t flags = 0x02; // clean session
    if (!m_opt.username.empty())
        flags |= 0x80;
    if (!m_opt.password.empty())
        flags |= 0x40;
    body.push_back(char(flags));
    put_u16(body, m_opt.keepalive_s);
    put_str(body, m_opt.client_id);
    if (!m_opt.username.empty())
        put_str(body, m_opt.username);
    if (!m_opt.password.empty())
        put_str(body, m_opt.password);
    m_last_rx = std::chrono::steady_clock::now();
    send(packet(0x10, body));
    read_more(gen);
}

void MqttClient::fail(unsigned gen, const std::string &why)
{
    if (gen != m_gen)
        return;
    bool was_up = m_session_up;
    ++m_gen; // invalidate pending handlers of this attempt
    close_transport();
    m_connected = false;
    m_session_up = false;
    BOOST_LOG_TRIVIAL(info) << "Workbench MQTT " << m_opt.host << ":" << m_opt.port << " " << (was_up ? "lost: " : "failed: ") << why;
    if (m_stopped)
        return;
    emit(was_up ? Event::Lost : Event::ConnectFailed, -1, why);
    schedule_reconnect();
}

void MqttClient::schedule_reconnect()
{
    if (m_stopped || !m_opt.auto_reconnect || m_refused)
        return;
    int s = m_backoff_s;
    m_backoff_s = std::min(m_backoff_s * 2, 30);
    m_retry.expires_after(std::chrono::seconds(s));
    m_retry.async_wait([self = shared_from_this()](boost::system::error_code ec) {
        if (!ec && !self->m_stopped)
            self->start_attempt();
    });
}

void MqttClient::close_transport()
{
    m_timer.cancel();
    m_resolver.cancel();
    if (m_stream) {
        boost::system::error_code ec;
        m_stream->next_layer().shutdown(tcp::socket::shutdown_both, ec);
        m_stream->next_layer().close(ec);
    }
    m_txq.clear();
    m_writing = false;
}

void MqttClient::read_more(unsigned gen)
{
    async_read_any(asio::buffer(m_chunk), [self = shared_from_this(), gen](boost::system::error_code ec, size_t n) {
        if (gen != self->m_gen || self->m_stopped)
            return;
        if (ec)
            return self->fail(gen, "read: " + ec.message());
        self->m_last_rx = std::chrono::steady_clock::now();
        self->m_rx.insert(self->m_rx.end(), self->m_chunk.begin(), self->m_chunk.begin() + n);
        // Parse every complete packet in the buffer.
        size_t pos = 0;
        while (true) {
            if (self->m_rx.size() - pos < 2)
                break;
            size_t len = 0, mul = 1, i = pos + 1;
            bool   complete = false;
            for (int k = 0; k < 4 && i < self->m_rx.size(); ++k, ++i) {
                len += size_t(self->m_rx[i] & 0x7F) * mul;
                mul *= 128;
                if (!(self->m_rx[i] & 0x80)) {
                    complete = true;
                    ++i;
                    break;
                }
            }
            if (!complete)
                break;
            if (self->m_rx.size() - i < len)
                break;
            self->handle_packet(self->m_rx[pos], self->m_rx.data() + i, len);
            if (gen != self->m_gen || self->m_stopped)
                return; // the handler failed the connection
            pos = i + len;
        }
        self->m_rx.erase(self->m_rx.begin(), self->m_rx.begin() + pos);
        if (self->m_rx.size() > 16 * 1024 * 1024)
            return self->fail(gen, "packet too large");
        self->read_more(gen);
    });
}

void MqttClient::handle_packet(uint8_t header, const uint8_t *p, size_t n)
{
    unsigned gen  = m_gen;
    uint8_t  type = header >> 4;
    switch (type) {
    case 2: { // CONNACK
        int rc = n >= 2 ? p[1] : -1;
        if (rc != 0) {
            if (rc == 4 || rc == 5)
                m_refused = true;
            ++m_gen;
            close_transport();
            BOOST_LOG_TRIVIAL(info) << "Workbench MQTT " << m_opt.host << ": CONNACK refused rc=" << rc;
            emit(Event::ConnectFailed, rc, "connection refused");
            schedule_reconnect();
            return;
        }
        m_session_up = true;
        m_refused    = false;
        m_connected  = true;
        m_backoff_s  = 2;
        m_timer.cancel();
        arm_keepalive(gen);
        emit(Event::Connected, 0, "");
        break;
    }
    case 3: { // PUBLISH
        int qos = (header >> 1) & 3;
        if (n < 2)
            return;
        size_t tl = (size_t(p[0]) << 8) | p[1];
        if (2 + tl > n)
            return;
        std::string topic(reinterpret_cast<const char *>(p + 2), tl);
        size_t      off = 2 + tl;
        uint16_t    id  = 0;
        if (qos > 0) {
            if (off + 2 > n)
                return;
            id = uint16_t((p[off] << 8) | p[off + 1]);
            off += 2;
        }
        std::string payload(reinterpret_cast<const char *>(p + off), n - off);
        if (qos == 1) {
            std::string b;
            put_u16(b, id);
            send(packet(0x40, b)); // PUBACK
        } else if (qos == 2) {
            std::string b;
            put_u16(b, id);
            send(packet(0x50, b)); // PUBREC
        }
        if (m_on_message)
            m_on_message(topic, payload);
        break;
    }
    case 6: { // PUBREL
        if (n >= 2) {
            std::string b(reinterpret_cast<const char *>(p), 2);
            send(packet(0x70, b)); // PUBCOMP
        }
        break;
    }
    case 9: // SUBACK
        emit(Event::SubAck, n >= 3 ? p[2] : 0x80, "");
        break;
    default: // PUBACK, PUBREC for our QoS 1 publishes, PINGRESP, UNSUBACK
        break;
    }
}

void MqttClient::send(std::string pkt)
{
    m_txq.push_back(std::make_shared<std::string>(std::move(pkt)));
    if (!m_writing)
        write_next();
}

void MqttClient::write_next()
{
    if (m_txq.empty() || !m_stream) {
        m_writing = false;
        return;
    }
    m_writing = true;
    auto     buf = m_txq.front();
    unsigned gen = m_gen;
    async_write_any(asio::buffer(*buf), [self = shared_from_this(), buf, gen](boost::system::error_code ec, size_t) {
        if (gen != self->m_gen)
            return;
        if (ec) {
            self->m_writing = false;
            return self->fail(gen, "write: " + ec.message());
        }
        if (!self->m_txq.empty())
            self->m_txq.pop_front();
        self->write_next();
    });
}

void MqttClient::arm_keepalive(unsigned gen)
{
    int period = std::max(5, m_opt.keepalive_s / 2);
    m_timer.expires_after(std::chrono::seconds(period));
    m_timer.async_wait([self = shared_from_this(), gen](boost::system::error_code ec) {
        if (ec || gen != self->m_gen || self->m_stopped)
            return;
        auto idle = std::chrono::steady_clock::now() - self->m_last_rx;
        if (idle > std::chrono::seconds(self->m_opt.keepalive_s * 3 / 2 + 5))
            return self->fail(gen, "keep-alive timeout");
        self->send(std::string("\xC0\x00", 2)); // PINGREQ
        self->arm_keepalive(gen);
    });
}

void MqttClient::subscribe(const std::string &topic, int qos)
{
    asio::post(m_io, [self = shared_from_this(), topic, qos] {
        if (!self->m_session_up)
            return;
        std::string b;
        uint16_t    id = self->m_next_id++;
        if (self->m_next_id == 0)
            self->m_next_id = 1;
        put_u16(b, id);
        put_str(b, topic);
        b.push_back(char(std::clamp(qos, 0, 1)));
        self->send(packet(0x82, b));
    });
}

bool MqttClient::publish(const std::string &topic, const std::string &payload, int qos)
{
    if (!m_connected)
        return false;
    asio::post(m_io, [self = shared_from_this(), topic, payload, qos] {
        if (!self->m_session_up)
            return;
        std::string b;
        put_str(b, topic);
        uint8_t h = 0x30;
        if (qos >= 1) {
            h = 0x32;
            uint16_t id = self->m_next_id++;
            if (self->m_next_id == 0)
                self->m_next_id = 1;
            put_u16(b, id);
        }
        b += payload;
        self->send(packet(h, b));
    });
    return true;
}

void MqttClient::disconnect()
{
    asio::post(m_io, [self = shared_from_this()] {
        bool was = self->m_session_up;
        self->m_stopped = true;
        self->m_retry.cancel();
        self->m_connected = false;
        if (was && self->m_stream) {
            // Best effort DISCONNECT, then close.
            auto     buf = std::make_shared<std::string>("\xE0\x00", 2);
            unsigned gen = ++self->m_gen;
            self->m_timer.cancel();
            self->async_write_any(asio::buffer(*buf), [self, buf, gen](boost::system::error_code, size_t) {
                if (gen == self->m_gen)
                    self->close_transport();
            });
        } else {
            ++self->m_gen;
            self->close_transport();
        }
        self->m_session_up = false;
        self->emit(Event::Closed, 0, "");
    });
}

void MqttClient::shutdown()
{
    asio::post(m_io, [self = shared_from_this()] {
        self->m_stopped   = true;
        self->m_connected = false;
        self->m_session_up = false;
        ++self->m_gen;
        self->m_retry.cancel();
        self->close_transport();
        self->m_on_event   = nullptr;
        self->m_on_message = nullptr;
    });
}

}}} // namespace Slic3r::GUI::Workbench
