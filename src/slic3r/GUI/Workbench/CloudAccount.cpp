#include "CloudAccount.hpp"
#include "MqttClient.hpp"
#include "NetPolicy.hpp"

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI { namespace Workbench {

CloudAccount::CloudAccount() = default;

std::string CloudAccount::rest_base() const { return std::string(); }

bool CloudAccount::logged_in() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return !m_token.empty();
}

nlohmann::json CloudAccount::logged_reply() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_token.empty())
        return {{"status", 0}};
    return {{"status", 1}, {"user_info", m_user.dump()}, {"access_token", ""}, {"login_token", ""}};
}

std::map<std::string, std::string> CloudAccount::request_headers(const std::string &, const std::string &) const { return {}; }

bool CloudAccount::mqtt_options(MqttOptions &) const { return false; }

void CloudAccount::set_login(const std::string &access_token, const nlohmann::json &user_info)
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_token = access_token;
        m_user  = user_info;
    }
    notify();
}

void CloudAccount::logout()
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_token.clear();
        m_user = nlohmann::json();
    }
    notify();
}

void CloudAccount::load() {}

void CloudAccount::set_listener(std::function<void()> fn)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_listener = std::move(fn);
}

void CloudAccount::notify()
{
    std::function<void()> fn;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        fn = m_listener;
    }
    if (fn)
        fn();
}

}}} // namespace Slic3r::GUI::Workbench
