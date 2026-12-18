#include "CloudCamera.hpp"
#include "CloudAccount.hpp"
#include "CloudPrint.hpp"
#include "LocalHttpServer.hpp"
#include "NetPolicy.hpp"

#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"
#include "slic3r/Utils/Http.hpp"

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <cstdio>
#include <cstring>

#ifdef __linux__
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace Slic3r { namespace GUI { namespace Workbench {

namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace {

// Agora's native Linux RTC SDK, the build that was tested with the printers (download URL as published by Agora in
// its own Python server SDK, agora_python_server_sdk 2.4.11). Only these five libraries are unpacked.
const char     *SDK_VERSION = "4.4.33.3";
const char     *SDK_URL     = "https://download.agora.io/sdk/release/agora_rtc_sdk.v4.4.33.3_29118_SERVER_20261124_1102_ubuntu14_04_5_1403129_external-20251021_1427-3a.zip";
const char     *SDK_SHA256  = "8622349762f67fe8c75785ba77eba1a222de9da78ccbf03ca5d1b3963b393c85";
const long long SDK_SIZE    = 33717514;
const char     *SDK_LIBS[]  = {"libagora_rtc_sdk.so", "libagora-ffmpeg.so", "libagora-fdkaac.so", "libagora-soundtouch.so", "libaosl.so"};

std::string sdk_url() { return loopback_only() ? env_or("ACNEXT_AGORA_SDK_URL", SDK_URL) : std::string(SDK_URL); }
std::string sdk_sha256() { return loopback_only() ? env_or("ACNEXT_AGORA_SDK_SHA256", SDK_SHA256) : std::string(SDK_SHA256); }
long long   sdk_size() { return loopback_only() ? std::atoll(env_or("ACNEXT_AGORA_SDK_SIZE", std::to_string(SDK_SIZE)).c_str()) : SDK_SIZE; }

fs::path agora_root() { return fs::path(Slic3r::data_dir()) / "workbench" / "agora"; }
fs::path sdk_dir() { return agora_root() / SDK_VERSION; }
fs::path run_dir() { return agora_root() / "run"; }

std::string host_of(const std::string &url)
{
    auto        s = url.find("://");
    std::string h = s == std::string::npos ? std::string() : url.substr(s + 3);
    h             = h.substr(0, h.find_first_of("/?#"));
    return h.substr(0, h.find(':'));
}

fs::path helper_path()
{
    if (loopback_only()) {
        std::string o = env_or("ACNEXT_CLOUDCAM_HELPER", "");
        if (!o.empty())
            return fs::path(o);
    }
#ifdef __linux__
    boost::system::error_code ec;
    fs::path                  exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec)
        return exe.parent_path() / "acnext-cloudcam";
#endif
    return {};
}

bool helper_present()
{
#ifdef __linux__
    fs::path p = helper_path();
    return !p.empty() && ::access(p.string().c_str(), X_OK) == 0;
#else
    return false;
#endif
}

std::string sha256_hex(const std::string &data)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int  n   = 0;
    EVP_MD_CTX   *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    EVP_DigestUpdate(ctx, data.data(), data.size());
    EVP_DigestFinal_ex(ctx, md, &n);
    EVP_MD_CTX_free(ctx);
    static const char *hex = "0123456789abcdef";
    std::string        s;
    for (unsigned i = 0; i < n; ++i) {
        s.push_back(hex[md[i] >> 4]);
        s.push_back(hex[md[i] & 15]);
    }
    return s;
}

std::string random_id()
{
    unsigned char b[12];
    if (RAND_bytes(b, sizeof b) != 1)
        for (auto &c : b)
            c = (unsigned char) std::rand();
    static const char *hex = "0123456789abcdef";
    std::string        s;
    for (auto c : b) {
        s.push_back(hex[c >> 4]);
        s.push_back(hex[c & 15]);
    }
    return s;
}

std::string as_text(const json &v)
{
    if (v.is_string())
        return v.get<std::string>();
    if (v.is_number_integer())
        return std::to_string(v.get<long long>());
    if (v.is_number())
        return std::to_string((long long) v.get<double>());
    return {};
}

void wipe(std::string &s)
{
    std::fill(s.begin(), s.end(), '\0');
    s.clear();
}

} // namespace

CloudCamera::CloudCamera(std::shared_ptr<CloudAccount> account) : m_account(std::move(account)) {}

CloudCamera::~CloudCamera() { shutdown(); }

void CloudCamera::shutdown()
{
    m_quit = true;
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto &kv : m_streams)
            ids.push_back(kv.first);
    }
    for (auto &id : ids)
        stop(id);
    if (m_dl_thread.joinable())
        m_dl_thread.join();
}

// ---- SDK -----------------------------------------------------------------------------------------------------------

bool CloudCamera::sdk_ready() const
{
    boost::system::error_code ec;
    for (const char *lib : SDK_LIBS)
        if (!fs::is_regular_file(sdk_dir() / lib, ec))
            return false;
    boost::nowide::ifstream f((sdk_dir() / "sha256").string());
    std::string             sha;
    f >> sha;
    return sha == sdk_sha256();
}

json CloudCamera::sdk_state() const
{
    std::string state = sdk_ready() ? "ready" : "missing";
    std::string err;
    double      pct = 0;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_dl_state == "downloading" || (m_dl_state == "failed" && state != "ready"))
            state = m_dl_state;
        err = m_dl_error;
        pct = m_dl_percent;
    }
    json j = {{"state", state}, {"version", SDK_VERSION}, {"size", sdk_size()}, {"host", host_of(sdk_url())}, {"percent", int(pct)}};
    if (state == "failed")
        j["error"] = err;
    return j;
}

void CloudCamera::sdk_download()
{
    auto set_failed = [this](const std::string &why) {
        BOOST_LOG_TRIVIAL(warning) << "Cloud camera: SDK download failed: " << why;
        std::lock_guard<std::mutex> lk(m_mutex);
        m_dl_state = "failed";
        m_dl_error = why;
    };
    std::string url = sdk_url();
    if (!host_allowed(host_of(url)))
        return set_failed("refused by loopback-only mode");
    BOOST_LOG_TRIVIAL(info) << "Cloud camera: downloading Agora SDK " << SDK_VERSION << " from " << host_of(url);
    std::string body, error;
    unsigned    status = 0;
    auto        http   = Http::get(url);
    http.timeout_connect(15)
        .size_limit(size_t(sdk_size()) * 2 + 1024 * 1024)
        .on_progress([this](Http::Progress p, bool &cancel) {
            if (m_quit)
                cancel = true;
            if (p.dltotal > 0) {
                std::lock_guard<std::mutex> lk(m_mutex);
                m_dl_percent = 100.0 * double(p.dlnow) / double(p.dltotal);
            }
        })
        .on_complete([&](std::string b, unsigned st) {
            body   = std::move(b);
            status = st;
        })
        .on_error([&](std::string, std::string err, unsigned st) {
            error  = err.empty() ? "HTTP " + std::to_string(st) : err;
            status = st;
        })
        .perform_sync();
    if (m_quit)
        return;
    if (!error.empty())
        return set_failed(error);
    if (status != 200)
        return set_failed("HTTP " + std::to_string(status));
    std::string sha = sha256_hex(body);
    if (sha != sdk_sha256())
        return set_failed("checksum mismatch");
    boost::system::error_code ec;
    fs::create_directories(agora_root(), ec);
    fs::path zip = agora_root() / "download.zip";
    fs::path tmp = agora_root() / (std::string(SDK_VERSION) + ".part");
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    {
        boost::nowide::ofstream f(zip.string(), std::ios::binary | std::ios::trunc);
        f.write(body.data(), std::streamsize(body.size()));
        if (!f)
            return set_failed("cannot write " + zip.string());
    }
    body.clear();
    body.shrink_to_fit();
    mz_zip_archive ar;
    mz_zip_zero_struct(&ar);
    if (!open_zip_reader(&ar, zip.string())) {
        fs::remove(zip, ec);
        return set_failed("cannot open the zip");
    }
    int found = 0;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&ar); ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&ar, i, &st) || st.m_is_directory)
            continue;
        std::string name = fs::path(st.m_filename).filename().string();
        for (const char *lib : SDK_LIBS)
            if (name == lib && mz_zip_reader_extract_to_file(&ar, i, (tmp / lib).string().c_str(), 0))
                ++found;
    }
    close_zip_reader(&ar);
    fs::remove(zip, ec);
    if (found != int(sizeof SDK_LIBS / sizeof SDK_LIBS[0])) {
        fs::remove_all(tmp, ec);
        return set_failed("libraries missing in the zip");
    }
    {
        boost::nowide::ofstream f((tmp / "sha256").string());
        f << sha << "\n";
    }
    fs::remove_all(sdk_dir(), ec);
    fs::rename(tmp, sdk_dir(), ec);
    if (ec)
        return set_failed("cannot install: " + ec.message());
    BOOST_LOG_TRIVIAL(info) << "Cloud camera: Agora SDK " << SDK_VERSION << " installed in " << sdk_dir().string();
    std::lock_guard<std::mutex> lk(m_mutex);
    m_dl_state.clear();
    m_dl_error.clear();
}

// ---- bridge ---------------------------------------------------------------------------------------------------------

json CloudCamera::api(const std::string &res, const json &args, int &code)
{
    auto arg = [&](const char *k) { return args.contains(k) ? as_text(args[k]) : std::string(); };
    if (res == "cloud_state")
        return json{{"helper", helper_present()}, {"sdk", sdk_state()}};
    if (res == "sdk_install") {
        // The user agreed in the page (what is downloaded, from where, its size, Agora's licence and statistics).
        if (sdk_ready())
            return 0;
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_dl_state == "downloading")
            return 0;
        if (m_dl_thread.joinable())
            m_dl_thread.join(); // the previous attempt has ended
        m_dl_state   = "downloading";
        m_dl_error.clear();
        m_dl_percent = 0;
        m_dl_thread  = std::thread([this] { sdk_download(); });
        return 0;
    }
    if (res == "cloud_open")
        return open(std::atoll(arg("printer_id").c_str()), code);
    if (res == "cloud_status") {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_streams.find(arg("id"));
        if (it == m_streams.end()) {
            code = -1;
            return json{{"state", "unknown"}};
        }
        return json{{"state", it->second->state}, {"reason", it->second->reason}};
    }
    if (res == "cloud_close") {
        stop(arg("id"));
        return 0;
    }
    code = -1;
    return nullptr;
}

json CloudCamera::open(long long printer_id, int &code)
{
    auto refuse = [&code](const std::string &reason, const std::string &msg = std::string()) {
        code   = -1;
        json j = {{"reason", reason}};
        if (!msg.empty())
            j["msg"] = msg;
        BOOST_LOG_TRIVIAL(info) << "Cloud camera: not opened: " << reason;
        return j;
    };
#ifndef __linux__
    return refuse("unsupported");
#endif
    if (printer_id <= 0)
        return refuse("printer");
    if (!m_account->logged_in())
        return refuse("signin");
    if (!helper_present())
        return refuse("helper-missing");
    if (!sdk_ready()) {
        json j   = refuse("sdk-missing");
        j["sdk"] = sdk_state();
        return j;
    }
    long        http = 0;
    std::string err;
    json        body = {{"order_id", 1001}, {"printer_id", printer_id}, {"shengwang_rtc_support", true}};
    json        r    = cloud_post_json(*m_account, "/work/operation/sendOrder", body.dump(), http, err);
    if (!r.is_object())
        return refuse("network", err.empty() ? "HTTP " + std::to_string(http) : err);
    int         rc  = r.contains("code") && r["code"].is_number() ? r["code"].get<int>() : 0;
    std::string msg = r.contains("msg") && r["msg"].is_string() ? r["msg"].get<std::string>() : std::string();
    if (rc == 10001)
        return refuse("signin", msg);
    if (rc != 1)
        return refuse("order", msg);
    const json &data = r.contains("data") && r["data"].is_object() ? r["data"] : json::object();
    const json &sw   = data.contains("shengwang") && data["shengwang"].is_object() ? data["shengwang"] : json::object();
    std::string publisher = sw.contains("uid") ? as_text(sw["uid"]) : std::string();
    if (publisher.empty() || publisher == "0") {
        if (data.contains("shengwang_device") && data["shengwang_device"].is_object() && data["shengwang_device"].contains("uid"))
            publisher = as_text(data["shengwang_device"]["uid"]);
    }
    auto field = [&sw](const char *k) { return sw.contains(k) ? as_text(sw[k]) : std::string(); };
    auto s     = std::make_shared<Stream>();
    s->id         = random_id();
    s->printer_id = printer_id;
    s->session    = {field("appid"), field("channel"), field("rtc_token"), field("client_uid"), publisher, field("encryption_mode"),
                     field("encryption_key"), field("encryption_kdf_salt")};
    if (s->session[0].empty() || s->session[1].empty() || s->session[2].empty() || publisher.empty()) {
        for (auto &v : s->session)
            wipe(v);
        return refuse("unsupported", msg);
    }
    BOOST_LOG_TRIVIAL(info) << "Cloud camera: video session received (encryption " << s->session[5] << ")";
    // One viewer per printer: a stream of the same printer that is still open is replaced.
    std::vector<std::string> old;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        prune_locked();
        for (auto &kv : m_streams)
            if (kv.second->printer_id == printer_id && !kv.second->reaped)
                old.push_back(kv.first);
        m_streams[s->id] = s;
    }
    for (auto &id : old)
        stop(id);
    return json{{"stream", "cloudcam/" + s->id}, {"id", s->id}};
}

void CloudCamera::prune_locked()
{
    auto now = std::chrono::steady_clock::now();
    for (auto it = m_streams.begin(); it != m_streams.end();) {
        auto &s   = *it->second;
        auto  age = std::chrono::duration_cast<std::chrono::seconds>(now - s.created).count();
        if ((s.state == "ready" && age > 120) || ((s.state == "ended" || s.state == "failed") && age > 1800)) {
            for (auto &v : s.session)
                wipe(v);
            it = m_streams.erase(it);
        } else
            ++it;
    }
}

void CloudCamera::stream(const std::string &id, HttpResponse &out)
{
    auto not_found = [&out](int st, const char *t) {
        out.status       = st;
        out.content_type = "text/plain; charset=utf-8";
        out.body         = t;
    };
#ifndef __linux__
    (void) id;
    return not_found(501, "not available");
#else
    std::shared_ptr<Stream> s;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_streams.find(id);
        if (it == m_streams.end() || it->second->state != "ready")
            return not_found(404, "not found");
        s        = it->second;
        s->state = "starting";
    }
    auto failed = [this, &s, &not_found](const char *why) {
        for (auto &v : s->session)
            wipe(v);
        std::lock_guard<std::mutex> lk(m_mutex);
        s->state  = "failed";
        s->reason = why;
        s->reaped = true;
        BOOST_LOG_TRIVIAL(warning) << "Cloud camera: helper not started: " << why;
        not_found(502, "helper not started");
    };
    boost::system::error_code ec;
    fs::create_directories(run_dir(), ec);
    // stdin: a socket pair, so a helper that died early cannot raise SIGPIPE here (send with MSG_NOSIGNAL).
    int in[2], outp[2], errp[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in) != 0)
        return failed("helper-start");
    if (pipe2(outp, O_CLOEXEC) != 0) {
        ::close(in[0]); ::close(in[1]);
        return failed("helper-start");
    }
    if (pipe2(errp, O_CLOEXEC) != 0) {
        ::close(in[0]); ::close(in[1]); ::close(outp[0]); ::close(outp[1]);
        return failed("helper-start");
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in[1], 0);
    posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
    posix_spawn_file_actions_adddup2(&fa, errp[1], 2);
    std::string              helper = helper_path().string();
    std::string              sdk    = sdk_dir().string();
    std::string              data   = run_dir().string();
    std::vector<std::string> argv_s = {helper, "--sdk", sdk, "--data", data, "--log-kb", "512"};
    std::vector<char *>      argv;
    for (auto &a : argv_s)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_s;
    for (char **e = environ; e && *e; ++e)
        if (std::strncmp(*e, "LD_LIBRARY_PATH=", 16) != 0 && std::strncmp(*e, "LD_PRELOAD=", 11) != 0)
            env_s.emplace_back(*e);
    env_s.push_back("LD_LIBRARY_PATH=" + sdk);
    std::vector<char *> envp;
    for (auto &e : env_s)
        envp.push_back(e.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    int   rc  = posix_spawn(&pid, helper.c_str(), &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    ::close(in[1]);
    ::close(outp[1]);
    ::close(errp[1]);
    if (rc != 0) {
        ::close(in[0]); ::close(outp[0]); ::close(errp[0]);
        return failed("helper-missing");
    }
    // Hand the session over, then forget it.
    std::string text;
    for (auto &v : s->session) {
        text += v;
        text += '\n';
        wipe(v);
    }
    s->session.clear();
    const char *p = text.data();
    size_t      n = text.size();
    while (n) {
        ssize_t w = ::send(in[0], p, n, MSG_NOSIGNAL);
        if (w <= 0)
            break;
        p += w;
        n -= size_t(w);
    }
    wipe(text);
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        s->pid   = pid;
        s->in_fd = in[0];
    }
    BOOST_LOG_TRIVIAL(info) << "Cloud camera: helper started (pid " << pid << ")";
    std::weak_ptr<CloudCamera> weak = weak_from_this();
    std::thread([weak, s, fd = errp[0]] {
        if (auto self = weak.lock())
            self->reader(s, fd);
        else
            ::close(fd);
    }).detach();
    out.source               = std::make_shared<HttpSource>();
    out.source->fd           = outp[0];
    out.source->content_type = "video/x-flv";
    out.source->on_close     = [weak, id] {
        if (auto self = weak.lock())
            self->stop(id);
    };
#endif
}

void CloudCamera::reader(std::shared_ptr<Stream> s, int err_fd)
{
#ifdef __linux__
    std::FILE *f = ::fdopen(err_fd, "r");
    if (!f) {
        ::close(err_fd);
        return;
    }
    char        buf[1024];
    std::string fail_reason;
    while (std::fgets(buf, sizeof buf, f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
            line.pop_back();
        // Only the helper's own lines (states and numbers); anything the SDK prints is dropped.
        if (line.rfind("cloudcam: ", 0) != 0)
            continue;
        BOOST_LOG_TRIVIAL(info) << "Cloud camera helper: " << line.substr(10, 300);
        auto fp = line.find("FAIL ");
        if (fp != std::string::npos) {
            std::string w = line.substr(fp + 5);
            fail_reason   = w.substr(0, w.find(' '));
        }
        if (line.find("first frame") != std::string::npos) {
            std::lock_guard<std::mutex> lk(m_mutex);
            if (s->state == "starting")
                s->state = "playing";
        }
    }
    std::fclose(f);
    int status = 0;
    ::waitpid(s->pid, &status, 0);
    std::lock_guard<std::mutex> lk(m_mutex);
    s->reaped = true;
    if (s->in_fd >= 0) {
        ::close(s->in_fd);
        s->in_fd = -1;
    }
    bool clean = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (s->stop_requested && (clean || (WIFSIGNALED(status) && (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGKILL)))) {
        s->state  = "ended";
        s->reason = "stopped";
    } else if (clean) {
        s->state  = "ended";
        s->reason = "ended";
    } else {
        s->state  = "failed";
        s->reason = !fail_reason.empty() && WIFEXITED(status) ? fail_reason : "crashed";
    }
    std::string how = WIFEXITED(status) ? "exit " + std::to_string(WEXITSTATUS(status)) : "signal " + std::to_string(WTERMSIG(status));
    if (s->state == "failed")
        BOOST_LOG_TRIVIAL(warning) << "Cloud camera: helper failed (" << how << ", " << s->reason << ")";
    else
        BOOST_LOG_TRIVIAL(info) << "Cloud camera: helper ended (" << how << ", " << s->reason << ")";
#else
    (void) s;
    (void) err_fd;
#endif
}

void CloudCamera::stop(const std::string &id)
{
#ifdef __linux__
    std::shared_ptr<Stream> s;
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        auto                        it = m_streams.find(id);
        if (it == m_streams.end())
            return;
        s = it->second;
        if (s->state == "ready") { // opened but never streamed
            for (auto &v : s->session)
                wipe(v);
            s->state  = "ended";
            s->reason = "stopped";
            return;
        }
        if (s->reaped || s->pid <= 0 || s->stop_requested)
            return;
        s->stop_requested = true;
        if (s->in_fd >= 0) {
            ::close(s->in_fd); // end of file on the helper's stdin = leave the channel
            s->in_fd = -1;
        }
        ::kill(s->pid, SIGTERM);
    }
    std::weak_ptr<CloudCamera> weak = weak_from_this();
    std::thread([weak, s] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        auto self = weak.lock();
        if (!self)
            return;
        std::lock_guard<std::mutex> lk(self->m_mutex);
        if (!s->reaped) {
            BOOST_LOG_TRIVIAL(warning) << "Cloud camera: helper did not leave in 3 s, killing it";
            ::kill(s->pid, SIGKILL);
        }
    }).detach();
#else
    (void) id;
#endif
}

}}} // namespace Slic3r::GUI::Workbench
