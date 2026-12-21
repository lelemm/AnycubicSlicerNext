// MCP tools added after real use showed what agents had to do by hand or offline: parts and modifiers inside an
// object (support blockers / enforcers, extra parts from files), several files as the parts of one object, the
// filament of a part, support painting by region, the plate (bed) type, filament colours and the prime tower
// position. Every change goes through the app's own functions; model changes take an undo snapshot.

#include "McpCore.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/PresetComboBoxes.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>

#include <cmath>
#include <regex>

namespace Slic3r { namespace GUI { namespace MCP {

// Mesh files a part or modifier can come from (STEP needs the app's interactive mesh settings, import it as an object).
static const std::vector<std::string> PART_EXTS = {".stl", ".obj", ".3mf", ".amf", ".ply"};

static const char *volume_type_name(ModelVolumeType t)
{
    switch (t) {
    case ModelVolumeType::MODEL_PART: return "part";
    case ModelVolumeType::NEGATIVE_VOLUME: return "negative_part";
    case ModelVolumeType::PARAMETER_MODIFIER: return "modifier";
    case ModelVolumeType::SUPPORT_BLOCKER: return "support_blocker";
    case ModelVolumeType::SUPPORT_ENFORCER: return "support_enforcer";
    default: return "other";
    }
}

static ModelVolumeType parse_volume_type(const std::string &s)
{
    if (s == "part") return ModelVolumeType::MODEL_PART;
    if (s == "negative_part") return ModelVolumeType::NEGATIVE_VOLUME;
    if (s == "modifier") return ModelVolumeType::PARAMETER_MODIFIER;
    if (s == "support_blocker") return ModelVolumeType::SUPPORT_BLOCKER;
    if (s == "support_enforcer") return ModelVolumeType::SUPPORT_ENFORCER;
    throw ToolError("type must be one of: part, negative_part, modifier, support_blocker, support_enforcer.");
}

// Optional [x, y, z] (or [x, y] when allow2) argument.
static std::optional<Vec3d> vec3_arg(const json &args, const char *key)
{
    if (!args.contains(key) || args[key].is_null()) return std::nullopt;
    const json &a = args[key];
    if (!a.is_array() || a.size() != 3) throw ToolError(std::string("'") + key + "' must be [x, y, z] in mm.");
    Vec3d v;
    for (int i = 0; i < 3; ++i) {
        if (!a[i].is_number()) throw ToolError(std::string("'") + key + "' must contain numbers.");
        v[i] = a[i].get<double>();
    }
    return v;
}

static std::vector<double> numbers_arg(const json &args, const char *key)
{
    std::vector<double> out;
    if (!args.contains(key) || args[key].is_null()) return out;
    if (!args[key].is_array()) throw ToolError(std::string("'") + key + "' must be a list of numbers.");
    for (auto &v : args[key]) {
        if (!v.is_number()) throw ToolError(std::string("'") + key + "' must contain numbers.");
        out.push_back(v.get<double>());
    }
    return out;
}

static int filament_count() { return (int) wxGetApp().preset_bundle->filament_presets.size(); }

static void check_filament(int filament, bool allow_zero = false)
{
    const int count = filament_count();
    if (filament < (allow_zero ? 0 : 1) || filament > count)
        throw ToolError("filament must be between " + std::string(allow_zero ? "0 (inherit the object's)" : "1") + " and " + std::to_string(count) +
                        " (the project has " + std::to_string(count) + " filaments; add filament slots in the app if more are needed).");
}

// Reads every mesh of a model file, merged, in the file's own coordinates (3MF build transforms applied).
static TriangleMesh read_mesh_file(const std::string &path)
{
    Model model;
    try {
        model = Model::read_from_file(path, nullptr, nullptr, LoadStrategy::LoadModel);
    } catch (const std::exception &e) {
        throw ToolError("Cannot read '" + path + "': " + e.what());
    }
    model.add_default_instances();
    TriangleMesh mesh = model.mesh();
    if (mesh.empty()) throw ToolError("'" + path + "' contains no mesh.");
    return mesh;
}

static BoundingBoxf3 volume_world_bbox(const ModelObject &o, const ModelVolume &v)
{
    return v.mesh().transformed_bounding_box(o.instances.front()->get_matrix() * v.get_matrix());
}

static json bbox_json(const BoundingBoxf3 &bb) { return json{{"min", vec3_json(bb.min, 2)}, {"max", vec3_json(bb.max, 2)}}; }

static int volume_index_of(const ModelObject &o, const ModelVolume *v)
{
    for (size_t i = 0; i < o.volumes.size(); ++i)
        if (o.volumes[i] == v) return int(i);
    return -1;
}

// Object-list item of a model volume (the list may order parts differently from ModelObject::volumes).
static wxDataViewItem list_item_of_volume(int obj_idx, int vol_idx)
{
    ObjectList *list = wxGetApp().obj_list();
    if (!list) return wxDataViewItem(nullptr);
    ObjectDataViewModel *m = list->GetModel();
    const ModelObject   &o = *plater().model().objects[obj_idx];
    for (int j = 0; j < (int) o.volumes.size(); ++j) {
        wxDataViewItem item = m->GetItemByVolumeId(obj_idx, j);
        if (item && m->get_real_volume_index_in_3d(obj_idx, j) == vol_idx) return item;
    }
    return wxDataViewItem(nullptr);
}

// ---------------------------------------------------------------------------------------------
// add_volume

static ToolOutput add_volume(const json &args, CallContext &)
{
    const ModelVolumeType type  = parse_volume_type(arg_string(args, "type"));
    const std::string     shape = arg_string(args, "shape", "");
    const std::string     path_arg = arg_string(args, "path", "");
    const std::string     placement = arg_string(args, "placement", "bed");
    if (shape.empty() == path_arg.empty()) throw ToolError("Give either 'shape' (box, cylinder, sphere) or 'path' (a mesh file in an exchange folder).");
    if (placement != "bed" && placement != "center") throw ToolError("placement must be 'bed' or 'center'.");
    const std::optional<Vec3d> center_arg = vec3_arg(args, "center_mm");
    if (!path_arg.empty() && center_arg) throw ToolError("center_mm is for shapes; a mesh file is placed by 'placement'.");

    TriangleMesh mesh;
    std::string  path, default_name;
    if (!path_arg.empty()) {
        path         = resolve_allowed_path(path_arg, false, false, PART_EXTS);
        mesh         = read_mesh_file(path); // off the UI thread
        default_name = boost::filesystem::path(path).filename().string();
    } else {
        const std::vector<double> size = numbers_arg(args, "size_mm");
        auto positive = [&](size_t n) {
            if (size.size() != n) return false;
            for (double v : size)
                if (!(v > 0.01 && v < 10000.)) return false;
            return true;
        };
        if (shape == "box") {
            if (!positive(3)) throw ToolError("A box needs size_mm = [x, y, z] (mm, each > 0.01).");
            mesh = TriangleMesh(its_make_cube(size[0], size[1], size[2]));
        } else if (shape == "cylinder") {
            if (!positive(2)) throw ToolError("A cylinder (vertical axis) needs size_mm = [diameter, height] (mm).");
            mesh = TriangleMesh(its_make_cylinder(0.5 * size[0], size[1], 2. * PI / 72.));
        } else if (shape == "sphere") {
            if (!positive(1)) throw ToolError("A sphere needs size_mm = [diameter] (mm).");
            mesh = TriangleMesh(its_make_sphere(0.5 * size[0], 2. * PI / 72.));
        } else
            throw ToolError("shape must be 'box', 'cylinder' or 'sphere'.");
        default_name = std::string(volume_type_name(type)) + "-" + shape;
    }
    // Centre the mesh on its bounding box: the volume transform then places that centre.
    const Vec3d mesh_center = mesh.bounding_box().center();
    mesh.translate(-mesh_center.cast<float>());

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        ModelObject &obj = *ref.object;
        if (obj.instances.empty()) throw ToolError("The object has no instance.");
        int filament = arg_int(args, "filament", 0);
        if (args.contains("filament") && type != ModelVolumeType::MODEL_PART && type != ModelVolumeType::PARAMETER_MODIFIER)
            throw ToolError("filament applies to parts and modifiers only.");
        if (filament != 0) check_filament(filament);

        const BoundingBoxf3 obj_bb = obj.instance_bounding_box(0);
        Vec3d world_center;
        if (!path.empty())
            world_center = placement == "bed" ? mesh_center : obj_bb.center();
        else
            world_center = center_arg ? *center_arg : obj_bb.center();

        Plater::TakeSnapshot snapshot(&plater(), std::string("MCP: add ") + volume_type_name(type));
        plater().exit_gizmo();
        const Transform3d inst_m = obj.instances.front()->get_matrix();
        ModelVolume *v = obj.add_volume(std::move(mesh), type, false);
        // World axis-aligned: undo the instance transform, then put the mesh centre at world_center.
        v->set_transformation(Geometry::Transformation(inst_m.inverse() * Geometry::translation_transform(world_center)));
        v->name = arg_string(args, "name", default_name);
        int extruder = 0;
        if (type == ModelVolumeType::MODEL_PART)
            extruder = filament != 0 ? filament : (obj.config.has("extruder") ? obj.config.opt_int("extruder") : 0);
        else if (type == ModelVolumeType::PARAMETER_MODIFIER)
            extruder = filament;
        v->config.set_key_value("extruder", new ConfigOptionInt(extruder));
        if (!path.empty())
            v->source.input_file = path;
        else
            v->source.is_from_builtin_objects = true;
        obj.invalidate_bounding_box();
        Slic3r::save_object_mesh(obj); // the app's crash backup, as when adding a part from the menu

        if (ObjectList *list = wxGetApp().obj_list()) {
            wxDataViewItemArray items = list->reorder_volumes_and_get_selection(ref.index, [v](const ModelVolume *mv) { return mv == v; });
            list->select_items(items);
            if (type == ModelVolumeType::MODEL_PART) plater().get_view3D_canvas3D()->update_instance_printable_state_for_object((size_t) ref.index);
            list->selection_changed();
            list->notify_instance_updated(ref.index);
        }
        plater().changed_object(ref.index);

        const ModelObject &after = *plater().model().objects[ref.index];
        json r;
        r["object_id"]      = after.id().id;
        r["volume_index"]   = volume_index_of(after, v);
        r["volume_id"]      = v->id().id;
        r["type"]           = volume_type_name(type);
        r["name"]           = v->name;
        r["triangles"]      = v->mesh().facets_count();
        r["bounding_box_mm"] = bbox_json(volume_world_bbox(after, *v));
        if (type == ModelVolumeType::MODEL_PART || type == ModelVolumeType::PARAMETER_MODIFIER) r["filament"] = extruder;
        r["coordinates"]    = "bed (scene) coordinates in mm, as in get_object; the volume follows every instance of the object";
        if (type == ModelVolumeType::SUPPORT_BLOCKER || type == ModelVolumeType::SUPPORT_ENFORCER)
            r["note"] = "Support blockers remove automatic supports inside the volume; enforcers add supports there (supports must be enabled). Slice to see the effect.";
        if (type == ModelVolumeType::PARAMETER_MODIFIER)
            r["note"] = "Set the modifier's own settings with set_settings (object_id + volume_index).";
        r["undo"] = std::string("Recorded in the undo history as 'MCP: add ") + volume_type_name(type) + "'.";
        return r;
    }, 120000);
    return o;
}

// ---------------------------------------------------------------------------------------------
// import_parts: several files as the parts of one new object

static ToolOutput import_parts(const json &args, CallContext &ctx)
{
    if (!args.contains("paths") || !args["paths"].is_array() || args["paths"].size() < 1)
        throw ToolError("'paths' must be a list of mesh files (inside an exchange folder).");
    if (args["paths"].size() > 64) throw ToolError("At most 64 parts per call.");
    const std::string placement = arg_string(args, "placement", "keep");
    if (placement != "keep" && placement != "free_spot") throw ToolError("placement must be 'keep' or 'free_spot'.");
    std::vector<int> filaments;
    if (args.contains("filaments") && !args["filaments"].is_null()) {
        if (!args["filaments"].is_array() || args["filaments"].size() != args["paths"].size())
            throw ToolError("'filaments' must have one entry per path (0 = the object's filament).");
        for (auto &f : args["filaments"]) {
            if (!f.is_number_integer()) throw ToolError("'filaments' must contain integers.");
            filaments.push_back(f.get<int>());
        }
    }
    struct Part { std::string path; std::string name; TriangleMesh mesh; };
    std::vector<Part> parts;
    for (auto &p : args["paths"]) {
        if (!p.is_string()) throw ToolError("'paths' must contain strings.");
        Part part;
        part.path = resolve_allowed_path(p.get<std::string>(), false, false, PART_EXTS);
        part.name = boost::filesystem::path(part.path).stem().string();
        part.mesh = read_mesh_file(part.path);
        parts.push_back(std::move(part));
        ctx.check_cancelled();
    }
    // Unique part names: they are how the new volumes are matched to their files below.
    for (size_t i = 0; i < parts.size(); ++i)
        for (size_t j = 0; j < i; ++j)
            if (parts[j].name == parts[i].name) parts[i].name += "_" + std::to_string(i + 1);

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        for (int f : filaments) check_filament(f, true);
        ObjectList *list = wxGetApp().obj_list();
        if (!list) throw ToolError("Object list not available.");
        Model &model  = plater().model();
        const size_t before = model.objects.size();
        const std::string name = arg_string(args, "name", parts.front().name);

        Plater::TakeSnapshot snapshot(&plater(), "MCP: import parts");
        plater().exit_gizmo();
        std::vector<std::pair<const TriangleMesh *, wxString>> meshes;
        for (const Part &p : parts) meshes.emplace_back(&p.mesh, from_u8(p.name));
        // The app's own "several meshes as one object" path: each part keeps its placement relative to the others;
        // center=false keeps the files' coordinates as bed coordinates (then drops the object onto the bed).
        list->load_mesh_object(meshes, from_u8(name), placement == "free_spot");
        if (model.objects.size() != before + 1) throw ToolError("The app did not create the object.");
        const int obj_idx = int(model.objects.size()) - 1;
        ModelObject &obj = *model.objects[obj_idx];
        for (ModelVolume *v : obj.volumes)
            for (size_t i = 0; i < parts.size(); ++i)
                if (v->name == parts[i].name) v->source.input_file = parts[i].path;

        // Filaments per part, like choosing them in the object list's filament column.
        json assigned = json::array();
        for (size_t i = 0; i < filaments.size(); ++i) {
            if (filaments[i] == 0) continue;
            for (size_t vi = 0; vi < obj.volumes.size(); ++vi) {
                if (obj.volumes[vi]->name != parts[i].name) continue;
                if (wxDataViewItem item = list_item_of_volume(obj_idx, int(vi))) {
                    list->select_item(item);
                    list->set_extruder_for_selected_items(filaments[i]);
                } else
                    obj.volumes[vi]->config.set_key_value("extruder", new ConfigOptionInt(filaments[i]));
                assigned.push_back(json{{"part", parts[i].name}, {"filament", filaments[i]}});
            }
        }
        plater().changed_object(obj_idx);

        json r = object_detail(obj_idx);
        json brief;
        brief["object_id"] = r["object_id"];
        brief["name"]      = r["name"];
        brief["instance"]  = r["instance_list"][0];
        json vols = json::array();
        for (size_t vi = 0; vi < obj.volumes.size(); ++vi) {
            const ModelVolume *v = obj.volumes[vi];
            vols.push_back(json{{"volume_index", vi}, {"name", v->name}, {"type", volume_type_name(v->type())}, {"filament", v->extruder_id()},
                                {"triangles", v->mesh().facets_count()}, {"bounding_box_mm", bbox_json(volume_world_bbox(obj, *v))}});
        }
        brief["parts"]     = vols;
        brief["placement"] = placement == "keep" ? "file coordinates kept as bed coordinates (object dropped onto the bed)"
                                                 : "parts keep their relative positions; the object was put on a free spot of the plate";
        if (!assigned.empty()) brief["filaments_assigned"] = assigned;
        brief["undo"] = "Recorded in the undo history as 'MCP: import parts'.";
        return brief;
    }, 120000);
    return o;
}

// ---------------------------------------------------------------------------------------------
// set_part_filament

static ToolOutput set_part_filament(const json &args, CallContext &)
{
    const int filament = arg_int(args, "filament");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref     = find_object_arg(args);
        const int vol_idx = arg_int(args, "volume_index");
        if (vol_idx < 0 || vol_idx >= (int) ref.object->volumes.size())
            throw ToolError("volume_index " + std::to_string(vol_idx) + " does not exist; the object has " + std::to_string(ref.object->volumes.size()) +
                            " volumes (see get_object).");
        ModelVolume *v = ref.object->volumes[vol_idx];
        if (v->type() != ModelVolumeType::MODEL_PART && v->type() != ModelVolumeType::PARAMETER_MODIFIER)
            throw ToolError("Only parts and modifiers have a filament; volume " + std::to_string(vol_idx) + " is a " + volume_type_name(v->type()) + ".");
        check_filament(filament, true);
        ObjectList *list = wxGetApp().obj_list();
        if (!list) throw ToolError("Object list not available.");
        const int old = v->config.has("extruder") ? v->config.opt_int("extruder") : 0;
        wxDataViewItem item = list_item_of_volume(ref.index, vol_idx);
        if (!item)
            throw ToolError("This volume has no row of its own in the object list (single-part object): use set_object_filament for the whole object.");
        list->select_item(item);
        list->set_extruder_for_selected_items(filament);
        const int now = v->config.has("extruder") ? v->config.opt_int("extruder") : 0;
        if (now != filament && !(filament == 0 && v->is_model_part())) throw ToolError("The app did not change the filament of this volume.");
        return json{{"object_id", ref.object->id().id}, {"volume_index", vol_idx}, {"name", v->name}, {"type", volume_type_name(v->type())},
                    {"old_filament", old}, {"new_filament", now}, {"effective_filament", v->extruder_id()},
                    {"note", "0 means the part follows the object's filament."},
                    {"undo", "Recorded in the undo history as 'Change Filaments'."}};
    });
    return o;
}

// ---------------------------------------------------------------------------------------------
// paint_supports

static EnforcerBlockerType parse_paint_state(const std::string &s)
{
    if (s == "blocker") return EnforcerBlockerType::BLOCKER;
    if (s == "enforcer") return EnforcerBlockerType::ENFORCER;
    if (s == "none") return EnforcerBlockerType::NONE;
    throw ToolError("state must be 'blocker', 'enforcer' or 'none' (erase).");
}

static json paint_counts(const ModelVolume &v)
{
    if (v.supported_facets.empty()) return json{{"enforcer_triangles", 0}, {"blocker_triangles", 0}};
    return json{{"enforcer_triangles", v.supported_facets.get_facets(v, EnforcerBlockerType::ENFORCER).indices.size()},
                {"blocker_triangles", v.supported_facets.get_facets(v, EnforcerBlockerType::BLOCKER).indices.size()}};
}

static ToolOutput paint_supports(const json &args, CallContext &)
{
    const EnforcerBlockerType state = parse_paint_state(arg_string(args, "state"));
    const std::string         rule  = arg_string(args, "select", "inside");
    if (rule != "inside" && rule != "centroid") throw ToolError("select must be 'inside' (all three corners in the box) or 'centroid'.");
    const std::optional<Vec3d> bmin = vec3_arg(args, "box_min_mm"), bmax = vec3_arg(args, "box_max_mm");
    if (bool(bmin) != bool(bmax)) throw ToolError("Give both box_min_mm and box_max_mm, or neither (whole object).");
    if (bmin && ((*bmax - *bmin).minCoeff() <= 0)) throw ToolError("box_max_mm must be greater than box_min_mm on every axis.");
    const bool   has_angle = args.contains("facing_down_within_deg") && !args["facing_down_within_deg"].is_null();
    const double angle     = arg_double(args, "facing_down_within_deg", 90.0);
    if (has_angle && (angle < 0 || angle > 180)) throw ToolError("facing_down_within_deg must be between 0 and 180.");
    if (!bmin && !has_angle && state != EnforcerBlockerType::NONE)
        throw ToolError("Limit the painting with a box (box_min_mm / box_max_mm) and/or facing_down_within_deg; painting a whole object "
                        "as blocker or enforcer is what the object's support settings already do. state 'none' without limits erases all support paint.");
    const bool dry_run = arg_bool(args, "dry_run", false);
    const double cos_limit = std::cos(angle * M_PI / 180.0);

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        ModelObject &obj = *ref.object;
        if (obj.instances.empty()) throw ToolError("The object has no instance.");
        std::vector<int> vols;
        if (args.contains("volume_index") && !args["volume_index"].is_null()) {
            int vi = arg_int(args, "volume_index");
            if (vi < 0 || vi >= (int) obj.volumes.size()) throw ToolError("volume_index out of range (see get_object).");
            if (!obj.volumes[vi]->is_model_part()) throw ToolError("Only model parts can be painted.");
            vols.push_back(vi);
        } else
            for (size_t i = 0; i < obj.volumes.size(); ++i)
                if (obj.volumes[i]->is_model_part()) vols.push_back(int(i));

        const Transform3d inst_m = obj.instances.front()->get_matrix();
        struct Sel { int vol; std::vector<int> facets; double area = 0; BoundingBoxf3 bb; };
        std::vector<Sel> sels;
        size_t total = 0;
        for (int vi : vols) {
            const ModelVolume          &v   = *obj.volumes[vi];
            const indexed_triangle_set &its = v.mesh().its;
            const Transform3d           t   = inst_m * v.get_matrix();
            Sel s{vi, {}, 0, {}};
            for (int f = 0; f < (int) its.indices.size(); ++f) {
                const auto  &tri = its.indices[f];
                const Vec3d a = t * its.vertices[tri[0]].cast<double>();
                const Vec3d b = t * its.vertices[tri[1]].cast<double>();
                const Vec3d c = t * its.vertices[tri[2]].cast<double>();
                if (bmin) {
                    auto in = [&](const Vec3d &p) { return (p.array() >= bmin->array()).all() && (p.array() <= bmax->array()).all(); };
                    if (rule == "inside" ? !(in(a) && in(b) && in(c)) : !in((a + b + c) / 3.0)) continue;
                }
                const Vec3d  n    = (b - a).cross(c - a);
                const double norm = n.norm();
                if (has_angle) {
                    if (norm <= 0) continue;
                    if (-n.z() / norm < cos_limit - 1e-9) continue; // angle between the normal and straight down
                }
                s.facets.push_back(f);
                s.area += 0.5 * norm;
                s.bb.merge(a); s.bb.merge(b); s.bb.merge(c);
            }
            total += s.facets.size();
            if (!s.facets.empty()) sels.push_back(std::move(s));
        }

        json per_volume = json::array();
        if (!dry_run && total > 0) {
            Plater::TakeSnapshot snapshot(&plater(), "MCP: paint supports");
            plater().exit_gizmo(); // an open paint gizmo would overwrite the data when it closes
            for (const Sel &s : sels) {
                ModelVolume     &v = *obj.volumes[s.vol];
                TriangleSelector selector(v.mesh());
                selector.deserialize(v.supported_facets.get_data(), true);
                for (int f : s.facets) selector.set_facet(f, state);
                v.supported_facets.set(selector);
            }
            if (ObjectList *list = wxGetApp().obj_list()) list->update_info_items(size_t(ref.index));
            plater().changed_object(ref.index);
        }
        for (const Sel &s : sels) {
            const ModelVolume &v = *obj.volumes[s.vol];
            json e{{"volume_index", s.vol}, {"name", v.name}, {"triangles_selected", s.facets.size()}, {"area_mm2", round_to(s.area, 2)},
                   {"bounding_box_mm", bbox_json(s.bb)}};
            if (!dry_run) e["paint_after"] = paint_counts(v);
            per_volume.push_back(e);
        }
        json r;
        r["object_id"]          = obj.id().id;
        r["state"]              = arg_string(args, "state");
        r["triangles_selected"] = total;
        r["volumes"]            = per_volume;
        r["dry_run"]            = dry_run;
        r["coordinates"]        = "bed (scene) coordinates in mm of the object's first instance, as in get_object";
        if (total == 0)
            r["note"] = "No triangle matched: check the box against get_object's bounding_box_mm (select 'inside' needs all three corners of a "
                        "triangle in the box; 'centroid' is looser).";
        else if (!dry_run)
            r["undo"] = "Recorded in the undo history as 'MCP: paint supports'. The paint is visible in the app's Support painting tool.";
        if (state == EnforcerBlockerType::ENFORCER) r["hint"] = "Enforcers only produce supports when supports are enabled (enable_support).";
        return r;
    }, 60000);
    return o;
}

// ---------------------------------------------------------------------------------------------
// set_bed_type

static ToolOutput set_bed_type(const json &args, CallContext &)
{
    const std::string wanted = arg_string(args, "bed_type");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        const ConfigOptionDef *def = print_config_def.get("curr_bed_type");
        std::vector<BedType>   supported = plater().sidebar().get_cur_combox_bed_types();
        auto name_of = [&](BedType bt) { return def->enum_values[size_t(bt) - 1]; };
        BedType bt = btCount;
        for (size_t i = 0; i < def->enum_values.size(); ++i)
            if (boost::iequals(def->enum_values[i], wanted) || (i < def->enum_labels.size() && boost::iequals(def->enum_labels[i], wanted)))
                bt = BedType(i + 1);
        std::string names;
        for (BedType s : supported) names += (names.empty() ? "" : ", ") + name_of(s);
        if (bt == btCount) throw ToolError("Unknown bed type '" + wanted + "'. The selected printer supports: " + names + ".");
        if (std::find(supported.begin(), supported.end(), bt) == supported.end())
            throw ToolError("The selected printer does not support '" + name_of(bt) + "'. Supported: " + names + ".");

        DynamicPrintConfig &proj = wxGetApp().preset_bundle->project_config;
        const BedType       old  = proj.opt_enum<BedType>("curr_bed_type");
        if (old != bt) plater().sidebar().set_bed_type_accord_combox(bt); // same as choosing it in the plate-type list
        const BedType now = proj.opt_enum<BedType>("curr_bed_type");
        if (now != bt) throw ToolError("The app did not switch the plate type.");

        json r;
        r["old"] = name_of(old);
        r["new"] = name_of(now);
        json sup = json::array();
        for (BedType s : supported) sup.push_back(name_of(s));
        r["supported"] = sup;
        // Bed temperatures the filaments ask for on this plate type.
        const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
        json temps = json::array();
        const ConfigOptionInts *first = full.option<ConfigOptionInts>(get_bed_temp_1st_layer_key(bt));
        const ConfigOptionInts *other = full.option<ConfigOptionInts>(get_bed_temp_key(bt));
        for (int i = 0; i < filament_count(); ++i)
            temps.push_back(json{{"filament", i + 1},
                                 {"first_layer_c", first && i < (int) first->values.size() ? json(first->values[i]) : json(nullptr)},
                                 {"other_layers_c", other && i < (int) other->values.size() ? json(other->values[i]) : json(nullptr)}});
        r["bed_temperatures"] = temps;
        r["temperature_keys"] = json::array({get_bed_temp_1st_layer_key(bt), get_bed_temp_key(bt)});
        json own = json::array();
        PartPlateList &plates = plater().get_partplate_list();
        for (int i = 0; i < plates.get_plate_count(); ++i)
            if (plates.get_plate(i)->get_bed_type() != btDefault) own.push_back(json{{"plate", i}, {"bed_type", name_of(plates.get_plate(i)->get_bed_type())}});
        if (!own.empty()) {
            r["plates_with_their_own_type"] = own;
            r["note"] = "These plates have their own plate type (plate settings) and do not follow this change.";
        }
        r["undo"] = "Like the plate-type list, this is a project setting outside the 3D undo history; call again with the old value to revert.";
        return r;
    });
    return o;
}

// ---------------------------------------------------------------------------------------------
// set_filament_color

static ToolOutput set_filament_color(const json &args, CallContext &)
{
    const int         filament = arg_int(args, "filament");
    const std::string color    = arg_string(args, "color");
    static const std::regex hex("^#[0-9A-Fa-f]{6}$");
    if (!std::regex_match(color, hex)) throw ToolError("color must be '#RRGGBB', e.g. '#8744B4'.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        check_filament(filament);
        auto &combos = plater().sidebar().combos_filament();
        if (filament > (int) combos.size()) throw ToolError("The filament list of the app has only " + std::to_string(combos.size()) + " entries.");
        DynamicPrintConfig        &proj   = wxGetApp().preset_bundle->project_config;
        const ConfigOptionStrings *colors = proj.option<ConfigOptionStrings>("filament_colour");
        const std::string old = colors && filament - 1 < (int) colors->values.size() ? colors->values[filament - 1] : std::string();
        const std::string upper = boost::to_upper_copy(color);
        // Same as picking the colour in the filament list: project config, colour swatch, 3D view, then the
        // flushing-volume recalculation the app does after a colour change.
        combos[filament - 1]->sync_colour_config({upper}, false);
        wxCommandEvent *evt = new wxCommandEvent(EVT_FILAMENT_COLOR_CHANGED);
        evt->SetInt(filament - 1);
        wxQueueEvent(&plater(), evt);
        colors = proj.option<ConfigOptionStrings>("filament_colour");
        const std::string now = colors && filament - 1 < (int) colors->values.size() ? colors->values[filament - 1] : std::string();
        if (!boost::iequals(now, upper)) throw ToolError("The app did not change the colour.");
        return json{{"filament", filament}, {"old", old}, {"new", now},
                    {"note", "Flushing volumes are recalculated for the new colour when that option is on in the app (as when picking the colour by hand)."},
                    {"undo", "Like picking a colour in the filament list, this is a project setting outside the 3D undo history; call again with the old value to revert."}};
    });
    return o;
}

// ---------------------------------------------------------------------------------------------
// set_prime_tower_position

static ToolOutput set_prime_tower_position(const json &args, CallContext &)
{
    if (!args.contains("x_mm") || !args["x_mm"].is_number() || !args.contains("y_mm") || !args["y_mm"].is_number())
        throw ToolError("Give x_mm and y_mm (front-left corner of the tower, in the plate's G-code coordinates).");
    const double x = args["x_mm"].get<double>(), y = args["y_mm"].get<double>();
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        const int   idx  = resolve_plate(args);
        const BoundingBoxf3 bed = plater().build_volume().bounding_volume();
        const Vec3d size = bed.size();
        if (x < 0 || y < 0 || x > size.x() || y > size.y())
            throw ToolError("The position must lie on the plate: x 0.." + std::to_string(int(size.x())) + ", y 0.." + std::to_string(int(size.y())) + " mm.");
        DynamicPrintConfig &proj = wxGetApp().preset_bundle->project_config;
        ConfigOptionFloats *ox = proj.option<ConfigOptionFloats>("wipe_tower_x", true);
        ConfigOptionFloats *oy = proj.option<ConfigOptionFloats>("wipe_tower_y", true);
        const double old_x = ox->get_at(idx), old_y = oy->get_at(idx);
        // Recorded like dragging the tower: the undo stack stores the tower position with the model.
        plater().take_snapshot("MCP: move prime tower");
        ConfigOptionFloat vx(x), vy(y);
        ox->set_at(&vx, idx, 0);
        oy->set_at(&vy, idx, 0);
        plater().get_partplate_list().get_plate(idx)->update_slice_result_valid_state(false);
        plater().update();
        plater().get_view3D_canvas3D()->reload_scene(true);
        json r{{"plate", idx}, {"old", json::array({round_to(old_x, 2), round_to(old_y, 2)})}, {"new", json::array({round_to(x, 2), round_to(y, 2)})},
               {"coordinates", "front-left corner of the tower in the plate's own (G-code) coordinates, mm"}};
        const DynamicPrintConfig full = wxGetApp().preset_bundle->full_config();
        if (const ConfigOptionBool *en = full.option<ConfigOptionBool>("enable_prime_tower"); en && !en->value)
            r["note"] = "The prime tower is disabled (enable_prime_tower = false); the position is kept for when it is enabled.";
        r["hint"]  = "After slicing, inspect_toolpaths shows the tower's real extent (feature 'Prime tower') next to the other extrusions.";
        r["undo"]  = "Recorded in the undo history as 'MCP: move prime tower'.";
        return r;
    });
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_edit_tools(Registry &r)
{
    auto add = [&r](ToolDef t) {
        t.read_only       = false;
        t.changes_project = true;
        r.add(std::move(t));
    };
    {
        ToolDef t;
        t.name        = "add_volume";
        t.title       = "Add a part, modifier or support blocker";
        t.category    = "Scene changes";
        t.description = "Adds a volume to an existing object, like the object list's Add part / Add modifier / Support blocker / "
                        "Support enforcer / Negative part commands: either a simple shape (box, cylinder with vertical axis, sphere) "
                        "of a given size centred at a point, or a mesh from a file in an exchange folder. Coordinates are bed (scene) "
                        "coordinates in mm, as reported by get_object. Typical uses: a support_blocker box inside a cavity or hole so "
                        "no support is generated there; a support_enforcer under a spot that needs support; a modifier with its own "
                        "settings (then set_settings with volume_index); a part from a file that was modelled in the same coordinates "
                        "as the object (placement 'bed'). Returns the new volume_index and its bounding box. Undoable.";
        t.input_schema = schema_object(
            json{{"object_id", prop_int("Object to add the volume to.")},
                 {"type", prop_enum("Kind of volume.", {"part", "negative_part", "modifier", "support_blocker", "support_enforcer"})},
                 {"shape", prop_enum("A generated shape (give size_mm).", {"box", "cylinder", "sphere"})},
                 {"size_mm", prop_array("box: [x, y, z]; cylinder: [diameter, height]; sphere: [diameter].", json{{"type", "number"}})},
                 {"center_mm", prop_array("Centre of the shape [x, y, z] in bed coordinates (default: centre of the object's bounding box).", json{{"type", "number"}})},
                 {"path", prop_string("Mesh file (STL, OBJ, 3MF, AMF, PLY) inside an exchange folder, instead of a shape.")},
                 {"placement", prop_enum("For a file: 'bed' (default) = the file's coordinates are bed coordinates; 'center' = centred on the object.", {"bed", "center"})},
                 {"name", prop_string("Name shown in the object list.")},
                 {"filament", prop_int("Filament (1-based) for a part or modifier; default: the object's.", 1)}},
            {"object_id", "type"});
        t.idempotent = false;
        t.run        = add_volume;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "import_parts";
        t.title       = "Import files as parts of one object";
        t.category    = "Scene changes";
        t.description = "Imports several mesh files (STL, OBJ, 3MF, AMF, PLY) from the exchange folders as the parts of ONE new object, "
                        "keeping their positions relative to each other (files exported in a common coordinate system stay "
                        "aligned), with an optional filament per part - e.g. a model split into a purple and a white part printed "
                        "as one object with a colour change. placement 'keep' (default) uses the files' coordinates as bed "
                        "coordinates; 'free_spot' moves the whole object to a free place on the plate. Undoable.";
        t.input_schema = schema_object(
            json{{"paths", prop_array("Mesh files, one per part.", json{{"type", "string"}})},
                 {"name", prop_string("Object name (default: the first file's name).")},
                 {"placement", prop_enum("'keep' (default) or 'free_spot'.", {"keep", "free_spot"})},
                 {"filaments", prop_array("Filament (1-based) per path, same order; 0 = the object's filament.", json{{"type", "integer"}})}},
            {"paths"});
        t.idempotent = false;
        t.run        = import_parts;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "set_part_filament";
        t.title       = "Assign a filament to a part";
        t.category    = "Scene changes";
        t.description = "Assigns one of the project's filaments (1-based) to one part or modifier of a multi-part object, like the "
                        "filament column of that part's row in the object list. 0 makes a part follow the object's filament. "
                        "For a whole object use set_object_filament. Undoable.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object.")},
                                            {"volume_index", prop_int("Part or modifier (see get_object volumes).", 0)},
                                            {"filament", prop_int("Filament number (1-based), or 0 to inherit the object's.", 0)}},
                                       {"object_id", "volume_index", "filament"});
        t.run = set_part_filament;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "paint_supports";
        t.title       = "Paint support blockers / enforcers";
        t.category    = "Scene changes";
        t.description = "Marks triangles of an object's surface as support blocker or enforcer (or erases the marks), the data the "
                        "app's Support painting tool stores, selected by region instead of by brush: triangles inside a box "
                        "(bed coordinates in mm, as in get_object; 'inside' = all three corners in the box, 'centroid' = its centre) "
                        "and/or triangles facing down within an angle of straight down. Typical use: blocker on the walls of a "
                        "socket or cavity so no support grows inside it. Whole triangles are painted. dry_run reports what would be "
                        "selected. Undoable; slice to see the effect (inspect_toolpaths with a box checks the region afterwards).";
        t.input_schema = schema_object(
            json{{"object_id", prop_int("Object to paint.")},
                 {"state", prop_enum("blocker, enforcer, or none to erase.", {"blocker", "enforcer", "none"})},
                 {"box_min_mm", prop_array("Box corner [x, y, z] (bed coordinates).", json{{"type", "number"}})},
                 {"box_max_mm", prop_array("Opposite box corner [x, y, z].", json{{"type", "number"}})},
                 {"select", prop_enum("'inside' (default): all three corners in the box; 'centroid': the triangle's centre in the box.", {"inside", "centroid"})},
                 {"facing_down_within_deg", prop_number("Only triangles whose normal is within this angle of straight down (0-180; 90 = any downward-facing triangle).")},
                 {"volume_index", prop_int("Only this part (default: all parts).", 0)},
                 {"dry_run", prop_bool("Only report the triangles that would be painted.")}},
            {"object_id", "state"});
        t.run = paint_supports;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "set_bed_type";
        t.title       = "Choose the plate type";
        t.category    = "Settings";
        t.description = "Chooses the build plate type (Textured PEI Plate, Cool Plate, ...) like the plate-type list of the "
                        "sidebar. It decides which bed temperatures of the filaments are used. Only types the selected printer "
                        "supports are accepted. Returns the bed temperatures for the new type and plates that have their own type.";
        t.input_schema = schema_object(json{{"bed_type", prop_string("Plate type name, e.g. 'Textured PEI Plate', 'Cool Plate', 'High Temp Plate'.")}}, {"bed_type"});
        t.run          = set_bed_type;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "set_filament_color";
        t.title       = "Set a filament colour";
        t.category    = "Settings";
        t.description = "Sets the colour of one filament slot (1-based) like the colour picker of the filament list: changes the 3D "
                        "view, the thumbnails and the colour written to the project, and the app recalculates flushing volumes when "
                        "that option is on. It does not change the filament preset.";
        t.input_schema = schema_object(json{{"filament", prop_int("Filament slot (1-based).", 1)}, {"color", prop_string("Colour as '#RRGGBB'.")}},
                                       {"filament", "color"});
        t.run = set_filament_color;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "set_prime_tower_position";
        t.title       = "Move the prime tower";
        t.category    = "Scene changes";
        t.description = "Moves the prime (wipe) tower of a plate, like dragging it in the 3D view. x_mm / y_mm are the tower's "
                        "front-left corner in the plate's own coordinates (the G-code X/Y). The current position is listed by "
                        "get_project. Undoable.";
        t.input_schema = schema_object(json{{"x_mm", prop_number("X of the front-left corner (mm).")},
                                            {"y_mm", prop_number("Y of the front-left corner (mm).")},
                                            {"plate", prop_int("Plate (0-based, -1 = current).", -1)}},
                                       {"x_mm", "y_mm"});
        t.run = set_prime_tower_position;
        add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
