#pragma once
// Sign-in to the Anycubic cloud: a web dialog shows the account provider's login page (OAuth code flow, as the
// official client: redirect to acnext://login?code=...), then the code is exchanged for the cloud token.
// The exchange's request/response fields are NOT known from the official client (CLOUD-NOTES.md B); the shape
// used here is a documented guess, verified only against the mock cloud.

#include <memory>

class wxWindow;

namespace Slic3r { namespace GUI { namespace Workbench {

class CloudAccount;

// UI thread. Shows the login dialog (if the vendor folder provides a login URL) and, on success, stores the
// sign-in in `account`. Returns immediately after the dialog closes; the token exchange runs in the background.
void start_cloud_login(wxWindow *parent, std::shared_ptr<CloudAccount> account);

}}} // namespace Slic3r::GUI::Workbench
