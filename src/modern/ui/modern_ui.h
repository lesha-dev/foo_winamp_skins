#pragma once

#include <string>

// The modern UI as seen from the Preferences page.
namespace wsz::modern_ui {

// The selected modern skin (empty = none).
std::wstring skin_path();
// Selects a skin: loads it now when the modern UI is running, else on its next start.
void set_skin(const std::wstring& path);
// The modern UI is the running user interface.
bool active();

} // namespace wsz::modern_ui
