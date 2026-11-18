// TrueType text drawn as Winamp's FreeType font renderer (freetypewac, freetype.wac) draws it: the modern
// engine uses it for skins older than format 1.3, as Wasabi does (newer ones get Win32 TextOut).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace wsz::modern::ft {

struct Style {
    int size = 14;   // Wasabi font size: 72/96 of it is the em in pixels
    int bold = 0;    // faux bold strength (Text's bold)
    bool italic = false;
    bool antialias = true;
};

class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // A font from file data; stem is its file name without extension (for Winamp's per-font size tweaks).
    // -1 when FreeType can't open it.
    int load(std::vector<uint8_t> data, const std::wstring& stem);
    // Winamp's chain for an id the skin doesn't define: Windows' Fonts\<id>.ttf, else Fonts\arial.ttf.
    int load_system(const std::wstring& id);

    int width(int font, const Style& st, std::wstring_view text);  // getTextWidth
    int ascent(int font, const Style& st);                         // getAscent: top of "M"
    int height(int font, const Style& st);                         // getTextHeight2: "M" top to "g" bottom + 2
    // drawText: pen at pen_x (pixels), baseline at baseline; coverage ORed into cov (bw x bh) as drawChar does.
    void draw(int font, const Style& st, std::wstring_view text, int pen_x, int baseline, std::vector<uint8_t>& cov, int bw, int bh);

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

} // namespace wsz::modern::ft
