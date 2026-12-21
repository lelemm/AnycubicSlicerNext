#pragma once

// Core types of the built-in MCP (Model Context Protocol) server: tool / resource / prompt definitions,
// the call context handed to tools, and the helper that runs code on the UI thread.
//
// Everything a tool does to the Model, the presets or any wx object goes through run_on_ui();
// the protocol and HTTP layers never touch application state directly.

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI { namespace MCP {

using json = nlohmann::ordered_json;

// Thrown by a tool when it cannot do what was asked. Becomes a tool result with isError = true,
// so the model sees the message and can correct itself. Messages must say what to do next.
class ToolError : public std::runtime_error
{
public:
    explicit ToolError(const std::string &msg, json details = json()) : std::runtime_error(msg), details(std::move(details)) {}
    json details;
};

// Thrown when the client cancelled the request (disconnect or notifications/cancelled).
class Cancelled : public std::runtime_error
{
public:
    Cancelled() : std::runtime_error("cancelled") {}
};

// Handed to every tool call.
class CallContext
{
public:
    // Reports progress; a no-op when the client did not ask for progress. `total` <= 0 means unknown.
    std::function<void(double progress, double total, const std::string &message)> progress;
    // Keeps the response stream alive and detects a closed connection (returns false when gone).
    std::function<bool()> heartbeat;
    std::shared_ptr<std::atomic<bool>> cancelled;
    std::string client_name;

    bool is_cancelled() const { return cancelled && cancelled->load(); }
    void check_cancelled() const
    {
        if (heartbeat && !heartbeat() && cancelled) cancelled->store(true);
        if (is_cancelled()) throw Cancelled();
    }
    void report(double p, double total, const std::string &msg) const
    {
        if (progress) progress(p, total, msg);
    }
};

// Result of a tool. `structured` is returned as structuredContent (and serialised into a text block);
// `content` holds extra blocks such as images.
struct ToolOutput
{
    json              structured = json::object();
    std::string       text; // optional short human-readable line placed before the JSON text
    std::vector<json> content;
};

struct ToolDef
{
    std::string name;
    std::string title;
    std::string category;    // grouping for the documentation only
    std::string description;
    json        input_schema;
    json        output_schema; // null = none declared
    bool        read_only   = true;
    bool        destructive = false;
    bool        idempotent  = true;
    bool        long_running = false; // answered as an SSE stream with progress / keep-alive
    bool        changes_project = false; // listed in the activity log, needs undo snapshot
    std::function<ToolOutput(const json &args, CallContext &ctx)> run;
};

struct ResourceDef
{
    std::string uri;
    std::string name;
    std::string title;
    std::string description;
    std::string mime_type = "application/json";
    std::function<std::string()> read;
};

struct PromptArg
{
    std::string name;
    std::string description;
    bool        required = false;
};

struct PromptDef
{
    std::string            name;
    std::string            title;
    std::string            description;
    std::vector<PromptArg> arguments;
    // Returns the "messages" array.
    std::function<json(const json &args)> get;
};

class Registry
{
public:
    static Registry &instance();

    void add(ToolDef def);
    void add(ResourceDef def);
    void add(PromptDef def);

    const std::vector<ToolDef>     &tools() const { return m_tools; }
    const std::vector<ResourceDef> &resources() const { return m_resources; }
    const std::vector<PromptDef>   &prompts() const { return m_prompts; }

    const ToolDef     *find_tool(const std::string &name) const;
    const ResourceDef *find_resource(const std::string &uri) const;
    const PromptDef   *find_prompt(const std::string &name) const;

    json tool_json(const ToolDef &t) const;

private:
    Registry();
    std::vector<ToolDef>     m_tools;
    std::vector<ResourceDef> m_resources;
    std::vector<PromptDef>   m_prompts;
};

// Registration functions, one per source file.
void register_project_tools(Registry &r);
void register_settings_tools(Registry &r);
void register_scene_tools(Registry &r);
void register_slice_tools(Registry &r);
void register_ui_tools(Registry &r);
void register_edit_tools(Registry &r);
void register_resources_and_prompts(Registry &r);

// ---------------------------------------------------------------------------------------------
// UI thread marshalling.

// Set while the server shuts down; pending UI calls are abandoned.
std::atomic<bool> &ui_shutting_down();

// Runs `fn` on the wx main thread and waits for it. If the UI thread does not pick the call up within
// `timeout_ms` (a modal dialog, a long operation), the call is abandoned (it will never run) and a
// ToolError is thrown. Exceptions thrown by `fn` are re-thrown in the calling thread.
void run_on_ui_impl(std::function<void()> fn, int timeout_ms);

template<class F> auto run_on_ui(F &&fn, int timeout_ms = 20000) -> decltype(fn())
{
    using R = decltype(fn());
    if constexpr (std::is_void_v<R>) {
        run_on_ui_impl([&fn]() { fn(); }, timeout_ms);
    } else {
        std::unique_ptr<R> out;
        run_on_ui_impl([&fn, &out]() { out = std::make_unique<R>(fn()); }, timeout_ms);
        return std::move(*out);
    }
}

// ---------------------------------------------------------------------------------------------
// Small JSON helpers for tools.

// Throws ToolError if the key is missing or has the wrong type.
std::string arg_string(const json &args, const char *key);
std::string arg_string(const json &args, const char *key, const std::string &def);
int         arg_int(const json &args, const char *key);
int         arg_int(const json &args, const char *key, int def);
double      arg_double(const json &args, const char *key, double def);
bool        arg_bool(const json &args, const char *key, bool def);

// JSON-schema building helpers.
json schema_object(json properties, std::vector<std::string> required = {});
json prop_string(const std::string &description);
json prop_enum(const std::string &description, const std::vector<std::string> &values);
json prop_int(const std::string &description, std::optional<int> minimum = {}, std::optional<int> maximum = {});
json prop_number(const std::string &description);
json prop_bool(const std::string &description);
json prop_array(const std::string &description, json items);

// Closest matches of `key` among `candidates` (for "did you mean" errors).
std::vector<std::string> closest_matches(const std::string &key, const std::vector<std::string> &candidates, size_t max_results = 3);

// Activity log entry for project-changing tools (implemented in McpActivity.cpp).
void log_activity(const std::string &client, const std::string &tool, const std::string &summary, bool ok);

}}} // namespace Slic3r::GUI::MCP
