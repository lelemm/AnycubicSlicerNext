#include "McpModel.hpp"
#include "McpServer.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "libslic3r/Geometry.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>

#include <cmath>

namespace Slic3r { namespace GUI { namespace MCP {

namespace fs = boost::filesystem;

Plater &plater()
{
    Plater *p = wxGetApp().plater();
    if (!p) throw ToolError("The 3D editor is not ready yet.");
    return *p;
}

double round_to(double v, int decimals)
{
    const double f = std::pow(10.0, decimals);
    return std::round(v * f) / f;
}

json vec3_json(const Vec3d &v, int decimals) { return json::array({round_to(v.x(), decimals), round_to(v.y(), decimals), round_to(v.z(), decimals)}); }

ObjectRef find_object(int object_id)
{
    Model &model = plater().model();
    for (size_t i = 0; i < model.objects.size(); ++i)
        if ((int) model.objects[i]->id().id == object_id) return {int(i), model.objects[i]};
    std::string ids;
    for (size_t i = 0; i < model.objects.size() && i < 50; ++i)
        ids += (i ? ", " : "") + std::to_string(model.objects[i]->id().id) + " (" + model.objects[i]->name + ")";
    if (model.objects.empty()) throw ToolError("Object " + std::to_string(object_id) + " not found: the project has no objects.");
    throw ToolError("Object " + std::to_string(object_id) + " not found. Existing object_id values: " + ids + ". Call list_objects for details.");
}

ObjectRef find_object_arg(const json &args, const char *key) { return find_object(arg_int(args, key)); }

int plate_of_instance(int obj_idx, int inst_idx) { return plater().get_partplate_list().find_instance(obj_idx, inst_idx); }

int resolve_plate(const json &args, const char *key)
{
    PartPlateList &list  = plater().get_partplate_list();
    int            plate = arg_int(args, key, -1);
    if (plate == -1) return list.get_curr_plate_index();
    if (plate < 0 || plate >= list.get_plate_count())
        throw ToolError("Plate " + std::to_string(plate) + " does not exist. Valid plates: 0.." + std::to_string(list.get_plate_count() - 1) +
                        " (or -1 for the current plate).");
    return plate;
}

static const char *volume_type_name(ModelVolumeType t)
{
    switch (t) {
    case ModelVolumeType::MODEL_PART: return "part";
    case ModelVolumeType::NEGATIVE_VOLUME: return "negative_volume";
    case ModelVolumeType::PARAMETER_MODIFIER: return "modifier";
    case ModelVolumeType::SUPPORT_BLOCKER: return "support_blocker";
    case ModelVolumeType::SUPPORT_ENFORCER: return "support_enforcer";
    default: return "other";
    }
}

json mesh_health(const TriangleMeshStats &s)
{
    json j;
    j["manifold"]             = s.manifold();
    j["open_edges"]           = s.open_edges;
    j["shells"]               = s.number_of_parts;
    j["auto_repaired"]        = s.repaired();
    j["repaired_errors"]      = json{{"edges_fixed", s.repaired_errors.edges_fixed},
                                {"degenerate_facets", s.repaired_errors.degenerate_facets},
                                {"facets_removed", s.repaired_errors.facets_removed},
                                {"facets_reversed", s.repaired_errors.facets_reversed},
                                {"backwards_edges", s.repaired_errors.backwards_edges}};
    return j;
}

static double object_volume_mm3(const ModelObject &o, size_t inst_idx)
{
    // Same formula the app uses for a part's volume: mesh volume times |det| of the full transform.
    double total = 0;
    if (inst_idx >= o.instances.size()) return 0;
    const Transform3d inst = o.instances[inst_idx]->get_matrix();
    for (const ModelVolume *v : o.volumes) {
        if (!v->is_model_part()) continue;
        const Transform3d t = inst * v->get_matrix();
        total += v->mesh().stats().volume * std::fabs(t.matrix().block(0, 0, 3, 3).determinant());
    }
    return total;
}

static json config_json(const ModelConfig &cfg)
{
    json j = json::object();
    for (const std::string &k : cfg.keys()) j[k] = cfg.opt_serialize(k);
    return j;
}

json object_summary(int obj_idx)
{
    const ModelObject &o = *plater().model().objects[obj_idx];
    json               j;
    j["object_id"] = o.id().id;
    j["index"]     = obj_idx;
    j["name"]      = o.name;
    if (!o.instances.empty()) {
        const BoundingBoxf3 bb = o.instance_convex_hull_bounding_box(size_t(0));
        j["size_mm"]           = vec3_json(bb.size(), 2);
        j["volume_mm3"]        = round_to(object_volume_mm3(o, 0), 1);
        j["plate"]             = plate_of_instance(obj_idx, 0);
        j["printable"]         = o.instances[0]->printable;
    }
    j["instances"]      = o.instances.size();
    j["triangles"]      = o.facets_count();
    j["parts"]          = std::count_if(o.volumes.begin(), o.volumes.end(), [](const ModelVolume *v) { return v->is_model_part(); });
    j["modifiers"]      = std::count_if(o.volumes.begin(), o.volumes.end(), [](const ModelVolume *v) { return !v->is_model_part(); });
    j["filament"]       = o.config.has("extruder") ? o.config.extruder() : 1;
    j["setting_overrides"] = o.config.size() - (o.config.has("extruder") ? 1 : 0);
    const TriangleMeshStats stats = o.get_object_stl_stats();
    j["mesh_ok"]        = stats.manifold();
    return j;
}

json object_detail(int obj_idx)
{
    const ModelObject &o = *plater().model().objects[obj_idx];
    json               j = object_summary(obj_idx);
    j["source_file"]     = o.input_file;
    json insts           = json::array();
    for (size_t i = 0; i < o.instances.size(); ++i) {
        const ModelInstance *inst = o.instances[i];
        json                 ij;
        ij["instance"]            = i;
        ij["plate"]               = plate_of_instance(obj_idx, int(i));
        ij["position_mm"]         = vec3_json(inst->get_offset(), 3);
        Vec3d rot                 = inst->get_rotation() * 180.0 / M_PI;
        ij["rotation_deg"]        = vec3_json(rot, 2);
        ij["scale"]               = vec3_json(inst->get_scaling_factor(), 4);
        ij["mirror"]              = vec3_json(inst->get_mirror(), 0);
        ij["printable"]           = inst->printable;
        const BoundingBoxf3 bb    = o.instance_bounding_box(i);
        ij["bounding_box_mm"]     = json{{"min", vec3_json(bb.min, 2)}, {"max", vec3_json(bb.max, 2)}};
        insts.push_back(ij);
    }
    j["instance_list"] = insts;
    json vols          = json::array();
    for (size_t i = 0; i < o.volumes.size(); ++i) {
        const ModelVolume *v = o.volumes[i];
        json               vj;
        vj["volume_index"]   = i;
        vj["volume_id"]      = v->id().id;
        vj["name"]           = v->name;
        vj["type"]           = volume_type_name(v->type());
        vj["triangles"]      = v->mesh().facets_count();
        vj["filament"]       = v->extruder_id();
        vj["offset_mm"]      = vec3_json(v->get_offset(), 3);
        vj["size_mm"]        = vec3_json(v->mesh().bounding_box().size().cwiseProduct(v->get_scaling_factor().cwiseAbs()), 2);
        vj["setting_overrides"] = config_json(v->config);
        if (v->is_model_part()) vj["mesh_health"] = mesh_health(v->mesh().stats());
        if (v->is_model_part() && !v->supported_facets.empty())
            vj["support_paint"] = json{{"enforcer_triangles", v->supported_facets.get_facets(*v, EnforcerBlockerType::ENFORCER).indices.size()},
                                       {"blocker_triangles", v->supported_facets.get_facets(*v, EnforcerBlockerType::BLOCKER).indices.size()}};
        {
            const BoundingBoxf3 vb = o.instances.empty() ? BoundingBoxf3() : v->mesh().transformed_bounding_box(o.instances.front()->get_matrix() * v->get_matrix());
            if (vb.defined) vj["bounding_box_mm"] = json{{"min", vec3_json(vb.min, 2)}, {"max", vec3_json(vb.max, 2)}};
        }
        vols.push_back(vj);
    }
    j["volumes"]           = vols;
    json overrides         = config_json(o.config);
    j["object_settings"]   = overrides;
    json ranges            = json::array();
    for (const auto &r : o.layer_config_ranges)
        ranges.push_back(json{{"from_z_mm", r.first.first}, {"to_z_mm", r.first.second}, {"settings", config_json(r.second)}});
    j["height_range_settings"] = ranges;
    j["mesh_health"]           = mesh_health(o.get_object_stl_stats());
#ifndef _WIN32
    j["mesh_health"]["note"] = "The app's 'Fix model' repair is only available on Windows; on this system errors can be reported but not repaired here.";
#endif
    return j;
}

// ---------------------------------------------------------------------------------------------

static bool path_is_inside(const fs::path &child, const fs::path &parent)
{
    auto c = child.begin(), p = parent.begin();
    for (; p != parent.end(); ++p, ++c) {
        if (c == child.end()) return false;
        if (*p == ".") continue;
#ifdef _WIN32
        if (!boost::iequals(c->string(), p->string())) return false;
#else
        if (*c != *p) return false;
#endif
    }
    return true;
}

std::string resolve_allowed_path(const std::string &path_in, bool for_write, bool overwrite, const std::vector<std::string> &exts)
{
    const std::vector<std::string> dirs = Server::allowed_dirs();
    if (dirs.empty()) throw ToolError("No exchange folder is configured. Ask the user to add one in Preferences > AI assistant (MCP).");
    if (path_in.empty()) throw ToolError("Empty path.");
    if (path_in.find('\0') != std::string::npos) throw ToolError("Invalid path.");

    fs::path p = fs::path(path_in);
    if (p.is_relative()) p = fs::path(dirs.front()) / p;
    boost::system::error_code ec;
    fs::path canon = fs::weakly_canonical(p, ec); // resolves "..", "." and existing symlinks
    if (ec) throw ToolError("Cannot resolve path '" + path_in + "': " + ec.message());

    bool inside = false;
    for (const std::string &d : dirs) {
        fs::path dc = fs::weakly_canonical(fs::path(d), ec);
        if (!ec && path_is_inside(canon, dc) && canon != dc) inside = true;
    }
    std::string allowed_list;
    for (size_t i = 0; i < dirs.size(); ++i) allowed_list += (i ? ", " : "") + dirs[i];
    if (!inside)
        throw ToolError("Path '" + path_in + "' is outside the folders the user allowed for MCP file exchange (" + allowed_list +
                        "). Use a path inside one of them, or a plain file name to use the first one.");

    if (!exts.empty()) {
        std::string ext = boost::algorithm::to_lower_copy(canon.extension().string());
        if (std::find(exts.begin(), exts.end(), ext) == exts.end()) {
            std::string list;
            for (size_t i = 0; i < exts.size(); ++i) list += (i ? ", " : "") + exts[i];
            throw ToolError("Unsupported file extension '" + ext + "'. Allowed: " + list + ".");
        }
    }
    if (for_write) {
        if (fs::exists(canon) && !overwrite)
            throw ToolError("File '" + canon.string() + "' already exists. Pass overwrite=true to replace it, or choose another name.");
        fs::create_directories(canon.parent_path(), ec);
    } else {
        if (!fs::exists(canon)) throw ToolError("File '" + canon.string() + "' does not exist.");
        if (!fs::is_regular_file(canon)) throw ToolError("'" + canon.string() + "' is not a regular file.");
    }
    return canon.string();
}

}}} // namespace Slic3r::GUI::MCP
