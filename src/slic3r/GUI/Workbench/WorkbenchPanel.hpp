#pragma once
// Device tab page for Anycubic printers: our Workbench web app (resources/web/workbench) in a web view,
// served by WorkbenchHost from 127.0.0.1 together with its host bridge.

#include <wx/panel.h>
#include <wx/webview.h>

#include <memory>

namespace Slic3r { namespace GUI { namespace Workbench {

class WorkbenchHost;

// True when the selected printer is an Anycubic printer without a user-configured print host, i.e. the
// Device tab should show the Workbench instead of the print host's web UI.
bool use_workbench_for_selected_printer();

class WorkbenchPanel : public wxPanel
{
public:
    explicit WorkbenchPanel(wxWindow *parent);
    ~WorkbenchPanel() override;

    bool Show(bool show = true) override;
    // The page was taken out of the Device tab: drop printer connections; the page reloads when shown again.
    void on_removed();
    // App language / theme changed.
    void reload();

    std::shared_ptr<WorkbenchHost> host() const { return m_host; }

private:
    void load_page();
    void on_navigating(wxWebViewEvent &evt);
    void on_new_window(wxWebViewEvent &evt);

    wxWebView                      *m_browser{nullptr};
    std::shared_ptr<WorkbenchHost>  m_host;
    std::shared_ptr<bool>           m_alive;
    bool                            m_loaded{false};
};

}}} // namespace Slic3r::GUI::Workbench
