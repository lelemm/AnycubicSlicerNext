// MCP tools: option catalogue, reading and changing settings (project and per object), presets, preferences.

#include "McpCore.hpp"
#include "McpModel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Tab.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/AppConfig.hpp"

#include <boost/algorithm/string.hpp>

#include <set>
#include <sstream>
#include <climits>

namespace Slic3r { namespace GUI { namespace MCP {

// ---------------------------------------------------------------------------------------------
// Option metadata

static const std::set<std::string> &keys_of(Preset::Type t)
{
    static const std::set<std::string> print(Preset::print_options().begin(), Preset::print_options().end());
    static const std::set<std::string> filament(Preset::filament_options().begin(), Preset::filament_options().end());
    static const std::set<std::string> printer(Preset::printer_options().begin(), Preset::printer_options().end());
    switch (t) {
    case Preset::TYPE_PRINT: return print;
    case Preset::TYPE_FILAMENT: return filament;
    default: return printer;
    }
}

static const std::set<std::string> &object_keys()
{
    static const std::set<std::string> keys = []() {
        std::set<std::string> s;
        for (auto &k : PrintRegionConfig().keys()) s.insert(k);
        for (auto &k : PrintObjectConfig().keys()) s.insert(k);
        return s;
    }();
    return keys;
}

static const std::set<std::string> &part_keys()
{
    static const std::set<std::string> keys = []() {
        std::set<std::string> s;
        for (auto &k : PrintRegionConfig().keys()) s.insert(k);
        return s;
    }();
    return keys;
}

static Preset::Type preset_type_of(const std::string &key)
{
    for (Preset::Type t : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER})
        if (keys_of(t).count(key)) return t;
    return Preset::TYPE_INVALID;
}

static const char *scope_name(Preset::Type t)
{
    switch (t) {
    case Preset::TYPE_PRINT: return "process";
    case Preset::TYPE_FILAMENT: return "filament";
    case Preset::TYPE_PRINTER: return "printer";
    default: return "other";
    }
}

static Preset::Type parse_type(const std::string &s)
{
    if (s == "process") return Preset::TYPE_PRINT;
    if (s == "filament") return Preset::TYPE_FILAMENT;
    if (s == "printer") return Preset::TYPE_PRINTER;
    throw ToolError("Unknown preset type '" + s + "'. Use 'process', 'filament' or 'printer'.");
}

static PresetCollection &collection(Preset::Type t)
{
    PresetBundle &b = *wxGetApp().preset_bundle;
    switch (t) {
    case Preset::TYPE_PRINT: return b.prints;
    case Preset::TYPE_FILAMENT: return b.filaments;
    default: return b.printers;
    }
}

static const char *type_name(ConfigOptionType t)
{
    switch (t) {
    case coFloat: return "float";
    case coFloats: return "float_list";
    case coInt: return "int";
    case coInts: return "int_list";
    case coString: return "string";
    case coStrings: return "string_list";
    case coPercent: return "percent";
    case coPercents: return "percent_list";
    case coFloatOrPercent: return "float_or_percent";
    case coFloatsOrPercents: return "float_or_percent_list";
    case coPoint: return "point";
    case coPoints: return "point_list";
    case coPoint3: return "point3";
    case coBool: return "bool";
    case coBools: return "bool_list";
    case coEnum: return "enum";
    case coEnums: return "enum_list";
    default: return "other";
    }
}

static const char *mode_name(ConfigOptionMode m)
{
    switch (m) {
    case comSimple: return "simple";
    case comAdvanced: return "advanced";
    default: return "develop";
    }
}

static std::vector<std::string> all_setting_keys()
{
    std::vector<std::string> out;
    for (Preset::Type t : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER})
        for (auto &k : keys_of(t))
            if (print_config_def.get(k)) out.push_back(k);
    return out;
}

static const ConfigOptionDef *def_or_throw(const std::string &key)
{
    const ConfigOptionDef *def = print_config_def.get(key);
    if (!def || preset_type_of(key) == Preset::TYPE_INVALID) {
        // Project options that are not in any preset have their own tools (agents looked for them here first).
        static const std::map<std::string, std::string> own_tool = {
            {"curr_bed_type", "the plate type is chosen with set_bed_type (current value in get_project.bed_type)"},
            {"filament_colour", "filament colours are set with set_filament_color (current colours in get_project.presets.filaments)"},
            {"wipe_tower_x", "the prime tower is moved with set_prime_tower_position (current position in get_project.plates)"},
            {"wipe_tower_y", "the prime tower is moved with set_prime_tower_position (current position in get_project.plates)"},
        };
        if (auto it = own_tool.find(key); it != own_tool.end())
            throw ToolError("'" + key + "' is a project option, not a preset setting: " + it->second + ".");
        auto        sugg = closest_matches(key, all_setting_keys());
        std::string m    = "Option '" + key + "' not found.";
        if (!sugg.empty()) {
            m += " Did you mean ";
            for (size_t i = 0; i < sugg.size(); ++i) m += (i ? ", " : "") + std::string("'") + sugg[i] + "'";
            m += "?";
        }
        m += " Use search_options to find option keys.";
        throw ToolError(m);
    }
    return def;
}

static json option_definition(const std::string &key, const ConfigOptionDef &def, bool with_tooltip)
{
    json j;
    j["key"]      = key;
    j["label"]    = def.full_label.empty() ? def.label : def.full_label;
    j["category"] = def.category;
    j["type"]     = type_name(def.type);
    if (!def.sidetext.empty()) j["unit"] = def.sidetext;
    if (def.min != static_cast<float>(INT_MIN)) j["min"] = def.min;
    if (def.max != static_cast<float>(INT_MAX)) j["max"] = def.max;
    if (!def.enum_values.empty()) {
        j["choices"] = def.enum_values;
        if (def.enum_labels.size() == def.enum_values.size()) j["choice_labels"] = def.enum_labels;
    }
    if (def.default_value) j["default"] = def.default_value->serialize();
    j["mode"]         = mode_name(def.mode);
    j["preset_type"]  = scope_name(preset_type_of(key));
    j["per_object"]   = object_keys().count(key) > 0;
    j["per_part"]     = part_keys().count(key) > 0;
    if (def.readonly) j["readonly"] = true;
    if (with_tooltip && !def.tooltip.empty()) j["tooltip"] = def.tooltip;
    return j;
}

// Value of an option as typed JSON.
static json value_json(const ConfigOption *opt)
{
    if (!opt) return nullptr;
    if (opt->nullable() && opt->is_nil()) return nullptr;
    switch (opt->type()) {
    case coFloat: return opt->getFloat();
    case coInt: return opt->getInt();
    case coBool: return opt->getBool();
    case coString: return static_cast<const ConfigOptionString *>(opt)->value;
    case coFloats: return static_cast<const ConfigOptionFloats *>(opt)->values;
    case coInts: return static_cast<const ConfigOptionInts *>(opt)->values;
    case coStrings: return static_cast<const ConfigOptionStrings *>(opt)->values;
    case coBools: {
        json a = json::array();
        for (auto v : static_cast<const ConfigOptionBools *>(opt)->values) a.push_back(v != 0);
        return a;
    }
    default: break;
    }
    if (opt->is_vector()) {
        json a = json::array();
        for (auto &s : static_cast<const ConfigOptionVectorBase *>(opt)->vserialize()) a.push_back(s);
        return a;
    }
    return opt->serialize();
}

static std::string scalar_to_string(const json &v, const std::string &key)
{
    if (v.is_boolean()) return v.get<bool>() ? "1" : "0";
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number()) {
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << v.get<double>();
        return ss.str();
    }
    if (v.is_string()) return v.get<std::string>();
    throw ToolError("Value for '" + key + "' must be a number, a boolean or a string (or a list of those for list options).");
}

// Builds a new option for `key` from a JSON value, validated against its definition. `current` is the
// current option (its size is kept for list options given a single value).
static std::unique_ptr<ConfigOption> make_option(const std::string &key, const ConfigOptionDef &def, const ConfigOption *current, const json &value)
{
    if (def.readonly) throw ToolError("Option '" + key + "' is read-only.");
    std::unique_ptr<ConfigOption> opt(current ? current->clone() : def.create_default_option());
    const bool                    vector = opt->is_vector();
    try {
        if (vector) {
            std::vector<std::string> items;
            if (value.is_array()) {
                for (auto &e : value) items.push_back(scalar_to_string(e, key));
                if (items.empty()) throw ToolError("Value for '" + key + "' must not be an empty list.");
            } else {
                size_t n = std::max<size_t>(1, static_cast<const ConfigOptionVectorBase *>(opt.get())->size());
                items.assign(n, scalar_to_string(value, key));
            }
            if (opt->type() == coStrings) {
                static_cast<ConfigOptionStrings *>(opt.get())->values = items;
            } else {
                std::string joined;
                for (size_t i = 0; i < items.size(); ++i) joined += (i ? "," : "") + items[i];
                if (!opt->deserialize(joined)) throw std::runtime_error("parse");
            }
        } else {
            if (value.is_array()) throw ToolError("Option '" + key + "' takes a single value, not a list.");
            std::string s = scalar_to_string(value, key);
            if (opt->type() == coString)
                static_cast<ConfigOptionString *>(opt.get())->value = s;
            else if (!opt->deserialize(s))
                throw std::runtime_error("parse");
        }
    } catch (const ToolError &) {
        throw;
    } catch (...) {
        std::string m = "Value " + value.dump() + " is not valid for '" + key + "' (type " + type_name(def.type) + ").";
        if (!def.enum_values.empty()) {
            m += " Allowed values: ";
            for (size_t i = 0; i < def.enum_values.size(); ++i) m += (i ? ", " : "") + def.enum_values[i];
            m += ".";
        }
        throw ToolError(m);
    }
    // Enum check (deserialize of a generic enum may accept unknown strings on some types).
    if (!def.enum_values.empty() && (def.type == coEnum || def.type == coString)) {
        const std::string s = opt->serialize();
        if (def.type == coEnum && !def.has_enum_value(s)) {
            std::string m = "Value '" + s + "' is not allowed for '" + key + "'. Allowed values: ";
            for (size_t i = 0; i < def.enum_values.size(); ++i) m += (i ? ", " : "") + def.enum_values[i];
            throw ToolError(m + ".");
        }
    }
    // Range check against the option definition.
    auto check = [&](double v, bool is_percent) {
        if (is_percent) return; // ranges in the definitions are for absolute values
        if (def.min != static_cast<float>(INT_MIN) && v < def.min)
            throw ToolError("Value " + std::to_string(v) + " for '" + key + "' is below the minimum " + std::to_string(def.min) +
                            (def.sidetext.empty() ? "" : " " + def.sidetext) + ".");
        if (def.max != static_cast<float>(INT_MAX) && v > def.max)
            throw ToolError("Value " + std::to_string(v) + " for '" + key + "' is above the maximum " + std::to_string(def.max) +
                            (def.sidetext.empty() ? "" : " " + def.sidetext) + ".");
    };
    switch (opt->type()) {
    case coFloat: check(opt->getFloat(), false); break;
    case coInt: check(opt->getInt(), false); break;
    case coPercent: check(opt->getFloat(), false); break;
    case coFloatOrPercent: check(opt->getFloat(), static_cast<ConfigOptionFloatOrPercent *>(opt.get())->percent); break;
    case coFloats:
        for (double v : static_cast<ConfigOptionFloats *>(opt.get())->values) check(v, false);
        break;
    case coInts:
        for (int v : static_cast<ConfigOptionInts *>(opt.get())->values) check(v, false);
        break;
    case coPercents:
        for (double v : static_cast<ConfigOptionPercents *>(opt.get())->values) check(v, false);
        break;
    default: break;
    }
    return opt;
}

// ---------------------------------------------------------------------------------------------

static ToolOutput search_options(const json &args, CallContext &)
{
    const std::string query    = boost::algorithm::to_lower_copy(arg_string(args, "query", ""));
    const std::string category = boost::algorithm::to_lower_copy(arg_string(args, "category", ""));
    const std::string type     = arg_string(args, "preset_type", "");
    const bool        per_obj  = arg_bool(args, "per_object_only", false);
    const bool        tooltips = arg_bool(args, "include_tooltips", false);
    const int         offset   = std::max(0, arg_int(args, "offset", 0));
    const int         limit    = std::clamp(arg_int(args, "limit", 50), 1, 200);
    const Preset::Type want    = type.empty() ? Preset::TYPE_INVALID : parse_type(type);

    // Option definitions are static data: no UI thread needed.
    std::vector<std::string> keys = all_setting_keys();
    std::sort(keys.begin(), keys.end());
    json                     items = json::array();
    std::map<std::string, int> categories;
    int                      total = 0;
    for (const std::string &k : keys) {
        const ConfigOptionDef *def = print_config_def.get(k);
        if (!def || def->label.empty()) continue; // internal options without UI
        if (want != Preset::TYPE_INVALID && preset_type_of(k) != want) continue;
        if (per_obj && !object_keys().count(k)) continue;
        if (!category.empty() && boost::algorithm::to_lower_copy(def->category) != category) continue;
        if (!query.empty()) {
            std::string hay = boost::algorithm::to_lower_copy(k + " " + def->label + " " + def->full_label + " " + def->category + " " + def->tooltip);
            std::vector<std::string> words;
            boost::split(words, query, boost::is_any_of(" "), boost::token_compress_on);
            bool all = true;
            for (auto &w : words)
                if (!w.empty() && hay.find(w) == std::string::npos) all = false;
            if (!all) continue;
        }
        categories[def->category]++;
        if (total >= offset && (int) items.size() < limit) items.push_back(option_definition(k, *def, tooltips));
        ++total;
    }
    ToolOutput o;
    o.structured["options"] = items;
    o.structured["total"]   = total;
    if (offset + (int) items.size() < total) o.structured["next_offset"] = offset + (int) items.size();
    o.structured["matching_categories"] = categories;
    return o;
}

static json current_value_entry(const std::string &key, int obj_idx, int vol_idx, bool with_def)
{
    const ConfigOptionDef *def  = def_or_throw(key);
    Preset::Type           type = preset_type_of(key);
    PresetCollection      &coll = collection(type);
    const DynamicPrintConfig &edited = coll.get_edited_preset().config;
    const DynamicPrintConfig &saved  = coll.get_selected_preset().config;
    json j;
    j["key"] = key;
    if (!def->sidetext.empty()) j["unit"] = def->sidetext;
    const ConfigOption *proj = edited.option(key);
    json project_value       = value_json(proj);
    std::string origin;
    if (proj && saved.option(key) && !(*proj == *saved.option(key)))
        origin = "changed in the project (unsaved, differs from preset '" + coll.get_selected_preset_name() + "')";
    else
        origin = "preset '" + coll.get_selected_preset_name() + "'";
    j["value"]  = project_value;
    j["origin"] = origin;
    if (obj_idx >= 0) {
        ModelObject &o = *plater().model().objects[obj_idx];
        if (vol_idx >= 0 && o.volumes[vol_idx]->config.has(key)) {
            j["value"]  = value_json(o.volumes[vol_idx]->config.option(key));
            j["origin"] = "part/modifier override";
            j["project_value"] = project_value;
        } else if (o.config.has(key)) {
            j["value"]  = value_json(o.config.option(key));
            j["origin"] = "object override";
            j["project_value"] = project_value;
        } else
            j["origin"] = origin + " (inherited by the object)";
    }
    if (type == Preset::TYPE_FILAMENT)
        j["note"] = "Filament values belong to the filament preset shown in the Filament settings tab ('" + coll.get_edited_preset().name +
                    "'); list values have one entry per filament of that preset.";
    if (with_def) j["definition"] = option_definition(key, *def, true);
    return j;
}

static void resolve_object_scope(const json &args, int &obj_idx, int &vol_idx)
{
    obj_idx = vol_idx = -1;
    if (args.contains("object_id") && !args["object_id"].is_null()) {
        ObjectRef ref = find_object_arg(args);
        obj_idx       = ref.index;
        if (args.contains("volume_index") && !args["volume_index"].is_null()) {
            vol_idx = arg_int(args, "volume_index");
            if (vol_idx < 0 || vol_idx >= (int) ref.object->volumes.size())
                throw ToolError("volume_index " + std::to_string(vol_idx) + " does not exist; object has " + std::to_string(ref.object->volumes.size()) +
                                " volumes (see get_object).");
        }
    } else if (args.contains("volume_index") && !args["volume_index"].is_null())
        throw ToolError("volume_index needs object_id.");
}

static ToolOutput get_settings(const json &args, CallContext &)
{
    const bool with_def = arg_bool(args, "include_definitions", false);
    std::vector<std::string> keys;
    if (args.contains("keys") && !args["keys"].is_null()) {
        if (!args["keys"].is_array()) throw ToolError("'keys' must be a list of option keys.");
        for (auto &k : args["keys"]) {
            if (!k.is_string()) throw ToolError("'keys' must contain strings.");
            keys.push_back(k.get<std::string>());
        }
        if (keys.size() > 200) throw ToolError("Ask for at most 200 keys per call.");
    }
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        int obj_idx, vol_idx;
        resolve_object_scope(args, obj_idx, vol_idx);
        json r;
        if (keys.empty()) {
            if (obj_idx < 0) throw ToolError("Give 'keys' (find them with search_options), or an object_id to list that object's overrides.");
            const ModelConfigObject &cfg = vol_idx >= 0 ? plater().model().objects[obj_idx]->volumes[vol_idx]->config
                                                        : plater().model().objects[obj_idx]->config;
            keys = cfg.keys();
        }
        json values = json::array();
        for (auto &k : keys) values.push_back(current_value_entry(k, obj_idx, vol_idx, with_def));
        r["settings"] = values;
        if (obj_idx >= 0) r["object_id"] = plater().model().objects[obj_idx]->id().id;
        if (vol_idx >= 0) r["volume_index"] = vol_idx;
        return r;
    });
    return o;
}

static ToolOutput set_settings(const json &args, CallContext &ctx)
{
    if (!args.contains("values") || !args["values"].is_object() || args["values"].empty())
        throw ToolError("'values' must be an object of option_key: value, e.g. {\"wall_loops\": 3, \"sparse_infill_density\": \"20%\"}.");
    const json values  = args["values"];
    const bool dry_run = arg_bool(args, "dry_run", false);

    ToolOutput o;
    o.structured = run_on_ui([&]() {
        int obj_idx, vol_idx;
        resolve_object_scope(args, obj_idx, vol_idx);
        json changes = json::array();

        if (obj_idx < 0) {
            // Project scope: change the edited presets through their settings tabs, exactly like typing in the tab.
            std::map<Preset::Type, DynamicPrintConfig> new_cfgs;
            for (auto it = values.begin(); it != values.end(); ++it) {
                const std::string      &key  = it.key();
                const ConfigOptionDef  *def  = def_or_throw(key);
                Preset::Type            type = preset_type_of(key);
                PresetCollection       &coll = collection(type);
                if (!new_cfgs.count(type)) new_cfgs[type] = coll.get_edited_preset().config;
                DynamicPrintConfig &cfg = new_cfgs[type];
                json old_v = value_json(cfg.option(key));
                if (it.value().is_null()) {
                    // Revert to the value saved in the selected preset.
                    const ConfigOption *saved = coll.get_selected_preset().config.option(key);
                    if (saved) cfg.set_key_value(key, saved->clone());
                } else
                    cfg.set_key_value(key, make_option(key, *def, cfg.option(key), it.value()).release());
                changes.push_back(json{{"key", key}, {"old", old_v}, {"new", value_json(cfg.option(key))}, {"preset_type", scope_name(type)}});
            }
            if (!dry_run) {
                for (auto &kv : new_cfgs) {
                    Tab *tab = wxGetApp().get_tab(kv.first);
                    if (!tab) throw ToolError("Settings tab not available.");
                    tab->load_config(kv.second);
                    wxGetApp().mainframe->on_config_changed(tab->get_config());
                }
                plater().update();
            }
            json r;
            r["scope"]   = "project";
            r["changes"] = changes;
            r["dry_run"] = dry_run;
            r["undo"]    = "Project settings are not part of the 3D undo history (the app keeps them in the presets): the changed "
                           "options show a revert arrow in the settings tab, and set_settings with value null restores the preset value. "
                           "Old values are listed above and in the MCP activity log.";
            return r;
        }

        // Object / part scope: stored in the Model, so it goes through an undo snapshot.
        ModelObject       &obj  = *plater().model().objects[obj_idx];
        ModelConfigObject &cfg  = vol_idx >= 0 ? obj.volumes[vol_idx]->config : obj.config;
        const auto        &allowed = vol_idx >= 0 ? part_keys() : object_keys();
        std::vector<std::pair<std::string, std::unique_ptr<ConfigOption>>> pending;
        for (auto it = values.begin(); it != values.end(); ++it) {
            const std::string     &key = it.key();
            const ConfigOptionDef *def = def_or_throw(key);
            if (!allowed.count(key) && key != "extruder")
                throw ToolError("Option '" + key + "' cannot be set per " + (vol_idx >= 0 ? "part" : "object") +
                                "; set it for the whole project (omit object_id). search_options with per_object_only=true lists the per-object options.");
            json old_v = cfg.has(key) ? value_json(cfg.option(key)) : json(nullptr);
            if (it.value().is_null()) {
                pending.emplace_back(key, nullptr);
                changes.push_back(json{{"key", key}, {"old", old_v}, {"new", nullptr}, {"note", "override removed, inherits the project value"}});
            } else {
                const ConfigOption *base = cfg.has(key) ? cfg.option(key) : collection(preset_type_of(key)).get_edited_preset().config.option(key);
                auto opt = make_option(key, *def, base, it.value());
                changes.push_back(json{{"key", key}, {"old", old_v}, {"new", value_json(opt.get())}});
                pending.emplace_back(key, std::move(opt));
            }
        }
        if (!dry_run) {
            Plater::TakeSnapshot snapshot(&plater(), "MCP: change object settings");
            for (auto &p : pending) {
                if (p.second)
                    cfg.set_key_value(p.first, p.second.release());
                else
                    cfg.erase(p.first);
            }
            ObjectList *list = wxGetApp().obj_list();
            if (list) {
                wxDataViewItem item = vol_idx >= 0 ? list->GetModel()->GetItemByVolumeId(obj_idx, vol_idx) : list->GetModel()->GetItemById(obj_idx);
                if (item) list->add_settings_item(item, &cfg.get());
            }
            plater().changed_object(obj_idx);
        }
        json r;
        r["scope"]     = vol_idx >= 0 ? "part" : "object";
        r["object_id"] = obj.id().id;
        if (vol_idx >= 0) r["volume_index"] = vol_idx;
        r["changes"]   = changes;
        r["dry_run"]   = dry_run;
        if (!dry_run) r["undo"] = "Recorded in the undo history as 'MCP: change object settings'.";
        return r;
    });
    return o;
}

static ToolOutput get_preset_changes(const json &args, CallContext &)
{
    const std::string type = arg_string(args, "preset_type", "");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        json r = json::object();
        for (Preset::Type t : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER}) {
            if (!type.empty() && parse_type(type) != t) continue;
            PresetCollection &coll = collection(t);
            json              list = json::array();
            for (const std::string &k : coll.current_dirty_options()) {
                json e{{"key", k}};
                e["preset_value"]  = value_json(coll.get_selected_preset().config.option(k));
                e["current_value"] = value_json(coll.get_edited_preset().config.option(k));
                list.push_back(e);
            }
            json pj;
            pj["preset"]  = coll.get_selected_preset_name();
            pj["changes"] = list;
            // Differences from the parent system preset (for user presets), if any.
            if (const Preset *parent = coll.get_selected_preset_parent(); parent && parent != &coll.get_selected_preset())
                pj["parent_preset"] = parent->name;
            r[scope_name(t)] = pj;
        }
        return r;
    });
    return o;
}

static ToolOutput list_presets(const json &args, CallContext &)
{
    const Preset::Type t            = parse_type(arg_string(args, "preset_type"));
    const bool         incompatible = arg_bool(args, "include_incompatible", false);
    const std::string  query        = boost::algorithm::to_lower_copy(arg_string(args, "query", ""));
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        PresetCollection &coll = collection(t);
        json              list = json::array();
        for (auto it = coll.begin(); it != coll.end(); ++it) {
            const Preset &p = *it;
            if (!p.is_visible) continue;
            if (!incompatible && !p.is_compatible) continue;
            if (!query.empty() && boost::algorithm::to_lower_copy(p.name).find(query) == std::string::npos) continue;
            json e{{"name", p.name}, {"kind", p.is_system ? "system" : (p.is_project_embedded ? "project" : "user")}, {"compatible", p.is_compatible}};
            if (p.name == coll.get_selected_preset_name()) e["selected"] = true;
            if (t == Preset::TYPE_PRINT) {
                if (const ConfigOption *lh = p.config.option("layer_height")) e["layer_height_mm"] = lh->getFloat();
            }
            list.push_back(e);
        }
        json r;
        r["preset_type"] = scope_name(t);
        r["presets"]     = list;
        if (t == Preset::TYPE_FILAMENT) r["filament_slots"] = wxGetApp().preset_bundle->filament_presets;
        return r;
    });
    return o;
}

static ToolOutput select_preset(const json &args, CallContext &)
{
    const Preset::Type t        = parse_type(arg_string(args, "preset_type"));
    const std::string  name     = arg_string(args, "name");
    const std::string  unsaved  = arg_string(args, "unsaved_changes", "refuse");
    const int          slot     = arg_int(args, "filament", 1);
    if (unsaved != "refuse" && unsaved != "discard" && unsaved != "keep")
        throw ToolError("unsaved_changes must be 'refuse', 'discard' or 'keep'.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        PresetCollection &coll   = collection(t);
        PresetBundle     &bundle = *wxGetApp().preset_bundle;
        std::string       real   = bundle.get_preset_name_by_alias(t, name);
        const Preset     *p      = coll.find_preset(real, false);
        if (!p || !p->is_visible) {
            std::vector<std::string> names;
            for (auto it = coll.begin(); it != coll.end(); ++it)
                if (it->is_visible && it->is_compatible) names.push_back(it->name);
            auto        sugg = closest_matches(name, names, 5);
            std::string m    = "Preset '" + name + "' not found.";
            if (!sugg.empty()) {
                m += " Similar: ";
                for (size_t i = 0; i < sugg.size(); ++i) m += (i ? "; " : "") + sugg[i];
                m += ".";
            }
            throw ToolError(m + " Use list_presets.");
        }
        if (!p->is_compatible) throw ToolError("Preset '" + real + "' is not compatible with the selected printer.");
        json r;
        r["preset_type"] = scope_name(t);
        r["previous"]    = coll.get_selected_preset_name();

        Tab *tab = wxGetApp().get_tab(t);
        if (!tab) throw ToolError("Settings tab not available.");

        const bool multi_filament = t == Preset::TYPE_FILAMENT && bundle.filament_presets.size() > 1;
        if (multi_filament) {
            if (slot < 1 || slot > (int) bundle.filament_presets.size())
                throw ToolError("filament must be between 1 and " + std::to_string(bundle.filament_presets.size()) + ".");
            r["previous"] = bundle.filament_presets[slot - 1];
            bundle.set_filament_preset(slot - 1, real);
            plater().update_project_dirty_from_presets();
            bundle.export_selections(*wxGetApp().app_config);
            plater().sidebar().update_presets(Preset::TYPE_FILAMENT);
            plater().sidebar().update_dynamic_filament_list();
            r["filament"] = slot;
        } else {
            std::vector<std::string> dirty = coll.current_dirty_options();
            DynamicPrintConfig       kept;
            if (!dirty.empty()) {
                if (unsaved == "refuse")
                    throw ToolError("The current " + std::string(scope_name(t)) + " preset has " + std::to_string(dirty.size()) +
                                        " unsaved changes. Call again with unsaved_changes='keep' to carry them over to the new preset, "
                                        "'discard' to drop them, or save them first with save_preset.",
                                    json{{"changed_keys", dirty}});
                if (unsaved == "keep")
                    for (auto &k : dirty)
                        if (const ConfigOption *opt = coll.get_edited_preset().config.option(k)) kept.set_key_value(k, opt->clone());
                coll.discard_current_changes();
                tab->update_dirty();
            }
            tab->select_preset(real);
            if (coll.get_selected_preset_name() != real) throw ToolError("The app did not switch to '" + real + "' (the selection was refused).");
            if (!kept.empty()) {
                DynamicPrintConfig cfg = coll.get_edited_preset().config;
                cfg.apply(kept, true);
                tab->load_config(cfg);
                wxGetApp().mainframe->on_config_changed(tab->get_config());
                r["kept_changes"] = kept.keys();
            }
            if (!dirty.empty() && unsaved == "discard") r["discarded_changes"] = dirty;
        }
        plater().update();
        r["selected"] = real;
        if (t == Preset::TYPE_PRINT)
            if (const ConfigOption *lh = coll.get_edited_preset().config.option("layer_height")) r["layer_height_mm"] = lh->getFloat();
        r["undo"] = "Preset selection is not part of the 3D undo history; select the previous preset again to revert.";
        return r;
    }, 60000);
    return o;
}

static ToolOutput save_preset(const json &args, CallContext &)
{
    const Preset::Type t         = parse_type(arg_string(args, "preset_type"));
    const std::string  name      = boost::trim_copy(arg_string(args, "name"));
    const bool         overwrite = arg_bool(args, "overwrite", false);
    if (name.empty()) throw ToolError("Preset name must not be empty.");
    if (Plater::has_illegal_filename_characters(name)) throw ToolError("Preset name contains characters not allowed in file names.");
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        PresetCollection &coll = collection(t);
        if (const Preset *existing = coll.find_preset(name, false)) {
            if (existing->is_system || existing->is_default) throw ToolError("'" + name + "' is a system preset name; choose another name.");
            if (!overwrite) throw ToolError("A user preset named '" + name + "' exists. Pass overwrite=true to replace it.");
        }
        Tab *tab = wxGetApp().get_tab(t);
        if (!tab) throw ToolError("Settings tab not available.");
        tab->save_preset(name);
        if (coll.get_selected_preset_name() != name) throw ToolError("Saving the preset failed.");
        return json{{"preset_type", scope_name(t)}, {"saved_as", name}, {"selected", true}};
    }, 60000);
    return o;
}

// ---------------------------------------------------------------------------------------------
// Application preferences: a safe subset (view and behaviour switches). Network, sync, account,
// developer and language options are deliberately excluded.

struct PrefDef
{
    const char *key;
    const char *description;
};
static const std::vector<PrefDef> &safe_prefs()
{
    static const std::vector<PrefDef> prefs = {
        {"zoom_to_mouse", "Zoom to the mouse position in the 3D view (bool)."},
        {"use_free_camera", "Free camera rotation in the 3D view (bool)."},
        {"use_perspective_camera", "Perspective instead of orthographic camera (bool)."},
        {"swap_mouse_buttons", "Swap pan and rotate mouse buttons (bool)."},
        {"reverse_mouse_wheel_zoom", "Reverse the mouse-wheel zoom direction (bool)."},
        {"auto_arrange", "Arrange the plate automatically after cloning (bool)."},
        {"auto_calculate", "Recalculate flushing volumes when a filament color changes (bool)."},
        {"show_splash_screen", "Show the splash screen at start (bool)."},
        {"use_inches", "Show lengths in inches instead of mm in the UI (bool; the MCP tools always use mm)."},
    };
    return prefs;
}

static ToolOutput get_preferences(const json &, CallContext &)
{
    ToolOutput o;
    o.structured = run_on_ui([]() {
        json list = json::array();
        for (auto &p : safe_prefs())
            list.push_back(json{{"key", p.key}, {"value", wxGetApp().app_config->get(p.key)}, {"description", p.description}});
        return json{{"preferences", list}};
    });
    return o;
}

static ToolOutput set_preference(const json &args, CallContext &)
{
    const std::string key = arg_string(args, "key");
    const bool        val = arg_bool(args, "value", false);
    if (!args.contains("value") || !args["value"].is_boolean()) throw ToolError("'value' must be true or false.");
    auto it = std::find_if(safe_prefs().begin(), safe_prefs().end(), [&](const PrefDef &p) { return key == p.key; });
    if (it == safe_prefs().end()) {
        std::string m = "Preference '" + key + "' cannot be changed through MCP. Allowed: ";
        for (size_t i = 0; i < safe_prefs().size(); ++i) m += (i ? ", " : "") + std::string(safe_prefs()[i].key);
        throw ToolError(m + ".");
    }
    ToolOutput o;
    o.structured = run_on_ui([&]() {
        AppConfig *cfg = wxGetApp().app_config;
        std::string old = cfg->get(key);
        if (key == "use_inches")
            cfg->set(key, val ? "1" : "0");
        else
            cfg->set_bool(key, val);
        cfg->save();
        plater().update_ui_from_settings();
        return json{{"key", key}, {"old", old}, {"new", cfg->get(key)}};
    });
    return o;
}

// ---------------------------------------------------------------------------------------------

void register_settings_tools(Registry &r)
{
    {
        ToolDef t;
        t.name        = "search_options";
        t.title       = "Search setting options";
        t.category    = "Settings";
        t.description = "Searches the catalogue of slicer settings (process, filament and printer options) by words in the key, "
                        "label, category or tooltip. Returns for each option: key, label, category, value type, unit, min/max, "
                        "allowed choices for enums, default, UI mode (simple/advanced/develop), which preset it belongs to, and "
                        "whether it can be overridden per object or per part. Use it to find the exact key before get_settings / "
                        "set_settings. Percent values are written like \"15%\".";
        t.input_schema = schema_object(
            json{{"query", prop_string("Words to match (all must match), e.g. 'wall loops', 'infill density', 'support'. Empty = all.")},
                 {"category", prop_string("Exact category name, e.g. 'Quality', 'Strength', 'Speed', 'Support', 'Others'.")},
                 {"preset_type", prop_enum("Only options of this preset type.", {"process", "filament", "printer"})},
                 {"per_object_only", prop_bool("Only options that can be overridden per object.")},
                 {"include_tooltips", prop_bool("Include the full help text of each option (longer output).")},
                 {"offset", prop_int("Skip this many results (pagination).", 0)},
                 {"limit", prop_int("Maximum results (default 50).", 1, 200)}});
        t.run = search_options;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_settings";
        t.title       = "Read settings";
        t.category    = "Settings";
        t.description = "Current values of setting options with their origin: the selected preset, an unsaved change in the "
                        "project, or an override on an object / part. Without object_id it reads the project values. With "
                        "object_id (and optionally volume_index) it reads what that object or part will use; with object_id and "
                        "no keys it lists that object's overrides.";
        t.input_schema = schema_object(
            json{{"keys", prop_array("Option keys, e.g. [\"wall_loops\", \"sparse_infill_density\", \"layer_height\"].", json{{"type", "string"}})},
                 {"object_id", prop_int("Read the values effective for this object.")},
                 {"volume_index", prop_int("Read the values for this part/modifier of the object (see get_object).", 0)},
                 {"include_definitions", prop_bool("Also return each option's definition (type, unit, range, choices, tooltip).")}});
        t.run = get_settings;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "set_settings";
        t.title       = "Change settings";
        t.category    = "Settings";
        t.description = "Changes one or more settings, validated against each option's definition (type, min/max, allowed "
                        "choices). Without object_id the change goes to the project's current presets exactly as if typed in "
                        "the settings tab (shown as modified, revertible in the tab; not saved to the preset until save_preset). "
                        "With object_id it sets per-object overrides (or per-part with volume_index), recorded in the undo "
                        "history. A null value removes an object override / restores the preset value. Use dry_run to validate "
                        "only. Nothing is applied if any value is invalid. Slice again to see the effect.";
        t.input_schema = schema_object(
            json{{"values", json{{"type", "object"},
                                 {"description", "Map of option key to new value: number, boolean, string (enum name or \"15%\" for percents), "
                                                 "a list for list options (a single value is applied to every entry), or null to revert."},
                                 {"additionalProperties", true}}},
                 {"object_id", prop_int("Apply as an override on this object instead of the project.")},
                 {"volume_index", prop_int("Apply on this part/modifier of the object.", 0)},
                 {"dry_run", prop_bool("Only validate and report what would change.")}},
            {"values"});
        t.read_only       = false;
        t.idempotent      = true;
        t.changes_project = true;
        t.run             = set_settings;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_preset_changes";
        t.title       = "Unsaved setting changes";
        t.category    = "Settings";
        t.description = "Lists, per preset type, the options whose current value differs from the selected preset (the unsaved "
                        "changes shown in the settings tabs), with the preset value and the current value.";
        t.input_schema = schema_object(json{{"preset_type", prop_enum("Only this preset type.", {"process", "filament", "printer"})}});
        t.run          = get_preset_changes;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "list_presets";
        t.title       = "List presets";
        t.category    = "Settings";
        t.description = "Lists the visible presets of a type (system, user and project presets) and marks the selected one. By "
                        "default only presets compatible with the selected printer. Process presets include their layer height "
                        "in mm, which is how layer-height profiles (e.g. 0.12 mm Fine, 0.20 mm Standard) are chosen.";
        t.input_schema = schema_object(json{{"preset_type", prop_enum("Preset type.", {"process", "filament", "printer"})},
                                            {"query", prop_string("Only names containing this text (case-insensitive).")},
                                            {"include_incompatible", prop_bool("Also list presets incompatible with the printer.")}},
                                       {"preset_type"});
        t.run = list_presets;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "select_preset";
        t.title       = "Select a preset";
        t.category    = "Settings";
        t.description = "Selects a printer, process or filament preset by name, like the preset combo boxes. If the current "
                        "preset has unsaved changes the call is refused unless unsaved_changes is 'keep' (carry the changed "
                        "options over to the new preset, like the app's 'Transfer') or 'discard'. With several filaments, "
                        "'filament' picks the slot (1-based). Changing the printer can change compatible process and filament presets.";
        t.input_schema = schema_object(json{{"preset_type", prop_enum("Preset type.", {"process", "filament", "printer"})},
                                            {"name", prop_string("Exact preset name from list_presets.")},
                                            {"unsaved_changes", prop_enum("What to do with unsaved changes of the current preset (default refuse).", {"refuse", "keep", "discard"})},
                                            {"filament", prop_int("Filament slot (1-based) when the project has several filaments.", 1)}},
                                       {"preset_type", "name"});
        t.read_only       = false;
        t.idempotent      = true;
        t.changes_project = true;
        t.run             = select_preset;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "save_preset";
        t.title       = "Save as user preset";
        t.category    = "Settings";
        t.description = "Saves the current values of a preset type (including unsaved changes) as a user preset with the given "
                        "name and selects it. Does not overwrite system presets; overwriting a user preset needs overwrite=true.";
        t.input_schema = schema_object(json{{"preset_type", prop_enum("Preset type.", {"process", "filament", "printer"})},
                                            {"name", prop_string("New preset name.")},
                                            {"overwrite", prop_bool("Replace an existing user preset with this name.")}},
                                       {"preset_type", "name"});
        t.read_only       = false;
        t.destructive     = false;
        t.changes_project = true;
        t.run             = save_preset;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "get_preferences";
        t.title       = "Read app preferences";
        t.category    = "Settings";
        t.description = "Reads the application preferences that this server may change (3D view and behaviour switches).";
        t.input_schema = schema_object(json::object());
        t.run          = get_preferences;
        r.add(t);
    }
    {
        ToolDef t;
        t.name        = "set_preference";
        t.title       = "Change an app preference";
        t.category    = "Settings";
        t.description = "Changes one application preference from the safe subset listed by get_preferences. Network, account, "
                        "sync, language and developer options cannot be changed through MCP.";
        t.input_schema = schema_object(json{{"key", prop_string("Preference key from get_preferences.")}, {"value", prop_bool("New value.")}},
                                       {"key", "value"});
        t.read_only       = false;
        t.changes_project = true;
        t.run             = set_preference;
        r.add(t);
    }
}

}}} // namespace Slic3r::GUI::MCP
