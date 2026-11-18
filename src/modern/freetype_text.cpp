// Winamp's FreeType text renderer (freetypewac/freetypefont.cpp) rebuilt on FreeType: same load flags, sizes,
// kerning, metrics, faux bold/italic and glyph blending, so skin TrueType text matches Winamp's pixels.
#include "modern/freetype_text.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <map>
#include <tuple>

namespace wsz::modern::ft {

namespace {

// FreeTypeFont::tweakSize: fonts Winamp draws bigger or smaller than asked.
int tweak_size(const std::wstring& face, int size) {
    auto is = [&](const wchar_t* n) { return _wcsicmp(face.c_str(), n) == 0; };
    if (is(L"nonstep")) return size - 1;
    if (is(L"04B_08__") || is(L"04b_03b_") || is(L"04b_09__") || is(L"04b_21") || is(L"ETHNOCENTRIC") || is(L"ETHNOCEN") || is(L"pixel"))
        return size + 3;
    if (is(L"Blocky")) return size + 6;
    if (is(L"Radiosta")) return size + 2;
    return size;
}

constexpr float kFauxBoldRatio = 0.1f;
constexpr double kPi = 3.14159; // as Winamp defines it
constexpr int kFauxItalicDegrees = 12;

std::vector<uint8_t> read_file(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

} // namespace

struct Renderer::Impl {
    struct Font {
        std::vector<uint8_t> data;
        FT_Face face = nullptr;
        std::wstring stem;
        FT_F26Dot6 size = -1;
    };
    struct Glyph {
        bool loaded = false, rendered = false;
        FT_Pos advance = 0; // the hinted advance, 26.6
        int left = 0, top = 0, width = 0, rows = 0, pitch = 0;
        unsigned char mode = 0;
        std::vector<uint8_t> bits;
    };
    using GlyphKey = std::tuple<int, FT_F26Dot6, FT_UInt, bool, bool>;
    using MetricKey = std::pair<int, FT_F26Dot6>;

    FT_Library lib = nullptr;
    std::vector<Font> fonts;
    std::map<std::wstring, int> system;
    std::map<GlyphKey, Glyph> glyphs;
    std::map<MetricKey, std::pair<FT_Pos, FT_Pos>> metrics; // "M" yMax, "g" yMin

    Impl() { FT_Init_FreeType(&lib); }
    ~Impl() {
        for (Font& f : fonts)
            if (f.face) FT_Done_Face(f.face);
        if (lib) FT_Done_FreeType(lib);
    }

    Font* get(int font) { return font >= 0 && font < int(fonts.size()) ? &fonts[size_t(font)] : nullptr; }

    // prepareCanvas/getTextExtent: FT_Set_Char_Size(MulDiv(size << 6, 72, 96)).
    FT_F26Dot6 set_size(Font& f, int size) {
        const FT_F26Dot6 n = MulDiv(tweak_size(f.stem, size) << 6, 72, 96);
        if (n != f.size) {
            FT_Set_Char_Size(f.face, 0, n, 0, 0);
            f.size = n;
        }
        return n;
    }

    const Glyph& glyph(int font, Font& f, FT_F26Dot6 size, FT_UInt index, const Style& st) {
        const GlyphKey key{font, size, index, st.italic, st.antialias};
        auto it = glyphs.find(key);
        if (it != glyphs.end()) return it->second;
        Glyph& g = glyphs[key];
        if (FT_Load_Glyph(f.face, index, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)) return g;
        g.loaded = true;
        g.advance = f.face->glyph->advance.x;
        FT_Glyph gl = nullptr;
        if (FT_Get_Glyph(f.face->glyph, &gl)) return g;
        if (st.italic) {
            // Sheared FAUX_ITALIC_DEGREES, as Winamp builds the matrix.
            FT_Matrix mat;
            mat.xx = FT_Fixed(std::cos(0.0) * (1 << 16));
            mat.xy = FT_Fixed(std::sin(0.0) * (1 << 16));
            mat.yx = -mat.xy;
            mat.yy = mat.xx;
            const FT_Fixed shear = FT_Fixed(std::tan(kPi * 2 / (360 / kFauxItalicDegrees)) * (1 << 16));
            mat.xy += FT_MulFix(shear, mat.xx);
            mat.yy += FT_MulFix(shear, mat.yx);
            FT_Vector v{0, 0};
            FT_Vector_Transform(&v, &mat);
            FT_Glyph_Transform(gl, &mat, &v);
        }
        if (FT_Glyph_To_Bitmap(&gl, st.antialias ? FT_RENDER_MODE_NORMAL : FT_RENDER_MODE_MONO, nullptr, 1)) {
            FT_Done_Glyph(gl);
            return g;
        }
        const auto* bg = reinterpret_cast<FT_BitmapGlyph>(gl);
        g.rendered = true;
        g.left = bg->left;
        g.top = bg->top;
        g.width = int(bg->bitmap.width);
        g.rows = int(bg->bitmap.rows);
        g.pitch = std::abs(bg->bitmap.pitch);
        g.mode = bg->bitmap.pixel_mode;
        if (bg->bitmap.buffer) g.bits.assign(bg->bitmap.buffer, bg->bitmap.buffer + size_t(g.pitch) * g.rows);
        FT_Done_Glyph(gl);
        return g;
    }

    std::pair<FT_Pos, FT_Pos> mg(int font, Font& f, const Style& st) {
        const FT_F26Dot6 size = set_size(f, st.size);
        auto it = metrics.find({font, size});
        if (it != metrics.end()) return it->second;
        auto cbox = [&](FT_ULong ch, bool top) -> FT_Pos {
            FT_Load_Glyph(f.face, FT_Get_Char_Index(f.face, ch), FT_LOAD_DEFAULT);
            FT_Glyph gl = nullptr;
            if (FT_Get_Glyph(f.face->glyph, &gl)) return 0;
            FT_BBox box{};
            FT_Glyph_Get_CBox(gl, FT_GLYPH_BBOX_UNSCALED, &box);
            FT_Done_Glyph(gl);
            return top ? box.yMax : box.yMin;
        };
        const std::pair<FT_Pos, FT_Pos> v{cbox('M', true), cbox('g', false)};
        metrics[{font, size}] = v;
        return v;
    }

    static int bold_passes(const Style& st, FT_Pos advance) {
        return st.bold ? std::max(int(float(advance >> 6) * kFauxBoldRatio), 2) : 1;
    }
};

Renderer::Renderer() : m(std::make_unique<Impl>()) {}
Renderer::~Renderer() = default;

int Renderer::load(std::vector<uint8_t> data, const std::wstring& stem) {
    if (!m->lib || data.empty()) return -1;
    Impl::Font f;
    f.data = std::move(data);
    f.stem = stem;
    if (FT_New_Memory_Face(m->lib, f.data.data(), FT_Long(f.data.size()), 0, &f.face)) return -1;
    FT_Select_Charmap(f.face, FT_ENCODING_UNICODE); // "Character mapping" at its default
    m->fonts.push_back(std::move(f));
    return int(m->fonts.size()) - 1;
}

int Renderer::load_system(const std::wstring& id) {
    std::wstring key = id;
    for (wchar_t& c : key) c = wchar_t(std::towlower(c));
    auto it = m->system.find(key);
    if (it != m->system.end()) return it->second;
    wchar_t win[MAX_PATH] = {};
    GetWindowsDirectoryW(win, MAX_PATH);
    const std::wstring dir = std::wstring(win) + L"\\Fonts\\";
    const bool has_ext = key.find(L".ttf") != std::wstring::npos;
    int font = -1;
    std::vector<uint8_t> data = read_file(dir + id + (has_ext ? L"" : L".ttf"));
    if (!data.empty()) font = load(std::move(data), id);
    if (font < 0) font = load(read_file(dir + L"arial.ttf"), L"arial");
    m->system[key] = font;
    return font;
}

int Renderer::width(int font, const Style& st, std::wstring_view text) {
    Impl::Font* f = m->get(font);
    if (!f || text.empty()) return 0;
    const FT_F26Dot6 size = m->set_size(*f, st.size);
    // freetype_width: kerning only after the first glyph, failed glyphs skipped.
    FT_Pos w = 0;
    FT_UInt prev = 0;
    for (wchar_t c : text) {
        if (!c) break;
        const FT_UInt index = FT_Get_Char_Index(f->face, c);
        FT_Vector delta{0, 0};
        if (w > 0 && FT_HAS_KERNING(f->face)) FT_Get_Kerning(f->face, prev, index, FT_KERNING_DEFAULT, &delta);
        const Impl::Glyph& g = m->glyph(font, *f, size, index, st);
        if (!g.loaded) continue;
        w += delta.x + g.advance;
        prev = index;
        if (!g.rendered) continue;
        w += FT_Pos(Impl::bold_passes(st, g.advance) - 1) << 6;
    }
    return int(w >> 6); // + HORIZONTAL_RPADDING + HORIZONTAL_LPADDING (1 - 1)
}

int Renderer::ascent(int font, const Style& st) {
    Impl::Font* f = m->get(font);
    return f ? int(m->mg(font, *f, st).first >> 6) : 0;
}

int Renderer::height(int font, const Style& st) {
    Impl::Font* f = m->get(font);
    if (!f) return 0;
    const auto [top, bottom] = m->mg(font, *f, st);
    return int((top - bottom) >> 6) + 2; // VERTICAL_TPADDING + VERTICAL_BPADDING
}

void Renderer::draw(int font, const Style& st, std::wstring_view text, int pen_x, int baseline, std::vector<uint8_t>& cov, int bw,
                    int bh) {
    Impl::Font* f = m->get(font);
    if (!f || bw <= 0 || bh <= 0) return;
    const FT_F26Dot6 size = m->set_size(*f, st.size);
    FT_Pos x = FT_Pos(pen_x) * 64;
    FT_UInt last = 0;
    for (wchar_t c : text) {
        if (!c) break;
        // drawChar
        const FT_UInt index = FT_Get_Char_Index(f->face, c);
        FT_Vector delta{0, 0};
        FT_Pos x0 = x;
        if (last && FT_HAS_KERNING(f->face)) {
            FT_Get_Kerning(f->face, last, index, FT_KERNING_DEFAULT, &delta);
            x0 += delta.x;
        }
        const Impl::Glyph& g = m->glyph(font, *f, size, index, st);
        if (!g.rendered) continue; // drawChar returns 0 and keeps lastchar
        const int r = Impl::bold_passes(st, g.advance);
        const int px = int(x0 >> 6);
        const int ys = std::max(0, baseline - g.top), ye = std::min(bh, baseline + g.rows - g.top);
        const int xs = std::max(0, px + g.left), xe = std::min(bw, px + g.left + g.width);
        if (ys < ye && xs < xe) {
            const uint8_t* src0 = g.bits.data() + ptrdiff_t(ys + g.top - baseline) * g.pitch + (xs - g.left - px);
            for (int z = 0; z < r; ++z)
                for (int y = ys; y < ye; ++y) {
                    const uint8_t* src = src0 + ptrdiff_t(y - ys) * g.pitch;
                    uint8_t* dst = cov.data() + size_t(y) * bw;
                    for (int xx = xs; xx < xe; ++xx) {
                        const int dx = xx + z;
                        if (dx >= bw) break; // Winamp writes into the next row here
                        int v;
                        if (g.mode == FT_PIXEL_MODE_GRAY) {
                            v = src[xx - xs];
                            if (z > 0) {
                                // overlay(): at strength 2 the last pass is BLEND_ADJ1(c, b, 0xB0) (its low byte)
                                // where it would brighten the pixel
                                const int c0 = dst[dx];
                                if (st.bold == 2 && z == r - 1 && c0 < v) v = ((v * 0x50) >> 8) + ((c0 * 0xB1) >> 8);
                                else v = std::min(255, c0 + v);
                            }
                        } else if (g.mode == FT_PIXEL_MODE_MONO) {
                            const int bit = xx - xs; // Winamp indexes from the clipped start
                            v = (src[bit >> 3] & (0x80 >> (bit & 7))) ? 0xFF : 0;
                        } else {
                            v = (y == ys || y == ye - 1 || xx == xs || xx == xe - 1) ? 0xFF : 0;
                        }
                        dst[dx] = uint8_t(dst[dx] | v);
                    }
                }
        }
        last = index;
        x += g.advance + delta.x + (FT_Pos(r - 1) << 6);
    }
}

} // namespace wsz::modern::ft
