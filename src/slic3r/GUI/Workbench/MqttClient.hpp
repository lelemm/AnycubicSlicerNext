#pragma once
// A compact MQTT 3.1.1 client on Boost.Asio (+ OpenSSL through asio::ssl), covering what the Workbench needs:
// CONNECT with user name / password, optional TLS with a client certificate, SUBSCRIBE, PUBLISH (QoS 0/1),
// receiving PUBLISH QoS 0/1/2, keep-alive pings, automatic reconnect with back-off, and a clean DISCONNECT.
//
// Why not a library: the dependency set already has Boost.Asio and OpenSSL; the MQTT clients that fit
// (Paho, mosquitto, async_mqtt) would have to be added to deps/ and rebuilt on every platform. The subset the
// printers use is small, so it is implemented here.
//
// Threading: every operation runs on the io_context passed in (one network thread). Public methods may be
// called from any thread; they post to that context. Callbacks are invoked on the network thread.

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI { namespace Workbench {

struct MqttOptions
{
    std::string host;
    uint16_t    port{1883};
    bool        tls{false};
    bool        verify_peer{false}; // printers present self-signed certificates
    std::string ca_pem;             // trusted CA when verify_peer
    std::string cert_pem;           // TLS client certificate (PEM), optional
    std::string key_pem;            // its private key (PEM), optional
    std::string username;
    std::string password;
    std::string client_id;
    uint16_t    keepalive_s{60};
    bool        auto_reconnect{true};
};

// Parses "ssl://h:p", "mqtts://h:p", "tls://h:p", "tcp://h:p", "mqtt://h:p" or "h:p" (a trailing "?..." is ignored).
// Returns false if no host could be read. Fills host, port and tls (default port 8883 for TLS, 1883 otherwise).
bool parse_broker_url(const std::string &url, MqttOptions &opt);

class MqttClient : public std::enable_shared_from_this<MqttClient>
{
public:
    enum class Event {
        Connected,     // code 0
        ConnectFailed, // code = CONNACK return code (1..5), or -1 network / TLS / timeout, -2 refused by policy
        Lost,          // established connection dropped; code -1
        SubAck,        // code = granted QoS or 0x80
        Closed         // after disconnect()
    };
    using EventFn   = std::function<void(Event, int code, const std::string &msg)>;
    using MessageFn = std::function<void(const std::string &topic, const std::string &payload)>;

    MqttClient(boost::asio::io_context &io, EventFn on_event, MessageFn on_message);
    ~MqttClient();

    void connect(const MqttOptions &opt);
    void subscribe(const std::string &topic, int qos = 0);
    // Queues a publish. False when not connected (nothing is sent).
    bool publish(const std::string &topic, const std::string &payload, int qos = 0);
    // Graceful: sends DISCONNECT, closes, stops reconnecting. Emits Closed.
    void disconnect();
    // Immediate close without callbacks (used at shutdown).
    void shutdown();

    bool is_connected() const { return m_connected.load(); }
    // True after a CONNACK refused the credentials (codes 4/5) and no successful connect since.
    bool credentials_refused() const { return m_refused.load(); }

private:
    using tcp = boost::asio::ip::tcp;

    void start_attempt();
    void on_transport_ready(unsigned gen);
    void fail(unsigned gen, const std::string &why);
    void schedule_reconnect();
    void close_transport();
    void read_more(unsigned gen);
    void handle_packet(uint8_t header, const uint8_t *p, size_t n);
    void send(std::string packet);
    void write_next();
    void arm_keepalive(unsigned gen);
    void emit(Event e, int code, const std::string &msg);

    template<class Buf, class Fn> void async_write_any(const Buf &b, Fn &&fn);
    template<class Buf, class Fn> void async_read_any(const Buf &b, Fn &&fn);

    boost::asio::io_context                                     &m_io;
    EventFn                                                       m_on_event;
    MessageFn                                                     m_on_message;
    MqttOptions                                                   m_opt;
    std::unique_ptr<boost::asio::ssl::context>                    m_ssl_ctx;
    std::unique_ptr<boost::asio::ssl::stream<tcp::socket>>        m_stream;
    tcp::resolver                                                 m_resolver;
    boost::asio::steady_timer                                     m_timer;      // connect timeout / keep-alive
    boost::asio::steady_timer                                     m_retry;      // reconnect back-off
    std::vector<uint8_t>                                          m_rx;
    std::array<uint8_t, 8192>                                     m_chunk{};
    std::deque<std::shared_ptr<std::string>>                      m_txq;
    bool                                                          m_writing{false};
    bool                                                          m_stopped{false};
    bool                                                          m_session_up{false}; // CONNACK 0 received
    unsigned                                                      m_gen{0};
    int                                                           m_backoff_s{2};
    uint16_t                                                      m_next_id{1};
    std::chrono::steady_clock::time_point                         m_last_rx;
    std::atomic<bool>                                             m_connected{false};
    std::atomic<bool>                                             m_refused{false};
};

}}} // namespace Slic3r::GUI::Workbench
