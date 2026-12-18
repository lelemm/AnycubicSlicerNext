// acnext-cloudcam — receives the camera of an Anycubic printer over the cloud (Agora RTC, as the official client) and
// writes it to stdout as live FLV (video only, H.264), which the Workbench page plays with the LAN camera's player.
//
// Why a separate program: Agora's RTC SDK is proprietary and its licence does not allow combining it with AGPLv3
// code. The slicer never links or loads it; it starts this helper and reads its output through a pipe. The helper
// itself is not linked against the SDK either: it is compiled against the SDK headers only and loads
// libagora_rtc_sdk.so at run time from the folder given with --sdk (downloaded by the app after the user agreed).
// See README.md in this folder.
//
// usage: acnext-cloudcam --sdk <dir> --data <dir> [--log-kb N] [--first-frame-timeout S]
//   stdin   8 lines, from the host (never stored, never logged): app id, channel, RTC token, our uid, the printer's
//           (publisher) uid, encryption mode (e.g. AES_256_GCM2), encryption key, KDF salt (base64).
//           stdin then stays open: end of file = leave the channel and exit (as SIGTERM / SIGINT).
//   stdout  live FLV. Nothing else is written to it (the SDK's own console output goes to /dev/null).
//   stderr  lines starting with "cloudcam: " (states and numbers only). On failure the last one is
//           "cloudcam: FAIL <reason>" with <reason> one of: session sdk-load sdk-init connect encryption no-video
//           printer-left token-expired output.
//   exit    0 stopped by the host or the reader went away; 2 session; 3 sdk-load; 4 sdk-init; 5 connect;
//           6 no-video; 7 printer-left; 8 encryption; 9 token-expired.
//   files   everything the SDK writes (agora-sdk.log capped by --log-kb, agora_cache.db, agoradns.dat, …) goes to
//           --data, which is also the working directory. The SDK's API log (agoraapi.log, with channel and uids) is
//           deleted at start and at exit.
//
// Recipe (tested against a real printer, .ux-review/spike-camera/REPORT.md): join as broadcaster (the printer ignores
// audience members), enable the channel encryption before connecting, subscribe the printer's video as encoded
// frames only, mux the H.264 access units (Annex-B, SPS/PPS on every IDR) into FLV.

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include "AgoraBase.h"
#include "AgoraMediaBase.h"
#include "IAgoraService.h"
#include "NGIAgoraLocalUser.h"
#include "NGIAgoraRtcConnection.h"
#include "NGIAgoraVideoTrack.h"

using namespace agora;
using namespace agora::rtc;
using Clock = std::chrono::steady_clock;

namespace {

const Clock::time_point T0 = Clock::now();
double secs_now() { return std::chrono::duration<double>(Clock::now() - T0).count(); }

std::mutex g_log_mutex;
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...)
{
    std::lock_guard<std::mutex> g(g_log_mutex);
    std::fprintf(stderr, "cloudcam: [%6.1f s] ", secs_now());
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

std::atomic<bool> g_stop{false};
std::atomic<int>  g_fail{0};          // exit code of the first failure
const char       *g_fail_reason = ""; // matching reason word
std::string       g_printer;          // publisher uid (compared, never printed)

void fail(int code, const char *reason)
{
    int expected = 0;
    if (g_fail.compare_exchange_strong(expected, code))
        g_fail_reason = reason;
    g_stop = true;
}

// ---- live FLV muxer (video only; H.264 Annex-B access units in) --------------------------------------------------
struct Flv
{
    bool                 header_done = false, seq_done = false;
    int64_t              t0          = -1;
    std::vector<uint8_t> sps, pps;

    static void put24(std::vector<uint8_t> &v, uint32_t x) { v.push_back(uint8_t(x >> 16)); v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x)); }
    static void put32(std::vector<uint8_t> &v, uint32_t x) { v.push_back(uint8_t(x >> 24)); put24(v, x & 0xFFFFFF); }
    static void tag(std::vector<uint8_t> &out, uint32_t ts, const std::vector<uint8_t> &body)
    {
        out.push_back(9); // video
        put24(out, uint32_t(body.size()));
        put24(out, ts & 0xFFFFFF);
        out.push_back(uint8_t(ts >> 24));
        put24(out, 0);
        out.insert(out.end(), body.begin(), body.end());
        put32(out, uint32_t(11 + body.size()));
    }
    static std::vector<std::pair<const uint8_t *, size_t>> nals(const uint8_t *b, size_t n)
    {
        std::vector<std::pair<const uint8_t *, size_t>> r;
        std::vector<std::pair<size_t, size_t>>          st; // (start code position, payload position)
        for (size_t i = 0; i + 3 <= n;) {
            if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) { st.push_back({i, i + 3}); i += 3; }
            else if (i + 4 <= n && b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 0 && b[i + 3] == 1) { st.push_back({i, i + 4}); i += 4; }
            else ++i;
        }
        for (size_t k = 0; k < st.size(); ++k) {
            size_t e = k + 1 < st.size() ? st[k + 1].first : n;
            if (e > st[k].second)
                r.push_back({b + st[k].second, e - st[k].second});
        }
        return r;
    }
    // Bytes to write; empty while waiting for the first IDR that carries SPS and PPS.
    std::vector<uint8_t> push(const uint8_t *au, size_t len, int64_t now_ms)
    {
        std::vector<uint8_t> out;
        bool                 idr = false;
        auto                 ns  = nals(au, len);
        for (auto &x : ns) {
            int t = x.first[0] & 0x1F;
            if (t == 7) sps.assign(x.first, x.first + x.second);
            else if (t == 8) pps.assign(x.first, x.first + x.second);
            else if (t == 5) idr = true;
        }
        if (!seq_done) {
            if (!(idr && sps.size() > 3 && !pps.empty()))
                return out;
            if (!header_done) {
                const uint8_t h[13] = {'F', 'L', 'V', 1, 1 /* video only */, 0, 0, 0, 9, 0, 0, 0, 0};
                out.insert(out.end(), h, h + 13);
                header_done = true;
            }
            std::vector<uint8_t> b = {0x17, 0, 0, 0, 0, 1, sps[1], sps[2], sps[3], 0xFF, 0xE1};
            b.push_back(uint8_t(sps.size() >> 8)); b.push_back(uint8_t(sps.size()));
            b.insert(b.end(), sps.begin(), sps.end());
            b.push_back(1);
            b.push_back(uint8_t(pps.size() >> 8)); b.push_back(uint8_t(pps.size()));
            b.insert(b.end(), pps.begin(), pps.end());
            t0 = now_ms;
            tag(out, 0, b);
            seq_done = true;
        }
        std::vector<uint8_t> b = {uint8_t(idr ? 0x17 : 0x27), 1, 0, 0, 0};
        for (auto &x : ns) {
            int t = x.first[0] & 0x1F;
            if (t == 7 || t == 8 || t == 9)
                continue;
            put32(b, uint32_t(x.second));
            b.insert(b.end(), x.first, x.first + x.second);
        }
        if (b.size() > 5)
            tag(out, uint32_t(now_ms - t0), b);
        return out;
    }
};

int g_out = -1; // the real stdout (FLV)

bool write_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t r = ::write(fd, p, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

struct Stats
{
    std::mutex m;
    long       frames = 0, keyframes = 0, bytes = 0;
    int        w = 0, h = 0;
    double     first = -1, last = -1;
} S;

class EncodedObserver : public media::IVideoEncodedFrameObserver
{
public:
    Flv flv;
    bool onEncodedVideoFrameReceived(rtc::uid_t, const uint8_t *buf, size_t len, const rtc::EncodedVideoFrameInfo &info) override
    {
        std::lock_guard<std::mutex> g(S.m);
        double now = secs_now();
        if (S.first < 0) {
            S.first = now;
            say("first frame: codec %d, %dx%d", int(info.codecType), info.width, info.height);
        }
        ++S.frames;
        S.bytes += long(len);
        S.last = now;
        if (info.frameType == VIDEO_FRAME_TYPE_KEY_FRAME)
            ++S.keyframes;
        if (info.width) {
            S.w = info.width;
            S.h = info.height;
        }
        if (info.codecType != VIDEO_CODEC_H264)
            return true; // only H.264 can be carried in FLV for the page's player
        auto out = flv.push(buf, len, int64_t(now * 1000));
        if (!out.empty() && g_out >= 0 && !write_all(g_out, out.data(), out.size())) {
            say("the reader closed the stream");
            ::close(g_out);
            g_out = -1;
            g_stop = true; // the viewer went away: a normal stop
        }
        return true;
    }
};

class ConnectionObserver : public IRtcConnectionObserver
{
public:
    void onConnected(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE r) override { say("connected (reason %d)", int(r)); }
    void onDisconnected(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE r) override { say("disconnected (reason %d)", int(r)); }
    void onConnecting(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE) override {}
    void onReconnecting(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE r) override { say("reconnecting (reason %d)", int(r)); }
    void onReconnected(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE) override { say("reconnected"); }
    void onCustomUserInfoUpdated(user_id_t, const char *) override {}
    void onConnectionLost(const TConnectionInfo &) override { say("connection lost"); }
    void onLastmileQuality(const QUALITY_TYPE) override {}
    void onLastmileProbeResult(const LastmileProbeResult &) override {}
    void onTokenPrivilegeWillExpire(const char *) override { say("token expires soon"); }
    void onTokenPrivilegeDidExpire() override { say("token expired"); fail(9, "token-expired"); }
    void onConnectionFailure(const TConnectionInfo &, CONNECTION_CHANGED_REASON_TYPE r)
        override { say("connection failed (reason %d)", int(r)); fail(5, "connect"); }
    void onUserJoined(user_id_t u) override { if (u && g_printer == u) say("printer joined"); }
    void onUserLeft(user_id_t u, USER_OFFLINE_REASON_TYPE r) override
    {
        if (u && g_printer == u) {
            say("printer left (reason %d)", int(r));
            m_printer_left = secs_now();
        }
    }
    void onTransportStats(const RtcStats &) override {}
    void onChannelMediaRelayStateChanged(int, int) override {}
    void onEncryptionError(ENCRYPTION_ERROR_TYPE e) override { say("encryption error %d", int(e)); fail(8, "encryption"); }
    void onError(ERROR_CODE_TYPE e, const char *) override { say("error %d", int(e)); }

    std::atomic<double> m_printer_left{-1};
};

class UserObserver : public ILocalUserObserver
{
public:
    void onAudioTrackPublishStart(agora_refptr<ILocalAudioTrack>) override {}
    void onAudioTrackPublishSuccess(agora_refptr<ILocalAudioTrack>) override {}
    void onAudioTrackUnpublished(agora_refptr<ILocalAudioTrack>) override {}
    void onAudioTrackPublicationFailure(agora_refptr<ILocalAudioTrack>, ERROR_CODE_TYPE) override {}
    void onLocalAudioTrackStatistics(const LocalAudioStats &) override {}
    void onRemoteAudioTrackStatistics(agora_refptr<rtc::IRemoteAudioTrack>, const RemoteAudioTrackStats &) override {}
    void onUserAudioTrackSubscribed(user_id_t, agora_refptr<rtc::IRemoteAudioTrack>) override {}
    void onUserAudioTrackStateChanged(user_id_t, agora_refptr<rtc::IRemoteAudioTrack>, REMOTE_AUDIO_STATE, REMOTE_AUDIO_STATE_REASON, int) override {}
    void onVideoTrackPublishStart(agora_refptr<ILocalVideoTrack>) override {}
    void onVideoTrackPublishSuccess(agora_refptr<ILocalVideoTrack>) override {}
    void onVideoTrackPublicationFailure(agora_refptr<ILocalVideoTrack>, ERROR_CODE_TYPE) override {}
    void onVideoTrackUnpublished(agora_refptr<ILocalVideoTrack>) override {}
    void onLocalVideoTrackStateChanged(agora_refptr<rtc::ILocalVideoTrack>, LOCAL_VIDEO_STREAM_STATE, LOCAL_VIDEO_STREAM_REASON) override {}
    void onLocalVideoTrackStatistics(agora_refptr<rtc::ILocalVideoTrack>, const LocalVideoTrackStats &) override {}
    void onUserVideoTrackSubscribed(user_id_t u, const VideoTrackInfo &ti, agora_refptr<rtc::IRemoteVideoTrack> t) override
    {
        if (u && g_printer == u)
            say("printer video subscribed (codec %d)", int(ti.codecType));
        track = t;
    }
    void onUserVideoTrackStateChanged(user_id_t, agora_refptr<rtc::IRemoteVideoTrack>, REMOTE_VIDEO_STATE, REMOTE_VIDEO_STATE_REASON, int) override {}
    void onFirstRemoteVideoFrameRendered(user_id_t, int, int, int) override {}
    void onRemoteVideoTrackStatistics(agora_refptr<rtc::IRemoteVideoTrack>, const RemoteVideoTrackStats &) override {}
    void onAudioVolumeIndication(const AudioVolumeInformation *, unsigned int, int) override {}
    void onActiveSpeaker(user_id_t) override {}
    void onAudioSubscribeStateChanged(const char *, user_id_t, STREAM_SUBSCRIBE_STATE, STREAM_SUBSCRIBE_STATE, int) override {}
    void onVideoSubscribeStateChanged(const char *, user_id_t, STREAM_SUBSCRIBE_STATE, STREAM_SUBSCRIBE_STATE, int) override {}
    void onAudioPublishStateChanged(const char *, STREAM_PUBLISH_STATE, STREAM_PUBLISH_STATE, int) override {}
    void onVideoPublishStateChanged(const char *, STREAM_PUBLISH_STATE, STREAM_PUBLISH_STATE, int) override {}
    void onFirstRemoteAudioFrame(user_id_t, int) override {}
    void onFirstRemoteAudioDecoded(user_id_t, int) override {}
    void onFirstRemoteVideoFrame(user_id_t, int, int, int) override {}
    void onFirstRemoteVideoDecoded(user_id_t, int, int, int) override {}
    void onVideoSizeChanged(user_id_t, int, int, int) override {}
    void onUserInfoUpdated(user_id_t, USER_MEDIA_INFO, bool) override {}

    agora_refptr<IRemoteVideoTrack> track;
};

std::vector<uint8_t> base64_decode(const std::string &s)
{
    std::vector<uint8_t> out;
    uint32_t             acc = 0;
    int                  bits = 0;
    for (char c : s) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else continue; // padding, whitespace
        acc = (acc << 6) | uint32_t(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(uint8_t(acc >> bits));
        }
    }
    return out;
}

bool read_line(std::string &out)
{
    out.clear();
    char c;
    while (true) {
        ssize_t r = ::read(STDIN_FILENO, &c, 1);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        if (c == '\n')
            break;
        if (c != '\r')
            out.push_back(c);
        if (out.size() > 8192)
            return false;
    }
    return true;
}

void wipe(std::string &s) { std::fill(s.begin(), s.end(), '\0'); s.clear(); }

void on_signal(int) { g_stop = true; }

// The SDK's API-call log (agoraapi.log*) records the channel name and the uids (the token it masks itself). It is
// not needed to run, so it is removed when the helper starts and when it ends.
void remove_api_logs()
{
    if (DIR *d = ::opendir(".")) {
        while (dirent *e = ::readdir(d))
            if (std::strncmp(e->d_name, "agoraapi", 8) == 0)
                ::unlink(e->d_name);
        ::closedir(d);
    }
}

} // namespace

int main(int argc, char **argv)
{
    std::string sdk_dir, data_dir;
    unsigned    log_kb = 512;
    int         first_frame_timeout = 25;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--sdk" && i + 1 < argc) sdk_dir = argv[++i];
        else if (a == "--data" && i + 1 < argc) data_dir = argv[++i];
        else if (a == "--log-kb" && i + 1 < argc) log_kb = unsigned(std::max(64, std::atoi(argv[++i])));
        else if (a == "--first-frame-timeout" && i + 1 < argc) first_frame_timeout = std::max(5, std::atoi(argv[++i]));
    }
    if (sdk_dir.empty() || data_dir.empty()) {
        std::fprintf(stderr, "usage: acnext-cloudcam --sdk <dir> --data <dir> [--log-kb N] [--first-frame-timeout S]\n");
        return 2;
    }
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    // The FLV goes to the real stdout; whatever the SDK prints on stdout goes nowhere.
    g_out = ::dup(STDOUT_FILENO);
    int devnull = ::open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        ::dup2(devnull, STDOUT_FILENO);
        ::close(devnull);
    }
    if (::chdir(data_dir.c_str()) != 0) {
        say("FAIL session (data folder not usable)");
        return 2;
    }
    remove_api_logs();

    std::string appid, channel, token, our_uid, mode, key, salt64;
    bool ok = read_line(appid) && read_line(channel) && read_line(token) && read_line(our_uid) && read_line(g_printer) &&
              read_line(mode) && read_line(key) && read_line(salt64);
    if (!ok || appid.empty() || channel.empty() || token.empty() || g_printer.empty()) {
        say("FAIL session");
        return 2;
    }
    // From now on end of file on stdin means "stop".
    std::thread([] {
        char buf[64];
        while (true) {
            ssize_t r = ::read(STDIN_FILENO, buf, sizeof buf);
            if (r < 0 && errno == EINTR)
                continue;
            if (r <= 0)
                break;
        }
        g_stop = true;
    }).detach();

    // Load the SDK (its dependencies are found next to it through LD_LIBRARY_PATH set by the host; loading them by
    // full path first makes that independent of the environment).
    for (const char *dep : {"libaosl.so", "libagora-ffmpeg.so", "libagora-fdkaac.so", "libagora-soundtouch.so"})
        dlopen((sdk_dir + "/" + dep).c_str(), RTLD_NOW | RTLD_GLOBAL);
    void *lib = dlopen((sdk_dir + "/libagora_rtc_sdk.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        say("FAIL sdk-load");
        return 3;
    }
    using CreateFn = base::IAgoraService *(*) ();
    auto create = reinterpret_cast<CreateFn>(dlsym(lib, "createAgoraService"));
    base::IAgoraService *service = create ? create() : nullptr;
    if (!service) {
        say("FAIL sdk-load");
        return 3;
    }

    std::string                     logfile = data_dir + "/agora-sdk.log";
    base::AgoraServiceConfiguration scfg;
    scfg.enableAudioProcessor     = false;
    scfg.enableAudioDevice        = false;
    scfg.enableVideo              = true;
    scfg.appId                    = appid.c_str();
    scfg.channelProfile           = CHANNEL_PROFILE_LIVE_BROADCASTING;
    scfg.logConfig.filePath       = logfile.c_str();
    scfg.logConfig.fileSizeInKB   = log_kb;
    scfg.logConfig.level          = commons::LOG_LEVEL::LOG_LEVEL_WARN;
    scfg.configDir                = data_dir.c_str();
    scfg.dataDir                  = data_dir.c_str();
    int r = service->initialize(scfg);
    if (r != 0) {
        say("service initialize -> %d", r);
        say("FAIL sdk-init");
        service->release();
        return 4;
    }

    RtcConnectionConfiguration ccfg;
    ccfg.autoSubscribeAudio            = false;
    ccfg.autoSubscribeVideo            = false;
    ccfg.enableAudioRecordingOrPlayout = false;
    ccfg.clientRoleType                = CLIENT_ROLE_BROADCASTER; // the printer does not count audience members
    ccfg.channelProfile                = CHANNEL_PROFILE_LIVE_BROADCASTING;
    agora_refptr<IRtcConnection> conn  = service->createRtcConnection(ccfg);
    if (!conn) {
        say("FAIL sdk-init");
        service->release();
        return 4;
    }
    ConnectionObserver cobs;
    UserObserver       uobs;
    EncodedObserver    eobs;
    conn->registerObserver(&cobs);
    conn->getLocalUser()->registerLocalUserObserver(&uobs);

    if (!mode.empty()) {
        EncryptionConfig ecfg;
        std::string      m = mode;
        for (auto &c : m)
            c = char(toupper((unsigned char) c));
        ecfg.encryptionMode = m == "AES_128_GCM2" ? AES_128_GCM2 : m == "AES_128_GCM" ? AES_128_GCM : m == "AES_256_GCM" ? AES_256_GCM : AES_256_GCM2;
        ecfg.encryptionKey  = key.c_str();
        auto salt           = base64_decode(salt64);
        std::memcpy(ecfg.encryptionKdfSalt, salt.data(), std::min<size_t>(sizeof ecfg.encryptionKdfSalt, salt.size()));
        std::fill(salt.begin(), salt.end(), 0);
        r = conn->enableEncryption(true, ecfg);
        std::memset(ecfg.encryptionKdfSalt, 0, sizeof ecfg.encryptionKdfSalt);
        if (r != 0) {
            say("enableEncryption -> %d", r);
            fail(8, "encryption");
        }
    }

    conn->getLocalUser()->registerVideoEncodedFrameObserver(&eobs);
    VideoSubscriptionOptions so;
    so.type             = VIDEO_STREAM_HIGH;
    so.encodedFrameOnly = true;
    if (!g_fail) {
        r = conn->getLocalUser()->subscribeVideo(g_printer.c_str(), so);
        if (r != 0)
            say("subscribeVideo -> %d", r);
        r = conn->connect(token.c_str(), channel.c_str(), our_uid.c_str());
        say("joining (connect -> %d)", r);
        if (r != 0)
            fail(5, "connect");
    }
    wipe(key);
    wipe(token);
    wipe(salt64);

    // Watch: no first frame in time, the printer gone, the stream stalled.
    double last_tick = secs_now();
    long   last_frames = 0;
    while (!g_stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        double now = secs_now();
        double first, last;
        {
            std::lock_guard<std::mutex> g(S.m);
            first = S.first;
            last  = S.last;
        }
        if (first < 0 && now > first_frame_timeout) {
            say("no video after %d s", first_frame_timeout);
            fail(6, "no-video");
        } else if (first >= 0 && now - last > 15) {
            double left = cobs.m_printer_left;
            say("no video for %.0f s", now - last);
            fail(left >= 0 ? 7 : 6, left >= 0 ? "printer-left" : "no-video");
        }
        if (now - last_tick >= 10) {
            std::lock_guard<std::mutex> g(S.m);
            say("frames %ld (+%.1f fps), %dx%d, %ld key, %.0f kbps", S.frames, (S.frames - last_frames) / (now - last_tick), S.w, S.h,
                S.keyframes, S.first >= 0 && now > S.first ? S.bytes * 8 / (now - S.first) / 1000 : 0.0);
            last_frames = S.frames;
            last_tick   = now;
        }
    }

    conn->getLocalUser()->unregisterVideoEncodedFrameObserver(&eobs);
    conn->getLocalUser()->unregisterLocalUserObserver(&uobs);
    r = conn->disconnect();
    say("leaving (disconnect -> %d)", r);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    conn->unregisterObserver(&cobs);
    uobs.track = nullptr;
    conn       = nullptr;
    service->release();
    remove_api_logs();
    if (g_out >= 0)
        ::close(g_out);
    {
        std::lock_guard<std::mutex> g(S.m);
        say("done: %ld frames, %dx%d", S.frames, S.w, S.h);
    }
    if (g_fail) {
        say("FAIL %s", g_fail_reason);
        return g_fail;
    }
    return 0;
}
