#pragma once

#include <string>
#include <vector>

namespace wsz::modern {
class Surface;
}

// The modern engine: run by the user interface (common/ui_host.cpp), seen from the Preferences pages.
namespace wsz::modern_ui {

// The engine's windows and skin, while a modern skin is selected (the user interface switches engines).
void start(user_interface::HookProc_t hook);
void stop();
void activate();
void hide();
bool is_visible();

// The selected modern skin (empty = none).
std::wstring skin_path();
// Selects a skin: loads it now when the modern UI is running, else on its next start.
void set_skin(const std::wstring& path);
// Tests: skins read this time of day (ms since midnight) from now on instead of the real one (-1: real).
void set_test_clock(int time_of_day_ms);
// Tests: animations, timers and tickers on a virtual time (Engine::use_virtual_time) that stands at 0 while the
// skin loads, then advances at the real pace to ms and stands still there (as the test Winamp's gen_skintest
// clock); ms < 0: from where it is on with real time. Given before the skin loads, it applies to that load.
void set_test_time(int ms);
// Tests: Text tickers off from the next skin load (g_test_tickers_off), as the test Winamp's gen_skintest has them.
void set_test_tickers_off();
// Tests: System.messageBox to the console only (no modal popup stopping the capture), answered MSGBOX_ABORTED.
void set_test_msgbox_off();
// Tests: every window at scale 1 (Engine::set_every_scale): the running skin's now, and the next skin load's once its
// scripts have started, as the test Winamp's gen_skintest sets them.
void set_test_scale_one();
// Tests: "{item guid}/<attribute>=<value>" set in the running skin, as its script's ConfigAttribute.setData would
// (onDataChanged sent): a plan's "config" step, a setting a script's popup menu changes (Bento's top panel content).
// false: a bad spec or no running modern skin.
bool set_test_config(const std::string& spec);
// Tests: the visualizer off in the running skin (Wasabi's spectrum analyzer mode 0), as the tracks state is captured.
void set_test_vis_off();
// The modern engine runs.
bool active();
// The running skin's About page (Winamp's skin.about.group) drawn at w x h, live: opened on the first call and
// kept running (scripts, timers, fades, vis) until close_about; false when the modern UI isn't running or the
// skin has none.
bool render_about(int w, int h, modern::Surface& out);
void close_about();
// The running skin's <skininfo> (name, author, comment...), empty when none.
std::wstring skin_info_text();
// The running skin's color themes (gamma sets) and the active one; empty when none is running.
std::vector<std::wstring> color_themes(std::wstring& current);
// Switches the running skin to a color theme (remembered for the skin).
void set_color_theme(const std::wstring& id);
// Prefs Modern > Scale: whether every window shares one scale (config::modern_scale_link) and that scale (1 = 100%,
// config::modern_scale), applied to the running skin at once.
void set_scale_link(bool on);
// Prefs Modern > Fonts: Winamp's alternate font options (config::modern_alt_fonts*), applied to the running skin at once.
void set_alt_fonts(bool on, bool keep_7bit);
void set_linked_scale(double s);
// Prefs Modern > Opacity: whether every window shares one opacity (config::modern_opacity_link) and that opacity
// (percent, config::modern_opacity), applied to the running skin at once.
void set_opacity_link(bool on);
void set_linked_opacity(int pct);
// The running skin declares its own options (Winamp's skin options menu).
bool skin_has_options();
// Prefs Modern > Current Skin > Options: the skin's options as Winamp's menu has them (gen_ff's
// MenuActions::installSkinOptions): pages (submenus) and on/off options, separators left out.
struct SkinOption {
    std::wstring name;
    bool folder = false;  // a page: its children
    bool checked = false; // an option: on
    bool command = false; // an option whose value isn't 0 or 1: run (flipped, as Winamp's click) rather than ticked
    int id = -1;          // an option: for toggle_skin_option
    std::vector<SkinOption> children;
};
std::vector<SkinOption> skin_options();
// Flips an option, as a click on its menu item in Winamp (the skin's onDataChanged then runs).
void toggle_skin_option(int id);

// What opens for Winamp's own "library", "video" or "vis" window (skin TOGGLE buttons, the Thinger): the UI
// element or Columns UI panel chosen in Options (config::modern_window_*), else guid_null for none.
GUID window_element(const char* which);
// The "default" choice: Album List / Spectrum (else the first library viewer / visualization); none for video.
// "albumart": what the skin's <albumart> objects show, by default Default UI's Album Art.
GUID window_default(const char* which);
// The album art choice changed: the shown <albumart> objects take it.
void album_art_changed();
// The choice for Winamp's library, video, vis or playlists window changed: the shown holders take it.
void window_elements_changed();

} // namespace wsz::modern_ui
