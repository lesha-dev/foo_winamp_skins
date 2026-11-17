#pragma once

#include <string>
#include <vector>

namespace wsz::modern {
class Surface;
}

// The modern UI as seen from the Preferences page.
namespace wsz::modern_ui {

// The selected modern skin (empty = none).
std::wstring skin_path();
// Selects a skin: loads it now when the modern UI is running, else on its next start.
void set_skin(const std::wstring& path);
// The modern UI is the running user interface.
bool active();
// The running skin's About page (Winamp's skin.about.group) drawn at w x h; false when the modern UI
// isn't running or the skin has none.
bool render_about(int w, int h, modern::Surface& out);
// The running skin's <skininfo> (name, author, comment...), empty when none.
std::wstring skin_info_text();
// The running skin's color themes (gamma sets) and the active one; empty when none is running.
std::vector<std::wstring> color_themes(std::wstring& current);
// Switches the running skin to a color theme (remembered for the skin).
void set_color_theme(const std::wstring& id);
// The running skin declares its own options (Winamp's skin options menu).
bool skin_has_options();

} // namespace wsz::modern_ui
