#include "CloudAccount.hpp"
#include "MqttClient.hpp"
#include "NetPolicy.hpp"

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

#include <wx/secretstore.h>

#include <chrono>
#include <sstream>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

static const char *SECRET_SERVICE = "AnycubicSlicerNext/WorkbenchCloud";
static const char *DEFAULT_REST   = "https://cloud-universe.anycubic.com/p/p/workbench/api";
static const char *DEFAULT_BROKER = "mqtts://mqtt-universe.anycubic.com:8883";
static const char *API_VERSION    = "2.0.0.7"; // official XX-Version (also hashed into XX-Signature)

static std::string read_file(const fs::path &p)
{
    boost::nowide::ifstream f(p.string(), std::ios::binary);
    if (!f)
        return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static std::string hex(const unsigned char *d, size_t n, bool upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s.push_back(digits[d[i] >> 4]);
        s.push_back(digits[d[i] & 15]);
    }
    return s;
}

static std::string md5hex(const std::string &in, bool upper)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int  len = 0;
    EVP_Digest(in.data(), in.size(), md, &len, EVP_md5(), nullptr);
    return hex(md, len, upper);
}

static std::string uuid4()
{
    unsigned char b[16];
    RAND_bytes(b, sizeof(b));
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    std::string h = hex(b, 16, false);
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20);
}

static std::string base64(const unsigned char *d, size_t n)
{
    std::string out(4 * ((n + 2) / 3) + 1, '\0');
    int         len = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(&out[0]), d, int(n));
    out.resize(len > 0 ? size_t(len) : 0);
    return out;
}

// Where the sign-in is kept when the desktop has no secret service (no keyring running): a file in the app's
// data folder that only the user can read. The token is not encrypted there.
static fs::path session_file() { return fs::path(Slic3r::data_dir()) / "workbench" / "cloud-session.json"; }

static bool write_session_file(const std::string &content)
{
    boost::system::error_code ec;
    fs::path p = session_file();
    fs::create_directories(p.parent_path(), ec);
    {
        boost::nowide::ofstream f(p.string(), std::ios::binary | std::ios::trunc); // create (or empty) it first
        if (!f)
            return false;
    }
    fs::permissions(p, fs::owner_read | fs::owner_write, ec); // restrict before the token goes in
    if (ec)
        return false;
    boost::nowide::ofstream f(p.string(), std::ios::binary | std::ios::trunc);
    f << content;
    return bool(f);
}

static void remove_session_file()
{
    boost::system::error_code ec;
    fs::remove(session_file(), ec);
}

CloudAccount::CloudAccount() = default;

std::string CloudAccount::sign(const std::string &app_id, const std::string &app_secret, const std::string &ts, const std::string &nonce)
{
    return md5hex(app_id + ts + API_VERSION + app_secret + nonce + app_id, true);
}

bool CloudAccount::mqtt_credentials(const std::string &user, const std::string &token, const std::string &ca_pem,
                                    std::string &client_id, std::string &username, std::string &password)
{
    // Encrypt the token with the CA certificate's public key (PKCS#1 v1.5, OpenSSL's default).
    BIO  *bio  = BIO_new_mem_buf(ca_pem.data(), int(ca_pem.size()));
    X509 *cert = bio ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr;
    if (bio)
        BIO_free(bio);
    if (!cert)
        return false;
    EVP_PKEY *pk = X509_get_pubkey(cert);
    X509_free(cert);
    if (!pk)
        return false;
    bool          ok  = false;
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(pk, nullptr);
    if (ctx && EVP_PKEY_encrypt_init(ctx) > 0) {
        size_t outlen = 0;
        if (EVP_PKEY_encrypt(ctx, nullptr, &outlen, reinterpret_cast<const unsigned char *>(token.data()), token.size()) > 0) {
            std::vector<unsigned char> out(outlen);
            if (EVP_PKEY_encrypt(ctx, out.data(), &outlen, reinterpret_cast<const unsigned char *>(token.data()), token.size()) > 0) {
                password = base64(out.data(), outlen);
                ok       = true;
            }
        }
    }
    if (ctx)
        EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(pk);
    if (!ok)
        return false;
    client_id = "pcf_" + md5hex(token, false);
    username  = "user|pcf|" + user + "|" + md5hex(client_id + password + client_id, false);
    return true;
}

void CloudAccount::load()
{
    CloudVendor v;
    std::string reason;
    std::string dir = env_or("ACNEXT_VENDOR_DIR", "");
    // Loopback-only (test) mode uses only an explicit ACNEXT_VENDOR_DIR (the mock's invented material), never the
    // user's configured or default folder with real vendor material.
    if (dir.empty() && wxGetApp().app_config && !loopback_only())
        dir = wxGetApp().app_config->get("workbench_vendor_dir");
    if (dir.empty() && !loopback_only()) {
        // Default 1: <data folder>/vendor (e.g. %APPDATA%\AnycubicSlicerNext\vendor on Windows). Read at run time
        // only: the material is never part of the repository, the build or an installer.
        boost::system::error_code ec;
        fs::path def = fs::path(Slic3r::data_dir()) / "vendor";
        if (!Slic3r::data_dir().empty() && fs::is_regular_file(def / "cloud.json", ec))
            dir = def.string();
    }
    if (dir.empty() && !loopback_only()) {
        // Default 2: <base>/.secrets/anycubic-cloud, where <base> is the folder that holds the app's resources/
        // (the repository root in a build tree, the install folder otherwise). Git-ignored, never shipped.
        boost::system::error_code ec;
        fs::path res = fs::canonical(fs::path(Slic3r::resources_dir()), ec);
        if (!ec) {
            fs::path def = res.parent_path() / ".secrets" / "anycubic-cloud";
            if (fs::is_directory(def, ec))
                dir = def.string();
        }
    }
    if (dir.empty())
        reason = "no vendor folder configured";
    else {
        fs::path d(dir);
        json     cfg = json::parse(read_file(d / "cloud.json"), nullptr, false);
        if (cfg.is_object()) {
            v.app_id      = cfg.value("app_id", std::string());
            v.app_secret  = cfg.value("app_secret", std::string());
            v.rest_base   = cfg.value("rest_base", std::string(DEFAULT_REST));
            v.mqtt_broker = cfg.value("mqtt_broker", std::string(DEFAULT_BROKER));
            v.device_type = cfg.value("device_type", std::string());
            if (v.device_type.empty())
                v.device_type = "pcf"; // the slicer's XX-Device-Type; anything else fails the code exchange
            v.login_url   = cfg.value("login_url", std::string());
        }
        v.client_crt = read_file(d / "mqtt_client.crt");
        v.client_key = read_file(d / "mqtt_client.key");
        v.ca_crt     = read_file(d / "mqtt_ca.crt");
        if (!v.complete_for_rest())
            reason = "vendor folder incomplete (cloud.json app_id/app_secret)";
    }
    if (loopback_only()) {
        // Test mode: only the mock cloud on 127.0.0.1.
        v.rest_base   = env_or("ACNEXT_CLOUD_BASE", "");
        v.mqtt_broker = env_or("ACNEXT_CLOUD_MQTT", "");
        v.login_url   = env_or("ACNEXT_CLOUD_LOGIN", "");
        MqttOptions o;
        std::string host;
        if (!v.rest_base.empty()) {
            auto s = v.rest_base.find("://");
            host   = s == std::string::npos ? "" : v.rest_base.substr(s + 3);
            host   = host.substr(0, host.find_first_of(":/"));
        }
        if (v.rest_base.empty() || !host_allowed(host)) {
            v.rest_base.clear();
            reason = "loopback-only mode without a loopback ACNEXT_CLOUD_BASE";
        }
        if (!v.login_url.empty()) {
            auto s = v.login_url.find("://");
            std::string lh = s == std::string::npos ? "" : v.login_url.substr(s + 3);
            if (!host_allowed(lh.substr(0, lh.find_first_of(":/"))))
                v.login_url.clear();
        }
        if (!v.mqtt_broker.empty() && (!parse_broker_url(v.mqtt_broker, o) || !host_allowed(o.host)))
            v.mqtt_broker.clear();
    }
    while (!v.rest_base.empty() && v.rest_base.back() == '/')
        v.rest_base.pop_back();

    std::string token;
    json        user;
    {
        wxString     who;
        wxSecretValue secret;
        wxSecretStore store = wxSecretStore::GetDefault();
        wxString      err;
        if (store.IsOk(&err) && store.Load(SECRET_SERVICE, who, secret)) {
            json j = json::parse(secret.GetAsString().ToStdString(), nullptr, false);
            if (j.is_object()) {
                token = j.value("token", std::string());
                user  = j.value("user", json::object());
            }
        }
        if (token.empty()) { // no secret service: the sign-in is in the data folder
            json j = json::parse(read_file(session_file()), nullptr, false);
            if (j.is_object()) {
                token = j.value("token", std::string());
                user  = j.value("user", json::object());
            }
        }
    }
    std::lock_guard<std::mutex> lk(m_mutex);
    m_vendor = v;
    m_reason = v.complete_for_rest() ? std::string() : reason;
    m_token  = token;
    m_user   = user;
    BOOST_LOG_TRIVIAL(info) << "Workbench cloud: " << (m_reason.empty() ? "available" : "unavailable: " + m_reason)
                            << (token.empty() ? ", signed out" : ", stored sign-in found");
}

std::string CloudAccount::rest_base() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_vendor.complete_for_rest() ? m_vendor.rest_base : std::string();
}

std::string CloudAccount::login_url() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_vendor.complete_for_rest() ? m_vendor.login_url : std::string();
}

std::string CloudAccount::unavailable_reason() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_reason;
}

bool CloudAccount::logged_in() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return !m_token.empty() && m_vendor.complete_for_rest();
}

json CloudAccount::logged_reply() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_token.empty() || !m_vendor.complete_for_rest())
        return {{"status", 0}};
    return {{"status", 1}, {"user_info", m_user.dump()}, {"access_token", ""}, {"login_token", ""}};
}

std::map<std::string, std::string> CloudAccount::request_headers() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    std::map<std::string, std::string> h;
    if (!m_vendor.complete_for_rest())
        return h;
    std::string ts    = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    std::string nonce = uuid4();
    h["XX-Nonce"]     = nonce;
    h["XX-Timestamp"] = ts;
    h["XX-Signature"] = sign(m_vendor.app_id, m_vendor.app_secret, ts, nonce);
    h["XX-Version"]   = API_VERSION;
    h["XX-IS-CN"]     = "0";
    h["XX-LANGUAGE"]  = "US"; // global/overseas; CN/RU/DE otherwise (official 0x18126f060)
    if (!m_vendor.device_type.empty())
        h["XX-Device-Type"] = m_vendor.device_type;
    if (!m_token.empty())
        h["XX-Token"] = m_token;
    return h;
}

bool CloudAccount::mqtt_options(MqttOptions &opt, std::string &why) const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    if (m_token.empty()) {
        why = "not signed in";
        return false;
    }
    if (!m_vendor.complete_for_mqtt() || !parse_broker_url(m_vendor.mqtt_broker, opt)) {
        why = "vendor material for cloud MQTT missing";
        return false;
    }
    // User part of the MQTT user name: GUESS (CLOUD-NOTES.md D) — the account e-mail, else its id.
    std::string user = m_user.value("user_email", m_user.value("email", std::string()));
    if (user.empty() && m_user.contains("id"))
        user = m_user["id"].is_string() ? m_user["id"].get<std::string>() : m_user["id"].dump();
    if (!mqtt_credentials(user, m_token, m_vendor.ca_crt, opt.client_id, opt.username, opt.password)) {
        why = "cannot derive MQTT credentials (CA certificate unreadable)";
        return false;
    }
    opt.cert_pem    = m_vendor.client_crt;
    opt.key_pem     = m_vendor.client_key;
    opt.verify_peer = false; // as the official client (CLOUD-NOTES.md D)
    opt.keepalive_s = 60;
    return true;
}

void CloudAccount::set_login(const std::string &access_token, const json &user_info)
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_token = access_token;
        m_user  = user_info.is_object() ? user_info : json::object();
    }
    wxSecretStore store = wxSecretStore::GetDefault();
    wxString      err;
    json          j{{"token", access_token}, {"user", user_info}};
    std::string   who   = user_info.value("email", std::string("account"));
    bool          saved = store.IsOk(&err) &&
                          store.Save(SECRET_SERVICE, wxString::FromUTF8(who), wxSecretValue(wxString::FromUTF8(j.dump())));
    if (saved)
        remove_session_file();
    else if (write_session_file(j.dump()))
        BOOST_LOG_TRIVIAL(info) << "Workbench cloud: no secret service; the sign-in is kept in the data folder (owner-only file)";
    else
        BOOST_LOG_TRIVIAL(warning) << "Workbench cloud: the sign-in could not be stored; it lasts until exit";
    notify();
}

void CloudAccount::logout()
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_token.clear();
        m_user = json::object();
    }
    wxSecretStore store = wxSecretStore::GetDefault();
    if (store.IsOk())
        store.Delete(SECRET_SERVICE);
    remove_session_file();
    notify();
}

void CloudAccount::set_pc_id(const std::string &id)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    m_pc_id = id;
}
std::string CloudAccount::pc_id() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_pc_id;
}
std::string CloudAccount::device_type() const
{
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_vendor.device_type.empty() ? std::string("pcf") : m_vendor.device_type;
}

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
