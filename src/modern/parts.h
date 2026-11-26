#pragma once
// Our system skin (parts/ in the repository, a skin.xml with our own art and fonts standing in for Winamp's system
// skin; SkinData::system()): the file foo_winamp_skins-parts.zip next to this module (the component, or the
// harness), else a "parts" folder there, else WSZ_PARTS (a folder or .zip; development).

#include <string>

namespace wsz::modern {

// Where the system skin is; empty when nowhere.
std::wstring parts_path();

} // namespace wsz::modern
