#pragma once
// "Print" to an Anycubic cloud printer: the sliced plate is uploaded and started, exactly as the official client
// 2.0.0.7 does it (.ux-review/official/PRINT-SEND-FLOW.md §1 B-F, read from the binaries):
//   B  POST /v2/cloud_storage/lockStorageSpace   JSON {"is_temp_file":1,"size":<n>,"name":"<task>.gcode"}
//   C  PUT  <data.preSignUrl>                    raw bytes, no Content-Type, no XX-* headers, no token
//      (on failure: POST /v2/cloud_storage/unlockStorageSpace {"id":<lock>,"is_delete_cos":1})
//   D  POST /v2/profile/newUploadFile            JSON, six keys, origin_file_md5 = upper-case MD5
//   E  POST /work/index/getUploadStatus          form id=<fileId>; 1.5 s after the upload, then up to 3 retries
//                                                every 1.5 s; starts anyway when the parse is not done
//   F  POST /work/operation/sendOrder            form, keys sorted, upper-case percent-encoding, order_id=1
// Everything runs natively (worker thread); the page only chooses the printer and the options and sees progress.
// The token never leaves CloudAccount::request_headers() and nothing with it is logged.

#include <nlohmann/json.hpp>

#include <boost/filesystem/path.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r { namespace GUI { namespace Workbench {

class CloudAccount;

// One sliced plate waiting to be sent (made by the UI thread when the user clicks Print).
struct CloudJob
{
    std::string             id;            // random, identifies the job towards the page
    std::string             task_name;     // default task name (project / plate name)
    std::string             printer_model; // printer_model of the sliced preset (model-mismatch rule)
    boost::filesystem::path gcode;         // plain G-code of the plate (temp file, ours)
    boost::filesystem::path gcode_3mf;     // packaged .gcode.3mf from the existing export (empty if it failed)
    nlohmann::json          filaments = nlohmann::json::array(); // [{index (0-based), color [r,g,b], type}]
    std::string             temp_dir;      // removed with the job
};

// One entry of the ACE mapping (§8), in the order of the official serializer.
struct AmsEntry
{
    int         paint_index{0};
    int         ams_index{0};
    int         paint_color[3]{0, 0, 0};
    int         ams_color[3]{0, 0, 0};
    std::string material_type;
};

struct TaskSettings
{
    int ai_detect{0};
    int camera_timelapse{0};
    int auto_leveling{0};
    int vibration_compensation{0};
    int flow_calibration{0};
    int dry_mode{0};
    int drying_duration_min{480}; // official UI default "8H"
    int drying_target_temp{50};   // official UI default "50"
};

// Wire builders, exposed for tests and for the mock comparison.
namespace wire {
std::string percent_encode(const std::string &s);         // RFC 3986 unreserved kept, others %XX upper case
std::string lock_body(long long size, const std::string &name);
std::string unlock_body(long long lock_id);
std::string register_body(long long lock_id, const std::string &md5_upper);
std::string order_data(long long file_id, const TaskSettings &s);
std::string ams_info(const std::vector<AmsEntry> &map);
std::string order_form(long long printer_id, long long file_id, const TaskSettings &s, const std::vector<AmsEntry> &map);
} // namespace wire

// One signed JSON POST to the cloud REST API (same transport as the send sequence; logs the path and the reply code
// only). Returns the parsed reply object, or null; `http` / `error` describe the transport.
nlohmann::json cloud_post_json(CloudAccount &account, const std::string &path, const std::string &body, long &http, std::string &error);

class CloudPrint
{
public:
    // progress(json) is called on worker / network threads with {job_id, step, percent?, state, msg?, failed_step?}.
    CloudPrint(std::shared_ptr<CloudAccount> account, std::function<void(const nlohmann::json &)> progress,
               std::function<void()> job_changed);
    ~CloudPrint();

    // UI thread: a new sliced plate is ready (replaces an unsent one). Returns false while a send is running.
    bool set_job(std::shared_ptr<CloudJob> job);
    bool busy() const { return m_busy; }

    // Bridge resources of module "print" (network thread).
    nlohmann::json api(const std::string &res, const nlohmann::json &args, int &code);

private:
    void run(std::shared_ptr<CloudJob> job, long long printer_id, std::string task_name, bool use_3mf, TaskSettings s,
             std::vector<AmsEntry> ams);
    void report(const nlohmann::json &j);
    void drop_job_locked();

    std::shared_ptr<CloudAccount>                 m_account;
    std::function<void(const nlohmann::json &)>   m_progress;
    std::function<void()>                         m_job_changed;
    mutable std::mutex                            m_mutex;
    std::shared_ptr<CloudJob>                     m_job;
    nlohmann::json                                m_last = nlohmann::json::object();
    std::atomic<bool>                             m_busy{false};
    std::atomic<bool>                             m_quit{false};
    std::thread                                   m_thread;
};

}}} // namespace Slic3r::GUI::Workbench
