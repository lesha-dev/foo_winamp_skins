// Text objects, fonts (skin TrueType files, system fonts, bitmap fonts) and the visualizer.
#include "modern/engine.h"
#include "modern/freetype_text.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace wsz::modern {

bool g_test_tickers_off = false;

namespace {

// Family name from a TrueType/OpenType 'name' table (nameID 1).
std::wstring ttf_family(const std::vector<uint8_t>& d) {
    auto u16 = [&](size_t o) -> unsigned { return o + 2 <= d.size() ? (d[o] << 8) | d[o + 1] : 0; };
    auto u32 = [&](size_t o) -> uint32_t { return o + 4 <= d.size() ? (uint32_t(u16(o)) << 16) | u16(o + 2) : 0; };
    if (d.size() < 12) return {};
    const unsigned ntables = u16(4);
    for (unsigned i = 0; i < ntables; ++i) {
        const size_t rec = 12 + size_t(i) * 16;
        if (rec + 16 > d.size()) break;
        if (std::memcmp(&d[rec], "name", 4) != 0) continue;
        const size_t tab = u32(rec + 8);
        const unsigned count = u16(tab + 2);
        const size_t strings = tab + u16(tab + 4);
        std::wstring mac;
        for (unsigned k = 0; k < count; ++k) {
            const size_t r = tab + 6 + size_t(k) * 12;
            const unsigned platform = u16(r), name_id = u16(r + 6), len = u16(r + 8), off = u16(r + 10);
            if (name_id != 1) continue;
            const size_t s = strings + off;
            if (s + len > d.size()) continue;
            if (platform == 3 || platform == 0) {
                std::wstring w;
                for (unsigned j = 0; j + 1 < len; j += 2) w += wchar_t((d[s + j] << 8) | d[s + j + 1]);
                if (!w.empty()) return w;
            } else if (platform == 1 && mac.empty()) {
                for (unsigned j = 0; j < len; ++j) mac += wchar_t(d[s + j]);
            }
        }
        return mac;
    }
    return {};
}

// The face Winamp's Win32 font renderer gives a font file it loads (TrueTypeFont_Win32::filenameToFontFace): the
// last Macintosh-platform full name (platform 1, name 4) in its name table, or none. Windows' own font files no
// longer have Macintosh names, so it creates them by an empty face name: GDI's default, Arial's metrics.
std::wstring ttf_winamp_face(const std::vector<uint8_t>& d) {
    auto u16 = [&](size_t o) -> unsigned { return o + 2 <= d.size() ? (d[o] << 8) | d[o + 1] : 0; };
    auto u32 = [&](size_t o) -> uint32_t { return o + 4 <= d.size() ? (uint32_t(u16(o)) << 16) | u16(o + 2) : 0; };
    if (d.size() < 12) return {};
    const unsigned ntables = std::min(u16(4), 40u);
    for (unsigned i = 0; i < ntables; ++i) {
        const size_t rec = 12 + size_t(i) * 16;
        if (rec + 16 > d.size()) break;
        if (std::memcmp(&d[rec], "name", 4) != 0) continue;
        const size_t tab = u32(rec + 8);
        const unsigned count = u16(tab + 2);
        const size_t strings = tab + u16(tab + 4);
        std::wstring name;
        for (unsigned k = 0; k < count; ++k) {
            const size_t r = tab + 6 + size_t(k) * 12;
            if (u16(r) != 1 || u16(r + 6) != 4) continue;
            const unsigned len = std::min(u16(r + 8), 255u), off = u16(r + 10);
            const size_t s = strings + off;
            if (s + len > d.size()) continue;
            name.clear();
            for (unsigned j = 0; j < len; ++j) name += wchar_t(d[s + j]); // code page 1252 there
        }
        return name;
    }
    return {};
}

// Glyph cell in a bitmap font (Winamp text.bmp layout): column, row.
bool bitmap_glyph(wchar_t ch, int& col, int& row) {
    switch (ch) {
    case L'Ä': case L'ä': col = 2; row = 2; return true; // A umlaut
    case L'Ö': case L'ö': col = 1; row = 2; return true;
    case L'Å': case L'å': col = 0; row = 2; return true;
    default: break;
    }
    if (ch >= L'A' && ch <= L'Z') { col = ch - L'A'; row = 0; return true; }
    if (ch >= L'a' && ch <= L'z') { col = ch - L'a'; row = 0; return true; }
    if (ch == L' ') { col = 30; row = 0; return true; }
    if (ch == L'"') { col = 26; row = 0; return true; }
    if (ch == L'@') { col = 27; row = 0; return true; }
    if (ch >= L'0' && ch <= L'9') { col = ch - L'0'; row = 1; return true; }
    row = 1;
    switch (ch) {
    case L'.': col = 11; return true;
    case L':': col = 12; return true;
    case L'(': col = 13; return true;
    case L')': col = 14; return true;
    case L'-': col = 15; return true;
    case L'\'': case L'`': col = 16; return true;
    case L'!': col = 17; return true;
    case L'_': col = 18; return true;
    case L'+': col = 19; return true;
    case L'\\': col = 20; return true;
    case L'/': col = 21; return true;
    case L'[': case L'{': case L'<': col = 22; return true;
    case L']': case L'}': case L'>': col = 23; return true;
    case L'~': case L'^': col = 24; return true;
    case L'&': col = 25; return true;
    case L'%': col = 26; return true;
    case L',': col = 27; return true;
    case L'=': col = 28; return true;
    case L'$': col = 29; return true;
    case L'#': col = 30; return true;
    case L'?': col = 3; row = 2; return true;
    case L'*': col = 4; row = 2; return true;
    default: col = 30; row = 0; return true;
    }
}

std::wstring format_time(int ms, bool hours) {
    if (ms < 0) ms = 0;
    int s = ms / 1000;
    wchar_t buf[32];
    if (hours && s >= 3600) swprintf(buf, 32, L"%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else swprintf(buf, 32, L"%d:%02d", s / 60, s % 60);
    return buf;
}

} // namespace

struct Engine::FontCache {
    std::map<std::string, std::wstring> faces; // font id -> installed family
    std::vector<HANDLE> resources;
    std::map<std::wstring, HFONT> fonts;
    HDC dc = nullptr;
    std::unique_ptr<ft::Renderer> ft;
    std::map<std::string, int> ft_fonts; // font id -> FreeType font
    ~FontCache() {
        for (auto& [k, f] : fonts) DeleteObject(f);
        for (HANDLE h : resources) RemoveFontMemResourceEx(h);
        if (dc) DeleteDC(dc);
    }
};

void Engine::FontCacheDeleter::operator()(FontCache* f) const { delete f; }

namespace {

// Whether Windows has a font of that face installed (not one of the process's private ones: asked before ours is added;
// one added for a skin before is removed with its engine's FontCache)
bool installed_face(const std::wstring& face) {
    if (face.empty() || face.size() >= LF_FACESIZE) return false;
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(lf.lfFaceName, face.c_str(), _TRUNCATE);
    HDC dc = GetDC(nullptr);
    bool found = false;
    EnumFontFamiliesExW(dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int {
        *reinterpret_cast<bool*>(p) = true;
        return 0;
    }, reinterpret_cast<LPARAM>(&found), 0);
    ReleaseDC(nullptr, dc);
    return found;
}

std::wstring face_for(Engine& e, Engine::FontCache& fc, const std::string& font, bool& bitmap, const FontDef*& def) {
    if (font == kEditStockFont) { // the stock font itself (text_font)
        def = nullptr;
        bitmap = false;
        return {};
    }
    def = e.skin().font(font);
    bitmap = def && def->bitmap;
    if (bitmap) return {};
    if (def && !def->face.empty()) return def->face; // a Windows font (face=: ours)
    auto it = fc.faces.find(to_lower(font));
    if (it != fc.faces.end()) return it->second;
    std::wstring face;
    if (def) {
        if (const auto* data = e.skin().font_file(*def)) {
            // TrueTypeFont_Win32::addFontResource: the face filenameToFontFace reads, the Macintosh full name (a
            // skin's fonts of one family told apart: Kepler_1.1's "Hemi Head 426 Fixed" beside its Regular); the
            // family name for a file without one (Winamp would get GDI's default font) and for the system skin's own
            // fonts, stand-ins whose Macintosh name GDI may not know (basic4.ttf's "Basic Regular" for "Basic⁴")
            if (!def->system) face = ttf_winamp_face(*data);
            if (face.empty()) face = ttf_family(*data);
            // TrueTypeFont_Win32::addFontResource adds it with AddFontResourceW (a temp file), which leaves an
            // installed font of that face drawn as installed: Braun_CC_50's arial.ttf, an older Arial, doesn't
            // replace Windows' for its texts. Ours is private (AddFontMemResourceEx), which would: not added then.
            if (!installed_face(face)) {
                DWORD n = 0;
                if (HANDLE h = AddFontMemResourceEx(const_cast<uint8_t*>(data->data()), DWORD(data->size()), nullptr, &n))
                    fc.resources.push_back(h);
            }
        }
    }
    // Unknown ids (e.g. Winamp's own "wasabi.font.*") fall back to Arial. A name is a Windows font only when
    // Windows' Fonts folder has <name>.ttf (Font::requestSkinFont), else Winamp's default font, Arial at 100%
    // (options.cpp "Default font", "Default font scale"): Ebonite's "Trebuchet MS" (trebuc.ttf) is drawn in Arial.
    if (face.empty()) {
        face = L"Arial";
        if (!font.empty() && font.find('.') == std::string::npos) {
            wchar_t win[MAX_PATH] = {};
            GetWindowsDirectoryW(win, MAX_PATH);
            // the file found: the face its name table gives Winamp (ttf_winamp_face), none: Arial's (GDI's default)
            const std::wstring path = std::wstring(win) + L"\\Fonts\\" + widen(font) + L".ttf";
            const DWORD a = GetFileAttributesW(path.c_str());
            if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
                std::vector<uint8_t> data;
                if (HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); h != INVALID_HANDLE_VALUE) {
                    data.resize(GetFileSize(h, nullptr));
                    DWORD got = 0;
                    if (data.empty() || !ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr)) data.clear();
                    data.resize(got);
                    CloseHandle(h);
                }
                if (const std::wstring f = ttf_winamp_face(data); !f.empty()) face = f;
            }
        }
    }
    fc.faces[to_lower(font)] = face;
    return face;
}

// The FreeType font for a text's font id, as Winamp's FreeType renderer loads it, or -1 for GDI: skins of format
// 1.3 and later get Wasabi's Win32 TextOut renderer instead, and bitmap fonts aren't TrueType.
int ft_font_for(Engine& e, Engine::FontCache& fc, const std::string& font) {
    if (e.skin().format_version() >= 1.3 || font == kEditStockFont) return -1;
    const std::string key = to_lower(font);
    auto it = fc.ft_fonts.find(key);
    if (it != fc.ft_fonts.end()) return it->second;
    if (!fc.ft) fc.ft = std::make_unique<ft::Renderer>();
    int f = -1;
    const FontDef* def = e.skin().font(font);
    if (def && (def->bitmap || def->px > 0)) { // bitmap, or fixed size (ours): GDI
        fc.ft_fonts[key] = -1;
        return -1;
    }
    if (def)
        // A CFF font (.otf, "OTTO"): Winamp's FreeType renderer draws Arial in its place (Shield_Amp's MyriadPro-Regular.otf,
        // Bingo!_Red_Chilli_Bijli's MyriadPro-Black.otf in the captures), so it falls back as an unloadable file
        if (const auto* data = e.skin().file(def->file); data && !(data->size() >= 4 && std::memcmp(data->data(), "OTTO", 4) == 0)) {
            // Its face name for the size tweaks: the file name up to its first dot.
            std::wstring stem = widen(def->file);
            if (const size_t slash = stem.find_last_of(L"/\\"); slash != std::wstring::npos) stem.erase(0, slash + 1);
            if (const size_t dot = stem.find(L'.'); dot != std::wstring::npos) stem.erase(dot);
            f = fc.ft->load(*data, stem);
        }
    // Not defined or not loadable: Windows' Fonts\<id>.ttf, else Arial (Font::requestSkinFont).
    if (f < 0) f = fc.ft->load_system(widen(font));
    fc.ft_fonts[key] = f;
    return f;
}

ft::Style ft_style(const Text& st) {
    ft::Style s;
    s.size = st.font_size;
    s.bold = st.bold ? std::max(1, st.bold_strength) : 0;
    s.italic = st.italic;
    s.antialias = st.antialias;
    return s;
}

// The text as the font shows it: in capitals for a font with uppercase=1.
std::wstring as_font_draws(const std::wstring& t, const FontDef* def) {
    if (!def || !def->uppercase || t.empty()) return t;
    std::wstring u = t;
    CharUpperBuffW(u.data(), DWORD(u.size()));
    return u;
}

// size: Wasabi's (fontsize=), or -em in pixels. width: the characters' average width in pixels, 0: the font's own.
HFONT get_font(Engine::FontCache& fc, const std::wstring& face, int size, bool bold, bool italic, bool aa, int width = 0, bool cleartype = false) {
    const std::wstring key = face + L"|" + std::to_wstring(size) + L"|" + std::to_wstring(width) + (bold ? L"b" : L"") + (italic ? L"i" : L"") +
                             (aa ? L"a" : L"") + (aa && cleartype ? L"c" : L"");
    auto it = fc.fonts.find(key);
    if (it != fc.fonts.end()) return it->second;
    const int height = size < 0 ? -size : std::max(1, MulDiv(size, 72, 96));
    HFONT f = CreateFontW(-height, width, 0, 0, bold ? FW_BOLD : FW_NORMAL, italic, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, aa ? (cleartype ? CLEARTYPE_QUALITY : ANTIALIASED_QUALITY) : NONANTIALIASED_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, face.c_str());
    fc.fonts[key] = f;
    return f;
}

// The GDI font a Text draws with: a fixed-size font (FontDef::px, ours) as defined; else as the Text asks,
// bold as FW_BOLD at any size (TrueTypeFont_Win32::MakeFont: Danielle_Fishel_Double_Diamond_1_1's current theme).
HFONT text_font(Engine::FontCache& fc, const std::wstring& face, const FontDef* def, const Text& st, bool& faux_bold, bool cleartype = false) {
    if (st.font == kEditStockFont) {
        SetTextCharacterExtra(fc.dc, 0);
        faux_bold = false;
        return HFONT(GetStockObject(ANSI_VAR_FONT));
    }
    if (def && def->px > 0) {
        faux_bold = def->faux_bold;
        SetTextCharacterExtra(fc.dc, def->spacing);
        return get_font(fc, face, -def->px, false, false, def->antialias < 0 ? st.antialias : def->antialias != 0, def->width);
    }
    SetTextCharacterExtra(fc.dc, 0);
    faux_bold = false;
    return get_font(fc, face, st.font_size, st.bold && !faux_bold, st.italic, st.antialias, 0, cleartype);
}

// Winamp's Win32 font renderer (format 1.3+ skins: Font::requestSkinFont) makes antialiased fonts with CLEARTYPE_QUALITY
// and keeps each channel's coverage while Windows' font smoothing type is ClearType (TrueTypeFont_Win32::MakeFont,
// restoreCanvas); our own fixed-size fonts stay greyscale
bool win32_cleartype(Engine& e, const FontDef* def, const Text& st) {
    if (!st.antialias || e.skin().format_version() < 1.3 || (def && def->px > 0)) return false;
    static const bool on = [] {
        UINT type = 0;
        return SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0, &type, 0) && type == FE_FONTSMOOTHINGCLEARTYPE;
    }();
    return on;
}

} // namespace

int Engine::measure_text(const std::wstring& text_in, const Text& st) {
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    const std::wstring face = face_for(*this, *m_fonts, st.font, bitmap, def);
    const std::wstring text = as_font_draws(text_in, def);
    if (bitmap) return int(text.size()) * (def->charwidth + def->hspacing);
    if (const int f = ft_font_for(*this, *m_fonts, st.font); f >= 0) return m_fonts->ft->width(f, ft_style(st), text);
    if (!m_fonts->dc) m_fonts->dc = CreateCompatibleDC(nullptr);
    bool faux_bold = false; // as draw_text
    HGDIOBJ old = SelectObject(m_fonts->dc, text_font(*m_fonts, face, def, st, faux_bold, win32_cleartype(*this, def, st)));
    SIZE sz{};
    if (def && def->charwidth > 0) sz.cx = int(text.size()) * def->charwidth; // ours: fixed cells
    else GetTextExtentPoint32W(m_fonts->dc, text.c_str(), int(text.size()), &sz);
    SelectObject(m_fonts->dc, old);
    return sz.cx + (faux_bold ? 1 : 0);
}

std::wstring Engine::ellipsize(const std::wstring& text_in, const Text& st, int w) {
    if (w <= 0 || text_in.empty() || measure_text(text_in, st) <= w) return text_in;
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    const std::wstring face = face_for(*this, *m_fonts, st.font, bitmap, def);
    if (!bitmap && ft_font_for(*this, *m_fonts, st.font) < 0 && !(def && def->charwidth > 0)) {
        if (!m_fonts->dc) m_fonts->dc = CreateCompatibleDC(nullptr);
        bool faux_bold = false;
        HGDIOBJ old = SelectObject(m_fonts->dc, text_font(*m_fonts, face, def, st, faux_bold, win32_cleartype(*this, def, st)));
        std::wstring buf = as_font_draws(text_in, def);
        buf.resize(buf.size() + 4); // DT_MODIFYSTRING: room for the ellipsis
        // TrueTypeFont_Win32::textOutEllipsed's flags (no DT_SINGLELINE), drawn on the measuring DC's 1x1 bitmap
        RECT r{0, 0, w, text_height(st)};
        DrawTextW(m_fonts->dc, buf.data(), int(wcslen(buf.c_str())), &r, DT_NOPREFIX | DT_END_ELLIPSIS | DT_NOCLIP | DT_MODIFYSTRING);
        SelectObject(m_fonts->dc, old);
        buf.resize(wcslen(buf.c_str()));
        return buf;
    }
    // FreeTypeFont::textOutEllipsed (freetypewac): the longest start that fits in w less the width of "...", whose last
    // character "..." then overwrites (its loop clears one character behind the one it measures): MMD3's playlists
    // list, "Playlist Title" in 19 px: "Pl" fits, "P..." shown
    const size_t n = text_in.size();
    const int limit = w - measure_text(L"...", st);
    size_t q = n;
    while (q > 0 && measure_text(text_in.substr(0, std::min(q + 1, n)), st) > limit) --q;
    return text_in.substr(0, q) + L"...";
}

int Engine::wasabi_width_pad(const Text& st) {
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    face_for(*this, *m_fonts, st.font, bitmap, def);
    if (bitmap || (def && def->px > 0) || ft_font_for(*this, *m_fonts, st.font) >= 0) return 0;
    return 2;
}

bool Engine::uses_freetype(const Text& st) {
    if (!m_fonts) m_fonts.reset(new FontCache());
    return ft_font_for(*this, *m_fonts, st.font) >= 0;
}

// TrueTypeFont_Win32::getTextExtent: the width plus VERTICAL_LPADDING (0) and VERTICAL_RPADDING (2), for the texts
// Wasabi's Win32 renderer draws (format 1.3+ skins' TrueType fonts; not bitmap fonts nor the stock edit font)
int Engine::win32_width_pad(const Text& st) {
    if (skin().format_version() < 1.3 || st.font == kEditStockFont) return 0;
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    face_for(*this, *m_fonts, st.font, bitmap, def);
    return bitmap || ft_font_for(*this, *m_fonts, st.font) >= 0 ? 0 : 2;
}

int Engine::text_height(const Text& st) {
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    const std::wstring face = face_for(*this, *m_fonts, st.font, bitmap, def);
    if (bitmap) return def->charheight;
    if (def && def->cap > 0) return def->charheight > 0 ? def->charheight : def->cap + 1; // ours, as a bitmap font's cell
    if (const int f = ft_font_for(*this, *m_fonts, st.font); f >= 0) return m_fonts->ft->height(f, ft_style(st));
    if (!m_fonts->dc) m_fonts->dc = CreateCompatibleDC(nullptr);
    bool faux_bold = false;
    HGDIOBJ old = SelectObject(m_fonts->dc, text_font(*m_fonts, face, def, st, faux_bold, win32_cleartype(*this, def, st)));
    TEXTMETRICW tm{};
    GetTextMetricsW(m_fonts->dc, &tm);
    SelectObject(m_fonts->dc, old);
    return int(tm.tmHeight) + 2;
}

bool Engine::win32_truetype(const Text& st) {
    if (skin().format_version() < 1.3) return false;
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    face_for(*this, *m_fonts, st.font, bitmap, def);
    return !bitmap && ft_font_for(*this, *m_fonts, st.font) < 0 && !(def && def->px > 0);
}

void Engine::draw_text(Surface& s, const RECT& r, const std::wstring& text_in, const Text& st, int alpha, int scroll, bool skin_text) {
    if (text_in.empty() || r.right <= r.left || r.bottom <= r.top) return;
    if (!m_fonts) m_fonts.reset(new FontCache());
    bool bitmap = false;
    const FontDef* def = nullptr;
    const std::wstring face = face_for(*this, *m_fonts, st.font, bitmap, def);
    const std::wstring text = as_font_draws(text_in, def);
    const int tw = measure_text(text, st);
    const int rw = r.right - r.left, rh = r.bottom - r.top;
    // A skin Text wider than its box (Wasabi's Text::getBufferPaintSize): drawn into a buffer of the text's width + 4
    // at x 2 (our r.left) with width + 2, aligned in that, and shown from the buffer's left (or the ticker's
    // position): +1 px centred, +2 right-aligned, never clipped to its middle.
    // That buffer is used from a text 4 px narrower than the box (our r, 2 px in: tw > rw - 2), so a text that
    // nearly fills its box sits 1 px right of its middle (CarlosPs_Nokia_3650's "Choose": 47 px in 50).
    const bool wider = skin_text ? tw > rw - 2 : tw > rw;
    // Win32 TrueType (format 1.3+): Wasabi measures the line with VERTICAL_RPADDING (+2), so its buffer is 2 px wider and
    // DrawTextW centres the line in a rect of the buffer's width - 2: 2 px in, not 1 (Baroque's title)
    const bool gdi_tt = !bitmap && ft_font_for(*this, *m_fonts, st.font) < 0 && !(def && def->px > 0);
    // ...and aligns it with DrawTextW (DT_CENTER / DT_RIGHT), on the width DrawTextW measures (DT_CALCRECT), which can be
    // less than GetTextExtentPoint32's (Danielle_Fishel_Double_Diamond_1_1's title: 635 for 637, 1 px further right)
    int aw = tw;
    if (skin_text && gdi_tt && st.font != kEditStockFont && st.align != "left" && !text.empty() && !(def && def->charwidth > 0)) {
        if (!m_fonts->dc) m_fonts->dc = CreateCompatibleDC(nullptr);
        bool fb = false;
        HGDIOBJ old = SelectObject(m_fonts->dc, text_font(*m_fonts, face, def, st, fb, win32_cleartype(*this, def, st)));
        RECT cr{0, 0, 0, 0};
        DrawTextW(m_fonts->dc, text.c_str(), int(text.size()), &cr, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(m_fonts->dc, old);
        if (cr.right > 0) aw = std::min(tw, int(cr.right));
    }
    // Win32 TrueType right-aligned: its buffer is 2 px wider too, and the line still fits its width - 2 there, so
    // DT_RIGHT puts it 4 px in (Braun_CC_50's "44100" in its 20 px box)
    const int over_pen = skin_text && wider ? (st.align == "center" ? (gdi_tt ? (tw + 4 - aw) / 2 : 1) : st.align == "right" ? (gdi_tt ? 4 : 2) + tw - aw : 0) : 0;
    int x;
    const bool centred = !(wider && (st.ticker || skin_text)) && st.align == "center";
    if (st.ticker && tw > rw) x = r.left - scroll + over_pen;
    else if (skin_text && wider) x = r.left + over_pen;
    else if (centred) x = r.left + (rw - aw) / 2;
    else if (st.align == "right") x = r.right - aw;
    else x = r.left;
    x += st.offset_x;
    if (m_own_font_fill && def && def->system) { // fallback_texture_area: where text in the system skin's fonts shows
        s.fill(RECT{std::max<LONG>(r.left, x), r.top, std::min<LONG>(r.right, x + tw), r.bottom}, m_own_font_fill);
        return;
    }

    if (bitmap) {
        // BitmapFont::setFontBitmap: the file in the skin, else file= is a bitmap element
        BitmapRef img = m_skin->bitmap(def->file);
        if (!img && !def->element.empty()) img = m_skin->bitmap(def->element);
        const int cw = def->charwidth, ch = def->charheight;
        if (!img || cw <= 0 || ch <= 0) return;
        const int adv = cw + def->hspacing;
        // BitmapFont::do_textOut: each line starts hspacing / 2 in; right-aligned it ends there past the box
        // (x2 - n * adv + hs / 2), centred it's halfway to that (x + (hs / 2 + w - n * adv) / 2)
        const int pad = def->hspacing / 2;
        // Wasabi's shadow pass (see finish below) with a bitmap font: the glyphs once more, at the shadow offset (a
        // bitmap font has no colour), before the text; left-aligned times always have it (Noinc's numfont: its
        // translucent outline blended twice)
        const bool shadow_pass = st.shadow || st.shadow_x || st.shadow_y;
        if (centred) x = r.left + (pad + rw - tw) / 2 + st.offset_x;
        // centred and wider than the box: in its buffer, the text's width + 2 (over_pen 1), the half spacing is
        // halved with the rest: x + (hs / 2 + 2) / 2 (Echerry's hspacing -5: +0, not 1 - 2)
        else if (over_pen == 1) x += (pad + 2) / 2 - over_pen;
        else x += pad;
        if (st.wrap && adv > 0) {
            // Word wrap down from where Text::onPaint puts it: centred (valign other than top) on getTextHeight, a
            // bitmap font's charheight, one line whatever their number (Nintendo's frame title: y=-4 h=18 in its
            // 11 px titlebar). Whole words per line, a word longer than a line is cut.
            const size_t per_line = size_t(std::max(1, rw / adv));
            int y0 = r.top + st.offset_y;
            if (st.valign != "top" && st.valign != "bottom") y0 += (rh - ch) / 2;
            for (int pass = shadow_pass ? 0 : 1; pass < 2; ++pass) {
            const int dx = pass ? 0 : st.shadow_x;
            int y = y0 + (pass ? 0 : st.shadow_y);
            size_t i = 0;
            while (i < text.size() && y < r.bottom) {
                while (i < text.size() && text[i] == L' ') ++i;
                size_t end = std::min(text.size(), i + per_line);
                // ours: a line break ends the line (Winamp's bitmap fonts draw it as a glyph)
                const size_t nl = text.find(L'\n', i);
                const bool hard = nl != std::wstring::npos && nl <= end;
                if (hard) end = nl;
                else if (end < text.size() && text[end] != L' ') {
                    const size_t sp = text.rfind(L' ', end);
                    if (sp != std::wstring::npos && sp > i) end = sp;
                }
                std::wstring line = text.substr(i, end - i);
                while (!line.empty() && line.back() == L' ') line.pop_back();
                const int lw = int(line.size()) * adv;
                int lx = r.left + st.offset_x + pad + dx;
                if (st.align == "center") lx = r.left + st.offset_x + (pad + rw - lw) / 2 + dx;
                else if (st.align == "right") lx = r.right - lw + st.offset_x + pad + dx;
                for (wchar_t c : line) {
                    int col, row;
                    bitmap_glyph(c, col, row);
                    s.draw(img, RECT{col * cw, row * ch, col * cw + cw, row * ch + ch}, RECT{lx, y, lx + cw, y + ch}, alpha);
                    lx += adv;
                }
                y += ch + def->vspacing;
                i = hard ? end + 1 : end;
            }
            }
            return;
        }
        int y = r.top + st.offset_y;
        if (st.valign == "center") y += (rh - ch) / 2;
        else if (st.valign == "bottom") y = r.bottom - ch;
        auto draw_run = [&](int x0, int y) {
            int cx = x0;
            for (wchar_t c : text) {
                int col, row;
                bitmap_glyph(c, col, row);
                const RECT src{col * cw, row * ch, col * cw + cw, row * ch + ch};
                s.draw(img, src, RECT{cx, y, cx + cw, y + ch}, alpha);
                cx += cw + def->hspacing;
            }
        };
        if (shadow_pass) draw_run(x + st.shadow_x, y + st.shadow_y);
        draw_run(x, y);
        return;
    }

    // TrueType coverage (cov, bw x bh) at x/y, tinted.
    auto finish = [&](const std::vector<uint8_t>& cov, int bw, int bh, int bx, int by, bool clip) {
        auto blit = [&](int x0) {
            // Wasabi draws the shadow pass only at a non-zero offset (bar the left-aligned time quirk below)
            if (st.shadow || st.shadow_x || st.shadow_y) s.blend_mask(cov, bw, bh, x0 + st.shadow_x, by + st.shadow_y, st.shadow_color, alpha);
            s.blend_mask(cov, bw, bh, x0, by, st.color, alpha);
        };
        if (clip) s.push_clip(r); // the rest of the line stays hidden, as in Winamp
        blit(bx);
        if (clip) s.pop_clip();
    };

    if (const int ftf = ft_font_for(*this, *m_fonts, st.font); ftf >= 0) {
        // Winamp's FreeType renderer: the text drawn into a bitmap with its baseline at the top of "M", the
        // bitmap blitted 1 + 2 px below the y Text asks for (textOut's y++ and VERTICAL_TPADDING); x++ and
        // HORIZONTAL_LPADDING (-1) cancel out.
        ft::Renderer& fr = *m_fonts->ft;
        const ft::Style fs = ft_style(st);
        const int asc = fr.ascent(ftf, fs), lh = fr.height(ftf, fs);
        if (st.wrap) {
            // Explicit lines, each wider than the box broken at its spaces (ours, see the GDI path below), ascent +
            // descent apart.
            std::vector<std::wstring> lines;
            for (size_t i = 0; i <= text.size();) {
                const size_t e = std::min(text.find(L'\n', i), text.size());
                const std::wstring l = text.substr(i, e - i);
                i = e + 1;
                if (fr.width(ftf, fs, l) <= rw) {
                    lines.push_back(l);
                    continue;
                }
                for (size_t a = 0; a < l.size();) {
                    size_t best = std::wstring::npos;
                    for (size_t j = a;;) { // the most whole words that fit (at least one: a longer word is cut)
                        const size_t w = std::min(l.find(L' ', j), l.size());
                        if (best != std::wstring::npos && fr.width(ftf, fs, l.substr(a, w - a)) > rw) break;
                        best = w;
                        if (w >= l.size()) break;
                        j = w + 1;
                    }
                    lines.push_back(l.substr(a, best - a));
                    a = best;
                    while (a < l.size() && l[a] == L' ') ++a;
                }
            }
            int longest = 0;
            for (const auto& l : lines) longest = std::max(longest, fr.width(ftf, fs, l));
            // A Text with no h of its own draws its lines below the box too, past it within the parent
            // (Freeform_Simpsons_Skin's About: a Wasabi:Text 12 px tall from wasabi.text.group shows its three
            // lines in Winamp); with an h they are cut (Energy3's 13 px check box label keeps one line)
            const int need = lh * int(lines.size());
            const bool below = !st.h_set && need > rh;
            // every line drawn, then centred and cut at the box: a buffer of the box's height would lose the lines
            // past it before the centring moves them up (H2O_Liquid's CPU-Usage text: 9 lines in 5, Bubbles gone)
            const int bw = std::max({1, rw, longest + 4}), bh = std::max({1, rh, need});
            std::vector<uint8_t> cov(size_t(bw) * bh);
            for (size_t k = 0; k < lines.size() && int(k) * lh < bh; ++k) fr.draw(ftf, fs, lines[k], 0, asc + int(k) * lh, cov, bw, bh);
            // Text::onPaint centres it as unwrapped text, on getTextHeight: the line height times the lines
            // (valign top: at the top; Wasabi has no bottom case there). Street_Fighter_Modern_v2's PLTime.
            int ty = r.top + st.offset_y;
            if (st.valign != "top" && st.valign != "bottom") ty += (rh - lh * int(lines.size())) / 2;
            const RECT own_clip = s.clip();
            if (below) {
                RECT oc = s.outer_clip();
                oc.left = std::max(oc.left, own_clip.left); // still cut at the box's sides
                oc.right = std::min(oc.right, own_clip.right);
                oc.top = std::max(oc.top, own_clip.top);
                s.set_clip(oc);
            }
            finish(cov, bw, bh, r.left + st.offset_x, ty + 3, longest + 4 > rw - 2 && !below);
            if (below) s.set_clip(own_clip);
            return;
        }
        // Text::onPaint + textOut2: a bitmap the box's width (+1) and height, the text aligned in it unless it's
        // wider than the box; centred vertically on its "Mg" height (integer division).
        const bool scrolling = st.ticker && tw > rw;
        int pen = over_pen;
        // a skin Text wider than its box keeps over_pen (its buffer, above); anything else is centred even when wider,
        // from left of the box (textOut2: (w - width) / 2, negative too: Bubble_Tea's 31 px "AUTO" button in 29)
        if (!scrolling && !(wider && skin_text)) {
            if (st.align == "center") pen = (rw - tw) / 2;
            else if (st.align == "right") pen = rw - tw;
        }
        const int bw = std::min((scrolling ? tw + over_pen : rw) + 1, 8192), bh = std::max(1, rh);
        std::vector<uint8_t> cov(size_t(bw) * bh);
        fr.draw(ftf, fs, text, pen, asc, cov, bw, bh);
        int ty = r.top + st.offset_y;
        if (st.valign == "bottom") ty = r.bottom - lh + st.offset_y;
        else if (st.valign != "top") ty += (rh - lh) / 2;
        finish(cov, bw, bh, (scrolling ? r.left - scroll : r.left) + st.offset_x, ty + 3, false);
        return;
    }

    // TrueType through GDI: render white-on-black coverage, then tint.
    FontCache& fc = *m_fonts;
    if (!fc.dc) fc.dc = CreateCompatibleDC(nullptr);
    bool faux_bold = false;
    const bool cleartype = win32_cleartype(*this, def, st);
    HFONT font = text_font(fc, face, def, st, faux_bold, cleartype);
    HGDIOBJ oldf = SelectObject(fc.dc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(fc.dc, &tm);
    const int th = tm.tmHeight;
    // textOut2's DrawTextW aligns the line on its own layout width (DT_CALCRECT's), 1 px under GetTextExtentPoint32's
    // (Arial bold 13 px "PLAYLIST EDITOR": 114, not 115), so centred and right-aligned lines go where Winamp has them
    // (Fc_Vaslui's playlist title)
    if (!st.wrap && !(def && def->charwidth > 0) && (centred || (st.align == "right" && !wider && !(st.ticker && tw > rw)))) {
        // only DrawText's own difference, measured without the font's spacing (DT_CALCRECT leaves the DC's character
        // extra out): the measured width keeps the spacing
        const int extra = GetTextCharacterExtra(fc.dc);
        SetTextCharacterExtra(fc.dc, 0);
        RECT cr{};
        DrawTextW(fc.dc, text.c_str(), int(text.size()), &cr, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        SIZE ext{};
        GetTextExtentPoint32W(fc.dc, text.c_str(), int(text.size()), &ext);
        SetTextCharacterExtra(fc.dc, extra);
        const int dtw = tw - std::max(0, int(ext.cx - cr.right));
        // Text::getBufferPaintSize: the buffer is the box or the text's preferred width (its width with
        // VERTICAL_RPADDING, + 4) if wider, and DrawTextW aligns in that buffer's width - 2: a skin text that fits but
        // for a few pixels is aligned in tw + 4 (Braun_CC_50's "cross fade": 45 px in its 50 px box, 2 px in, not 1)
        // (Win32 renderer only, format 1.3+: Act3scene2_-_prototype's 0.8 README stays centred in its box)
        const int aw2 = skin_text && !wider && m_skin->format_version() >= 1.3 ? std::max(rw, tw + 4) : rw;
        x = (centred ? r.left + (aw2 - dtw) / 2 : r.left + aw2 - dtw) + st.offset_x;
    }
    // Wrapped text: Winamp's Text draws it into a buffer as wide as its longest line (+4) when that's wider than
    // the box, so only explicit line breaks break it and the rest of a long line is cut off at the box's edge
    // (ClipUp_101's colour customizer loses most of its first sentence). Ours: drawn in the box's width, so a
    // line wider than the box breaks at its spaces, by decision (UNSUPPORTED.txt). Its lines are always
    // left-aligned, whatever align says (as Winamp shows them).
    int longest = 0;
    if (st.wrap)
        for (size_t i = 0; i <= text.size();) {
            const size_t e = std::min(text.find(L'\n', i), text.size());
            SIZE sz{};
            GetTextExtentPoint32W(fc.dc, text.c_str() + i, int(e - i), &sz);
            longest = std::max<int>(longest, sz.cx);
            i = e + 1;
        }
    const bool too_wide = st.wrap && longest + 4 > rw - 2;
    const int bw = st.wrap ? std::max(1, rw) : std::min(tw + 4, 8192), bh = st.wrap ? std::max(1, rh) : std::max(th, 1);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = bw;
    bi.bmiHeader.biHeight = -bh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(fc.dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) {
        SelectObject(fc.dc, oldf);
        return;
    }
    HGDIOBJ oldb = SelectObject(fc.dc, dib);
    std::memset(bits, 0, size_t(bw) * bh * 4);
    SetBkMode(fc.dc, TRANSPARENT);
    SetTextColor(fc.dc, RGB(255, 255, 255));
    if (st.wrap) {
        RECT tr{0, 0, bw, bh};
        const UINT fmt = DT_WORDBREAK | DT_NOPREFIX | DT_LEFT;
        DrawTextW(fc.dc, text.c_str(), int(text.size()), &tr, fmt);
    } else if (def && def->charwidth > 0) {
        // ours: each glyph centred in a cell of charwidth pixels, as Winamp's fixed-cell bitmap fonts place them
        // (default-font.png's colon in its cell's middle columns)
        const int cw = def->charwidth;
        for (size_t i = 0; i < text.size(); ++i) {
            SIZE gs{};
            GetTextExtentPoint32W(fc.dc, &text[i], 1, &gs);
            TextOutW(fc.dc, int(i) * cw + (cw - int(gs.cx)) / 2, 0, &text[i], 1);
        }
    } else {
        // TrueTypeFont_Win32::textOut2, Text's draw: DrawTextW, not TextOutW - it places words after a space 1 px
        // closer (Arial 12 px: "Album Art", Ebonite's Album Art frame). Ours on one line, as we measure it.
        RECT tr{0, 0, bw, bh};
        DrawTextW(fc.dc, text.c_str(), int(text.size()), &tr, DT_LEFT | DT_NOPREFIX | DT_NOCLIP | DT_SINGLELINE);
    }
    GdiFlush();
    std::vector<uint8_t> cov(size_t(bw) * bh);
    std::vector<uint32_t> cov_rgb(cleartype ? cov.size() : 0);
    const auto* px = static_cast<const uint32_t*>(bits);
    for (size_t i = 0; i < cov.size(); ++i) {
        const uint32_t p = px[i];
        cov[i] = uint8_t(std::max({(p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF}));
        if (cleartype) cov_rgb[i] = p & 0xFFFFFF;
    }
    if (faux_bold)
        for (int y = 0; y < bh; ++y)
            for (int col = bw - 1; col > 0; --col) {
                uint8_t& c = cov[size_t(y) * bw + col];
                c = std::max(c, cov[size_t(y) * bw + col - 1]);
                if (cleartype) {
                    uint32_t& p = cov_rgb[size_t(y) * bw + col];
                    const uint32_t q = cov_rgb[size_t(y) * bw + col - 1];
                    p = std::max(p & 0xFF0000u, q & 0xFF0000u) | std::max(p & 0xFF00u, q & 0xFF00u) | std::max(p & 0xFFu, q & 0xFFu);
                }
            }
    SelectObject(fc.dc, oldb);
    SelectObject(fc.dc, oldf);
    DeleteObject(dib);

    int y = r.top + st.offset_y;
    if (st.wrap) x = r.left + st.offset_x;
    else if (st.valign == "center" || st.valign.empty()) y += (rh - th) / 2;
    else if (st.valign == "bottom") y = r.bottom - th;
    // A skin's text as Winamp's Win32 TextOut renderer places it (truetypefont_win32.cpp): its height is the
    // cell plus 2 (VERTICAL_TPADDING + VERTICAL_BPADDING), centred as Wasabi's Text does (integer division),
    // and drawn 1 px lower.
    if (skin_text && !st.wrap && (st.valign == "center" || st.valign.empty() || st.valign == "top")) {
        int ty = r.top + st.offset_y;
        if (st.valign != "top") ty += (rh - (th + 2)) / 2;
        y = ty + 1;
    } else if (skin_text && st.wrap && st.valign == "top") {
        y = r.top + st.offset_y + 1; // textOutWrapped: the same blit 1 px down (a check box's label)
    }
    if (def && def->cap > 0 && !st.wrap) { // ours: a bitmap font's cell, its capitals at the top (as drawn above)
        const int cell = def->charheight > 0 ? def->charheight : def->cap + 1;
        y = r.top + st.offset_y;
        if (st.valign == "center" || st.valign.empty()) y += (rh - cell) / 2;
        else if (st.valign == "bottom") y = r.bottom - cell;
        y += def->cap_top - (tm.tmAscent - def->cap);
    }
    if (cleartype) {
        if (too_wide) s.push_clip(r);
        if (st.shadow || st.shadow_x || st.shadow_y) s.blend_mask_rgb(cov_rgb, bw, bh, x + st.shadow_x, y + st.shadow_y, st.shadow_color, alpha);
        s.blend_mask_rgb(cov_rgb, bw, bh, x, y, st.color, alpha);
        if (too_wide) s.pop_clip();
        return;
    }
    finish(cov, bw, bh, x, y, too_wide);
}

// --- Text --------------------------------------------------------------------------------------

std::wstring Text::parse_text(const std::wstring& s) {
    // A typed \n next to a real line break (before or after it) is one break: skins written for Winamp, whose
    // XML parser makes the real ones spaces, put a \n at each line's start or end (Blue_and_Silver_Pro's About).
    std::wstring t;
    t.reserve(s.size());
    auto typed = [&](size_t i) { return i + 1 < s.size() && s[i] == L'\\' && s[i + 1] == L'n'; };
    auto real = [&](size_t i) -> size_t { // the length of a real line break at i (CR LF, CR or LF), else 0
        if (i >= s.size()) return 0;
        if (s[i] == L'\r') return i + 1 < s.size() && s[i + 1] == L'\n' ? 2 : 1;
        return s[i] == L'\n' ? 1 : 0;
    };
    for (size_t i = 0; i < s.size();) {
        if (typed(i)) {
            t += L'\n';
            i += 2;
            i += real(i);
        } else if (const size_t n = real(i)) {
            t += L'\n';
            i += n;
            if (typed(i)) i += 2;
        } else t += s[i++];
    }
    return t;
}

bool Text::apply_param(const std::string& n, const std::string& v) {
    if (alt_on) swap_alt_font(); // the fields hold the font again; choose_font picks the alternate one later
    if (n == "text" || n == "default") { // one value in Wasabi (deftext), as setText()
        std::wstring t = parse_text(widen(v));
        // Text::onTextChanged: a new text's width (getTextWidth -> GetFontInfo) fetches the color
        if (t != text && !t.empty()) color_fetched = true;
        text = std::move(t);
        // TEXT_SETTEXT: onTextChanged at once, heard by the scripts loaded so far (Abducted's notifier, loaded after
        // its options' dropdowns set their text, doesn't fade in from it)
        notify_text_changed();
    }
    else if (n == "display") {
        display = to_lower(v);
        if (display == "timeremaining") time_remaining = true;
        // Other values are text feed ids in Wasabi (SkinParser::getDisplay -> DISPLAY_SERVICE); Winamp registers only
        // PE_Info and VID_Info, so any other one shows just the text set on it (text/default, scripts), as here.
    } else if (n == "rightclickaction") {
        // As Wasabi's TextBase: the action on a right click; gen_ff's only one used is "trackmenu" (the playing
        // track's menu, which song titles get anyway)
        rclick_action = to_lower(trim(v));
        if (winamp_knows_action(rclick_action) && rclick_action != "trackmenu" && !is_supported_button_action(rclick_action))
            unsupported_value(n, v);
    } else if (n == "translate") {
        // Winamp: @VARS@ replaced (we always do) and the Winamp3 locale lookup, which returns the text as it is
        return ignored(n, "no effect in Winamp 5");
    } else if (n == "leftpadding") lpadding = parse_int(v);
    else if (n == "rightpadding") rpadding = parse_int(v);
    else if (n == "font") font = alt_set.font = v;
    else if (n == "fontsize") font_size = alt_set.font_size = std::max(1, parse_int(v, 14));
    else if (n == "color") {
        m_engine->skin().color(v, color);
        color_param = v;
        COLORREF skin_color;
        color_raw = color_fetched && !m_engine->skin().themed_color(v, skin_color, ""); // a skin color: its own filtering
        alt_set.color = color;
        alt_set.color_param = v;
    } else if (n == "altfont") alt_set.font = v;
    else if (n == "altfontsize") alt_set.font_size = std::max(1, parse_int(v, 14));
    else if (n == "altcolor") {
        m_engine->skin().color(v, alt_set.color);
        alt_set.color_param = v;
    } else if (n == "altbold") {
        alt_set.bold = parse_bool(v);
        alt_set.bold_strength = parse_int(v, alt_set.bold ? 1 : 0);
    } else if (n == "altitalic") alt_set.italic = parse_bool(v);
    else if (n == "altantialias") alt_set.antialias = parse_bool(v, true);
    else if (n == "shadowcolor") {
        m_engine->skin().color(v, shadow_color);
        shadow_color_param = v;
    }
    else if (n == "shadowx") { shadow_x = parse_int(v); }
    else if (n == "shadowy") { shadow_y = parse_int(v); }
    else if (n == "align") {
        align = to_lower(v);
        if (!align.empty() && align != "left" && align != "center" && align != "right") unsupported_value(n, v);
    }
    else if (n == "valign") {
        valign = to_lower(v);
        if (!valign.empty() && valign != "top" && valign != "center" && valign != "bottom") unsupported_value(n, v);
        // Wasabi's Text tests valign against tataki's ALIGN_CENTER (1) and skinparse's ALIGN_TOP (0); "bottom" parses
        // to skinparse's ALIGN_BOTTOM, also 1: it centres.
        if (valign == "bottom") valign = "center";
        alt_set.valign = valign;
    }
    else if (n == "altvalign") { // Text::setXuiParam TEXT_SETALTVALIGN: valign[1] only
        alt_set.valign = to_lower(v);
        if (!alt_set.valign.empty() && alt_set.valign != "top" && alt_set.valign != "center" && alt_set.valign != "bottom") unsupported_value(n, v);
        if (alt_set.valign == "bottom") alt_set.valign = "center";
    }
    else if (n == "bold") {
        bold = alt_set.bold = parse_bool(v);
        bold_strength = alt_set.bold_strength = parse_int(v, bold ? 1 : 0);
    }
    else if (n == "italic") italic = alt_set.italic = parse_bool(v);
    else if (n == "antialias") antialias = alt_set.antialias = parse_bool(v, true);
    else if (n == "ticker") ticker = parse_bool(v) && !g_test_tickers_off;
    else if (n == "tickerstep") ticker_step = parse_int(v, 1);
    else if (n == "wrap") wrap = parse_bool(v);
    else if (n == "offsetx") offset_x = parse_int(v);
    else if (n == "timecolonwidth") time_colon_w = parse_int(v, -1);
    else if (n == "forcefixed") force_fixed = parse_int(v) != 0;
    else if (n == "forceupcase" || n == "forceuppercase") force_case = parse_int(v) != 0 ? 1 : (force_case == 1 ? 0 : force_case);
    else if (n == "forcelocase" || n == "forcelowercase") force_case = parse_int(v) != 0 ? -1 : (force_case == -1 ? 0 : force_case);
    else if (n == "offsety") offset_y = parse_int(v);
    else if (n == "showlen") show_len = parse_bool(v);
    else if (n == "timeroffstyle") {
        timer_off_style = v;
        if (const int s = parse_int(v, 0); s < 0 || s > 3) unsupported_value(n, v);
    }
    else if (n == "nograb") nograb = parse_bool(v);
    else if (n == "cbsource") cbsources.push_back(v);
    else return GuiObject::apply_param(n, v);
    invalidate();
    return true;
}

// As Wasabi's Text::getPrintedText: alternate text, else text/default/setText() (one value), else the display.
std::wstring Text::shown_text() const {
    if (!alternate.empty()) return alternate;
    if (_wcsicmp(text.c_str(), L":componentname") == 0 || _wcsicmp(text.c_str(), L"@componentname@") == 0 ||
        _wcsicmp(text.c_str(), L":componenttitle") == 0) {
        // a standard frame's title: the hosted component's (container's) name
        const Layout* l = layout();
        return l && l->container ? l->container->name : std::wstring();
    }
    if (!text.empty()) {
        if (text.find_first_of(L":@") == std::wstring::npos) return text;
        // As Wasabi's VarMgr::subst on a value: the variables within a longer text (case-sensitive), e.g.
        // 666HIM666's "666 :componentname 666".
        std::wstring t = text;
        auto replace = [&t](const wchar_t* find, const std::wstring& with) {
            const size_t n = wcslen(find);
            for (size_t p = t.find(find); p != std::wstring::npos; p = t.find(find, p + with.size())) t.replace(p, n, with);
        };
        const Layout* l = layout();
        if (l && l->container) {
            const std::wstring id = widen(l->container->id);
            replace(L":componentname", l->container->name);
            replace(L"@COMPONENTNAME@", l->container->name);
            replace(L":containerid", id);
            replace(L"@CONTAINERID@", id);
        }
        if (const Group* g = parent()) {
            const std::wstring id = widen(g->id);
            replace(L":groupid", id);
            replace(L"@GROUPID@", id);
        }
        return t;
    }
    if (!display.empty() && m_engine) {
        Host& host = m_engine->host();
        const int st = host.play_status();
        if (display == "songname" || display == "songtitle") {
            if (st == 0 && host.title().empty()) return {};
            std::wstring t = host.title();
            if (show_len && host.length_ms() > 0) t += L" (" + format_time(host.length_ms(), false) + L")";
            return t;
        }
        if (display == "componentbucket")
            return cbsources.empty() ? ComponentBucket::hover_text_in(layout()) : ComponentBucket::hover_text_of(*m_engine, cbsources, layout());
        if (display == "pe_info") return host.playlist_info(); // a text feed (svc_textFeed) of Winamp's
        if (display == "vid_info") return {}; // Winamp's video window's info text feed: no such window here
        // By decision from the tags: Winamp 5 leaves both empty (only a Wasabi metadb fills them; gen_ff has none). UNSUPPORTED.txt
        if (display == "songartist") return host.metadata(L"artist");
        if (display == "songalbum") return host.metadata(L"album");
        if (display == "songlength") return host.length_ms() > 0 ? format_time(host.length_ms(), true) : std::wstring();
        if (display == "songinfo" || display == "songinfo_localise") return st == 0 ? std::wstring() : host.song_info();
        if (display == "songbitrate") return st == 0 ? std::wstring() : std::to_wstring(host.bitrate());
        // Text::corecb_onSampleRateChange: "%d" of gen_ff's getSamplerate(), in Hz (44100: a narrow box clips it)
        if (display == "songsamplerate") return st == 0 || host.samplerate() <= 0 ? std::wstring() : std::to_wstring(host.samplerate());
        if (display == "time" || display == "timeelapsed" || display == "timeremaining") {
            if (st == 0) {
                const int style = parse_int(timer_off_style, 0);
                return style == 1 ? L"00:00" : style == 2 ? L"" : style == 3 ? L"0:00:00" : L"  :  ";
            }
            const int len = host.length_ms(), pos = host.position_ms();
            if (time_remaining && len > 0) return L"-" + format_time(len - pos, false);
            return format_time(pos, false);
        }
    }
    return {};
}

void Text::swap_alt_font() {
    std::swap(font, alt_set.font);
    std::swap(color_param, alt_set.color_param);
    std::swap(font_size, alt_set.font_size);
    std::swap(bold_strength, alt_set.bold_strength);
    std::swap(bold, alt_set.bold);
    std::swap(italic, alt_set.italic);
    std::swap(antialias, alt_set.antialias);
    std::swap(color, alt_set.color);
    std::swap(valign, alt_set.valign);
    alt_on = !alt_on;
}

// As Wasabi's Text (onPaint, getPreferences, getTextWidth): the alternate font while the option "Alternate Fonts" is on,
// unless "No 7-bit TTF AltFonts" keeps the font for a text of only 7-bit characters.
void Text::choose_font(const std::wstring& t) const {
    bool want = m_engine && m_engine->host().alt_fonts();
    if (want && m_engine->host().alt_fonts_keep_7bit())
        want = std::any_of(t.begin(), t.end(), [](wchar_t c) { return c > 127; });
    if (want != alt_on) const_cast<Text*>(this)->swap_alt_font();
}

// Wasabi's Text::getTextWidth: the canvas's width (with the Win32 renderer's 2 px, wasabi_width_pad) + 4 (Ebonite's
// tooltip, sized as it + 20, as wide as in Winamp)
int Text::text_width() const {
    if (!m_engine) return 0;
    const std::wstring t = shown_text();
    choose_font(t);
    return m_engine->measure_text(t, *this) + m_engine->wasabi_width_pad(*this) + 4;
}

int Text::drawn_width() const {
    if (!m_engine) return 0;
    choose_font(shown_text());
    return m_engine->measure_text(drawn_text(), *this);
}

// Wasabi's Text: CharUpperW / CharLowerW on the text it draws and sizes (onPaint, getPreferences).
std::wstring Text::drawn_text() const {
    std::wstring t = shown_text();
    if (force_case > 0 && !t.empty()) CharUpperBuffW(t.data(), DWORD(t.size()));
    else if (force_case < 0 && !t.empty()) CharLowerBuffW(t.data(), DWORD(t.size()));
    // A line break in a one-line Text (no wrap) drawn as a space, by decision (Winamp draws a box)
    if (!wrap) std::replace(t.begin(), t.end(), L'\n', L' ');
    return t;
}
static std::vector<std::wstring> split_w(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t from = 0;
    for (size_t i; (i = s.find(sep, from)) != std::wstring::npos; from = i + 1) out.push_back(s.substr(from, i - from));
    out.push_back(s.substr(from));
    return out;
}

// As Wasabi's Text::getPreferences (the size of a text without w/h): 32 while it shows nothing; else
// the widest line, each tab-separated part + 4 (a time: minutes, colon and seconds), and fontsize per line.
int Text::auto_width() const {
    if (xui_group_size) return 320;
    if (!m_engine) return 0;
    choose_font(shown_text());
    const std::wstring t = drawn_text();
    if (t.empty()) return 32;
    const bool time = display == "time" || display == "timeelapsed" || display == "timeremaining";
    // each getTextWidth with the Win32 renderer's padding (Danielle_Fishel_Double_Diamond_1_1's notifier: its title's width + 40)
    const int pad = m_engine->win32_width_pad(*this);
    // A time's whole width, by decision: Winamp's Text::getPreferences copies the minutes with WCSCPYN(mins, thaname,
    // p - thaname), whose count holds the terminator, so its box is one minutes character narrower and a centred
    // time is clipped, starting left of it (Bleu_Thing_V3's shade timer). Not copied (UNSUPPORTED.txt).
    if (const size_t colon = t.find(L':'); time && colon != std::wstring::npos) {
        if (force_fixed) {
            const int fixw = m_engine->measure_text(L"0", *this) + pad;
            return fixw * int(t.size() - 1) + (time_colon_w == -1 ? fixw : time_colon_w);
        }
        const int wc = m_engine->measure_text(L":", *this) + pad;
        return m_engine->measure_text(t.substr(0, colon), *this) + m_engine->measure_text(t.substr(colon + 1), *this) + 2 * pad +
               (time_colon_w == -1 ? wc : time_colon_w) + lpadding + rpadding;
    }
    int best = 0;
    for (const std::wstring& line : split_w(t, L'\n')) {
        int lw = 0;
        for (const std::wstring& part : split_w(line, L'\t')) lw += m_engine->measure_text(part, *this) + pad + 4;
        best = std::max(best, lw);
    }
    return best + lpadding + rpadding;
}

int Text::auto_height() const {
    if (xui_group_size) return 12;
    const std::wstring t = shown_text();
    choose_font(t);
    if (t.empty()) return 32;
    return font_size * int(std::count(t.begin(), t.end(), L'\n') + 1);
}

void Text::paint(Surface& s, int a) {
    if (!m_engine) return;
    choose_font(shown_text());
    // Wasabi paints an object with alpha into its own buffer and blends that once: a shadow pass under the text
    // (a left-aligned time always has one) doesn't darken it twice (Nokia_6600_AWK's alpha 50 colon)
    const bool time = display == "time" || display == "timeelapsed" || display == "timeremaining";
    if (a < 255 && (shadow || shadow_x || shadow_y || (time && align == "left"))) {
        // kept (a time redrawn under a visualizer's every frame: allocating and clearing a whole window's buffer
        // each time was most of the frame); only the clip is drawn, cleared and blended
        thread_local Surface buf;
        if (buf.width() != s.width() || buf.height() != s.height()) buf.resize(s.width(), s.height());
        const RECT k = s.clip();
        for (int y = std::max<int>(k.top, 0); y < std::min<int>(k.bottom, buf.height()); ++y)
            if (k.right > k.left) std::fill_n(buf.data() + size_t(y) * buf.width() + std::max<int>(k.left, 0), std::max(0, std::min<int>(k.right, buf.width()) - std::max<int>(k.left, 0)), 0u);
        buf.push_clip(k);
        paint_passes(buf, 255);
        buf.pop_clip();
        s.blend(buf, 0, 0, a);
        return;
    }
    paint_passes(s, a);
}

void Text::paint_passes(Surface& s, int a) {
    // TextBase / Text: the colours go through the color theme (GammaFilter), an RGB one as gammagroup "Text" (its
    // shadow "Text backgrounds"), a skin color by its own gammagroup
    struct Themed {
        COLORREF& c;
        COLORREF saved;
        ~Themed() { c = saved; }
    };
    auto themed = [&](const std::string& param, COLORREF c, const char* group) {
        COLORREF t = c;
        if (param.empty() || !m_engine->skin().themed_color(param, t, "")) t = m_engine->skin().filter_color(c, group);
        return t;
    };
    const Themed keep_color{color, color}, keep_shadow{shadow_color, shadow_color};
    if (!color_raw) color = themed(color_param, color, "Text");
    color_fetched = true;
    shadow_color = themed(shadow_color_param, shadow_color, "Text backgrounds");
    if (const FontDef* fd = m_engine->skin().font(font); fd && fd->system && fd->glyph_color_set) {
        // our stand-in for a Winamp bitmap font: the glyphs' own color, the shadow pass drawing them again
        color = shadow_color = m_engine->skin().filter_color(fd->glyph_color, fd->glyph_gamma);
    }
    std::wstring t = drawn_text();
    const bool time = display == "time" || display == "timeelapsed" || display == "timeremaining";
    if (const size_t colon = t.find(L':'); time && colon != std::wstring::npos) {
        // Winamp's time layout (Text's DISPLAY_TIME): minutes, ':' and seconds placed one by one, the colon
        // advancing timecolonwidth (else its own width); 2 px in from the left or right edge, centred
        // without. Its shadow goes the other way: shadowx/shadowy up-left of the text.
        const std::wstring mins = t.substr(0, colon), secs = t.substr(colon + 1);
        // forcefixed: every character in a cell as wide as "0" (the colon's too, unless timecolonwidth says)
        // (Canvas::getTextWidth: with the Win32 renderer's 2 px of padding, Engine::wasabi_width_pad: Oddworld's
        // colon and seconds 2 px further right)
        const int pad = m_engine->wasabi_width_pad(*this);
        auto width_of = [&](const std::wstring& p) { return p.empty() ? 0 : m_engine->measure_text(p, *this) + pad; };
        const int fixw = force_fixed ? width_of(L"0") : 0;
        const int wm = force_fixed ? fixw * int(mins.size()) : width_of(mins);
        const int ws = force_fixed ? fixw * int(secs.size()) : width_of(secs);
        const int wc = time_colon_w != -1 ? time_colon_w : force_fixed ? fixw : width_of(L":");
        int mx; // the minutes' left edge
        // leftpadding / rightpadding: further in from that edge (not centred)
        if (align == "right") mx = m_rect.right - 2 - rpadding - ws - wc - wm;
        else if (align == "center") mx = m_rect.left + (width() - ws - wm - wc) / 2;
        else mx = m_rect.left + 2 + lpadding;
        const std::string saved_align = align;
        const int sx = shadow_x, sy = shadow_y;
        const bool saved_shadow = shadow;
        // Left-aligned, Wasabi always draws the shadow pass (Text::onPaint tests the shadowx/shadowy arrays, not
        // their values, there): the shadow colour (black by default) under the text, at its offset or none, so
        // the text looks bolder.
        if (saved_align == "left") shadow = true;
        align = "left";
        shadow_x = -sx, shadow_y = -sy;
        // Each part is Canvas::textOut(x, y, txt): no box, so FreeType's bitmap is the text's height, at y centred on
        // it (EI_V2's 35 px clock in an 18 px box keeps its bottom row); the box's height elsewhere
        RECT pr{0, m_rect.top + sy, 0, m_rect.bottom + sy};
        if ((valign == "center" || valign.empty()) && m_engine->uses_freetype(*this)) {
            const int lh = m_engine->text_height(*this);
            pr.top += (int(m_rect.bottom - m_rect.top) - lh) / 2;
            pr.bottom = pr.top + lh;
        }
        auto one = [&](const std::wstring& p, int px) {
            const int pw = m_engine->measure_text(p, *this);
            m_engine->draw_text(s, RECT{px, pr.top, px + pw, pr.bottom}, p, *this, a, 0, true);
        };
        auto part = [&](const std::wstring& p, int px) {
            if (!force_fixed) return one(p, px);
            for (wchar_t ch : p) { // Text::textOut with a width char: centred in its cell (dw / 2), both widths padded
                const std::wstring c(1, ch);
                one(c, px + (fixw - width_of(c)) / 2);
                px += fixw;
            }
        };
        // Right-aligned, Wasabi draws seconds, colon, minutes (that order decides the overlap when timecolonwidth
        // is narrower than the colon's cell); otherwise minutes, colon, seconds.
        if (saved_align == "right") {
            part(secs, mx + wm + wc);
            part(L":", mx + wm);
            part(mins, mx);
        } else {
            part(mins, mx);
            part(L":", mx + wm);
            part(secs, mx + wm + wc);
        }
        align = saved_align;
        shadow_x = sx, shadow_y = sy;
        shadow = saved_shadow;
        return;
    }
    // Winamp's Text draws 2 px in from the left (from the right for times).
    RECT r = m_rect;
    if (display == "time" || display == "timeelapsed" || display == "timeremaining") r.right -= 2;
    else r.left += 2;
    // With leftpadding / rightpadding, where Text::onPaint puts the text (pad_layout), drawn from there.
    const int saved_x = offset_x;
    const std::string saved_align = align;
    int scroll = ticker_offset;
    if (lpadding || rpadding) {
        int px = 0;
        pad_layout(px);
        align = "left";
        offset_x += px - 2 - ticker_offset;
        scroll = 0;
    }
    if (t.find(L'\t') == std::wstring::npos) m_engine->draw_text(s, r, t, *this, a, scroll, true);
    else {
        // Text::onBufferPaint: the text in pieces at its tabs (PathParserW "\t"), each drawn alone (DrawTextW: no
        // tab drawn); the first as aligned, the others right-aligned in the box (Azenis_mimi's notifier: the album
        // on the left, the format on the right)
        size_t from = 0;
        for (int i = 0;; ++i) {
            const size_t tab = t.find(L'\t', from);
            const std::wstring piece = t.substr(from, tab == std::wstring::npos ? std::wstring::npos : tab - from);
            if (i == 1) align = "right";
            if (!piece.empty()) m_engine->draw_text(s, r, piece, *this, a, i == 0 ? scroll : 0, true);
            if (tab == std::wstring::npos) break;
            from = tab + 1;
        }
    }
    offset_x = saved_x;
    align = saved_align;
}

bool Text::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b == MouseButton::right) {
        // As Wasabi's TextBase::onRightButtonDown: rightclickaction runs at the press (trackmenu: our track menu at
        // the release instead)
        rclick_ran = false;
        if (!rclick_action.empty() && rclick_action != "trackmenu" && is_supported_button_action(rclick_action) && m_engine) {
            rclick_ran = true;
            Ref<GuiObject> keep(this);
            m_engine->host().action(rclick_action, "", layout());
            return true;
        }
    }
    if (b == MouseButton::left && (display == "time" || display == "timeelapsed" || display == "timeremaining")) {
        time_remaining = !time_remaining;
        invalidate();
        return true;
    }
    if (b == MouseButton::left && ticker && !nograb && !wrap) {
        const int over = scroll_span();
        if (over > 0) {
            m_grab = true;
            m_grab_x = int(p.x) + std::clamp(ticker_offset, 0, over);
            return true;
        }
    }
    return false;
}

// The song title: double-click shows the track's properties, as the classic main window's title (ours, not
// Winamp's), unless a script handles the double-click (e.g. PlDir.showCurrentlyPlayingEntry): then only that.
void Text::on_dblclick(POINT p) {
    GuiObject::on_dblclick(p);
    const bool scripted = m_engine && m_engine->last_fire_handled;
    if (is_song_title() && dblclick_action.empty() && m_engine && !scripted)
        m_engine->host().action("view_file_info", "", layout());
}

void Text::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    if (!m_grab) return;
    const int over = std::max(0, scroll_span());
    const int pos = std::clamp(m_grab_x - int(p.x), 0, over);
    if (pos != ticker_offset) {
        ticker_offset = pos;
        invalidate();
    }
}

void Text::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    if (!m_grab) return;
    m_grab = false;
    if (m_engine) ticker_next = m_engine->now() + 1.0; // a moment before scrolling on from there
}

// Text::initDisplay: a song or time display takes its text at onInit (setName -> onTextChanged), before the scripts
// of its group run; later changes only are heard from there (Avalon_Winamp_Modern's timer.maki keeps the "000:00" it
// sets while stopped: the hidden time source stays "  :  ")
void Text::on_init() {
    GuiObject::on_init();
    if (display == "time" || display == "timeelapsed" || display == "timeremaining" || display == "songname" ||
        display == "songtitle" || display == "songartist" || display == "songalbum" || display == "songlength" ||
        display == "songinfo" || display == "songinfo_localise" || display == "songbitrate" || display == "songsamplerate")
        notify_text_changed();
}

void Text::notify_text_changed() {
    std::wstring t = shown_text();
    if (t.size() == last_notified.size() &&
        std::equal(t.begin(), t.end(), last_notified.begin(), [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); }))
        return;
    last_notified = t;
    // Text::onTextChanged: notifyParent(AUTOWHCHANGED) (Freeform_Simpsons_Skin's check boxes: their group's
    // autowidthsource text, set by checkbox.maki after the group measured "ERROR")
    Group::child_auto_size_changed(*this);
    fire("ontextchanged", {Value::of_string(t)});
}

bool Text::tick(double now) {
    if (!alternate.empty() && now >= alternate_until) alternate.clear(); // shown again below
    notify_text_changed();
    if (!is_visible()) return false;
    bool dirty = false;
    { // display content, script text and expiring alternate text all change on their own
        std::wstring t = shown_text();
        if (t != last_shown) {
            last_shown = std::move(t);
            // a new track (or text) scrolls from its start, after the pause (Text::resetTicker)
            ticker_offset = 0;
            ticker_back = false;
            ticker_next = now + 4.0;
            dirty = true;
        }
    }
    // Wasabi's Text::advanceTicker: back and forth between the start and where the text's end (rightpadding
    // past it) meets the box's, tickerstep px a step, 4 s (TTS_DELAY) at either end. Its timer: 25 ms for the
    // song texts, 250 ms for the time, 50 ms for the Thinger's; every 2nd tick moves (Text Ticker Speed's
    // default, 1/2). Other displays don't scroll by themselves.
    const bool song = display == "songname" || display == "songtitle" || display == "songartist" || display == "songalbum" ||
                      display == "songlength" || display == "songinfo" || display == "songinfo_localise";
    const bool time = display == "time" || display == "timeelapsed" || display == "timeremaining";
    const double step = song ? 0.05 : time ? 0.5 : display == "componentbucket" ? 0.1 : 0;
    const int span = scroll_span();
    if (ticker && is_song_title() && m_engine && !m_engine->host().autoscroll_title()) {
        if (ticker_offset && !m_grab && now >= ticker_next) { // off: back to the start (dragging still works)
            ticker_offset = 0;
            dirty = true;
        }
    } else if (ticker && !m_grab && step > 0) {
        if (span <= 0) {
            if (ticker_offset) {
                ticker_offset = 0;
                dirty = true;
            }
        } else if (now >= ticker_next) {
            ticker_next = now + step;
            ticker_offset = std::clamp(ticker_offset + (ticker_back ? -ticker_step : ticker_step), 0, span);
            if (ticker_offset >= span) {
                ticker_back = true;
                ticker_next = now + 4.0;
            } else if (ticker_offset <= 0) {
                ticker_back = false;
                ticker_next = now + 4.0;
            }
            dirty = true;
        }
    }
    return dirty;
}

// How far the ticker scrolls (Text's cur_len less the box's width - 2): the text's width, both paddings with it
// where they apply (see paint).
int Text::scroll_span() const {
    if (!lpadding && !rpadding) return drawn_width() - (width() - 2);
    int px = 0;
    return pad_layout(px) - (width() - 2);
}

// Text::onPaint with paddings: the text drawn into a buffer as wide as the box, or as the text + 4 + both
// paddings (getBufferPaintSize: its suggested width) when wider; a text that fits that less 2 and the
// paddings (only an edge case) goes left-aligned. Unless it's centred, it starts leftpadding further in;
// then it's aligned in the buffer's width - 2 from there. x: where it starts (box pixels, before scrolling).
// Returns cur_len, the length the ticker scrolls over: the text's width and, with the padding applied, both.
int Text::pad_layout(int& x) const {
    const int tw = drawn_width();
    const int bufw = std::max(width(), tw + 4 + lpadding + rpadding);
    const bool fits = tw <= bufw - 2 - lpadding - rpadding;
    const std::string a = fits ? align : "left";
    const bool want = !fits || a != "center";
    const int x0 = 2 + (want ? lpadding : 0), boxw = bufw - 2;
    x = a == "center" ? x0 + (boxw - tw) / 2 : a == "right" ? x0 + boxw - tw : x0;
    return tw + (want ? lpadding + rpadding : 0);
}

// --- SongTicker --------------------------------------------------------------------------------

SongTicker::SongTicker(Engine* e, Group* parent) : Text(e, cls::GuiObject, parent) {
    song_ticker = true;
    valign = alt_set.valign = "top"; // TrueTypeFont::textOut2 / BitmapFont: from the box's top
    if (g_test_tickers_off) mode = Mode::off; // as gen_skintest sets it in the test Winamp
}

bool SongTicker::apply_param(const std::string& n, const std::string& v) {
    if (n == "ticker") {
        const std::string m = to_lower(trim(v));
        if (m == "bounce") mode = Mode::bounce;
        else if (m == "scroll") {
            mode = Mode::scroll;
            m_direction = 1;
        } else if (m == "off") {
            mode = Mode::off;
            m_position = 0;
        } else unsupported_value(n, v);
        if (g_test_tickers_off) mode = Mode::off, m_position = 0;
        invalidate();
        return true;
    }
    // Text's own parameters, not TextBase's: SongTicker doesn't have them
    for (const char* t : {"text", "default", "display", "showlen", "forcefixed", "valign", "shadowcolor", "shadowx", "shadowy",
                          "tickerstep", "wrap", "offsetx", "offsety", "timecolonwidth", "timeroffstyle", "nograb", "forceupcase",
                          "forceuppercase", "forcelocase", "forcelowercase"})
        if (n == t) return ignored(n, "not a SongTicker parameter");
    return Text::apply_param(n, v);
}

// The title as the main window song title format in Preferences makes it (by decision, not Winamp's BuildTitle: no
// " (m:ss)" added, the format has its own length and separator); with no current entry the application's version string.
std::wstring SongTicker::shown() const {
    if (!m_engine) return {};
    Host& h = m_engine->host();
    std::wstring t = h.title();
    if (t.empty()) return h.version_string();
    return t;
}

int SongTicker::width_of(const std::wstring& t) const {
    return m_engine->measure_text(t, *this) + m_engine->wasabi_width_pad(*this);
}

// getBufferPaintSource: padded, the title's width with the paddings (what has to fit); cycle, how far a rotation goes
// (the width of the title: it scrolls joined to itself, no " *** " added: the title format has its own separator).
bool SongTicker::place(const std::wstring& disp, int& padded, int& cycle) {
    padded = width_of(disp) + lpadding - rpadding;
    cycle = width_of(disp + disp) - width_of(disp);
    const int area = width();
    if (padded <= area) {
        m_position = 0;
        return false;
    }
    const int extra = padded - area;
    switch (mode) {
    case Mode::off: m_position = std::clamp(m_position, 0, extra); return false;
    case Mode::scroll:
        if (cycle > 0) m_position = ((m_position % cycle) + cycle) % cycle;
        return true;
    case Mode::bounce:
        if (m_position >= extra) {
            m_position = extra - 1;
            m_direction = -1;
            m_skip = 2000 / 39;
        }
        if (m_position < 0) {
            m_position = 0;
            m_direction = 1;
            m_skip = 2000 / 39;
        }
        return false;
    }
    return false;
}

void SongTicker::paint(Surface& s, int a) {
    if (!m_engine) return;
    const std::wstring disp = shown();
    choose_font(disp);
    int padded = 0, cycle = 0;
    const bool rotate = place(disp, padded, cycle);
    const std::wstring which = rotate ? disp + disp : disp;
    // the buffer: the box, or the text and paddings when wider; the text drawn leftpadding in, aligned in the rest
    const int text_w = width_of(which) + lpadding - rpadding;
    const int buf_w = std::max(width(), text_w);
    const LONG left = m_rect.left + lpadding - m_position;
    // SongTicker::onBufferPaint draws at y 0 of its buffer, whatever valign says; Wasabi's Win32 TrueType renderer
    // blits its text VERTICAL_TPADDING (1) px down (TrueTypeFont_Win32::restoreCanvas), bitmap fonts don't
    // (hm_Touch_m's titles 1 px lower, Winamp_Modern's bitmap ticker where it was)
    const LONG top = m_rect.top + (m_engine->win32_truetype(*this) ? 1 : 0);
    const RECT r{left, top, left + std::max(0, buf_w - lpadding + rpadding), m_rect.bottom};
    const COLORREF saved = color;
    if (color_param.empty() || !m_engine->skin().themed_color(color_param, color, "")) color = m_engine->skin().filter_color(saved, "Text");
    s.push_clip(m_rect);
    m_engine->draw_text(s, r, which, *this, a, 0);
    s.pop_clip();
    color = saved;
}

bool SongTicker::tick(double now) {
    if (!is_visible()) return false;
    bool dirty = false;
    if (const std::wstring t = shown(); t != last_shown) {
        last_shown = t;
        dirty = true;
    }
    const bool moving = mode != Mode::off && !m_grabbing && m_engine && m_engine->host().autoscroll_title();
    if (!moving) {
        m_last = now;
        return dirty;
    }
    int padded = 0, cycle = 0;
    place(last_shown, padded, cycle);
    if (padded <= width()) {
        m_last = now;
        return dirty;
    }
    constexpr double px_time = 0.039; // SONGTICKER_SCROLL_ONE_PIXEL_MS: 13 / Text Ticker Speed (1/3)
    if (m_last < 0) m_last = now;
    if (m_skip > 0) { // bounce: a pause at either end, in timer periods
        if (now - m_last >= px_time) {
            m_skip -= int((now - m_last) / px_time);
            m_last = now;
        }
        return dirty;
    }
    const int steps = int((now - m_last) / px_time);
    if (steps > 0) {
        m_last += steps * px_time; // the remainder carries over, as Winamp's error shaping
        m_position += m_direction * steps;
        dirty = true;
    }
    return dirty;
}

bool SongTicker::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    if (b != MouseButton::left) return false;
    m_grabbing = true;
    m_grab_at = int(p.x) + m_position;
    return true;
}

void SongTicker::on_mouse_move(POINT p) {
    GuiObject::on_mouse_move(p);
    if (!m_grabbing) return;
    m_position = m_grab_at - int(p.x);
    int padded = 0, cycle = 0;
    place(last_shown.empty() ? shown() : last_shown, padded, cycle);
    invalidate();
}

void SongTicker::on_mouse_up(POINT p, MouseButton b) {
    GuiObject::on_mouse_up(p, b);
    m_grabbing = false;
}

// --- Vis ---------------------------------------------------------------------------------------
// As Wasabi's SAWnd (widgets/sa.cpp) over QuickPaintWnd.

Vis::Vis(Engine* e, ClassId c, Group* parent) : GuiObject(e, c, parent) {
    int m = 1;
    if (e && e->host().cfg_attrib(cfg_sa_mode, m)) mode = m; // the global mode; mode="" and setMode() override it
}

bool Vis::apply_param(const std::string& n, const std::string& v) {
    // colorband1 is the bottom band
    if (n.compare(0, 9, "colorband") == 0 && n.size() > 9 && n != "colorbandpeak") {
        const int i = parse_int(n.substr(9)) - 1;
        if (i >= 0 && i < 16) m_engine->skin().color(v, bands[i]);
        else return GuiObject::apply_param(n, v);
    } else if (n == "colorallbands") {
        COLORREF c = 0;
        if (m_engine->skin().color(v, c))
            for (auto& b : bands) b = c;
    } else if (n == "colorbandpeak") m_engine->skin().color(v, peak);
    else if (n.compare(0, 8, "colorosc") == 0 && n != "colorallosc") {
        const int i = parse_int(n.substr(8)) - 1;
        if (i >= 0 && i < 5) m_engine->skin().color(v, osc[i]);
        else return GuiObject::apply_param(n, v);
    } else if (n == "colorallosc") {
        COLORREF c = 0;
        if (m_engine->skin().color(v, c))
            for (int i = 0; i < 4; ++i) osc[i] = c; // as Wasabi: not the 5th
    } else if (n == "mode") {
        mode = parse_int(v, 0);
        if (mode > 2) mode = 0; // as Wasabi
        if (mode < 0 || parse_int(v, 0) > 2) unsupported_value(n, v);
    } else if (n == "gammagroup") gammagroup = v;
    else if (n == "peaks") peaks = parse_int(v, 0) != 0;
    else if (n == "falloff") falloff = parse_int(v, 0);
    else if (n == "peakfalloff") peak_falloff = parse_int(v, 0);
    else if (n == "fliph") flip_h = parse_int(v, 0) != 0;
    else if (n == "flipv") flip_v = parse_int(v, 0) != 0;
    else if (n == "fps") {
        if (const int fps = parse_int(v, 0)) speed_ms = 1000 / fps;
    } else if (n == "channel") ignored(n, "no effect in Winamp");
    else if (n == "coloring") {
        const std::string c = to_lower(v);
        if (c == "normal") coloring = 0;
        else if (c == "fire") coloring = 1;
        else if (c == "line") coloring = 2;
        else unsupported_value(n, v);
    } else if (n == "oscstyle") {
        const std::string c = to_lower(v);
        if (c == "dots") osc_style = 0;
        else if (c == "solid") osc_style = 1;
        else if (c == "lines") osc_style = 2;
        else unsupported_value(n, v);
    } else if (n == "bandwidth") {
        const std::string c = to_lower(v);
        if (c == "wide") thin = false;
        else if (c == "thin") thin = true;
        else unsupported_value(n, v);
    } else return GuiObject::apply_param(n, v);
    return true;
}

bool Vis::on_mouse_down(POINT p, MouseButton b) {
    GuiObject::on_mouse_down(p, b);
    // As Wasabi: unless the script handled the press, the next mode, stored as the global one. The other Vis
    // objects keep theirs: SAWnd::viewer_onEvent compares the changed attribute's name (wide) as a narrow
    // string, so it never matches; only a Vis made later starts with it.
    if (b == MouseButton::left && m_engine && !m_engine->last_fire_handled) {
        mode = mode + 1 > 2 ? 0 : mode + 1;
        invalidate();
        m_engine->set_sa_mode_from_vis(mode);
    }
    return true;
}

bool Vis::tick(double now) {
    if (!m_engine || !is_visible()) {
        m_last = 0; // Wasabi stops the analyser thread while hidden
        return false;
    }
    // One frame per wait of `speed` ms on Wasabi's thread, which Windows' default 15.625 ms timer
    // granularity rounds up (25 ms: 32 frames a second).
    const double period = std::max(1.0, std::ceil(std::max(1, speed_ms) / 15.625)) * 0.015625;
    m_pending += m_last == 0 ? period : std::clamp(now - m_last, 0.0, 0.25);
    m_last = now;
    if (m_pending < period) return false;
    // Winamp's analyser data: 75 values 0..255 (the 76th is the first scope value, which Wasabi's
    // last bar reads too) and 75 scope values.
    int spec[76] = {}, scope[75] = {};
    if (mode != 0) m_engine->host().sa_data(spec, scope);
    uint8_t before[16][76];
    std::memcpy(before, m_cells, sizeof before);
    for (; m_pending >= period; m_pending -= period) frame(spec, scope);
    return std::memcmp(before, m_cells, sizeof before) != 0;
}

void Vis::frame(const int* spec, const int* scope) {
    static constexpr int fo[5] = {3, 6, 12, 16, 32};
    static constexpr float pfo[5] = {1.05f, 1.1f, 1.2f, 1.4f, 1.6f};
    std::memset(m_cells, 0, sizeof m_cells);
    if (mode == 0) return;
    if (mode == 2) {
        int lv = -1;
        for (int col = 0; col < 75; ++col) {
            int v = std::clamp(int(static_cast<signed char>(scope[col])) + 8, 0, 15);
            const uint8_t c = uint8_t(std::abs(v / 2 - 4) + 18);
            if (osc_style == 0) m_cells[v][col] = c;
            else if (osc_style == 1) {
                if (lv == -1) lv = v;
                const int t = lv;
                lv = v;
                if (v >= t) while (v >= t) m_cells[v--][col] = c;
                else while (v < t) m_cells[v++][col] = c;
            } else if (v > 7) while (v > 7) m_cells[v--][col] = c;
            else while (v <= 7) m_cells[v++][col] = c;
        }
    } else {
        const int dbx = fo[std::clamp(falloff, 0, 4)];
        const float spfo = pfo[std::clamp(peak_falloff, 0, 4)];
        for (int col = 0; col < 75; ++col) {
            const int t0 = col & ~3;
            int v = thin ? spec[col] : (spec[t0] + spec[t0 + 1] + spec[t0 + 2] + spec[t0 + 3]) / 4;
            if (v > 15) v = 15;
            if ((v << 4) < m_bx[col]) v = (m_bx[col] -= dbx) >> 4;
            else m_bx[col] = v << 4;
            if (m_bx[col] < 0) m_bx[col] = 0;
            if (v < 0) v = 0;
            const int t = coloring == 1 ? v + 2 : coloring == 2 ? 17 - v : 17;
            if (m_peak[col] <= v * 256) {
                m_peak[col] = v * 256;
                m_peak_speed[col] = 3.0f;
            }
            if (thin || (col & 3) != 3) {
                for (int row = 0; row < v; ++row) m_cells[15 - row][col] = uint8_t(coloring == 2 ? t : t - row);
                // drawn at the bottom row too, so a still analyser shows a row of dots
                if (peaks && m_peak[col] / 256 >= 0 && m_peak[col] / 256 <= 15) m_cells[15 - m_peak[col] / 256][col] = 23;
            }
            m_peak[col] -= int(m_peak_speed[col]);
            m_peak_speed[col] *= spfo;
            if (m_peak[col] < 0) m_peak[col] = 0;
        }
    }
    if (flip_v)
        for (int row = 0; row < 8; ++row) std::swap(m_cells[row], m_cells[15 - row]);
    if (flip_h)
        for (auto& row : m_cells)
            for (int col = 0; col < 38; ++col) std::swap(row[col], row[75 - col]);
}

void Vis::paint(Surface& s, int a) {
    if (mode == 0 || !m_engine) return;
    const int W = width(), H = height();
    if (W <= 0 || H <= 0 || a <= 0) return;
    // As Wasabi: the picture goes through the color theme's gammagroup ("Vis/Eq" by default).
    uint32_t pal[24] = {};
    auto col = [&](COLORREF c) {
        c = m_engine->skin().filter_color(c, gammagroup);
        return premul(uint8_t(std::min(a, 255)), GetRValue(c), GetGValue(c), GetBValue(c));
    };
    for (int i = 0; i < 16; ++i) pal[17 - i] = col(bands[i]);
    for (int i = 0; i < 5; ++i) pal[18 + i] = col(osc[i]);
    pal[23] = col(peak);
    // QuickPaintWnd: cells 0..71 x 0..15 stretched nearest-neighbour onto the object (16.16 steps).
    const int dxv = (72 << 16) / W, dyv = (16 << 16) / H;
    for (int dy = 0; dy < H; ++dy) {
        const int sy = std::min(15, (dy * dyv) >> 16);
        for (int dx = 0; dx < W; ++dx) {
            const uint8_t c = m_cells[sy][std::min(75, (dx * dxv) >> 16)];
            if (c) s.fill(RECT{m_rect.left + dx, m_rect.top + dy, m_rect.left + dx + 1, m_rect.top + dy + 1}, pal[c]);
        }
    }
}

} // namespace wsz::modern
