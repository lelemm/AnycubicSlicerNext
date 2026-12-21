// MCP tools: slicing, slicing results, G-code export.

#include "McpCore.hpp"
#include "McpHooks.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/Event.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

#include <boost/filesystem.hpp>
#include <boost/algorithm/string.hpp>
#include <map>
#include <set>
#include <thread>

namespace Slic3r { namespace GUI { namespace MCP {

namespace {
struct CompletionState
{
    std::mutex  mtx;
    long        generation = 0;
    int         plate      = -1;
    bool        success    = false;
    bool        cancelled  = false;
    std::string error;
};
CompletionState &completion()
{
    static CompletionState s;
    return s;
}
} // namespace

void on_process_completed(int plate_index, bool success, bool cancelled, const std::string &error_message)
{
    auto &s = completion();
    std::lock_guard<std::mutex> lk(s.mtx);
    ++s.generation;
    s.plate     = plate_index;
    s.success   = success;
    s.cancelled = cancelled;
    s.error     = error_message;
}

static const char *move_type_name(EMoveType t)
{
    switch (t) {
    case EMoveType::Retract: return "retract";
    case EMoveType::Unretract: return "unretract";
    case EMoveType::Seam: return "seam";
    case EMoveType::Tool_change: return "tool_change";
    case EMoveType::Color_change: return "color_change";
    case EMoveType::Pause_Print: return "pause";
    case EMoveType::Custom_GCode: return "custom_gcode";
    case EMoveType::Travel: return "travel";
    case EMoveType::Wipe: return "wipe";
    case EMoveType::Extrude: return "extrude";
    default: return "other";
    }
}

static json print_warnings(const Print &print)
{
    json list = json::array();
    auto add  = [&](const PrintStateBase::StateWithWarnings &st, const std::string &object) {
        for (const auto &w : st.warnings) {
            json e{{"level", w.level == PrintStateBase::WarningLevel::CRITICAL ? "critical" : "warning"}, {"message", w.message}};
            if (!object.empty()) e["object"] = object;
            list.push_back(e);
        }
    };
    for (int s = 0; s < (int) psCount; ++s) add(print.step_state_with_warnings(static_cast<PrintStep>(s)), "");
    for (const PrintObject *po : print.objects())
        for (int s = 0; s < (int) posCount; ++s)
            add(po->step_state_with_warnings(static_cast<PrintObjectStep>(s)), po->model_object() ? po->model_object()->name : "");
    return list;
}

// Builds the report of a sliced plate from the app's own results (GCodeProcessorResult and Print statistics).
json slice_report(int plate_idx, const std::set<std::string> &include, int layer_offset, int layer_limit)
{
    PartPlate *plate = plater().get_partplate_list().get_plate(plate_idx);
    if (!plate->is_slice_result_valid())
        throw ToolError("Plate " + std::to_string(plate_idx) + " has no valid slicing result (not sliced yet, or changed since). Call slice first.");
    GCodeProcessorResult *res   = plate->get_slice_result();
    Print                *print = plate->fff_print();
    if (!res || !print) throw ToolError("No slicing result available for plate " + std::to_string(plate_idx) + ".");
    std::lock_guard<std::mutex> lk(res->result_mutex);

    const auto &ps   = res->print_statistics;
    const auto &mode = ps.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)];
    // 2.5 keeps per-role / per-move / per-layer times only in the moves (each move carries its own time),
    // the preview (libvgcode) sums them the same way.
    const size_t                                 tm = static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal);
    std::map<ExtrusionRole, double>              roles_times;
    std::map<EMoveType, double>                  moves_times;
    std::map<unsigned int, double>               layer_time;
    std::map<unsigned int, float>                layer_z;
    for (const auto &m : res->moves) {
        const double t = m.time[tm];
        moves_times[m.type] += t;
        if (m.type == EMoveType::Extrude) {
            roles_times[m.extrusion_role] += t;
            auto z = layer_z.find(m.layer_id);
            if (z == layer_z.end() || m.position.z() > z->second) layer_z[m.layer_id] = m.position.z();
        }
        layer_time[m.layer_id] += t;
    }
    // layers = the ones with extrusions (as the preview's layer slider)
    std::vector<std::pair<unsigned int, float>> layers_z(layer_z.begin(), layer_z.end());
    json        r;
    r["plate"]                 = plate_idx;
    r["estimated_time_s"]      = round_to(mode.time, 1);
    r["estimated_time"]        = get_time_dhms(mode.time);
    r["prepare_time_s"]        = round_to(mode.prepare_time, 1);
    r["layer_count"]           = layers_z.size();
    const PrintStatistics &pst = print->print_statistics();
    r["totals"] = json{{"filament_m", round_to(pst.total_used_filament / 1000.0, 3)},
                       {"filament_g", round_to(pst.total_weight, 2)},
                       {"cost", round_to(pst.total_cost, 2)},
                       {"filament_changes", pst.total_toolchanges},
                       {"wipe_tower_filament_m", round_to(pst.total_wipe_tower_filament / 1000.0, 3)},
                       {"note", "As computed by the app's G-code export; cost uses the filament presets' price per kg (0 if not set)."}};

    json fil = json::array();
    for (const auto &kv : ps.total_volumes_per_extruder) {
        const size_t id = kv.first;
        const double d  = id < res->filament_diameters.size() ? res->filament_diameters[id] : 1.75;
        const double rho = id < res->filament_densities.size() ? res->filament_densities[id] : 0.0;
        const double cost_kg = id < res->filament_costs.size() ? res->filament_costs[id] : 0.0;
        auto split = [&](const std::map<size_t, double> &m) {
            auto it = m.find(id);
            const double v = it == m.end() ? 0.0 : it->second;
            return json{{"m", round_to(v / (M_PI * 0.25 * d * d) / 1000.0, 3)}, {"g", round_to(v * rho * 0.001, 2)}};
        };
        const double weight = kv.second * rho * 0.001;
        json e;
        e["filament"]   = id + 1;
        e["total"]      = split(ps.total_volumes_per_extruder);
        e["model"]      = split(ps.model_volumes_per_extruder);
        e["support"]    = split(ps.support_volumes_per_extruder);
        e["wipe_tower"] = split(ps.wipe_tower_volumes_per_extruder);
        e["flush"]      = split(ps.flush_per_filament);
        e["cost"]       = round_to(weight * cost_kg * 0.001, 2);
        e["diameter_mm"] = d;
        e["density_g_cm3"] = rho;
        fil.push_back(e);
    }
    r["filaments"] = fil;

    if (include.count("time_by_feature")) {
        json roles = json::array();
        for (const auto &rt : roles_times) {
            json e{{"feature", ExtrusionEntity::role_to_string(rt.first)}, {"time_s", round_to(rt.second, 1)},
                   {"percent", mode.time > 0 ? round_to(100.0 * rt.second / mode.time, 1) : 0.0}};
            auto u = ps.used_filaments_per_role.find(rt.first);
            if (u != ps.used_filaments_per_role.end()) {
                e["filament_m"] = round_to(u->second.first, 3);
                e["filament_g"] = round_to(u->second.second, 2);
            }
            roles.push_back(e);
        }
        r["time_by_feature"] = roles;
    }
    if (include.count("time_by_move")) {
        json moves = json::array();
        for (const auto &mt : moves_times)
            moves.push_back(json{{"move", move_type_name(mt.first)}, {"time_s", round_to(mt.second, 1)}});
        r["time_by_move"] = moves;
    }
    if (include.count("objects")) {
        json objs = json::array();
        for (const PrintObject *po : print->objects())
            objs.push_back(json{{"object", po->model_object() ? po->model_object()->name : ""},
                                {"object_id", po->model_object() ? (int) po->model_object()->id().id : -1},
                                {"layers", po->layer_count()},
                                {"support_layers", po->support_layer_count()}});
        r["objects"] = objs;
    }
    if (include.count("layers")) {
        // Layers with extrusions, in order; time = every move of that layer (travels included), from the estimator.
        const int   n       = (int) layers_z.size();
        json        layers  = json::array();
        for (int i = std::max(0, layer_offset); i < n && (int) layers.size() < layer_limit; ++i) {
            json e{{"layer", i + 1}, {"time_s", round_to(layer_time[layers_z[i].first], 2)}, {"z_mm", round_to(layers_z[i].second, 3)}};
            layers.push_back(e);
        }
        r["layers"] = layers;
        if (layer_offset + (int) layers.size() < n) r["layers_next_offset"] = layer_offset + (int) layers.size();
    }
    // Warnings and errors the app reported for this plate.
    json warnings = json::array();
    for (const auto &w : res->warnings) {
        json e{{"level", w.level >= 2 ? "error" : (w.level == 1 ? "warning" : "tip")}, {"code", w.msg}};
        if (!w.error_code.empty()) e["error_code"] = w.error_code;
        if (!w.params.empty()) e["params"] = w.params;
        warnings.push_back(e);
    }
    for (auto &w : print_warnings(*print)) warnings.push_back(w);
    if (res->conflict_result)
        warnings.push_back(json{{"level", "error"},
                                {"message", "Toolpath conflict between '" + res->conflict_result->_objName1 + "' and '" + res->conflict_result->_objName2 + "'"},
                                {"height_mm", res->conflict_result->_height}});
    if (res->toolpath_outside) warnings.push_back(json{{"level", "error"}, {"message", "Toolpaths go outside the printable area."}});
    r["warnings"] = warnings;
    return r;
}

static std::set<std::string> include_arg(const json &args)
{
    std::set<std::string> inc;
    if (args.contains("include") && args["include"].is_array())
        for (auto &v : args["include"])
            if (v.is_string()) inc.insert(v.get<std::string>());
    static const std::set<std::string> valid = {"time_by_feature", "time_by_move", "objects", "layers"};
    for (auto &s : inc)
        if (!valid.count(s)) throw ToolError("Unknown include '" + s + "'. Valid: time_by_feature, time_by_move, objects, layers.");
    return inc;
}

// ---------------------------------------------------------------------------------------------

static ToolOutput slice(const json &args, CallContext &ctx)
{
    const bool all       = arg_bool(args, "all_plates", false);
    const int  timeout_s = std::clamp(arg_int(args, "timeout_s", 900), 10, 7200);
    std::set<std::string> include = include_arg(args);

    long gen0;
    {
        std::lock_guard<std::mutex> lk(completion().mtx);
        gen0 = completion().generation;
    }
    std::vector<int> targets = run_on_ui([&]() {
        Plater &p = plater();
        if (p.model().objects.empty()) throw ToolError("The project has no objects to slice.");
        PartPlateList   &list = p.get_partplate_list();
        std::vector<int> t;
        if (all) {
            for (int i = 0; i < list.get_plate_count(); ++i)
                if (list.get_plate(i)->has_printable_instances()) t.push_back(i);
            if (t.empty()) throw ToolError("No plate has printable objects.");
        } else {
            int idx = resolve_plate(args);
            if (!list.get_plate(idx)->has_printable_instances()) throw ToolError("Plate " + std::to_string(idx) + " has no printable objects.");
            t.push_back(idx);
            if (idx != list.get_curr_plate_index()) p.select_plate(idx);
        }
        // Same as the Slice button (MainFrame: exit gizmo, update, post the slice event, show Preview).
        p.exit_gizmo();
        p.update(true, true);
        wxPostEvent(&p, SimpleEvent(all ? EVT_GLTOOLBAR_SLICE_ALL : EVT_GLTOOLBAR_SLICE_PLATE));
        if (MainFrame *mf = wxGetApp().mainframe; mf && mf->m_tabpanel) mf->m_tabpanel->SelectPageByName(TAB_ID_PREVIEW);
        return t;
    });

    const auto start    = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::seconds(timeout_s);
    auto       idle_since = std::chrono::steady_clock::time_point();
    ctx.report(0, 100, "Slicing started");
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        ctx.check_cancelled();
        {
            std::lock_guard<std::mutex> lk(completion().mtx);
            auto &c = completion();
            if (c.generation > gen0 && !c.success) {
                if (c.cancelled) throw ToolError("Slicing was cancelled in the app.");
                throw ToolError("Slicing failed: " + (c.error.empty() ? std::string("unknown error") : c.error), json{{"plate", c.plate}});
            }
        }
        struct Poll { bool slicing; int valid; double percent; std::string validation; };
        Poll st = run_on_ui([&]() {
            Poll           s{plater().is_background_process_slicing(), 0, 0, {}};
            PartPlateList &list = plater().get_partplate_list();
            double         sum  = 0;
            for (int t : targets) {
                PartPlate *pl = list.get_plate(t);
                if (pl->is_slice_result_valid()) {
                    ++s.valid;
                    sum += 100;
                } else
                    sum += std::clamp<double>(pl->get_slicing_percent(), 0, 99);
            }
            s.percent = sum / targets.size();
            if (!s.slicing && s.valid < (int) targets.size()) {
                // Not slicing and not done: ask the app's validation why (objects outside the bed, ...).
                StringObjectException e = list.get_current_fff_print().validate();
                s.validation            = e.string;
            }
            return s;
        });
        ctx.report(std::floor(st.percent), 100, "Slicing");
        const auto now = std::chrono::steady_clock::now();
        if (!st.slicing && st.valid == (int) targets.size() && now - start > std::chrono::milliseconds(600)) break;
        if (!st.slicing && st.valid < (int) targets.size()) {
            if (idle_since == std::chrono::steady_clock::time_point()) idle_since = now;
            if (!st.validation.empty() && now - idle_since > std::chrono::seconds(2))
                throw ToolError("Slicing did not run. The app reports: " + st.validation);
            if (now - idle_since > std::chrono::seconds(all ? 20 : 8))
                throw ToolError("Slicing did not start or stopped without a result. Check the app window for a message.");
        } else
            idle_since = std::chrono::steady_clock::time_point();
        if (now > deadline) throw ToolError("Slicing is still running after " + std::to_string(timeout_s) + " s; call get_slice_result later.");
    }
    ctx.report(100, 100, "Sliced");

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        json r;
        json plates = json::array();
        for (int t : targets) plates.push_back(slice_report(t, include, 0, 200));
        r["plates"]  = plates;
        r["elapsed_s"] = round_to(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 1);
        return r;
    }, 60000);
    return o;
}

static ToolOutput get_slice_result(const json &args, CallContext &)
{
    std::set<std::string> include = include_arg(args);
    const int offset = std::max(0, arg_int(args, "layer_offset", 0));
    const int limit  = std::clamp(arg_int(args, "layer_limit", 200), 1, 2000);
    ToolOutput o;
    o.structured = run_on_ui([&]() { return slice_report(resolve_plate(args), include, offset, limit); }, 60000);
    return o;
}

static ToolOutput export_gcode(const json &args, CallContext &ctx)
{
    const bool        overwrite = arg_bool(args, "overwrite", false);
    const std::string path      = resolve_allowed_path(arg_string(args, "path"), true, overwrite, {".gcode"});
    namespace fs                = boost::filesystem;
    run_on_ui([&]() {
        int        idx   = resolve_plate(args);
        PartPlate *plate = plater().get_partplate_list().get_plate(idx);
        if (!plate->is_slice_result_valid()) throw ToolError("Plate " + std::to_string(idx) + " is not sliced (or changed since). Call slice first.");
        if (plater().is_export_gcode_scheduled()) throw ToolError("Another export is running in the app.");
        if (idx != plater().get_partplate_list().get_curr_plate_index()) plater().select_plate(idx);
        boost::system::error_code ec;
        if (overwrite) fs::remove(path, ec);
        plater().mcp_export_gcode(path);
    });
    // The app copies the sliced G-code (running post-processing scripts, if configured) in the background.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(300);
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        ctx.check_cancelled();
        bool scheduled = run_on_ui([]() { return plater().is_export_gcode_scheduled(); });
        if (!scheduled && fs::exists(path)) break;
        if (!scheduled && !fs::exists(path)) {
            std::lock_guard<std::mutex> lk(completion().mtx);
            if (!completion().success && !completion().error.empty()) throw ToolError("Export failed: " + completion().error);
        }
        if (std::chrono::steady_clock::now() > deadline) throw ToolError("The export did not finish within 300 s.");
    }
    ToolOutput o;
    o.structured = json{{"path", path}, {"size_bytes", (long long) fs::file_size(path)}};
    o.text       = "G-code written to " + path;
    return o;
}


// ---------------------------------------------------------------------------------------------
// inspect_toolpaths: questions agents answered by parsing exported G-code (tool changes per layer, prime tower
// extent, peak volumetric flow, retraction on travels, supports inside a cavity), answered from the app's own
// processed moves (GCodeProcessorResult) instead.

namespace {
constexpr double MIN_FLOW_SEGMENT = 0.1; // mm

struct Box3
{
    Vec3d min = Vec3d::Constant(-1e30), max = Vec3d::Constant(1e30);
    bool  limited = false;
};

// Liang-Barsky: part [t0, t1] of segment a->b inside the box; false if none.
bool clip_segment(const Vec3d &a, const Vec3d &b, const Box3 &box, double &t0, double &t1)
{
    t0 = 0;
    t1 = 1;
    if (!box.limited) return true;
    const Vec3d d = b - a;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-12) {
            if (a[i] < box.min[i] || a[i] > box.max[i]) return false;
            continue;
        }
        double u0 = (box.min[i] - a[i]) / d[i], u1 = (box.max[i] - a[i]) / d[i];
        if (u0 > u1) std::swap(u0, u1);
        t0 = std::max(t0, u0);
        t1 = std::min(t1, u1);
        if (t0 > t1) return false;
    }
    return true;
}

struct FeatureStats
{
    double length = 0, volume = 0;
    std::set<unsigned int> layers;
    std::set<int> filaments;
    double z_min = 1e30, z_max = -1e30;
    BoundingBoxf bb;
    double max_rate = 0, max_actual_rate = 0, max_speed = 0, fan_min = 1e30, fan_max = -1e30, width_min = 1e30, width_max = 0;
    Vec3d  max_rate_at = Vec3d::Zero();
    unsigned int max_rate_layer = 0;
    std::vector<std::pair<float, float>> rates; // (volumetric rate, volume) for weighted percentiles
};

double weighted_percentile(std::vector<std::pair<float, float>> &v, double q)
{
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    double total = 0;
    for (auto &p : v) total += p.second;
    double acc = 0;
    for (auto &p : v) {
        acc += p.second;
        if (acc >= q * total) return p.first;
    }
    return v.back().first;
}
} // namespace

static ToolOutput inspect_toolpaths(const json &args, CallContext &)
{
    Box3 box;
    auto read3 = [&](const char *key, Vec3d &out) {
        if (!args.contains(key) || args[key].is_null()) return false;
        const json &a = args[key];
        if (!a.is_array() || a.size() != 3) throw ToolError(std::string("'") + key + "' must be [x, y, z] in mm.");
        for (int i = 0; i < 3; ++i) {
            if (!a[i].is_number()) throw ToolError(std::string("'") + key + "' must contain numbers.");
            out[i] = a[i].get<double>();
        }
        return true;
    };
    const bool has_min = read3("box_min_mm", box.min), has_max = read3("box_max_mm", box.max);
    if (has_min != has_max) throw ToolError("Give both box_min_mm and box_max_mm, or neither.");
    box.limited = has_min;
    if (args.contains("z_min_mm") && args["z_min_mm"].is_number()) { box.min.z() = std::max(box.min.z(), args["z_min_mm"].get<double>()); box.limited = true; }
    if (args.contains("z_max_mm") && args["z_max_mm"].is_number()) { box.max.z() = std::min(box.max.z(), args["z_max_mm"].get<double>()); box.limited = true; }
    if (box.limited && (box.max - box.min).minCoeff() < 0) throw ToolError("The region is empty (a max is below its min).");

    std::set<ExtrusionRole> roles_wanted;
    std::string             role_names;
    for (int r = erNone + 1; r < erMixed; ++r) role_names += (role_names.empty() ? "" : ", ") + ExtrusionEntity::role_to_string(ExtrusionRole(r));
    if (args.contains("features") && !args["features"].is_null()) {
        if (!args["features"].is_array()) throw ToolError("'features' must be a list of feature names.");
        for (auto &f : args["features"]) {
            if (!f.is_string()) throw ToolError("'features' must contain strings.");
            bool found = false;
            for (int r = erNone + 1; r < erMixed; ++r)
                if (boost::iequals(ExtrusionEntity::role_to_string(ExtrusionRole(r)), f.get<std::string>())) {
                    roles_wanted.insert(ExtrusionRole(r));
                    found = true;
                }
            if (!found) throw ToolError("Unknown feature '" + f.get<std::string>() + "'. Features: " + role_names + ".");
        }
    }
    const double min_travel = std::max(0.0, arg_double(args, "min_travel_mm", 2.0));
    const int    tc_limit   = std::clamp(arg_int(args, "tool_change_limit", 100), 0, 5000);

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        const int  plate_idx = resolve_plate(args);
        PartPlate *plate     = plater().get_partplate_list().get_plate(plate_idx);
        if (!plate->is_slice_result_valid())
            throw ToolError("Plate " + std::to_string(plate_idx) + " has no valid slicing result (not sliced yet, or changed since). Call slice first.");
        GCodeProcessorResult *res = plate->get_slice_result();
        if (!res) throw ToolError("No slicing result available for plate " + std::to_string(plate_idx) + ".");
        std::lock_guard<std::mutex> lk(res->result_mutex);
        const auto &moves = res->moves;

        // Layer numbering as in get_slice_result: layers that have extrusions, 1-based.
        std::map<unsigned int, float> layer_z;
        for (const auto &m : moves)
            if (m.type == EMoveType::Extrude) {
                auto it = layer_z.find(m.layer_id);
                if (it == layer_z.end() || m.position.z() > it->second) layer_z[m.layer_id] = m.position.z();
            }
        std::map<unsigned int, int> layer_no;
        {
            int n = 0;
            for (auto &kv : layer_z) layer_no[kv.first] = ++n;
        }
        auto layer_of = [&](unsigned int id) -> json {
            auto it = layer_no.lower_bound(id);
            return it == layer_no.end() ? json(nullptr) : json(it->second);
        };

        const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
        const ConfigOptionFloats *max_flow_opt = full.option<ConfigOptionFloats>("filament_max_volumetric_speed");
        auto flow_limit = [&](int fil) { return max_flow_opt && fil < (int) max_flow_opt->values.size() ? max_flow_opt->values[fil] : 0.0; };

        std::map<ExtrusionRole, FeatureStats> feats;
        std::map<int, std::pair<unsigned int, unsigned int>> filament_layers; // filament -> first/last layer id with extrusion
        json   tool_changes = json::array();
        int    tool_change_total = 0;
        int    current_filament  = -1;
        double peak_rate = 0;
        json   peak;
        std::map<int, int> over_limit; // filament -> extrusion moves above its max volumetric speed

        // Travels between two extrusions.
        struct Travel { double len = 0; bool retracted = false; bool lifted = false; Vec3d from, to; float z0 = 0; unsigned int layer = 0; ExtrusionRole before = erNone; };
        bool   seen_extrusion = false, in_travel = false, retracted = false;
        Travel cur;
        ExtrusionRole last_role = erNone;
        int    travels = 0, travels_retracted = 0, travels_lifted = 0;
        double travel_total = 0;
        std::vector<Travel> unretracted;

        for (size_t i = 1; i < moves.size(); ++i) {
            const auto &m  = moves[i];
            const Vec3d a  = moves[i - 1].position.cast<double>();
            const Vec3d b  = m.position.cast<double>();
            switch (m.type) {
            case EMoveType::Retract:
            case EMoveType::Wipe: retracted = true; break;
            case EMoveType::Unretract: retracted = false; break;
            case EMoveType::Tool_change: {
                ++tool_change_total;
                const int to = m.extruder_id;
                if ((int) tool_changes.size() < tc_limit) {
                    json e{{"layer", layer_of(m.layer_id)}, {"z_mm", round_to(m.print_z > 0 ? m.print_z : m.position.z(), 3)}, {"to_filament", to + 1}};
                    e["from_filament"] = current_filament < 0 ? json(nullptr) : json(current_filament + 1);
                    tool_changes.push_back(e);
                }
                current_filament = to;
                break;
            }
            case EMoveType::Travel:
                if (seen_extrusion) {
                    if (!in_travel) {
                        in_travel = true;
                        cur = Travel();
                        cur.from = a; cur.z0 = float(a.z()); cur.layer = m.layer_id; cur.before = last_role;
                    }
                    cur.len += (b - a).head<2>().norm();
                    cur.retracted |= retracted;
                    cur.lifted |= b.z() > cur.z0 + 0.01;
                    cur.to = b;
                }
                break;
            case EMoveType::Extrude: {
                if (in_travel) {
                    in_travel = false;
                    const bool in_z = !box.limited || (cur.z0 >= box.min.z() - 1e-6 && cur.z0 <= box.max.z() + 1e-6);
                    if (cur.len >= min_travel && in_z) {
                        ++travels;
                        travel_total += cur.len;
                        if (cur.retracted) ++travels_retracted;
                        else unretracted.push_back(cur);
                        if (cur.lifted) ++travels_lifted;
                    }
                }
                seen_extrusion = true;
                last_role      = m.extrusion_role;
                auto fl = filament_layers.emplace(m.extruder_id, std::make_pair(m.layer_id, m.layer_id)).first;
                fl->second.first  = std::min(fl->second.first, m.layer_id);
                fl->second.second = std::max(fl->second.second, m.layer_id);
                if (!roles_wanted.empty() && !roles_wanted.count(m.extrusion_role)) break;
                double t0, t1;
                if (!clip_segment(a, b, box, t0, t1)) break;
                const double len = (b - a).norm() * (t1 - t0);
                if (len <= 0) break;
                const Vec3d  p0 = a + (b - a) * t0, p1 = a + (b - a) * t1;
                FeatureStats &f = feats[m.extrusion_role];
                const double vol = double(m.mm3_per_mm) * len;
                const double rate = m.volumetric_rate(), actual = m.actual_volumetric_rate();
                f.length += len;
                f.volume += vol;
                f.layers.insert(m.layer_id);
                f.filaments.insert(m.extruder_id);
                f.z_min = std::min(f.z_min, std::min(p0.z(), p1.z()));
                f.z_max = std::max(f.z_max, std::max(p0.z(), p1.z()));
                f.bb.merge(Vec2d(p0.x(), p0.y()));
                f.bb.merge(Vec2d(p1.x(), p1.y()));
                // Maxima only over segments of at least MIN_FLOW_SEGMENT: the G-code rounds coordinates and E, so the
                // cross-section of a very short segment (e.g. 0.002 mm with E 0.00008) is far off and would make a false peak.
                const bool reliable = (b - a).norm() >= MIN_FLOW_SEGMENT;
                if (reliable && rate > f.max_rate) { f.max_rate = rate; f.max_rate_at = p1; f.max_rate_layer = m.layer_id; }
                if (reliable) f.max_actual_rate = std::max(f.max_actual_rate, double(actual));
                f.max_speed       = std::max(f.max_speed, double(m.feedrate));
                f.fan_min = std::min(f.fan_min, double(m.fan_speed));
                f.fan_max = std::max(f.fan_max, double(m.fan_speed));
                f.width_min = std::min(f.width_min, double(m.width));
                f.width_max = std::max(f.width_max, double(m.width));
                f.rates.emplace_back(rate, float(vol));
                if (reliable && rate > peak_rate) {
                    peak_rate = rate;
                    peak = json{{"mm3_per_s", round_to(rate, 2)}, {"feature", ExtrusionEntity::role_to_string(m.extrusion_role)},
                                {"filament", m.extruder_id + 1}, {"layer", layer_of(m.layer_id)}, {"at_mm", vec3_json(p1, 2)},
                                {"speed_mm_s", round_to(m.feedrate, 1)}, {"width_mm", round_to(m.width, 3)}, {"layer_height_mm", round_to(m.height, 3)}};
                }
                const double lim = flow_limit(m.extruder_id);
                if (reliable && lim > 0 && rate > lim + 1e-3) ++over_limit[m.extruder_id];
                break;
            }
            default: break;
            }
        }

        const auto &densities = res->filament_densities;
        json features = json::array();
        for (auto &kv : feats) {
            FeatureStats &f = kv.second;
            json e;
            e["feature"]    = ExtrusionEntity::role_to_string(kv.first);
            e["length_mm"]  = round_to(f.length, 1);
            e["volume_mm3"] = round_to(f.volume, 2);
            double grams = 0;
            if (f.filaments.size() == 1) {
                const int fil = *f.filaments.begin();
                if (fil < (int) densities.size()) grams = f.volume * densities[fil] * 0.001;
                e["filament_g"] = round_to(grams, 3);
            }
            json fl = json::array();
            for (int x : f.filaments) fl.push_back(x + 1);
            e["filaments"] = fl;
            e["layers"]    = f.layers.size();
            e["first_layer"] = layer_of(*f.layers.begin());
            e["last_layer"]  = layer_of(*f.layers.rbegin());
            e["z_range_mm"]  = json::array({round_to(f.z_min, 3), round_to(f.z_max, 3)});
            e["xy_extent_mm"] = json{{"min", json::array({round_to(f.bb.min.x(), 2), round_to(f.bb.min.y(), 2)})},
                                     {"max", json::array({round_to(f.bb.max.x(), 2), round_to(f.bb.max.y(), 2)})}};
            e["line_width_mm"] = json::array({round_to(f.width_min, 3), round_to(f.width_max, 3)});
            e["volumetric_flow_mm3_s"] = json{{"median", round_to(weighted_percentile(f.rates, 0.5), 2)},
                                              {"p95", round_to(weighted_percentile(f.rates, 0.95), 2)},
                                              {"max", round_to(f.max_rate, 2)},
                                              {"max_after_acceleration", round_to(f.max_actual_rate, 2)}};
            e["max_speed_mm_s"] = round_to(f.max_speed, 1);
            e["fan_percent"]    = json::array({round_to(f.fan_min, 0), round_to(f.fan_max, 0)});
            features.push_back(e);
        }

        json r;
        r["plate"]           = plate_idx;
        r["plate_origin_mm"] = vec3_json(plate->get_origin(), 2);
        r["coordinates"]     = "bed (scene) coordinates in mm, as in get_object; G-code X/Y = these minus plate_origin_mm";
        if (box.limited)
            r["region"] = json{{"min_mm", vec3_json(box.min.cwiseMax(Vec3d::Constant(-1e6)), 3)}, {"max_mm", vec3_json(box.max.cwiseMin(Vec3d::Constant(1e6)), 3)},
                               {"note", "Extrusions are clipped to the region: lengths and volumes count only the part inside it."}};
        r["features"] = features;
        if (features.empty())
            r["features_note"] = box.limited ? "No extrusion of the selected features inside the region." : "No extrusion of the selected features.";

        json fil_layers = json::array();
        for (auto &kv : filament_layers)
            fil_layers.push_back(json{{"filament", kv.first + 1}, {"first_layer", layer_of(kv.second.first)}, {"last_layer", layer_of(kv.second.second)}});
        json tc;
        tc["total"]  = tool_change_total;
        tc["note"]   = "Each entry is a tool / filament change command in the G-code; the first one loads the starting filament.";
        tc["list"]   = tool_changes;
        if (tool_change_total > (int) tool_changes.size()) tc["truncated"] = true;
        tc["filament_layers"] = fil_layers;
        r["tool_changes"] = tc;

        json flow;
        flow["peak"] = peak.is_null() ? json(nullptr) : peak;
        json limits = json::array();
        for (auto &kv : filament_layers) {
            json e{{"filament", kv.first + 1}, {"max_volumetric_speed_mm3_s", round_to(flow_limit(kv.first), 2)}};
            e["extrusion_moves_above_it"] = over_limit.count(kv.first) ? over_limit[kv.first] : 0;
            limits.push_back(e);
        }
        flow["filament_limits"] = limits;
        flow["note"] = "Volumetric flow = commanded speed x extrusion cross-section; 'max_after_acceleration' uses the speed the time "
                       "estimator reaches with the machine's acceleration limits. Peaks and counts ignore segments shorter than 0.1 mm, "
                       "whose cross-section the rounded G-code coordinates cannot give reliably.";
        r["flow"] = flow;

        std::sort(unretracted.begin(), unretracted.end(), [](const Travel &x, const Travel &y) { return x.len > y.len; });
        json longest = json::array();
        for (size_t i = 0; i < unretracted.size() && i < 5; ++i) {
            const Travel &t = unretracted[i];
            longest.push_back(json{{"length_mm", round_to(t.len, 2)}, {"from_mm", vec3_json(t.from, 2)}, {"to_mm", vec3_json(t.to, 2)},
                                   {"layer", layer_of(t.layer)}, {"after_feature", ExtrusionEntity::role_to_string(t.before)}});
        }
        r["travels"] = json{{"min_length_mm", min_travel},
                            {"count", travels},
                            {"total_mm", round_to(travel_total, 1)},
                            {"with_retraction", travels_retracted},
                            {"without_retraction", travels - travels_retracted},
                            {"with_z_hop", travels_lifted},
                            {"longest_without_retraction", longest},
                            {"note", "A travel is the movement between two extrusions; it counts as retracted when a retraction or a wipe "
                                     "happened before or during it. Only travels starting inside the z range (if given) are counted."}};
        return r;
    }, 120000);
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_slice_tools(Registry &r)
{
    {
        ToolDef t;
        t.name        = "slice";
        t.title       = "Slice";
        t.category    = "Slice and results";
        t.description = "Slices the current (or given) plate, or all plates, exactly like the Slice button, waits for the result "
                        "(sending progress notifications if you pass a progressToken) and returns the report: estimated print "
                        "time, layer count, filament use per filament in m and g (model / support / wipe tower / flush), cost, "
                        "and the app's warnings and errors. Use include for more detail. The app switches to the Preview tab.";
        t.input_schema = schema_object(
            json{{"plate", prop_int("Plate to slice (0-based, -1 = current; default current).", -1)},
                 {"all_plates", prop_bool("Slice every plate with printable objects.")},
                 {"include", prop_array("Extra report sections.", json{{"type", "string"}, {"enum", {"time_by_feature", "time_by_move", "objects", "layers"}}})},
                 {"timeout_s", prop_int("Give up waiting after this many seconds (default 900; slicing continues in the app).", 10, 7200)}});
        t.read_only    = false;
        t.idempotent   = true;
        t.long_running = true;
        t.changes_project = true;
        t.run          = slice;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_slice_result";
        t.title       = "Slicing result";
        t.category    = "Slice and results";
        t.description = "Report of the last valid slicing of a plate (see slice). Sections: always time, layers, filaments, totals "
                        "and warnings; optionally time_by_feature (outer wall, sparse infill, support, ...: time, %, m, g), "
                        "time_by_move (travel, retract, ...), objects (layer counts per object) and layers (per-layer time and "
                        "height, paginated). Fails if the plate is not sliced or was changed after slicing.";
        t.input_schema = schema_object(
            json{{"plate", prop_int("Plate (0-based, -1 = current).", -1)},
                 {"include", prop_array("Extra report sections.", json{{"type", "string"}, {"enum", {"time_by_feature", "time_by_move", "objects", "layers"}}})},
                 {"layer_offset", prop_int("First layer (0-based) for the layers section.", 0)},
                 {"layer_limit", prop_int("Maximum layers in the layers section (default 200).", 1, 2000)}});
        t.run = get_slice_result;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "inspect_toolpaths";
        t.title       = "Inspect the toolpaths";
        t.category    = "Slice and results";
        t.description = "Answers questions about the sliced toolpaths of a plate from the app's own processed G-code, without exporting "
                        "and parsing it: per feature (outer wall, support, support interface, prime tower, brim, ...) the extruded "
                        "length, volume, grams, layers, z range, XY extent, line widths, volumetric flow (median / p95 / max), speed "
                        "and fan range; every tool (filament) change with its layer and height, and the first/last layer of each "
                        "filament; the peak volumetric flow and how many moves exceed each filament's max volumetric speed; and the "
                        "travels between extrusions with / without retraction (longest unretracted ones listed). Limit it to a box "
                        "and/or z range (bed coordinates, as in get_object) and/or to some features - e.g. features [\"Support\", "
                        "\"Support interface\"] with a box around a socket shows whether supports were generated inside it.";
        t.input_schema = schema_object(
            json{{"plate", prop_int("Plate (0-based, -1 = current).", -1)},
                 {"features", prop_array("Only these features (names as in get_slice_result time_by_feature, e.g. 'Support', 'Prime tower', 'Outer wall').", json{{"type", "string"}})},
                 {"box_min_mm", prop_array("Region corner [x, y, z] (bed coordinates).", json{{"type", "number"}})},
                 {"box_max_mm", prop_array("Opposite region corner [x, y, z].", json{{"type", "number"}})},
                 {"z_min_mm", prop_number("Only from this height.")},
                 {"z_max_mm", prop_number("Only up to this height.")},
                 {"min_travel_mm", prop_number("Ignore travels shorter than this (default 2 mm).")},
                 {"tool_change_limit", prop_int("Maximum tool changes listed (default 100).", 0, 5000)}});
        t.run = inspect_toolpaths;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "export_gcode";
        t.title       = "Export G-code";
        t.category    = "Slice and results";
        t.description = "Writes the G-code of a sliced plate to a file in an exchange folder, like Export G-code (post-processing "
                        "scripts configured in the process preset run as usual). Nothing is sent to a printer.";
        t.input_schema = schema_object(json{{"path", prop_string("Output .gcode file inside an exchange folder (or a plain file name).")},
                                            {"plate", prop_int("Plate (0-based, -1 = current).", -1)},
                                            {"overwrite", prop_bool("Replace an existing file.")}},
                                       {"path"});
        t.read_only       = false;
        t.idempotent      = true;
        t.long_running    = true;
        t.changes_project = true;
        t.run             = export_gcode;
        r.add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
