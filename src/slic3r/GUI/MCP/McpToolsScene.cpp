// MCP tools: changing the scene (import, replace mesh, transform, orient, arrange, duplicate, delete, split,
// filament assignment, plates, simplify). Each change goes through the app's own functions and undo snapshots.

#include "McpCore.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/QuadricEdgeCollapse.hpp"
#include "libslic3r/Geometry.hpp"

#include <limits>

#include <boost/filesystem.hpp>
#include <thread>

namespace Slic3r { namespace GUI { namespace MCP {

static const std::vector<std::string> MODEL_EXTS = {".stl", ".obj", ".3mf", ".step", ".stp", ".amf", ".ply"};

// Selects the given objects in the 3D scene and the object list (like clicking them).
static void select_objects(const std::vector<int> &obj_idxs)
{
    GLCanvas3D *canvas = plater().get_view3D_canvas3D();
    Selection  &sel    = canvas->get_selection();
    sel.clear();
    for (int idx : obj_idxs) sel.add_object((unsigned) idx, false);
    if (ObjectList *list = wxGetApp().obj_list()) list->update_selections();
    canvas->set_as_dirty();
}

static std::vector<int> object_ids_arg(const json &args, const char *key, bool required)
{
    std::vector<int> ids;
    if (!args.contains(key) || args[key].is_null()) {
        if (required) throw ToolError(std::string("Missing required argument '") + key + "'.");
        return ids;
    }
    if (!args[key].is_array()) throw ToolError(std::string("'") + key + "' must be a list of object ids.");
    for (auto &v : args[key]) {
        if (!v.is_number_integer()) throw ToolError(std::string("'") + key + "' must contain integers.");
        ids.push_back(v.get<int>());
    }
    return ids;
}

// Waits for the app's background UI job (orient, arrange, ...) to finish.
static void wait_for_ui_jobs(CallContext &ctx, int timeout_s)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    while (true) {
        bool idle = run_on_ui([]() { return plater().get_ui_job_worker().is_idle(); });
        if (idle) return;
        ctx.check_cancelled();
        if (std::chrono::steady_clock::now() > deadline) throw ToolError("The operation is still running in the app after " + std::to_string(timeout_s) + " s.");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

static json objects_brief()
{
    json  list  = json::array();
    Model &model = plater().model();
    for (size_t i = 0; i < model.objects.size(); ++i) list.push_back(object_summary(int(i)));
    return list;
}

// ---------------------------------------------------------------------------------------------

static ToolOutput import_model(const json &args, CallContext &)
{
    const std::string path = resolve_allowed_path(arg_string(args, "path"), false, false, MODEL_EXTS);
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        Model &model  = plater().model();
        size_t before = model.objects.size();
        std::vector<boost::filesystem::path> files{boost::filesystem::path(path)};
        // LoadModel only: geometry, no printer/process settings from the file.
        std::vector<size_t> added = plater().load_files(files, LoadStrategy::LoadModel, false);
        if (model.objects.size() == before) throw ToolError("The app did not import anything from '" + path + "'. A dialog may have been shown to the user; check the app window.");
        json r;
        json list = json::array();
        for (size_t i = before; i < model.objects.size(); ++i) list.push_back(object_summary(int(i)));
        r["imported"] = list;
        r["undo"]     = "Recorded in the undo history.";
        return r;
    }, 120000);
    o.text = "Imported " + path;
    return o;
}

static ToolOutput replace_object_mesh(const json &args, CallContext &)
{
    const std::string path = resolve_allowed_path(arg_string(args, "path"), false, false, {".stl", ".obj", ".3mf", ".step", ".stp", ".amf", ".ply"});
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref     = find_object_arg(args);
        int       vol_idx = arg_int(args, "volume_index", -1);
        if (vol_idx < 0) {
            // Default: the only model part. Ambiguous for multi-part objects.
            int parts = 0;
            for (size_t i = 0; i < ref.object->volumes.size(); ++i)
                if (ref.object->volumes[i]->is_model_part()) {
                    ++parts;
                    vol_idx = int(i);
                }
            if (parts != 1)
                throw ToolError("Object has " + std::to_string(parts) + " parts; pass volume_index (see get_object) to choose the part to replace.");
        }
        if (vol_idx >= (int) ref.object->volumes.size()) throw ToolError("volume_index out of range.");
        json before = object_summary(ref.index);
        if (!plater().mcp_replace_volume_mesh(ref.index, vol_idx, path))
            throw ToolError("The app could not replace the mesh from '" + path + "' (unreadable file or no mesh in it).");
        json r;
        r["object_id"] = plater().model().objects[ref.index]->id().id;
        r["before"]    = before;
        r["after"]     = object_summary(ref.index);
        r["kept"]      = "Instance transforms (position, rotation, scale), the part's transform, settings, modifiers and paint "
                         "data are carried over as in the app's 'Replace with STL'; the new mesh is centred like the old one. A "
                         "single-part object takes the new file's name, as in the app.";
        r["undo"]      = "Recorded in the undo history as 'Replace with STL'.";
        return r;
    }, 120000);
    return o;
}

static ToolOutput transform_object(const json &args, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef      ref  = find_object_arg(args);
        const int      inst_idx = arg_int(args, "instance", 0);
        if (inst_idx < 0 || inst_idx >= (int) ref.object->instances.size()) throw ToolError("instance out of range.");
        ModelInstance *inst = ref.object->instances[inst_idx];
        auto read3 = [&](const char *key, bool &present) {
            present = args.contains(key) && !args[key].is_null();
            Vec3d v = Vec3d::Zero();
            if (!present) return v;
            if (!args[key].is_array() || args[key].size() != 3) throw ToolError(std::string("'") + key + "' must be [x, y, z].");
            for (int i = 0; i < 3; ++i) {
                if (!args[key][i].is_number()) throw ToolError(std::string("'") + key + "' must contain numbers.");
                v[i] = args[key][i].get<double>();
            }
            return v;
        };
        bool has_pos, has_move, has_rot, has_scale;
        Vec3d pos   = read3("position_mm", has_pos);
        Vec3d move  = read3("move_by_mm", has_move);
        Vec3d rot   = read3("rotate_by_deg", has_rot);
        Vec3d scale = read3("scale", has_scale);
        if (!has_pos && !has_move && !has_rot && !has_scale) throw ToolError("Give at least one of position_mm, move_by_mm, rotate_by_deg, scale.");
        if (has_scale)
            for (int i = 0; i < 3; ++i)
                if (scale[i] <= 0.001 || scale[i] > 1000) throw ToolError("Scale factors must be between 0.001 and 1000 (1 = 100%).");
        json before = object_detail(ref.index)["instance_list"][inst_idx];

        Plater::TakeSnapshot snapshot(&plater(), "MCP: transform object");
        if (has_rot) {
            // Rotation about the world axes, applied after the current rotation (like the rotate gizmo).
            Transform3d r = Geometry::rotation_transform(rot * M_PI / 180.0);
            Geometry::Transformation t = inst->get_transformation();
            Transform3d m = t.get_matrix();
            const Vec3d off = m.translation();
            m.translation() = Vec3d::Zero();
            m = r * m;
            m.translation() = off;
            inst->set_transformation(Geometry::Transformation(m));
        }
        if (has_scale) inst->set_scaling_factor(scale);
        if (has_move) inst->set_offset(inst->get_offset() + move);
        if (has_pos) inst->set_offset(pos);
        ref.object->invalidate_bounding_box();
        if (arg_bool(args, "drop_to_bed", true)) ref.object->ensure_on_bed();
        plater().changed_object(ref.index);
        plater().get_view3D_canvas3D()->set_as_dirty();
        json r;
        r["object_id"] = ref.object->id().id;
        r["before"]    = before;
        r["after"]     = object_detail(ref.index)["instance_list"][inst_idx];
        r["undo"]      = "Recorded in the undo history as 'MCP: transform object'.";
        return r;
    });
    return o;
}

static ToolOutput auto_orient(const json &args, CallContext &ctx)
{
    std::vector<int> ids = object_ids_arg(args, "object_ids", false);
    json before = run_on_ui([&]() {
        std::vector<int> idxs;
        for (int id : ids) idxs.push_back(find_object(id).index);
        select_objects(idxs);
        json b = objects_brief();
        if (!plater().get_ui_job_worker().is_idle()) throw ToolError("Another operation is running in the app; try again in a moment.");
        plater().orient();
        return b;
    });
    wait_for_ui_jobs(ctx, 300);
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        json r;
        r["oriented"] = ids.empty() ? json("all objects") : json(ids);
        r["before"]   = before;
        r["after"]    = objects_brief();
        r["undo"]     = "Recorded in the undo history as 'Orient'.";
        return r;
    });
    return o;
}

static ToolOutput arrange(const json &, CallContext &ctx)
{
    run_on_ui([&]() {
        select_objects({});
        if (!plater().get_ui_job_worker().is_idle()) throw ToolError("Another operation is running in the app; try again in a moment.");
        plater().arrange();
    });
    wait_for_ui_jobs(ctx, 300);
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        json r;
        r["objects"] = objects_brief();
        r["undo"]    = "Recorded in the undo history as 'Arrange'.";
        return r;
    });
    return o;
}

static ToolOutput duplicate_object(const json &args, CallContext &ctx)
{
    const int copies = arg_int(args, "copies", 1);
    if (copies < 1 || copies > 100) throw ToolError("copies must be between 1 and 100.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        select_objects({ref.index});
        size_t before = ref.object->instances.size();
        plater().increase_instances(copies);
        json r = object_summary(ref.index);
        r["instances_before"] = before;
        r["undo"]             = "Recorded in the undo history.";
        return r;
    });
    wait_for_ui_jobs(ctx, 120); // auto-arrange after cloning, if enabled in preferences
    return o;
}

static ToolOutput delete_object(const json &args, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref  = find_object_arg(args);
        std::string name = ref.object->name;
        int         id   = ref.object->id().id;
        select_objects({ref.index});
        plater().remove_selected();
        return json{{"deleted_object_id", id}, {"name", name}, {"remaining_objects", plater().model().objects.size()},
                    {"undo", "Recorded in the undo history; the user can undo the deletion."}};
    });
    return o;
}

static ToolOutput split_object(const json &args, CallContext &)
{
    const std::string mode = arg_string(args, "mode", "objects");
    if (mode != "objects" && mode != "parts") throw ToolError("mode must be 'objects' or 'parts'.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        select_objects({ref.index});
        size_t objs_before  = plater().model().objects.size();
        size_t parts_before = ref.object->volumes.size();
        if (mode == "objects") {
            if (!plater().can_split(true)) throw ToolError("This object cannot be split into objects (it has a single connected shell, several parts, or is not a single full selection).");
            plater().split_object();
        } else {
            if (!plater().can_split(false)) throw ToolError("This object cannot be split into parts (it has a single connected shell).");
            plater().split_volume();
        }
        json r;
        r["mode"]           = mode;
        r["objects_before"] = objs_before;
        r["objects_after"]  = plater().model().objects.size();
        r["parts_before"]   = parts_before;
        r["objects"]        = objects_brief();
        r["undo"]           = "Recorded in the undo history.";
        return r;
    });
    return o;
}

static ToolOutput set_object_filament(const json &args, CallContext &)
{
    const int filament = arg_int(args, "filament");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref   = find_object_arg(args);
        const int count = (int) wxGetApp().preset_bundle->filament_presets.size();
        if (filament < 1 || filament > count)
            throw ToolError("filament must be between 1 and " + std::to_string(count) + " (the project has " + std::to_string(count) + " filaments).");
        ObjectList *list = wxGetApp().obj_list();
        if (!list) throw ToolError("Object list not available.");
        list->select_item(list->GetModel()->GetItemById(ref.index));
        int old = ref.object->config.has("extruder") ? ref.object->config.extruder() : 1;
        list->set_extruder_for_selected_items(filament);
        return json{{"object_id", ref.object->id().id}, {"old_filament", old}, {"new_filament", filament},
                    {"undo", "Recorded in the undo history as 'Change Filaments'."}};
    });
    return o;
}

static ToolOutput add_plate(const json &, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        PartPlateList &list = plater().get_partplate_list();
        if (!plater().can_add_plate()) throw ToolError("No more plates can be added.");
        plater().take_snapshot("add partplate");
        list.create_plate();
        int idx = list.get_plate_count() - 1;
        plater().select_plate(idx);
        plater().update();
        return json{{"plate", idx}, {"plates", list.get_plate_count()}, {"undo", "Recorded in the undo history as 'add partplate'."}};
    });
    return o;
}

static ToolOutput delete_plate(const json &args, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        int idx = resolve_plate(args);
        PartPlateList &list = plater().get_partplate_list();
        if (list.get_plate_count() <= 1) throw ToolError("The last plate cannot be deleted.");
        int objects = (int) list.get_plate(idx)->get_objects_on_this_plate().size();
        plater().delete_plate(idx);
        return json{{"deleted_plate", idx}, {"objects_that_were_on_it", objects}, {"plates", list.get_plate_count()},
                    {"note", "Objects on a deleted plate are removed with it."}, {"undo", "Recorded in the undo history as 'delete partplate'."}};
    });
    return o;
}

static ToolOutput simplify_object(const json &args, CallContext &ctx)
{
    const double ratio  = arg_double(args, "target_ratio", 0.0);
    const int    target = arg_int(args, "target_triangles", 0);
    if (target <= 0 && (ratio <= 0.0 || ratio >= 1.0)) throw ToolError("Give target_triangles (> 0) or target_ratio between 0 and 1 (e.g. 0.5 keeps half).");

    struct Job { int obj_idx; int vol_idx; size_t id; indexed_triangle_set its; size_t before; std::string name; };
    std::vector<Job> jobs = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        std::vector<Job> js;
        for (size_t i = 0; i < ref.object->volumes.size(); ++i) {
            ModelVolume *v = ref.object->volumes[i];
            if (!v->is_model_part()) continue;
            js.push_back(Job{ref.index, int(i), v->id().id, v->mesh().its, v->mesh().facets_count(), v->name});
        }
        if (js.empty()) throw ToolError("The object has no model parts to simplify.");
        return js;
    });

    size_t total_before = 0;
    for (auto &j : jobs) total_before += j.before;
    // Run the app's quadric edge-collapse decimation off the UI thread, then swap the meshes in.
    size_t done = 0;
    for (auto &j : jobs) {
        uint32_t wanted = target > 0 ? uint32_t(std::max<double>(4.0, double(target) * double(j.before) / double(total_before)))
                                     : uint32_t(std::max<double>(4.0, double(j.before) * ratio));
        float    max_error = std::numeric_limits<float>::max();
        its_quadric_edge_collapse(
            j.its, wanted, &max_error, [&ctx]() { ctx.check_cancelled(); },
            [&](int pct) { ctx.report(double(done * 100 + pct) / double(jobs.size()), 100, "Simplifying " + j.name); });
        ++done;
    }

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        // The object must be unchanged since we copied it.
        for (auto &j : jobs)
            if (j.vol_idx >= (int) ref.object->volumes.size() || ref.object->volumes[j.vol_idx]->id().id != j.id)
                throw ToolError("The object changed while it was being simplified; nothing was applied.");
        plater().take_snapshot("MCP: simplify " + ref.object->name);
        plater().clear_before_change_mesh(ref.index);
        json parts = json::array();
        for (auto &j : jobs) {
            ModelVolume *mv = ref.object->volumes[j.vol_idx];
            mv->set_mesh(TriangleMesh(std::move(j.its)));
            mv->calculate_convex_hull();
            mv->invalidate_convex_hull_2d();
            mv->set_new_unique_id();
            parts.push_back(json{{"part", mv->name}, {"triangles_before", j.before}, {"triangles_after", mv->mesh().facets_count()}});
        }
        ref.object->invalidate_bounding_box();
        ref.object->ensure_on_bed();
        plater().changed_mesh(ref.index);
        if (ObjectList *list = wxGetApp().obj_list()) list->update_item_error_icon(ref.index, -1);
        json r;
        r["object_id"] = ref.object->id().id;
        r["parts"]     = parts;
        r["method"]    = "the app's quadric edge-collapse simplification (same as the Simplify gizmo)";
        r["after"]     = object_summary(ref.index);
        r["undo"]      = "Recorded in the undo history.";
        return r;
    }, 60000);
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_scene_tools(Registry &r)
{
    auto add = [&r](ToolDef t) {
        t.read_only       = false;
        t.changes_project = true;
        r.add(std::move(t));
    };
    {
        ToolDef t;
        t.name        = "import_model";
        t.title       = "Import a model file";
        t.category    = "Scene changes";
        t.description = "Adds the objects of a model file (STL, OBJ, 3MF, STEP, AMF, PLY) from an exchange folder to the project, "
                        "like File > Import. Only geometry is imported, not printer/process settings. Returns the new objects.";
        t.input_schema = schema_object(json{{"path", prop_string("File inside an exchange folder (or a plain file name in the first one).")}}, {"path"});
        t.idempotent   = false;
        t.run          = import_model;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "replace_object_mesh";
        t.title       = "Replace an object's mesh";
        t.category    = "Scene changes";
        t.description = "Replaces the mesh of one part of an object with the mesh from a file (the app's 'Replace with STL'), "
                        "keeping the object's name, placement, settings and modifiers. This is how an optimised model comes back: "
                        "export_model -> modify outside -> replace_object_mesh. For multi-part objects pass volume_index.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object to update.")},
                                            {"path", prop_string("New mesh file inside an exchange folder.")},
                                            {"volume_index", prop_int("Part to replace (see get_object); optional for single-part objects.", 0)}},
                                       {"object_id", "path"});
        t.idempotent  = true;
        t.destructive = true;
        t.run         = replace_object_mesh;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "transform_object";
        t.title       = "Move, rotate or scale";
        t.category    = "Scene changes";
        t.description = "Moves, rotates and/or scales one instance of an object. Rotation is in degrees about the world X, Y, Z "
                        "axes, applied on top of the current rotation; scale factors are relative to the original mesh "
                        "(1 = 100%); position is the instance origin in bed coordinates (mm). By default the object is dropped "
                        "onto the bed afterwards. Returns the transform before and after.";
        t.input_schema = schema_object(
            json{{"object_id", prop_int("Object to transform.")},
                 {"instance", prop_int("Instance index (default 0).", 0)},
                 {"position_mm", prop_array("Absolute position [x, y, z] in mm.", json{{"type", "number"}})},
                 {"move_by_mm", prop_array("Relative move [dx, dy, dz] in mm.", json{{"type", "number"}})},
                 {"rotate_by_deg", prop_array("Rotation [rx, ry, rz] in degrees about the world axes.", json{{"type", "number"}})},
                 {"scale", prop_array("Absolute scale factors [sx, sy, sz] (1 = original size).", json{{"type", "number"}})},
                 {"drop_to_bed", prop_bool("Place the lowest point on the bed afterwards (default true).")}},
            {"object_id"});
        t.idempotent = false;
        t.run        = transform_object;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "auto_orient";
        t.title       = "Auto-orient";
        t.category    = "Scene changes";
        t.description = "Runs the app's auto-orientation (minimises overhangs / support) on the given objects, or on all objects "
                        "when object_ids is omitted. Waits for it to finish and returns the sizes before and after.";
        t.input_schema = schema_object(json{{"object_ids", prop_array("Objects to orient; omit for all.", json{{"type", "integer"}})}});
        t.long_running = true;
        t.idempotent   = false;
        t.run          = auto_orient;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "arrange";
        t.title       = "Arrange all objects";
        t.category    = "Scene changes";
        t.description = "Runs the app's arrange on all objects (spreads them over the plates using the arrange settings). Waits "
                        "for it to finish and returns the objects with their plates.";
        t.input_schema = schema_object(json::object());
        t.long_running = true;
        t.idempotent   = false;
        t.run          = arrange;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "duplicate_object";
        t.title       = "Add copies";
        t.category    = "Scene changes";
        t.description = "Adds instances (copies sharing the same mesh and settings) of an object, like the '+' button.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object to copy.")}, {"copies", prop_int("Number of copies to add (default 1).", 1, 100)}},
                                       {"object_id"});
        t.idempotent   = false;
        t.long_running = true;
        t.run          = duplicate_object;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "delete_object";
        t.title       = "Delete an object";
        t.category    = "Scene changes";
        t.description = "Deletes an object (all its instances) from the project. Undoable in the app.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object to delete.")}}, {"object_id"});
        t.destructive  = true;
        t.idempotent   = false;
        t.run          = delete_object;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "split_object";
        t.title       = "Split an object";
        t.category    = "Scene changes";
        t.description = "Splits an object made of several disconnected shells into separate objects ('objects') or into parts of "
                        "the same object ('parts'), like the Split buttons.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object to split.")}, {"mode", prop_enum("Split into (default objects).", {"objects", "parts"})}},
                                       {"object_id"});
        t.idempotent = false;
        t.run        = split_object;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "set_object_filament";
        t.title       = "Assign a filament";
        t.category    = "Scene changes";
        t.description = "Assigns one of the project's filaments (1-based) to a whole object, like the filament column of the "
                        "object list. Part-level assignments of that object are cleared, as in the app.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object.")}, {"filament", prop_int("Filament number (1-based).", 1)}},
                                       {"object_id", "filament"});
        t.run = set_object_filament;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "add_plate";
        t.title       = "Add a plate";
        t.category    = "Scene changes";
        t.description = "Adds an empty plate and makes it current.";
        t.input_schema = schema_object(json::object());
        t.idempotent   = false;
        t.run          = add_plate;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "delete_plate";
        t.title       = "Delete a plate";
        t.category    = "Scene changes";
        t.description = "Deletes a plate together with the objects on it (as the app does). The last plate cannot be deleted.";
        t.input_schema = schema_object(json{{"plate", prop_int("Plate index (0-based, -1 = current).", -1)}}, {"plate"});
        t.destructive  = true;
        t.idempotent   = false;
        t.run          = delete_plate;
        add(t);
    }
    {
        ToolDef t;
        t.name        = "simplify_object";
        t.title       = "Simplify a mesh";
        t.category    = "Scene changes";
        t.description = "Reduces the triangle count of an object's parts with the app's quadric edge-collapse simplification "
                        "(the Simplify tool), runs in the background with progress, and records an undo step. Give either "
                        "target_triangles (for the whole object) or target_ratio (0-1).";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object to simplify.")},
                                            {"target_triangles", prop_int("Wanted triangle count for the whole object.", 4)},
                                            {"target_ratio", prop_number("Fraction of triangles to keep, between 0 and 1.")}},
                                       {"object_id"});
        t.long_running = true;
        t.destructive  = true;
        t.idempotent   = false;
        t.run          = simplify_object;
        add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
