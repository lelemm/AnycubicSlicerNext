#pragma once

// Hooks the application calls to keep the MCP server informed. Kept tiny so that the files of other
// components only need this header.

#include <string>

namespace Slic3r { namespace GUI { namespace MCP {

// Called on the UI thread when a background slicing / export run ends (Plater::priv::on_process_completed).
void on_process_completed(int plate_index, bool success, bool cancelled, const std::string &error_message);

// Starts / stops the server according to the preferences. Call on the UI thread after the main frame exists,
// and when the MCP preferences change.
void apply_server_config();
// Stops the server (application shutdown). Safe to call more than once.
void shutdown_server();

}}} // namespace Slic3r::GUI::MCP
