#pragma once
// ui-next print: the slicer's "Print" action for Anycubic printers that use the Workbench (no print host set).
// A click exports the sliced plate to a temporary file, switches to the Device tab and opens the send sheet there;
// the upload and start run natively in the Workbench host (CloudPrint.hpp).
// Only cloud printers can receive a job. A LAN-only setup keeps the button disabled with the reason as tooltip
// (the LAN upload format is not known, see web/workbench/CLOUD-NOTES.md F).

#include <wx/string.h>

namespace Slic3r { namespace GUI { namespace Workbench {

// The selected printer prints through the Workbench (Anycubic printer without a print host).
bool print_action_applies();
// A job can be handed over now: the Device tab exists, the user is signed in to the cloud, no send is running.
// `why` (optional) receives the reason when not.
bool print_action_ready(wxString *why = nullptr);
// UI thread. Exports the current plate and opens the send sheet in the Device tab.
void run_print_action();

}}} // namespace Slic3r::GUI::Workbench
