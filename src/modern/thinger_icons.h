#pragma once
// Our own Thinger (ComponentBucket) icons, for skins without Winamp's winamp.thinger.* bitmaps:
// 44x34 PNGs in res/thinger, built into the module as resources (thinger_icons.rc).

#include "modern/surface.h"

#include <string>

namespace wsz::modern {

enum class IconState { normal, hover, selected };

// Playlist ("pledit"), Library ("library") and Visualization ("vis"); cached. Empty for other ids or
// when the module has no such resource.
BitmapRef thinger_icon(const std::string& id, IconState state);

} // namespace wsz::modern
