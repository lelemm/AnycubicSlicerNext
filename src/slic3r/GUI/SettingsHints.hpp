#pragma once

// ui-next: rich hint cards for the settings sidebar.
// Content comes from resources/hints/settings_<lang>.json, keyed by option key
// ("wall_loops"), by sidebar section ("section:profile") or by settings
// category ("category:Quality"). Values shown on the card (profile value,
// current value, limits) are read from the preset bundle at show time.

#include <functional>
#include <map>
#include <string>
#include <vector>

#include <wx/string.h>
#include <wx/gdicmn.h>

class wxWindow;

namespace Slic3r {
class DynamicPrintConfig;
namespace GUI {

class HintCard;

class SettingsHints
{
public:
    struct Entry
    {
        wxString title;
        wxString text;
        wxString less_label, less_text;
        wxString more_label, more_text;
        // enum value -> explanation, kept in file order
        std::vector<std::pair<std::string, wxString>> options;
        bool     has_usual = false;
        double   usual_min = 0., usual_max = 0.;
    };

    static SettingsHints &get();

    bool has(const std::string &key);
    const Entry *find(const std::string &key);

    // Show the card for an option. Options without a written entry get a card built from their own
    // definition (description, limits, values). Returns false (and shows nothing) only when the key
    // is not a known option with a description, so the caller can fall back to its tooltip.
    // with_wiki adds the line telling that a click on the name opens the wiki page.
    bool show_for_option(const std::string &opt_key, const wxRect &anchor_screen_rect, bool with_wiki = false);
    // True when show_for_option() would show a card for this key.
    bool covers(const std::string &opt_key);
    // Show the card for a section / category key. extra_footer is appended as the last line.
    bool show_for_key(const std::string &key, const wxRect &anchor_screen_rect, const wxString &extra_footer = wxEmptyString);
    void hide();
    bool is_shown_for(const std::string &key) const;

    // Show the card while the mouse is over `win` or one of its children.
    void bind_hover(wxWindow *win, const std::string &key, std::function<wxString()> footer = nullptr);

    // Human readable value of an option, localized (enum labels, On/Off, units).
    static wxString format_value(const DynamicPrintConfig &config, const std::string &opt_key);
    // Localized label of an option, preferring the full label.
    static wxString option_label(const std::string &opt_key);
    // Like option_label(), but when another process option has the same name (e.g. "Inner wall" is both a
    // line width and a speed) the settings page is added, as the full tabs do: "Inner wall (Speed)".
    static wxString option_label_unambiguous(const std::string &opt_key);

    void reload();

private:
    SettingsHints() = default;
    void load();
    HintCard *card();

    bool                         m_loaded = false;
    std::string                  m_lang;
    std::map<std::string, Entry> m_entries;
    HintCard                    *m_popup = nullptr;
    std::string                  m_shown_key;
};

} // namespace GUI
} // namespace Slic3r
