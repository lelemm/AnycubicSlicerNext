// MCP tools: UI state and control, undo/redo; MCP resources and prompts.

#include "McpCore.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/Notebook.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <set>

namespace Slic3r { namespace GUI { namespace MCP {

json project_summary_json();                                                     // McpToolsProject.cpp
json slice_report(int plate_idx, const std::set<std::string> &include, int, int); // McpToolsSlice.cpp

// MCP tab name -> notebook page name (2.5: pages are addressed by name; Prepare and Preview share the plater)
static const std::vector<std::pair<std::string, std::string>> &tab_names()
{
    static const std::vector<std::pair<std::string, std::string>> tabs = {
        {"home", TAB_ID_HOME}, {"prepare", TAB_ID_PREPARE}, {"preview", TAB_ID_PREVIEW}, {"device", TAB_ID_MONITOR}, {"project", TAB_ID_PROJECT}};
    return tabs;
}

// Shows a main tab the way the top bar does (notebook selection; its page-change handler switches the
// 3D editor / preview canvases).
static void show_tab(const std::string &page)
{
    MainFrame *mf = wxGetApp().mainframe;
    if (mf && mf->m_tabpanel && mf->m_tabpanel->GetSelectedPageName() != page) mf->m_tabpanel->SelectPageByName(page);
}

// Undo/redo and camera moves work only in the 3D editor (as in the app): switch there first and let the
// page change be processed before the next UI call.
static void ensure_editor_shown()
{
    run_on_ui([]() { show_tab(TAB_ID_PREPARE); });
    run_on_ui([]() {
        if (!plater().is_view3D_shown()) plater().select_view_3D("3D");
    });
}

static json undo_history()
{
    json        undo = json::array(), redo = json::array();
    const char *text = nullptr;
    for (int i = 0; i < 10 && plater().undo_redo_string_getter(true, i, &text); ++i) undo.push_back(text ? text : "");
    for (int i = 0; i < 10 && plater().undo_redo_string_getter(false, i, &text); ++i) redo.push_back(text ? text : "");
    return json{{"undo", undo}, {"redo", redo}};
}

static ToolOutput get_ui_state(const json &, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([]() {
        json      r;
        MainFrame *mf  = wxGetApp().mainframe;
        wxString   sel = mf && mf->m_tabpanel ? mf->m_tabpanel->GetSelectedPageName() : wxString();
        r["tab"]       = "other";
        for (auto &t : tab_names())
            if (sel == t.second) r["tab"] = t.first;
        Selection &s   = plater().get_view3D_canvas3D()->get_selection();
        json       ids = json::array();
        Model     &m   = plater().model();
        for (const auto &kv : s.get_content())
            if (kv.first >= 0 && kv.first < (int) m.objects.size()) ids.push_back(m.objects[kv.first]->id().id);
        r["selected_object_ids"] = ids;
        r["current_plate"]       = plater().get_partplate_list().get_curr_plate_index();
        r["history"]             = undo_history();
        return r;
    });
    return o;
}

static ToolOutput switch_tab(const json &args, CallContext &)
{
    const std::string name = arg_string(args, "tab");
    std::string       pos;
    for (auto &t : tab_names())
        if (t.first == name) pos = t.second;
    if (pos.empty()) throw ToolError("Unknown tab '" + name + "'. Use home, prepare, preview, device or project.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        show_tab(pos);
        return json{{"tab", name}};
    });
    return o;
}

static ToolOutput select_objects(const json &args, CallContext &)
{
    if (!args.contains("object_ids") || !args["object_ids"].is_array()) throw ToolError("'object_ids' must be a list (empty to clear the selection).");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        std::vector<int> idxs;
        for (auto &v : args["object_ids"]) {
            if (!v.is_number_integer()) throw ToolError("'object_ids' must contain integers.");
            idxs.push_back(find_object(v.get<int>()).index);
        }
        GLCanvas3D *canvas = plater().get_view3D_canvas3D();
        Selection  &sel    = canvas->get_selection();
        sel.clear();
        for (int i : idxs) sel.add_object((unsigned) i, false);
        if (ObjectList *list = wxGetApp().obj_list()) list->update_selections();
        canvas->set_as_dirty();
        return json{{"selected", args["object_ids"]}};
    });
    return o;
}

static ToolOutput focus_camera(const json &args, CallContext &)
{
    const std::string target = arg_string(args, "target", "plate");
    const std::string view   = arg_string(args, "view", "");
    static const std::vector<std::string> views = {"", "iso", "top", "bottom", "front", "rear", "left", "right"};
    if (std::find(views.begin(), views.end(), view) == views.end()) throw ToolError("view must be iso, top, bottom, front, rear, left or right.");
    ToolOutput o;
    ensure_editor_shown();
    o.structured = run_on_ui([&]() {
        GLCanvas3D *canvas = plater().get_view3D_canvas3D();
        if (!view.empty()) canvas->select_view(view);
        if (target == "selection") {
            if (canvas->get_selection().is_empty()) throw ToolError("Nothing is selected; use select_objects first or target 'plate'.");
            canvas->zoom_to_selection();
        } else if (target == "all")
            canvas->zoom_to_volumes();
        else if (target == "plate")
            canvas->zoom_to_plate(resolve_plate(args));
        else
            throw ToolError("target must be 'selection', 'plate' or 'all'.");
        canvas->set_as_dirty();
        return json{{"target", target}, {"view", view.empty() ? "unchanged" : view}};
    });
    return o;
}

static ToolOutput open_setting(const json &args, CallContext &)
{
    const std::string key = arg_string(args, "key");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        Preset::Type type = Preset::TYPE_INVALID;
        for (Preset::Type t : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER}) {
            const auto &keys = t == Preset::TYPE_PRINT ? Preset::print_options() : (t == Preset::TYPE_FILAMENT ? Preset::filament_options() : Preset::printer_options());
            if (std::find(keys.begin(), keys.end(), key) != keys.end()) type = t;
        }
        if (type == Preset::TYPE_INVALID) throw ToolError("Option '" + key + "' not found; use search_options.");
        plater().sidebar().jump_to_option(key, type, std::wstring());
        return json{{"opened", key}};
    });
    return o;
}

static ToolOutput undo(const json &args, CallContext &)
{
    const int steps = std::clamp(arg_int(args, "steps", 1), 1, 20);
    ToolOutput o;
    ensure_editor_shown();
    o.structured = run_on_ui([&]() {
        json done = json::array();
        for (int i = 0; i < steps && plater().can_undo(); ++i) {
            std::string name;
            plater().undo_redo_topmost_string_getter(true, name);
            plater().undo();
            done.push_back(name);
        }
        if (done.empty()) throw ToolError("Nothing to undo.");
        return json{{"undone", done}, {"history", undo_history()},
                    {"note", "Only 3D/project changes are in this history; preset setting changes are reverted with set_settings value null."}};
    });
    return o;
}

static ToolOutput redo(const json &args, CallContext &)
{
    const int steps = std::clamp(arg_int(args, "steps", 1), 1, 20);
    ToolOutput o;
    ensure_editor_shown();
    o.structured = run_on_ui([&]() {
        json done = json::array();
        for (int i = 0; i < steps && plater().can_redo(); ++i) {
            std::string name;
            plater().undo_redo_topmost_string_getter(false, name);
            plater().redo();
            done.push_back(name);
        }
        if (done.empty()) throw ToolError("Nothing to redo.");
        return json{{"redone", done}, {"history", undo_history()}};
    });
    return o;
}

void register_ui_tools(Registry &r)
{
    {
        ToolDef t;
        t.name         = "get_ui_state";
        t.title        = "UI state";
        t.category     = "UI control";
        t.description  = "Which main tab is shown (home, prepare, preview, device, project), the selected objects, the current "
                         "plate, and the most recent undo / redo steps.";
        t.input_schema = schema_object(json::object());
        t.run          = get_ui_state;
        r.add(t);
    }
    {
        ToolDef t;
        t.name         = "switch_tab";
        t.title        = "Switch main tab";
        t.category     = "UI control";
        t.description  = "Shows a main tab of the app: home, prepare (3D editor), preview (sliced result), device, project.";
        t.input_schema = schema_object(json{{"tab", prop_enum("Tab to show.", {"home", "prepare", "preview", "device", "project"})}}, {"tab"});
        t.read_only    = false;
        t.run          = switch_tab;
        r.add(t);
    }
    {
        ToolDef t;
        t.name         = "select_objects";
        t.title        = "Select objects";
        t.category     = "UI control";
        t.description  = "Selects objects in the 3D editor and the object list (an empty list clears the selection), e.g. to "
                         "show the user which object you are talking about.";
        t.input_schema = schema_object(json{{"object_ids", prop_array("Objects to select.", json{{"type", "integer"}})}}, {"object_ids"});
        t.read_only    = false;
        t.run          = select_objects;
        r.add(t);
    }
    {
        ToolDef t;
        t.name         = "focus_camera";
        t.title        = "Frame the camera";
        t.category     = "UI control";
        t.description  = "Moves the 3D editor's camera: optionally to a standard view direction, then frames the selection, a "
                         "plate or all objects. Changes only what the user sees.";
        t.input_schema = schema_object(json{{"target", prop_enum("What to frame (default plate).", {"selection", "plate", "all"})},
                                            {"plate", prop_int("Plate for target 'plate' (0-based, -1 = current).", -1)},
                                            {"view", prop_enum("View direction.", {"iso", "top", "bottom", "front", "rear", "left", "right"})}});
        t.read_only    = false;
        t.run          = focus_camera;
        r.add(t);
    }
    {
        ToolDef t;
        t.name         = "open_setting";
        t.title        = "Show a setting to the user";
        t.category     = "UI control";
        t.description  = "Opens the settings page that contains an option and highlights it, so the user can see or edit it.";
        t.input_schema = schema_object(json{{"key", prop_string("Option key (see search_options).")}}, {"key"});
        t.read_only    = false;
        t.run          = open_setting;
        r.add(t);
    }
    {
        ToolDef t;
        t.name            = "undo";
        t.title           = "Undo";
        t.category        = "UI control";
        t.description     = "Undoes the last step(s) of the app's undo history (the same as Ctrl+Z), including changes made "
                            "through this server. Returns what was undone.";
        t.input_schema    = schema_object(json{{"steps", prop_int("How many steps (default 1).", 1, 20)}});
        t.read_only       = false;
        t.idempotent      = false;
        t.changes_project = true;
        t.run             = undo;
        r.add(t);
    }
    {
        ToolDef t;
        t.name            = "redo";
        t.title           = "Redo";
        t.category        = "UI control";
        t.description     = "Redoes step(s) undone before (Ctrl+Y).";
        t.input_schema    = schema_object(json{{"steps", prop_int("How many steps (default 1).", 1, 20)}});
        t.read_only       = false;
        t.idempotent      = false;
        t.changes_project = true;
        t.run             = redo;
        r.add(t);
    }
}

// ---------------------------------------------------------------------------------------------

static json user_text(const std::string &text) { return json{{"role", "user"}, {"content", json{{"type", "text"}, {"text", text}}}}; }

void register_resources_and_prompts(Registry &r)
{
    {
        ResourceDef d;
        d.uri         = "slicer://project/summary";
        d.name        = "project-summary";
        d.title       = "Current project summary";
        d.description = "Same content as the get_project tool, as a document.";
        d.read        = []() { return run_on_ui([]() { return project_summary_json(); }).dump(2); };
        r.add(d);
    }
    {
        ResourceDef d;
        d.uri         = "slicer://objects";
        d.name        = "objects";
        d.title       = "Objects in the project";
        d.description = "Summary of every object (as list_objects without pagination).";
        d.read        = []() {
            return run_on_ui([]() {
                       json list = json::array();
                       for (size_t i = 0; i < plater().model().objects.size(); ++i) list.push_back(object_summary(int(i)));
                       return list;
                   })
                .dump(2);
        };
        r.add(d);
    }
    {
        ResourceDef d;
        d.uri         = "slicer://slice/current-plate";
        d.name        = "slice-report";
        d.title       = "Slicing report of the current plate";
        d.description = "Report of the current plate's valid slicing result, with time by feature and per-object layers.";
        d.read        = []() {
            return run_on_ui([]() {
                       return slice_report(plater().get_partplate_list().get_curr_plate_index(), {"time_by_feature", "objects"}, 0, 0);
                   })
                .dump(2);
        };
        r.add(d);
    }
    {
        PromptDef p;
        p.name        = "review_printability";
        p.title       = "Review this project for printability";
        p.description = "Asks the assistant to inspect the loaded project and report printability risks, using only the app's data.";
        p.arguments   = {{"focus", "Optional extra focus, e.g. 'overhangs' or 'thin walls'.", false}};
        p.get         = [](const json &args) {
            std::string focus = args.value("focus", "");
            std::string text =
                "Review the project loaded in the slicer for printability. Steps: call get_project; list_objects; for each object "
                "call get_object (mesh health, size, overrides) and render_view from iso and front; check the key settings with "
                "get_settings (layer_height, wall_loops, sparse_infill_density, enable_support, support_type, brim_type); slice "
                "and read get_slice_result with include [\"time_by_feature\", \"objects\"]. Report: problems found by the app "
                "(warnings, non-manifold meshes, objects outside the plate), risks you see in the images, and concrete setting "
                "changes with the option key and value. Do not change anything until the user agrees.";
            if (!focus.empty()) text += " Pay particular attention to: " + focus + ".";
            return json::array({user_text(text)});
        };
        r.add(p);
    }
    {
        PromptDef p;
        p.name        = "reduce_print_time";
        p.title       = "Reduce print time without changing dimensions";
        p.description = "Asks the assistant to try setting changes that reduce the app's estimated print time, comparing slices.";
        p.arguments   = {{"max_quality_loss", "How much quality may be traded, e.g. 'none', 'small', 'any'.", false}};
        p.get         = [](const json &args) {
            std::string q = args.value("max_quality_loss", "small");
            std::string text =
                "Reduce the estimated print time of the current plate without scaling or modifying the geometry. Slice once "
                "and record the baseline with get_slice_result include [\"time_by_feature\"]. Then try one change at a time "
                "(for example sparse_infill_density, sparse_infill_pattern, wall_loops, layer height via a process preset, "
                "support settings), using set_settings, slicing again and comparing time and filament after each change. Keep "
                "only changes that help; revert others with set_settings value null. Acceptable quality loss: " + q +
                ". Finish with a table of changes, time saved and trade-offs, and leave the best combination applied.";
            return json::array({user_text(text)});
        };
        r.add(p);
    }
    {
        PromptDef p;
        p.name        = "optimize_mesh_roundtrip";
        p.title       = "Optimise a model outside and bring it back";
        p.description = "Export an object's mesh, improve it with external tools, and replace it in the project.";
        p.arguments   = {{"object_id", "Object to work on (see list_objects).", true}, {"goal", "What to improve, e.g. 'reduce triangles' or 'add chamfer'.", false}};
        p.get         = [](const json &args) {
            std::string id   = args.contains("object_id") ? (args["object_id"].is_string() ? args["object_id"].get<std::string>() : args["object_id"].dump()) : "?";
            std::string goal = args.value("goal", "improve printability");
            std::string text = "Work on object " + id + ". Goal: " + goal + ". Read it with get_object and render_view; export it with "
                               "export_model (scope object, format stl, coordinates object) to the exchange folder; modify the mesh with your own tools "
                               "into a new file in the same folder; bring it back with replace_object_mesh; slice and compare "
                               "get_slice_result before and after. The user can undo the replacement in the app.";
            return json::array({user_text(text)});
        };
        r.add(p);
    }
}

}}} // namespace Slic3r::GUI::MCP
