#pragma once
// SSDP discovery of Anycubic printers on the LAN (M-SEARCH over UDP multicast 239.255.255.250:1900).
// In loopback-only mode (NetPolicy) the search is sent by unicast to 127.0.0.1:ACNEXT_SSDP_PORT instead,
// and nothing is sent to the real network.

#include <boost/asio.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>

namespace Slic3r { namespace GUI { namespace Workbench {

struct SsdpResponse
{
    std::map<std::string, std::string> headers; // lower-case names
    std::string                        from_ip;
};

class SsdpSearch : public std::enable_shared_from_this<SsdpSearch>
{
public:
    using FoundFn = std::function<void(const SsdpResponse &)>;
    using DoneFn  = std::function<void()>;

    explicit SsdpSearch(boost::asio::io_context &io) : m_io(io), m_socket(io), m_timer(io), m_resend(io) {}

    // Sends `count` M-SEARCH requests for search target `st`, collects answers for `timeout_ms`.
    // `found` once per distinct USN; `done` at the end. Both on the network thread.
    void start(const std::string &st, int count, int timeout_ms, FoundFn found, DoneFn done);
    void cancel();

private:
    void send_one();
    void receive();
    void finish();

    boost::asio::io_context        &m_io;
    boost::asio::ip::udp::socket    m_socket;
    boost::asio::steady_timer       m_timer;
    boost::asio::steady_timer       m_resend;
    boost::asio::ip::udp::endpoint  m_target;
    boost::asio::ip::udp::endpoint  m_sender;
    std::array<char, 4096>          m_buf{};
    std::string                     m_request;
    int                             m_left{0};
    bool                            m_active{false};
    std::set<std::string>           m_seen;
    FoundFn                         m_found;
    DoneFn                          m_done;
};

}}} // namespace Slic3r::GUI::Workbench
