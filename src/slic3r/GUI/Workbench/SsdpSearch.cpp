#include "SsdpSearch.hpp"
#include "NetPolicy.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/log/trivial.hpp>

#include <sstream>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace asio = boost::asio;
using udp      = asio::ip::udp;

void SsdpSearch::start(const std::string &st, int count, int timeout_ms, FoundFn found, DoneFn done)
{
    asio::post(m_io, [self = shared_from_this(), st, count, timeout_ms, found, done] {
        self->cancel();
        self->m_found  = found;
        self->m_done   = done;
        self->m_left   = std::clamp(count, 1, 5);
        self->m_active = true;
        self->m_seen.clear();

        boost::system::error_code ec;
        if (loopback_only()) {
            int port = std::atoi(env_or("ACNEXT_SSDP_PORT", "19000").c_str());
            self->m_target = udp::endpoint(asio::ip::make_address_v4("127.0.0.1"), uint16_t(port));
            self->m_socket.open(udp::v4(), ec);
            if (!ec)
                self->m_socket.bind(udp::endpoint(asio::ip::make_address_v4("127.0.0.1"), 0), ec);
        } else {
            self->m_target = udp::endpoint(asio::ip::make_address_v4("239.255.255.250"), 1900);
            self->m_socket.open(udp::v4(), ec);
            if (!ec)
                self->m_socket.bind(udp::endpoint(udp::v4(), 0), ec);
            if (!ec)
                self->m_socket.set_option(asio::ip::multicast::hops(2), ec);
        }
        if (ec) {
            BOOST_LOG_TRIVIAL(warning) << "Workbench SSDP: socket: " << ec.message();
            return self->finish();
        }
        int mx = std::clamp(timeout_ms / 1000, 1, 5);
        std::ostringstream r;
        r << "M-SEARCH * HTTP/1.1\r\n"
          << "HOST: 239.255.255.250:1900\r\n"
          << "MAN: \"ssdp:discover\"\r\n"
          << "MX: " << mx << "\r\n"
          << "ST: " << st << "\r\n\r\n";
        self->m_request = r.str();
        self->receive();
        self->send_one();
        self->m_timer.expires_after(std::chrono::milliseconds(std::clamp(timeout_ms, 500, 30000)));
        self->m_timer.async_wait([self](boost::system::error_code ec) {
            if (!ec)
                self->finish();
        });
    });
}

void SsdpSearch::send_one()
{
    if (!m_active || m_left <= 0)
        return;
    --m_left;
    auto buf = std::make_shared<std::string>(m_request);
    m_socket.async_send_to(asio::buffer(*buf), m_target, [self = shared_from_this(), buf](boost::system::error_code ec, size_t) {
        if (ec)
            BOOST_LOG_TRIVIAL(info) << "Workbench SSDP: send: " << ec.message();
        if (!self->m_active || self->m_left <= 0)
            return;
        self->m_resend.expires_after(std::chrono::milliseconds(800));
        self->m_resend.async_wait([self](boost::system::error_code ec) {
            if (!ec)
                self->send_one();
        });
    });
}

void SsdpSearch::receive()
{
    m_socket.async_receive_from(asio::buffer(m_buf), m_sender, [self = shared_from_this()](boost::system::error_code ec, size_t n) {
        if (ec || !self->m_active)
            return;
        std::string from = self->m_sender.address().to_string();
        if (host_allowed(from)) {
            SsdpResponse resp;
            resp.from_ip = from;
            std::istringstream in(std::string(self->m_buf.data(), n));
            std::string        line;
            std::getline(in, line);
            if (boost::algorithm::istarts_with(line, "HTTP/1.1 200") || boost::algorithm::istarts_with(line, "NOTIFY")) {
                while (std::getline(in, line)) {
                    boost::algorithm::trim(line);
                    auto c = line.find(':');
                    if (c == std::string::npos)
                        continue;
                    std::string k = boost::algorithm::to_lower_copy(boost::algorithm::trim_copy(line.substr(0, c)));
                    resp.headers[k] = boost::algorithm::trim_copy(line.substr(c + 1));
                }
                std::string usn = resp.headers["usn"];
                if (!usn.empty() && self->m_seen.insert(usn).second && self->m_found)
                    self->m_found(resp);
            }
        }
        self->receive();
    });
}

void SsdpSearch::finish()
{
    if (!m_active)
        return;
    m_active = false;
    boost::system::error_code ec;
    m_timer.cancel();
    m_resend.cancel();
    m_socket.close(ec);
    auto done = std::move(m_done);
    m_found   = nullptr;
    m_done    = nullptr;
    if (done)
        done();
}

void SsdpSearch::cancel()
{
    if (!m_active)
        return;
    m_active = false;
    boost::system::error_code ec;
    m_timer.cancel();
    m_resend.cancel();
    m_socket.close(ec);
    m_found = nullptr;
    m_done  = nullptr;
}

}}} // namespace Slic3r::GUI::Workbench
