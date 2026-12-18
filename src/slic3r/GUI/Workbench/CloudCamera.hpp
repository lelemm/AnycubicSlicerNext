#pragma once
// Cloud camera of the Workbench: live video of a cloud-connected Anycubic printer, in the same card and player as the
// LAN camera.
//
// How (tested against a real printer, see cloudcam/README.md):
//   1. The page asks camera/cloud_open {printer_id}. We check the sign-in, the helper program and Agora's SDK, then
//      send order 1001 ourselves (POST /work/operation/sendOrder {"order_id":1001,"printer_id":…,
//      "shengwang_rtc_support":true}); the reply's data.shengwang holds the Agora channel, token and media keys.
//      Those never reach the page: it gets a one-time stream path "cloudcam/<id>".
//   2. GET /<token>/cloudcam/<id> starts the helper (cloudcam/acnext_cloudcam.cpp, a separate program), hands it the
//      session on stdin, and streams its stdout (live FLV) as chunked video/x-flv. When the page closes the stream
//      the helper is told to leave (stdin closed, SIGTERM; SIGKILL after 3 s). No stop order exists: the printer
//      stops publishing 30 s after its last viewer left.
//   3. camera/cloud_status?id= tells the page why a stream ended (helper's reason word, or "crashed").
//
// Agora's SDK is proprietary and may not be combined with this AGPLv3 program, so it is neither shipped nor linked:
// after the user agreed in the page (camera/sdk_install), the SDK zip is downloaded from Agora's own server, checked
// against a fixed SHA-256, and five libraries are unpacked to <datadir>/workbench/agora/<version>/. Everything the
// SDK writes at run time goes to <datadir>/workbench/agora/run/. Deleting <datadir>/workbench/agora removes it all.
//
// Tests (ACNEXT_NET_LOOPBACK=1 only): ACNEXT_CLOUDCAM_HELPER (another helper program, e.g. the fake one in
// web/workbench/mock), ACNEXT_AGORA_SDK_URL / ACNEXT_AGORA_SDK_SHA256 / ACNEXT_AGORA_SDK_SIZE (a mock SDK zip).

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r { namespace GUI { namespace Workbench {

class CloudAccount;
struct HttpResponse;

class CloudCamera : public std::enable_shared_from_this<CloudCamera>
{
public:
    explicit CloudCamera(std::shared_ptr<CloudAccount> account);
    ~CloudCamera();

    // Bridge resources of module "camera" (network thread): cloud_state, sdk_install, cloud_open, cloud_status,
    // cloud_close.
    nlohmann::json api(const std::string &res, const nlohmann::json &args, int &code);

    // GET /<token>/cloudcam/<id>: fills `out` with the helper's stream, or an error response.
    void stream(const std::string &id, HttpResponse &out);

    // Stops every helper and a running download (app exit).
    void shutdown();

private:
    struct Stream
    {
        std::string                           id;
        long long                             printer_id{0};
        std::vector<std::string>              session; // 8 lines for the helper, wiped once handed over
        int                                   pid{-1};
        int                                   in_fd{-1};
        bool                                  reaped{false};
        bool                                  stop_requested{false};
        std::string                           state{"ready"}; // ready, starting, playing, ended, failed
        std::string                           reason;
        std::chrono::steady_clock::time_point created{std::chrono::steady_clock::now()};
    };

    nlohmann::json sdk_state() const;
    bool           sdk_ready() const;
    void           sdk_download();
    nlohmann::json open(long long printer_id, int &code);
    void           stop(const std::string &id);
    void           reader(std::shared_ptr<Stream> s, int err_fd);
    void           prune_locked();

    std::shared_ptr<CloudAccount>                  m_account;
    mutable std::mutex                             m_mutex;
    std::map<std::string, std::shared_ptr<Stream>> m_streams;
    // SDK download
    std::string       m_dl_state; // "", downloading, failed
    std::string       m_dl_error;
    double            m_dl_percent{0};
    std::thread       m_dl_thread;
    std::atomic<bool> m_quit{false};
};

}}} // namespace Slic3r::GUI::Workbench
