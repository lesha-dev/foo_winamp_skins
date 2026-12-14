#include "modern/list_colors.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>

namespace wsz::modern {

PlaylistColors playlist_colors(const SkinData& skin) {
    PlaylistColors c{RGB(0, 0, 0), RGB(0, 255, 0), RGB(0, 0, 198), RGB(255, 255, 255)}; // Winamp's own
    if (const auto* txt = skin.file("pledit.txt")) {
        // [Text] Normal/Current/NormalBG/SelectedBG = [#]RRGGBB
        std::string s(txt->begin(), txt->end()), section;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t end = s.find_first_of("\r\n", pos);
            if (end == std::string::npos) end = s.size();
            const std::string line = trim(s.substr(pos, end - pos));
            pos = end + 1;
            if (line.size() > 1 && line[0] == '[') { section = to_lower(trim(line.substr(1, line.find(']') - 1))); continue; }
            const size_t eq = line.find('=');
            if (section != "text" || eq == std::string::npos) continue;
            const std::string key = to_lower(trim(line.substr(0, eq)));
            std::string v = trim(line.substr(eq + 1));
            if (v.empty()) continue;
            if (v[0] == '#') v.erase(0, 1);
            const unsigned long x = strtoul(v.c_str(), nullptr, 16);
            const COLORREF col = RGB((x >> 16) & 255, (x >> 8) & 255, x & 255);
            if (key == "normal") c.text = col;
            else if (key == "current") c.current = col;
            else if (key == "normalbg") c.background = col;
            else if (key == "selectedbg") c.selected_bg = col;
        }
        return c;
    }
    // Skin colors through the color theme (a color's own group, else "Text").
    auto has = [&](const char* id, uint32_t& out) {
        COLORREF v;
        if (!skin.themed_color(id, v, "text")) return false;
        out = v;
        return true;
    };
    auto color = [&](const char* id) { // SkinColor: magenta when undefined
        uint32_t v = 0xFFFF00FF;
        has(id, v);
        return v;
    };
    auto swap = [](uint32_t v) -> uint32_t { return (v & 0xFF00FF00) | ((v & 0xFF0000) >> 16) | ((v & 0xFF) << 16); };
    auto avg = [](uint32_t a, uint32_t b) -> uint32_t { return ((a >> 1) & 0xFF7F7F7F) + ((b >> 1) & 0xFF7F7F7F); };
    auto lumidiff = [](uint32_t a, uint32_t b) { // MIN((r, g), b): the red difference drops out
        const int g = std::abs(int((a >> 8) & 0xFF) - int((b >> 8) & 0xFF));
        const int bl = std::abs(int(a & 0xFF) - int(b & 0xFF));
        return std::min(g, bl);
    };
    // skin_getBitmapColor: the middle pixel, read with the 1 px wider canvas' stride off by one.
    auto bitmap_color = [&](const char* id) -> uint32_t {
        const BitmapRef bm = skin.bitmap(id);
        if (!bm) return 0xFFFF00FF;
        const int w = bm.width(), h = bm.height();
        const int i = w / 2 + (h / 2) * w + 1;
        const int x = i % (w + 1), y = i / (w + 1);
        return x < w && y < h ? bm.pixel(x, y) : 0;
    };
    // getWindowBackground: wasabi.window.background, else (Winamp: the middle of a generic window it
    // renders: the skin's frame texture, stretched over it, so its middle pixel (Toby_Keith's 400x400 bg.png:
    // black at 0,0, 193,52,24 there), else) wasabi.basetexture's first pixel: the skin's, else the system
    // skin's (ours: the same 53,53,53 as Winamp's first pixel).
    uint32_t wb = 0xFF000000;
    if (uint32_t v; has("wasabi.window.background", v)) wb = swap(v);
    else if (const BitmapRef ft = skin.defines_bitmap("wasabi.frame.basetexture") ? skin.bitmap("wasabi.frame.basetexture") : BitmapRef{})
        wb = ft.pixel(ft.width() / 2, ft.height() / 2);
    else if (const BitmapRef bt = skin.bitmap("wasabi.basetexture")) wb = bt.pixel(0, 0);

    const bool interpolate = skin.format_version() * 10 < 10;
    uint32_t text, cur, bg, selbg, v;
    // Without the skin's wasabi.list.background: Winamp's own (system-elements.xml), black there, through the
    // skin's "Display Backgrounds" gamma group (Amp3LCD's boost: 151,154,129)
    bg = (has("wasabi.list.background", v) ? v
          : skin.bitmap("wasabi.list.background") ? swap(bitmap_color("wasabi.list.background"))
                                                  : skin.filter_color(RGB(0, 0, 0), "Display Backgrounds")) & 0xFFFFFF;
    text = (has("wasabi.list.text", v) ? v : color("wasabi.edit.text")) & 0xFFFFFF;
    if (interpolate) {
        uint32_t t = text;
        t = lumidiff(t, bg) < 0x1F ? avg(text, 0xFF7F7F7F) : t;
        t = lumidiff(t, bg) < 0x1F ? avg(text, 0xFF101010) : t;
        text = t & 0xFFFFFF;
    }
    uint32_t selected;
    if (has("wasabi.list.text.selected.background", v)) {
        selected = v;
        selbg = v;
    } else {
        selected = swap(has("wasabi.list.item.selected", v) ? v : color("wasabi.tree.selected"));
        uint32_t col = swap(color("wasabi.list.column.background"));
        const uint32_t a = std::max((col & 0xFF0000) >> 16, std::max((col & 0xFF00) >> 8, col & 0xFF));
        col = a < 0x1F ? avg(wb, 0xFF000000) : col;
        const uint32_t listbkg = swap(bg);
        for (const auto& [x, y] : {std::pair{wb, 0xFF7F7F7Fu}, {listbkg, 0xFF7F7F7Fu}, {wb, 0xFFF0F0F0u},
                                   {listbkg, 0xFFF0F0F0u}, {col, 0xFFF0F0F0u}, {col, 0xFF101010u}})
            selected = lumidiff(selected, listbkg) < 0x2F ? avg(x, y) : selected;
        selected = lumidiff(selected, swap(text)) < 0x1F ? avg(selected, 0xFF101010) : selected;
        selected = lumidiff(selected, swap(text)) < 0x1F ? avg(selected, 0xFFF0F0F0) : selected;
        selected &= 0xFFFFFF;
        selbg = swap(selected);
    }
    if (has("wasabi.list.text.current", v)) cur = v;
    else {
        auto poor = [&](uint32_t x) { return lumidiff(x, text) < 0x3F || lumidiff(x, bg) < 0x2F; };
        uint32_t act = avg(selected, text);
        act = poor(act) ? avg(bg, 0xFFFFFFFF) : act;
        act = poor(act) ? avg(bg, 0xFF101010) : act;
        act = poor(act) ? avg(selected, text) : act;
        act = poor(act) ? avg(selected, bg) : act;
        act = poor(act) ? avg(text, bg) : act;
        cur = act;
    }
    return PlaylistColors{COLORREF(bg & 0xFFFFFF), COLORREF(text & 0xFFFFFF), COLORREF(selbg & 0xFFFFFF), COLORREF(cur & 0xFFFFFF)};
}

} // namespace wsz::modern
