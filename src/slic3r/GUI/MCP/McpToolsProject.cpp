// MCP tools: reading the project and its objects, rendering views, exporting geometry.

#include "McpCore.hpp"
#include "McpModel.hpp"
#include "McpServer.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/Format/STL.hpp"
#include "libslic3r/Format/OBJ.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"

#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/base64.h>
#include <wx/glcanvas.h>

namespace Slic3r { namespace GUI { namespace MCP {

static json preset_info(PresetCollection &coll)
{
    json j;
    j["name"]          = coll.get_selected_preset_name();
    const Preset &sel  = coll.get_selected_preset();
    j["kind"]          = sel.is_system ? "system" : (sel.is_default ? "default" : (sel.is_project_embedded ? "project" : "user"));
    auto dirty         = coll.current_dirty_options();
    j["unsaved_changes"] = dirty.size();
    return j;
}

json project_summary_json()
{
    Plater       &p      = plater();
    PresetBundle &bundle = *wxGetApp().preset_bundle;
    json          j;
    j["project_name"]     = into_u8(p.get_project_name());
    j["project_file"]     = into_u8(p.get_project_filename(".3mf"));
    j["unsaved_changes"]  = p.is_project_dirty() || p.is_presets_dirty();
    j["printer_technology"] = p.printer_technology() == ptFFF ? "FFF" : "SLA";
    json presets;
    presets["printer"] = preset_info(bundle.printers);
    presets["process"] = preset_info(bundle.prints);
    json fil           = json::array();
    for (size_t i = 0; i < bundle.filament_presets.size(); ++i) {
        json f{{"filament", i + 1}, {"name", bundle.filament_presets[i]}};
        const ConfigOptionStrings *colors = bundle.project_config.option<ConfigOptionStrings>("filament_colour");
        if (colors && i < colors->values.size()) f["color"] = colors->values[i];
        fil.push_back(f);
    }
    presets["filaments"] = fil;
    presets["filament_tab_edits"] = preset_info(bundle.filaments);
    j["presets"]         = presets;

    const BoundingBoxf3 bed = p.build_volume().bounding_volume();
    j["build_volume_mm"]    = vec3_json(bed.size(), 1);
    const ConfigOptionDef *bed_def = print_config_def.get("curr_bed_type");
    auto bed_name = [bed_def](BedType bt) { return bt > btDefault && bt < btCount ? bed_def->enum_values[size_t(bt) - 1] : std::string("default"); };
    j["bed_type"] = bed_name(bundle.project_config.opt_enum<BedType>("curr_bed_type"));
    const DynamicPrintConfig full = bundle.full_config();
    const bool tower = full.has("enable_prime_tower") && full.opt_bool("enable_prime_tower");
    const ConfigOptionFloats *tower_x = bundle.project_config.option<ConfigOptionFloats>("wipe_tower_x");
    const ConfigOptionFloats *tower_y = bundle.project_config.option<ConfigOptionFloats>("wipe_tower_y");

    PartPlateList &plates = p.get_partplate_list();
    json           pl     = json::array();
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate *plate = plates.get_plate(i);
        json       pj;
        pj["plate"]      = i;
        pj["name"]       = plate->get_plate_name();
        pj["objects"]    = plate->get_objects_on_this_plate().size();
        pj["sliced"]     = plate->is_slice_result_valid();
        pj["current"]    = i == plates.get_curr_plate_index();
        if (plate->get_bed_type() != btDefault) pj["own_bed_type"] = bed_name(plate->get_bed_type());
        if (tower && tower_x && tower_y)
            pj["prime_tower_position_mm"] = json::array({round_to(tower_x->get_at(i), 2), round_to(tower_y->get_at(i), 2)});
        pl.push_back(pj);
    }
    j["plates"]        = pl;
    j["objects_total"] = p.model().objects.size();
    j["can_undo"]      = p.can_undo();
    j["exchange_dirs"] = Server::allowed_dirs();
    return j;
}

static ToolOutput get_project(const json &, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([]() { return project_summary_json(); });
    return o;
}

static ToolOutput list_objects(const json &args, CallContext &)
{
    const int plate  = arg_int(args, "plate", -2);
    const int offset = std::max(0, arg_int(args, "offset", 0));
    const int limit  = std::clamp(arg_int(args, "limit", 100), 1, 500);
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        Model &model = plater().model();
        if (plate != -2) {
            json a{{"plate", plate}};
            resolve_plate(a);
        }
        json list  = json::array();
        int  total = 0;
        for (size_t i = 0; i < model.objects.size(); ++i) {
            json s = object_summary(int(i));
            if (plate != -2) {
                int want = plate == -1 ? plater().get_partplate_list().get_curr_plate_index() : plate;
                if (s.value("plate", -1) != want) continue;
            }
            if (total >= offset && (int) list.size() < limit) list.push_back(s);
            ++total;
        }
        json r;
        r["objects"] = list;
        r["total"]   = total;
        if (offset + (int) list.size() < total) r["next_offset"] = offset + (int) list.size();
        r["units"]   = json{{"size_mm", "mm (x, y, z) of the first instance, after its transform"}, {"volume_mm3", "mm^3 of the model parts"}};
        return r;
    });
    return o;
}

static ToolOutput get_object(const json &args, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        ObjectRef ref = find_object_arg(args);
        return object_detail(ref.index);
    });
    return o;
}

// ---------------------------------------------------------------------------------------------

static std::string png_base64(const ThumbnailData &data)
{
    const unsigned w = data.width, h = data.height;
    wxImage        img(w, h);
    unsigned char *rgb = img.GetData();
    // Pixels come from glReadPixels: RGBA, bottom row first. Composite on a light background so a vision model
    // sees the part clearly (transparent pixels would otherwise read as black).
    const int bg = 236;
    for (unsigned y = 0; y < h; ++y) {
        const unsigned char *src = &data.pixels[(h - 1 - y) * w * 4];
        unsigned char       *dst = rgb + y * w * 3;
        for (unsigned x = 0; x < w; ++x) {
            const int a = src[x * 4 + 3];
            for (int c = 0; c < 3; ++c) dst[x * 3 + c] = (unsigned char) ((src[x * 4 + c] * a + bg * (255 - a)) / 255);
        }
    }
    wxMemoryOutputStream stream;
    if (!img.SaveFile(stream, wxBITMAP_TYPE_PNG)) throw ToolError("Could not encode the image as PNG.");
    const size_t      size = stream.GetSize();
    std::vector<char> buf(size);
    stream.CopyTo(buf.data(), size);
    return into_u8(wxBase64Encode(buf.data(), size));
}

static ToolOutput render_view(const json &args, CallContext &)
{
    const std::string view = arg_string(args, "view", "iso");
    static const std::vector<std::string> views = {"iso", "top", "bottom", "front", "rear", "left", "right"};
    if (std::find(views.begin(), views.end(), view) == views.end())
        throw ToolError("Unknown view '" + view + "'. Use one of: iso, top, bottom, front, rear, left, right.");
    const int  size       = std::clamp(arg_int(args, "size", 512), 64, 1024);
    const bool has_object = args.contains("object_id") && !args["object_id"].is_null();

    json       info;
    std::string b64 = run_on_ui([&]() {
        Plater &p = plater();
        int     plate_idx;
        int     obj_idx = -1;
        if (has_object) {
            ObjectRef ref = find_object_arg(args);
            obj_idx       = ref.index;
            plate_idx     = plate_of_instance(obj_idx, 0);
            if (plate_idx < 0) throw ToolError("Object " + std::to_string(ref.object->id().id) + " lies outside every plate; move it onto a plate first (arrange or transform_object).");
            info["object_id"] = ref.object->id().id;
            info["object_name"] = ref.object->name;
        } else
            plate_idx = resolve_plate(args);
        info["plate"] = plate_idx;

        GLCanvas3D *canvas = p.get_view3D_canvas3D();
        if (!canvas || !canvas->get_wxglcanvas()) throw ToolError("The 3D view is not available.");
        wxGLContext *ctx = wxGetApp().init_glcontext(*canvas->get_wxglcanvas());
        if (!ctx || !canvas->get_wxglcanvas()->SetCurrent(*ctx)) throw ToolError("Could not activate the OpenGL context for rendering.");

        // Restrict rendering to one object by toggling the printable flag the thumbnail renderer filters on.
        const GLVolumeCollection &vols = canvas->get_volumes();
        std::vector<std::pair<GLVolume *, bool>> saved;
        if (obj_idx >= 0) {
            for (GLVolume *v : vols.volumes) {
                saved.emplace_back(v, bool(v->printable));
                v->printable = v->object_idx() == obj_idx;
            }
        }
        ThumbnailData          data;
        const ThumbnailsParams params{{}, false, true, false, true, plate_idx};
        GLCanvas3D::thumbnail_view_override = view;
        try {
            canvas->render_thumbnail(data, size, size, params, Camera::EType::Perspective);
        } catch (...) {
            GLCanvas3D::thumbnail_view_override.clear();
            for (auto &s : saved) s.first->printable = s.second;
            throw;
        }
        GLCanvas3D::thumbnail_view_override.clear();
        for (auto &s : saved) s.first->printable = s.second;
        if (!data.is_valid()) throw ToolError("Rendering failed (no OpenGL framebuffer available).");
        return png_base64(data);
    }, 30000);

    ToolOutput o;
    info["view"]      = view;
    info["size_px"]   = size;
    info["note"]      = "Rendered with the app's thumbnail renderer: model parts only (no modifiers, bed or supports), colored by filament.";
    o.structured      = info;
    o.content.push_back(json{{"type", "image"}, {"data", b64}, {"mimeType", "image/png"}});
    return o;
}

// ---------------------------------------------------------------------------------------------

static ToolOutput export_model(const json &args, CallContext &)
{
    const std::string scope  = arg_string(args, "scope");
    const std::string format = arg_string(args, "format", "stl");
    const bool        overwrite = arg_bool(args, "overwrite", false);
    const std::string coords = arg_string(args, "coordinates", "world");
    if (coords != "world" && coords != "object") throw ToolError("coordinates must be 'world' or 'object'.");
    if (coords == "object" && scope != "object") throw ToolError("coordinates 'object' is only for scope 'object'.");
    if (scope != "object" && scope != "plate" && scope != "project") throw ToolError("scope must be 'object', 'plate' or 'project'.");
    if (format != "stl" && format != "obj" && format != "3mf") throw ToolError("format must be 'stl', 'obj' or '3mf'.");
    if (format == "3mf" && scope == "object") throw ToolError("3MF export is per plate or per project; use format 'stl' or 'obj' for one object.");
    if (format != "3mf" && scope == "project") throw ToolError("Use format '3mf' for the whole project, or scope 'plate' / 'object' for STL/OBJ.");
    const std::string path = resolve_allowed_path(arg_string(args, "path"), true, overwrite, {"." + format});

    json info = run_on_ui([&]() {
        Plater &p = plater();
        json    r;
        if (format == "3mf") {
            int plate_idx = scope == "plate" ? resolve_plate(args) : -1;
            int ret       = p.export_3mf(boost::filesystem::path(path), SaveStrategy::Silence, plate_idx);
            if (ret < 0) throw ToolError("The 3MF export failed (is the project empty?).");
            r["plate"] = plate_idx;
            return r;
        }
        TriangleMesh mesh;
        if (scope == "object") {
            ObjectRef ref = find_object_arg(args);
            if (coords == "object") {
                // Model parts in the object's own coordinates (no instance placement): the form expected back by
                // replace_object_mesh for single-part objects.
                for (const ModelVolume *v : ref.object->volumes)
                    if (v->is_model_part())
                        mesh.merge(v->mesh());
                r["coordinates"] = "the parts' own mesh coordinates in mm (no part or instance placement, rotation or scale applied)";
            } else
                mesh = Plater::combine_mesh_fff(*ref.object, 0);
            r["object_id"] = ref.object->id().id;
        } else {
            int        plate_idx = resolve_plate(args);
            Model     &model     = p.model();
            for (size_t i = 0; i < model.objects.size(); ++i)
                for (size_t k = 0; k < model.objects[i]->instances.size(); ++k)
                    if (plate_of_instance(int(i), int(k)) == plate_idx) mesh.merge(Plater::combine_mesh_fff(*model.objects[i], int(k)));
            r["plate"] = plate_idx;
        }
        if (mesh.empty()) throw ToolError("Nothing to export: no model parts found.");
        bool ok = format == "stl" ? store_stl(path.c_str(), &mesh, true) : store_obj(path.c_str(), &mesh);
        if (!ok) throw ToolError("Writing '" + path + "' failed.");
        r["triangles"] = mesh.facets_count();
        if (!r.contains("coordinates")) r["coordinates"] = "world coordinates in mm (instance transforms applied, bed origin)";
        return r;
    }, 120000);
    info["path"]   = path;
    info["format"] = format;
    ToolOutput o;
    o.structured = info;
    o.text       = "Exported to " + path;
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_project_tools(Registry &r)
{
    {
        ToolDef t;
        t.name        = "get_project";
        t.title       = "Project summary";
        t.category    = "Project and scene";
        t.description = "Summary of the project open in the slicer: file name, unsaved state, selected printer / process / "
                        "filament presets (and how many unsaved setting changes each has), build volume in mm, plates with "
                        "object counts and whether each is sliced, and the folders where this server may read and write files "
                        "(exchange_dirs). Call this first.";
        t.input_schema = schema_object(json::object());
        t.run          = get_project;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "list_objects";
        t.title       = "List objects";
        t.category    = "Project and scene";
        t.description = "Lists the objects in the project with their stable object_id (use it in every other tool), name, plate, "
                        "size in mm (first instance, after rotation/scale), model volume in mm^3, triangle count, number of "
                        "instances, parts and modifiers, assigned filament (1-based), number of per-object setting overrides, "
                        "and whether the mesh is manifold.";
        t.input_schema = schema_object(json{{"plate", prop_int("Only objects on this plate (0-based); -1 = current plate; omit for all plates.", -1)},
                                            {"offset", prop_int("Skip this many objects (pagination).", 0)},
                                            {"limit", prop_int("Maximum objects returned (default 100).", 1, 500)}});
        t.run = list_objects;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_object";
        t.title       = "Object details";
        t.category    = "Project and scene";
        t.description = "Everything the app knows about one object: instances (position mm, rotation degrees, scale, mirror, "
                        "plate, printable, bounding box), volumes (parts, negative volumes, modifiers, support blockers/enforcers) "
                        "with their own setting overrides and filament, per-object setting overrides, height-range settings, "
                        "and mesh health as computed by the app on load (open edges, shells, auto-repaired errors).";
        t.input_schema = schema_object(json{{"object_id", prop_int("Object id from list_objects.")}}, {"object_id"});
        t.run          = get_object;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "render_view";
        t.title       = "Render an image";
        t.category    = "Geometry out";
        t.description = "Renders a PNG image of one object or of a whole plate with the app's thumbnail renderer, from a chosen "
                        "direction, so you can look at the part. Model parts only (modifiers, bed and supports are not drawn), "
                        "colored by filament, on a light grey background. Use several views (e.g. iso, front, top) to judge "
                        "orientation and overhangs.";
        t.input_schema = schema_object(json{{"object_id", prop_int("Render only this object (its first instance's plate). Omit to render a plate.")},
                                            {"plate", prop_int("Plate to render when object_id is omitted (0-based, -1 = current).", -1)},
                                            {"view", prop_enum("Viewing direction (default iso).", {"iso", "top", "bottom", "front", "rear", "left", "right"})},
                                            {"size", prop_int("Image width and height in pixels (default 512).", 64, 1024)}});
        t.run = render_view;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "export_model";
        t.title       = "Export geometry";
        t.category    = "Geometry out";
        t.description = "Writes geometry to a file in an allowed exchange folder so you can analyse or modify it with other tools: "
                        "one object or one plate as STL/OBJ (world coordinates in mm, all instance transforms applied, model "
                        "parts merged; negative volumes and modifiers are not subtracted), or a plate / the whole project as a "
                        "3MF (the app's project format, with settings): scope 'project' + format '3mf' is the way to save a copy of "
                        "the project; the app keeps working on its current file. Bring a modified mesh back with "
                        "replace_object_mesh (export it with coordinates='object' for that).";
        t.input_schema = schema_object(json{{"scope", prop_enum("What to export.", {"object", "plate", "project"})},
                                            {"format", prop_enum("File format (default stl). 3mf only for plate/project.", {"stl", "obj", "3mf"})},
                                            {"object_id", prop_int("Object to export when scope = object.")},
                                            {"plate", prop_int("Plate when scope = plate (0-based, -1 = current).", -1)},
                                            {"path", prop_string("Output file: a file name (saved in the first exchange folder) or a path inside an exchange folder. Extension must match format.")},
                                            {"coordinates", prop_enum("For scope object: 'world' (default, as placed on the bed) or 'object' (the part's own coordinates, use this when the file will come back through replace_object_mesh).", {"world", "object"})},
                                            {"overwrite", prop_bool("Replace an existing file (default false).")}},
                                       {"scope", "path"});
        t.read_only   = false;
        t.destructive = false;
        t.idempotent  = true;
        t.changes_project = true; // listed in the activity log
        t.run         = export_model;
        r.add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
