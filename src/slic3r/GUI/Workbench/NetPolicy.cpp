#include "NetPolicy.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <cstdlib>

namespace Slic3r { namespace GUI { namespace Workbench {

std::string env_or(const char *name, const std::string &def)
{
    const char *v = std::getenv(name);
    return (v && *v) ? std::string(v) : def;
}

bool loopback_only()
{
    static const bool on = [] {
        std::string v = env_or("ACNEXT_NET_LOOPBACK", "");
        return !v.empty() && v != "0";
    }();
    return on;
}

static bool is_loopback(const std::string &host)
{
    if (boost::algorithm::to_lower_copy(host) == "localhost")
        return true;
    boost::system::error_code ec;
    auto a = boost::asio::ip::make_address(host, ec);
    return !ec && a.is_loopback();
}

bool host_allowed(const std::string &host)
{
    if (!loopback_only())
        return true;
    return is_loopback(host);
}

bool is_lan_printer_address(const std::string &host)
{
    if (loopback_only())
        return is_loopback(host);
    boost::system::error_code ec;
    auto a = boost::asio::ip::make_address(host, ec);
    if (ec || !a.is_v4())
        return false;
    auto b = a.to_v4().to_bytes();
    return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
}

}}} // namespace Slic3r::GUI::Workbench
