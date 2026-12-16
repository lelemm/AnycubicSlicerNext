#pragma once

// User-facing parts of the MCP server: the Preferences section, the status indicator in the top bar and the
// activity log window.

class wxWindow;
class wxSizer;

namespace Slic3r { namespace GUI { namespace MCP {

// Controls for Preferences (switch, status, port, token + "copy configuration", exchange folders, activity log).
wxSizer *create_preferences_section(wxWindow *page);

// Small indicator shown next to the slice buttons while the server is enabled; green while a client is active.
// Clicking it opens the activity log.
wxWindow *create_status_indicator(wxWindow *parent);

void show_activity_log(wxWindow *parent);

}}} // namespace Slic3r::GUI::MCP
