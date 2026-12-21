#include "McpCore.hpp"

#include <wx/app.h>

#include <algorithm>
#include <cmath>
#include <thread>

namespace Slic3r { namespace GUI { namespace MCP {

Registry &Registry::instance()
{
    static Registry reg;
    return reg;
}

Registry::Registry()
{
    register_project_tools(*this);
    register_settings_tools(*this);
    register_scene_tools(*this);
    register_slice_tools(*this);
    register_ui_tools(*this);
    register_edit_tools(*this);
    register_resources_and_prompts(*this);
    // Deterministic order for tools/list.
    std::stable_sort(m_tools.begin(), m_tools.end(), [](const ToolDef &a, const ToolDef &b) { return a.name < b.name; });
}

void Registry::add(ToolDef def) { m_tools.emplace_back(std::move(def)); }
void Registry::add(ResourceDef def) { m_resources.emplace_back(std::move(def)); }
void Registry::add(PromptDef def) { m_prompts.emplace_back(std::move(def)); }

const ToolDef *Registry::find_tool(const std::string &name) const
{
    for (const ToolDef &t : m_tools)
        if (t.name == name) return &t;
    return nullptr;
}

const ResourceDef *Registry::find_resource(const std::string &uri) const
{
    for (const ResourceDef &r : m_resources)
        if (r.uri == uri) return &r;
    return nullptr;
}

const PromptDef *Registry::find_prompt(const std::string &name) const
{
    for (const PromptDef &p : m_prompts)
        if (p.name == name) return &p;
    return nullptr;
}

json Registry::tool_json(const ToolDef &t) const
{
    json j;
    j["name"]        = t.name;
    j["title"]       = t.title;
    j["description"] = t.description;
    j["inputSchema"] = t.input_schema;
    if (!t.output_schema.is_null()) j["outputSchema"] = t.output_schema;
    json ann;
    ann["title"]          = t.title;
    ann["readOnlyHint"]   = t.read_only;
    ann["destructiveHint"] = t.destructive;
    ann["idempotentHint"] = t.idempotent;
    ann["openWorldHint"]  = false;
    j["annotations"] = ann;
    return j;
}

// ---------------------------------------------------------------------------------------------

std::atomic<bool> &ui_shutting_down()
{
    static std::atomic<bool> flag{false};
    return flag;
}

namespace {
struct UiCall
{
    std::mutex              mtx;
    std::condition_variable cv;
    // 0 = queued, 1 = running, 2 = abandoned, 3 = done
    std::atomic<int>        state{0};
    std::exception_ptr      error;
    std::function<void()>   fn;
};
} // namespace

void run_on_ui_impl(std::function<void()> fn, int timeout_ms)
{
    if (ui_shutting_down()) throw ToolError("The application is closing.");
    if (wxTheApp == nullptr) throw ToolError("The application is not running.");

    auto call = std::make_shared<UiCall>();
    call->fn  = std::move(fn);
    wxTheApp->CallAfter([call]() {
        int expected = 0;
        if (!call->state.compare_exchange_strong(expected, 1)) return; // abandoned by the caller
        try {
            call->fn();
        } catch (...) {
            call->error = std::current_exception();
        }
        {
            std::lock_guard<std::mutex> lk(call->mtx);
            call->state = 3;
        }
        call->cv.notify_all();
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lk(call->mtx);
    while (call->state.load() != 3) {
        call->cv.wait_for(lk, std::chrono::milliseconds(100));
        if (call->state.load() == 3) break;
        const bool expired = std::chrono::steady_clock::now() >= deadline || ui_shutting_down();
        if (expired) {
            int expected = 0;
            if (call->state.compare_exchange_strong(expected, 2)) {
                if (ui_shutting_down()) throw ToolError("The application is closing.");
                throw ToolError("The application did not respond within " + std::to_string(timeout_ms / 1000) +
                                " s. A dialog may be open in the slicer window, or it is busy; ask the user to close it and retry.");
            }
            // Already running on the UI thread: it will finish, keep waiting (unless the app is closing).
            if (ui_shutting_down() && call->state.load() != 3) throw ToolError("The application is closing.");
        }
    }
    if (call->error) std::rethrow_exception(call->error);
}

// ---------------------------------------------------------------------------------------------

static const json &require(const json &args, const char *key)
{
    if (!args.is_object() || !args.contains(key) || args[key].is_null())
        throw ToolError(std::string("Missing required argument '") + key + "'.");
    return args[key];
}

std::string arg_string(const json &args, const char *key)
{
    const json &v = require(args, key);
    if (!v.is_string()) throw ToolError(std::string("Argument '") + key + "' must be a string.");
    return v.get<std::string>();
}

std::string arg_string(const json &args, const char *key, const std::string &def)
{
    if (!args.is_object() || !args.contains(key) || args[key].is_null()) return def;
    return arg_string(args, key);
}

int arg_int(const json &args, const char *key)
{
    const json &v = require(args, key);
    if (!v.is_number_integer() && !(v.is_number_float() && v.get<double>() == std::floor(v.get<double>())))
        throw ToolError(std::string("Argument '") + key + "' must be an integer.");
    return v.get<int>();
}

int arg_int(const json &args, const char *key, int def)
{
    if (!args.is_object() || !args.contains(key) || args[key].is_null()) return def;
    return arg_int(args, key);
}

double arg_double(const json &args, const char *key, double def)
{
    if (!args.is_object() || !args.contains(key) || args[key].is_null()) return def;
    if (!args[key].is_number()) throw ToolError(std::string("Argument '") + key + "' must be a number.");
    return args[key].get<double>();
}

bool arg_bool(const json &args, const char *key, bool def)
{
    if (!args.is_object() || !args.contains(key) || args[key].is_null()) return def;
    if (!args[key].is_boolean()) throw ToolError(std::string("Argument '") + key + "' must be true or false.");
    return args[key].get<bool>();
}

json schema_object(json properties, std::vector<std::string> required)
{
    json s;
    s["type"]       = "object";
    s["properties"] = properties.is_null() ? json::object() : properties;
    if (!required.empty()) s["required"] = required;
    s["additionalProperties"] = false;
    return s;
}

json prop_string(const std::string &description) { return json{{"type", "string"}, {"description", description}}; }

json prop_enum(const std::string &description, const std::vector<std::string> &values)
{
    return json{{"type", "string"}, {"enum", values}, {"description", description}};
}

json prop_int(const std::string &description, std::optional<int> minimum, std::optional<int> maximum)
{
    json j{{"type", "integer"}, {"description", description}};
    if (minimum) j["minimum"] = *minimum;
    if (maximum) j["maximum"] = *maximum;
    return j;
}

json prop_number(const std::string &description) { return json{{"type", "number"}, {"description", description}}; }
json prop_bool(const std::string &description) { return json{{"type", "boolean"}, {"description", description}}; }
json prop_array(const std::string &description, json items)
{
    return json{{"type", "array"}, {"items", items}, {"description", description}};
}

static size_t edit_distance(const std::string &a, const std::string &b)
{
    std::vector<size_t> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) prev[j] = j;
    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= b.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

std::vector<std::string> closest_matches(const std::string &key, const std::vector<std::string> &candidates, size_t max_results)
{
    std::vector<std::pair<size_t, std::string>> scored;
    for (const std::string &c : candidates) {
        size_t d = edit_distance(key, c);
        // Substring matches are strong hints ("wall_loop" -> "wall_loops").
        if (c.find(key) != std::string::npos || key.find(c) != std::string::npos) d = std::min<size_t>(d, 1);
        if (d <= std::max<size_t>(2, key.size() / 3)) scored.emplace_back(d, c);
    }
    std::sort(scored.begin(), scored.end());
    std::vector<std::string> out;
    for (auto &s : scored) {
        if (out.size() >= max_results) break;
        out.push_back(s.second);
    }
    return out;
}

}}} // namespace Slic3r::GUI::MCP
