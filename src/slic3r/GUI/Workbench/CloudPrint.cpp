#include "CloudPrint.hpp"
#include "CloudAccount.hpp"
#include "NetPolicy.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>

#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <sstream>

namespace Slic3r { namespace GUI { namespace Workbench {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

// ---- wire format ---------------------------------------------------------------------------------------------------

namespace wire {

std::string percent_encode(const std::string &s)
{
    static const char *hex = "0123456789ABCDEF";
    std::string        out;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~')
            out.push_back(char(c));
        else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

static std::string jstr(const std::string &s) { return json(s).dump(-1, ' ', false, json::error_handler_t::replace); }

// Key order of serializer 0x180151910: is_temp_file, size, name. A print job passes is_temp_file 1.
std::string lock_body(long long size, const std::string &name)
{
    return "{\"is_temp_file\":1,\"size\":" + std::to_string(size) + ",\"name\":" + jstr(name) + "}";
}

// Serializer 0x180151ca0; only sent when the PUT failed.
std::string unlock_body(long long lock_id) { return "{\"id\":" + std::to_string(lock_id) + ",\"is_delete_cos\":1}"; }

// Serializer 0x180147fe0 / table 0x180150010: all six keys, in this order; official fields zero for a slicer job.
std::string register_body(long long lock_id, const std::string &md5_upper)
{
    return "{\"user_lock_space_id\":" + std::to_string(lock_id) +
           ",\"official_file_id\":0,\"official_file_type\":0,\"folder_id\":0,\"origin_file_md5\":" + jstr(md5_upper) +
           ",\"official_file_key\":\"\"}";
}

// Reflection writer 0x180e07ae0: compact, this key order, camera_timelapse emitted twice (same member).
std::string order_data(long long file_id, const TaskSettings &s)
{
    std::string ts = "{\"ai_detect\":" + std::to_string(s.ai_detect) + ",\"camera_timelapse\":" + std::to_string(s.camera_timelapse) +
                     ",\"auto_leveling\":" + std::to_string(s.auto_leveling) +
                     ",\"vibration_compensation\":" + std::to_string(s.vibration_compensation) +
                     ",\"flow_calibration\":" + std::to_string(s.flow_calibration) +
                     ",\"camera_timelapse\":" + std::to_string(s.camera_timelapse) + ",\"dry_mode\":" + std::to_string(s.dry_mode) +
                     ",\"drying_settings\":{\"duration\":" + std::to_string(s.drying_duration_min) +
                     ",\"target_temp\":" + std::to_string(s.drying_target_temp) + "}}";
    return "{\"file_id\":" + std::to_string(file_id) +
           ",\"filetype\":0,\"project_type\":1,\"template_id\":5,\"matrix\":\"1,1\",\"task_settings\":" + ts + ",\"evoke_from\":0}";
}

static std::string rgb(const int c[3])
{
    return "[" + std::to_string(c[0]) + "," + std::to_string(c[1]) + "," + std::to_string(c[2]) + "]";
}

// 0x1802ec950 -> 0x1802dbde0; item 0x1802cd660 + 0x1802b8770.
std::string ams_info(const std::vector<AmsEntry> &map)
{
    std::string items;
    for (const AmsEntry &e : map) {
        if (!items.empty())
            items += ",";
        items += "{\"paint_index\":" + std::to_string(e.paint_index) + ",\"ams_index\":" + std::to_string(e.ams_index) +
                 ",\"paint_color\":" + rgb(e.paint_color) + ",\"ams_color\":" + rgb(e.ams_color) +
                 ",\"material_type\":" + jstr(e.material_type) + "}";
    }
    return std::string("{\"use_ams\":") + (map.empty() ? "false" : "true") + ",\"ams_box_mapping\":[" + items + "]}";
}

// contrlPrinter 0x1802e8a00: std::map -> keys sorted; is_delete_file only for order 1; ams_info appended last when the
// mapping count is not 0.
std::string order_form(long long printer_id, long long file_id, const TaskSettings &s, const std::vector<AmsEntry> &map)
{
    std::string f = "data=" + percent_encode(order_data(file_id, s)) + "&is_delete_file=0&order_id=1&printer_id=" +
                    percent_encode(std::to_string(printer_id)) + "&project_id=0";
    if (!map.empty())
        f += "&ams_info=" + percent_encode(ams_info(map));
    return f;
}

} // namespace wire

// ---- HTTP (libcurl, set up like the official client: no User-Agent, Expect disabled) -------------------------------

namespace {

const char *CT_JSON = "application/json; charset=UTF-8";
const char *CT_FORM = "application/x-www-form-urlencoded";

struct Reply
{
    long        http{0};
    std::string body;
    std::string error; // transport error, empty if a reply arrived
    json        j;     // parsed body (discarded if not JSON)
    bool        ok() const { return http == 200 && j.is_object() && j.value("code", 0) == 1; }
    std::string server_msg() const
    {
        if (j.is_object() && j.contains("msg") && j["msg"].is_string() && !j["msg"].get<std::string>().empty())
            return j["msg"].get<std::string>();
        if (!error.empty())
            return error;
        if (http != 0 && http != 200)
            return "HTTP " + std::to_string(http);
        if (j.is_object() && j.contains("code"))
            return "code " + j["code"].dump();
        return "unexpected reply";
    }
};

size_t write_cb(char *data, size_t size, size_t n, void *userp)
{
    auto *s = static_cast<std::string *>(userp);
    if (s->size() > 4 * 1024 * 1024)
        return 0;
    s->append(data, size * n);
    return size * n;
}

void common_opts(CURL *c, char *errbuf)
{
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    // Same TLS settings as the slicer's Http class, which every cloud REST call of this bridge already uses.
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
}

std::string host_of(const std::string &url)
{
    auto s = url.find("://");
    std::string h = s == std::string::npos ? std::string() : url.substr(s + 3);
    h             = h.substr(0, h.find_first_of("/?#"));
    auto at       = h.rfind('@');
    if (at != std::string::npos)
        h = h.substr(at + 1);
    if (!h.empty() && h[0] == '[')
        return h.substr(1, h.find(']') - 1);
    return h.substr(0, h.find(':'));
}

// One signed POST to the cloud REST API (BaseClient::SendRequest: XX-* headers of the account, given content type).
Reply rest_post(CloudAccount &account, const std::string &path, const char *content_type, const std::string &body)
{
    Reply       r;
    std::string base = account.rest_base();
    if (base.empty()) {
        r.error = "cloud not available";
        return r;
    }
    if (!host_allowed(host_of(base))) {
        r.error = "refused by loopback-only mode";
        return r;
    }
    CURL *c = curl_easy_init();
    if (!c) {
        r.error = "curl init failed";
        return r;
    }
    char        errbuf[CURL_ERROR_SIZE + 1] = {0};
    std::string url                         = base + path;
    curl_slist *hl                          = nullptr;
    hl = curl_slist_append(hl, (std::string("Content-Type: ") + content_type).c_str());
    for (auto &kv : account.request_headers())
        hl = curl_slist_append(hl, (kv.first + ": " + kv.second).c_str());
    hl = curl_slist_append(hl, "Expect:");
    common_opts(c, errbuf);
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_POST, 1L);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(body.size()));
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 45L);
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.http);
    if (rc != CURLE_OK)
        r.error = std::string(curl_easy_strerror(rc)) + (errbuf[0] ? std::string(": ") + errbuf : std::string());
    curl_slist_free_all(hl);
    curl_easy_cleanup(c);
    r.j = json::parse(r.body, nullptr, false);
    BOOST_LOG_TRIVIAL(info) << "Cloud print: POST " << path << " -> HTTP " << r.http
                            << (r.j.is_object() && r.j.contains("code") ? " code " + r.j["code"].dump() : std::string())
                            << (r.error.empty() ? std::string() : " (" + r.error + ")");
    return r;
}

long long to_ll(const json &v)
{
    if (v.is_number_integer())
        return v.get<long long>();
    if (v.is_number())
        return (long long) v.get<double>();
    if (v.is_string())
        return std::atoll(v.get<std::string>().c_str());
    return 0;
}

std::string md5_file_upper(const fs::path &p, std::string &err)
{
    std::FILE *f = boost::nowide::fopen(p.string().c_str(), "rb");
    if (!f) {
        err = "cannot read the file";
        return {};
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_md5(), nullptr);
    std::vector<char> buf(1 << 16);
    size_t            n;
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0)
        EVP_DigestUpdate(ctx, buf.data(), n);
    std::fclose(f);
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int  len = 0;
    EVP_DigestFinal_ex(ctx, md, &len);
    EVP_MD_CTX_free(ctx);
    static const char *hex = "0123456789ABCDEF";
    std::string        s;
    for (unsigned i = 0; i < len; ++i) {
        s.push_back(hex[md[i] >> 4]);
        s.push_back(hex[md[i] & 15]);
    }
    return s;
}

struct PutState
{
    std::FILE                       *f{nullptr};
    std::string                      etag;
    std::function<void(int)>         progress;
    int                              last{-1};
    std::atomic<bool>               *quit{nullptr};
};

size_t put_read(char *buf, size_t size, size_t n, void *userp)
{
    auto *s = static_cast<PutState *>(userp);
    return std::fread(buf, 1, size * n, s->f);
}

size_t put_header(char *buf, size_t size, size_t n, void *userp)
{
    auto       *s = static_cast<PutState *>(userp);
    std::string line(buf, size * n);
    auto        colon = line.find(':');
    if (colon != std::string::npos) {
        std::string name = line.substr(0, colon);
        for (auto &ch : name)
            ch = char(std::tolower((unsigned char) ch));
        if (name == "etag") {
            std::string v = line.substr(colon + 1);
            std::string t;
            for (char ch : v)
                if (ch != '"' && ch != ' ' && ch != '\r' && ch != '\n' && ch != '\t')
                    t.push_back(ch);
            s->etag = t;
        }
    }
    return size * n;
}

int put_progress(void *userp, curl_off_t, curl_off_t, curl_off_t ultotal, curl_off_t ulnow)
{
    auto *s = static_cast<PutState *>(userp);
    if (s->quit && *s->quit)
        return 1;
    if (ultotal > 0) {
        int pct = int(ulnow * 100 / ultotal);
        if (pct != s->last) {
            s->last = pct;
            if (s->progress)
                s->progress(pct);
        }
    }
    return 0;
}

// HttpClient::UploadFile 0x180344570: one PUT of the raw file, Content-Length = size, only header set: "Expect:"
// (empty, disables 100-continue). No Content-Type, no XX-* headers, no token. Success iff HTTP 200.
Reply put_file(const std::string &url, const fs::path &file, long long size, PutState &st)
{
    Reply r;
    st.f = boost::nowide::fopen(file.string().c_str(), "rb");
    if (!st.f) {
        r.error = "cannot read the file";
        return r;
    }
    CURL *c = curl_easy_init();
    if (!c) {
        std::fclose(st.f);
        r.error = "curl init failed";
        return r;
    }
    char        errbuf[CURL_ERROR_SIZE + 1] = {0};
    curl_slist *hl                          = curl_slist_append(nullptr, "Expect:");
    common_opts(c, errbuf);
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(c, CURLOPT_INFILESIZE_LARGE, curl_off_t(size));
    curl_easy_setopt(c, CURLOPT_READFUNCTION, put_read);
    curl_easy_setopt(c, CURLOPT_READDATA, &st);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, put_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &st);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &r.body);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, put_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &st);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    // The official client sets no overall timeout; we only give up when nothing moves for two minutes.
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 120L);
    CURLcode rc = curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r.http);
    if (rc != CURLE_OK)
        r.error = std::string(curl_easy_strerror(rc)) + (errbuf[0] ? std::string(": ") + errbuf : std::string());
    curl_slist_free_all(hl);
    curl_easy_cleanup(c);
    std::fclose(st.f);
    st.f = nullptr;
    // The storage host is logged, never the presigned URL (its query string is a credential).
    BOOST_LOG_TRIVIAL(info) << "Cloud print: PUT to " << host_of(url) << " -> HTTP " << r.http
                            << (r.error.empty() ? std::string() : " (" + r.error + ")");
    return r;
}

std::string random_id()
{
    unsigned char b[8];
    RAND_bytes(b, sizeof(b));
    static const char *hex = "0123456789abcdef";
    std::string        s;
    for (unsigned char c : b) {
        s.push_back(hex[c >> 4]);
        s.push_back(hex[c & 15]);
    }
    return s;
}

} // namespace

json cloud_post_json(CloudAccount &account, const std::string &path, const std::string &body, long &http, std::string &error)
{
    Reply r = rest_post(account, path, CT_JSON, body);
    http    = r.http;
    error   = r.error;
    return r.j.is_object() ? r.j : json();
}

// ---- CloudPrint ------------------------------------------------------------------------------------------------------

CloudPrint::CloudPrint(std::shared_ptr<CloudAccount> account, std::function<void(const json &)> progress, std::function<void()> job_changed)
    : m_account(std::move(account)), m_progress(std::move(progress)), m_job_changed(std::move(job_changed))
{}

CloudPrint::~CloudPrint()
{
    m_quit = true;
    if (m_thread.joinable())
        m_thread.join();
    std::lock_guard<std::mutex> lk(m_mutex);
    drop_job_locked();
}

void CloudPrint::drop_job_locked()
{
    if (m_job && !m_job->temp_dir.empty()) {
        boost::system::error_code ec;
        fs::remove_all(m_job->temp_dir, ec);
    }
    m_job.reset();
}

bool CloudPrint::set_job(std::shared_ptr<CloudJob> job)
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_busy)
            return false;
        drop_job_locked();
        if (job && job->id.empty())
            job->id = random_id();
        m_job  = std::move(job);
        m_last = json::object();
    }
    if (m_job_changed)
        m_job_changed();
    return true;
}

void CloudPrint::report(const json &j)
{
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_last = j;
    }
    if (m_progress)
        m_progress(j);
}

json CloudPrint::api(const std::string &res, const json &args, int &code)
{
    if (res == "job") {
        std::lock_guard<std::mutex> lk(m_mutex);
        json out = {{"busy", m_busy.load()}, {"last", m_last}};
        if (!m_job)
            out["job"] = nullptr;
        else {
            boost::system::error_code ec;
            out["job"] = {{"id", m_job->id},
                          {"task_name", m_job->task_name},
                          {"printer_model", m_job->printer_model},
                          {"filaments", m_job->filaments},
                          {"has_3mf", !m_job->gcode_3mf.empty()},
                          {"size", (long long) fs::file_size(m_job->gcode, ec)}};
        }
        return out;
    }
    if (res == "discard") {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_busy || !m_job || args.value("job_id", std::string()) != m_job->id) {
            code = -1;
            return -1;
        }
        drop_job_locked();
        m_last = json::object();
        return 0;
    }
    if (res == "send") {
        auto fail = [&code](const char *why) {
            code = -1;
            return json{{"msg", why}};
        };
        std::shared_ptr<CloudJob> job;
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            if (m_busy)
                return fail("busy"); // official "Task conflict": one send at a time
            if (!m_job || args.value("job_id", std::string()) != m_job->id)
                return fail("no job");
            job = m_job;
        }
        if (!m_account->logged_in())
            return fail("not signed in");
        long long   printer_id = args.contains("printer_id") ? to_ll(args["printer_id"]) : 0;
        std::string name       = args.value("task_name", std::string());
        while (!name.empty() && std::isspace((unsigned char) name.back()))
            name.pop_back();
        while (!name.empty() && std::isspace((unsigned char) name.front()))
            name.erase(name.begin());
        if (name.empty())
            return fail("empty name"); // "Name can't be empty."
        if (printer_id < 10)
            return fail("no printer"); // official: device id < 10 is refused
        bool use_3mf = args.value("use_3mf", false);
        if (use_3mf && job->gcode_3mf.empty())
            return fail("no 3mf");
        TaskSettings s;
        json         st  = args.contains("settings") && args["settings"].is_object() ? args["settings"] : json::object();
        auto         bit = [&st](const char *k) { return st.contains(k) && to_ll(st[k]) == 1 ? 1 : 0; };
        s.ai_detect              = 0; // not offered (its capability flag is not known)
        s.camera_timelapse       = bit("camera_timelapse");
        s.auto_leveling          = bit("auto_leveling");
        s.vibration_compensation = bit("vibration_compensation");
        s.flow_calibration       = bit("flow_calibration");
        s.dry_mode               = 0; // drying not offered: the numeric dry_mode values are unknown
        std::vector<AmsEntry> ams;
        if (args.contains("ams") && args["ams"].is_array()) {
            for (const json &e : args["ams"]) {
                if (!e.is_object())
                    return fail("bad mapping");
                AmsEntry a;
                a.paint_index = int(to_ll(e.value("paint_index", json(0))));
                a.ams_index   = int(to_ll(e.value("ams_index", json(-1))));
                if (a.ams_index < 0)
                    return fail("unmapped filament"); // "Assign filaments to correct ACE Pro slots before printing."
                for (int i = 0; i < 3; ++i) {
                    if (e.contains("paint_color") && e["paint_color"].is_array() && e["paint_color"].size() >= 3)
                        a.paint_color[i] = std::clamp(int(to_ll(e["paint_color"][i])), 0, 255);
                    if (e.contains("ams_color") && e["ams_color"].is_array() && e["ams_color"].size() >= 3)
                        a.ams_color[i] = std::clamp(int(to_ll(e["ams_color"][i])), 0, 255);
                }
                a.material_type = e.value("material_type", std::string());
                ams.push_back(a);
            }
        }
        if (m_thread.joinable())
            m_thread.join(); // the previous (finished) send
        m_busy = true;
        report({{"job_id", job->id}, {"step", "lock"}, {"state", "running"}});
        m_thread = std::thread([this, job, printer_id, name, use_3mf, s, ams] { run(job, printer_id, name, use_3mf, s, ams); });
        return 0;
    }
    code = -1;
    return nullptr;
}

void CloudPrint::run(std::shared_ptr<CloudJob> job, long long printer_id, std::string task_name, bool use_3mf, TaskSettings s,
                     std::vector<AmsEntry> ams)
{
    const std::string id = job->id;
    auto error = [&](const std::string &step, const std::string &msg) {
        BOOST_LOG_TRIVIAL(warning) << "Cloud print: step " << step << " failed: " << msg;
        m_busy = false;
        report({{"job_id", id}, {"step", step}, {"state", "error"}, {"failed_step", step}, {"msg", msg}});
    };
    auto pause = [this](int ms) {
        for (int t = 0; t < ms && !m_quit; t += 50)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    };

    const fs::path file = use_3mf ? job->gcode_3mf : job->gcode;
    // §3: "<task>.gcode", or "<task>.gcode.3mf" when the printer reports gcode_3mf_support.
    const std::string upload_name = task_name + (use_3mf ? ".gcode.3mf" : ".gcode");
    boost::system::error_code ec;
    const long long size = (long long) fs::file_size(file, ec);
    if (ec || size <= 0)
        return error("lock", "G-code export failed");
    std::string md5_err;
    const std::string md5 = md5_file_upper(file, md5_err);
    if (md5.empty())
        return error("lock", md5_err);

    // B. lock storage space
    Reply lock = rest_post(*m_account, "/v2/cloud_storage/lockStorageSpace", CT_JSON, wire::lock_body(size, upload_name));
    if (!lock.ok())
        return error("lock", lock.server_msg());
    const json &ld      = lock.j.contains("data") ? lock.j["data"] : json();
    long long   lock_id = ld.is_object() && ld.contains("id") ? to_ll(ld["id"]) : 0;
    std::string put_url = ld.is_object() && ld.contains("preSignUrl") && ld["preSignUrl"].is_string() ? ld["preSignUrl"].get<std::string>() : "";
    if (lock_id == 0 || put_url.empty())
        return error("lock", "no upload address in the reply");

    // C. PUT the raw bytes
    report({{"job_id", id}, {"step", "upload"}, {"state", "running"}, {"percent", 0}});
    Reply put;
    if (!host_allowed(host_of(put_url)))
        put.error = "refused by loopback-only mode";
    else {
        PutState st;
        st.quit     = &m_quit;
        st.progress = [this, id](int pct) { report({{"job_id", id}, {"step", "upload"}, {"state", "running"}, {"percent", pct}}); };
        put         = put_file(put_url, file, size, st);
        if (put.http == 200 && !st.etag.empty()) {
            std::string e = st.etag;
            for (auto &ch : e)
                ch = char(std::toupper((unsigned char) ch));
            // AMBIGUOUS in the official client whether a mismatch fails the upload; it treats HTTP 200 as success.
            BOOST_LOG_TRIVIAL(info) << "Cloud print: ETag " << (e == md5 ? "matches" : "differs from") << " the MD5 of the file";
        }
    }
    if (put.http != 200 || !put.error.empty()) {
        std::string msg = !put.error.empty() ? put.error : "HTTP " + std::to_string(put.http);
        rest_post(*m_account, "/v2/cloud_storage/unlockStorageSpace", CT_JSON, wire::unlock_body(lock_id));
        return error("upload", msg);
    }
    report({{"job_id", id}, {"step", "upload"}, {"state", "running"}, {"percent", 100}});

    // D. register the uploaded object
    report({{"job_id", id}, {"step", "register"}, {"state", "running"}});
    Reply reg = rest_post(*m_account, "/v2/profile/newUploadFile", CT_JSON, wire::register_body(lock_id, md5));
    if (!reg.ok())
        return error("register", reg.server_msg());
    long long file_id = reg.j.contains("data") && reg.j["data"].is_object() && reg.j["data"].contains("id") ? to_ll(reg.j["data"]["id"]) : 0;

    // E. wait for the server-side parse: 1.5 s, then getUploadStatus; re-armed every 1.5 s while retries < 3, then
    //    the task starts anyway. A file id <= 0 skips the query (the client only waits 1.5 s).
    report({{"job_id", id}, {"step", "parse"}, {"state", "running"}});
    pause(1500);
    if (file_id > 0) {
        bool done = false;
        for (int retries = 0; !m_quit; ++retries) {
            Reply q = rest_post(*m_account, "/work/index/getUploadStatus", CT_FORM, "id=" + std::to_string(file_id));
            if (q.ok() && q.j.contains("data") && q.j["data"].is_object()) {
                const json &d = q.j["data"];
                if (to_ll(d.value("id", json(0))) == file_id && to_ll(d.value("status", json(0))) == 1)
                    done = true;
                BOOST_LOG_TRIVIAL(info) << "Cloud print: slice status " << d.value("status", json(nullptr)).dump() << ", gcode_id "
                                        << d.value("gcode_id", json(nullptr)).dump();
            }
            if (done)
                break;
            if (retries >= 3) {
                BOOST_LOG_TRIVIAL(info) << "Cloud print: slice parse not ready after " << retries << " retries, start the task anyway";
                break;
            }
            pause(1500);
        }
    }
    if (m_quit)
        return;

    // F. start the print: sendOrder order 1
    report({{"job_id", id}, {"step", "start"}, {"state", "running"}});
    Reply ord = rest_post(*m_account, "/work/operation/sendOrder", CT_FORM, wire::order_form(printer_id, file_id, s, ams));
    if (!ord.ok())
        return error("start", ord.server_msg());
    json done = {{"job_id", id}, {"step", "done"}, {"state", "done"}};
    if (ord.j.contains("data") && ord.j["data"].is_object() && ord.j["data"].contains("task_id"))
        done["task_id"] = ord.j["data"]["task_id"];
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_job == job)
            drop_job_locked();
    }
    m_busy = false;
    report(done);
    if (m_job_changed)
        m_job_changed();
}

}}} // namespace Slic3r::GUI::Workbench
