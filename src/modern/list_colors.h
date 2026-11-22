#pragma once
// The playlist's colors as Winamp's playlist editor takes them from a modern skin (gen_ff's skin colors, or the
// skin's pledit.txt), shared by our playlist list and the test harness's stand-in for it.

#include "modern/skin_data.h"

namespace wsz::modern {

struct PlaylistColors {
    COLORREF background, text, selected_bg, current;
};

PlaylistColors playlist_colors(const SkinData& skin);

} // namespace wsz::modern
