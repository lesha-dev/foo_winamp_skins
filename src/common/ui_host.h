#pragma once

#include <string>

// The user interface (Winamp Skins): one for both engines. foobar2000's main window is a hidden window of ours,
// which stays while the engines switch: the classic engine (classic/main_window) for a classic skin, the modern
// one (modern/ui/modern_ui) for a modern skin.
namespace wsz::ui_host {

// Our user interface is foobar2000's.
bool active();

// The selected skin: the running engine's (config::modern_engine's when ours isn't the user interface). Empty = none.
std::wstring skin_path();

// Selects a skin, of either kind: loaded now, by the engine it needs (switching engines when it's the other one)
// when our user interface runs, else remembered for its start. Empty: the running engine unloads its skin.
// `interactive`: errors in a message box (classic). Call it from a place an engine can go away under: a menu
// of an engine's own window defers it (fb2k::inMainThread).
void select_skin(const std::wstring& path, bool interactive = true);

} // namespace wsz::ui_host
