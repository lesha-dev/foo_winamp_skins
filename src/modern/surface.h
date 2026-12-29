#pragma once
// Premultiplied ARGB images and drawing for the modern engine (software compositing).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace wsz::modern {

// Premultiplied BGRA, top-down.
struct Bitmap {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    bool empty() const { return w <= 0 || h <= 0; }
    uint32_t at(int x, int y) const { return px[size_t(y) * w + x]; }
};

// Decodes PNG/BMP/JPG/GIF via WIC into premultiplied BGRA. Empty bitmap on failure.
Bitmap decode_bitmap(const void* data, size_t size);
// Classic skins' magenta (255,0,255) is transparent in BMPs.
void key_magenta(Bitmap& b);

// A rectangle of a bitmap (skin <bitmap> element).
struct BitmapRef {
    std::shared_ptr<const Bitmap> img;
    RECT src{}; // in img
    int width() const { return src.right - src.left; }
    int height() const { return src.bottom - src.top; }
    explicit operator bool() const { return img && width() > 0 && height() > 0; }
    // Pixel in the referenced rectangle (premultiplied); 0 outside.
    uint32_t pixel(int x, int y) const;
};

class Surface {
public:
    void resize(int w, int h);
    void clear(uint32_t argb = 0);
    int width() const { return m_w; }
    int height() const { return m_h; }
    uint32_t* data() { return m_px.data(); }
    const uint32_t* data() const { return m_px.data(); }
    uint32_t at(int x, int y) const { return m_px[size_t(y) * m_w + x]; }

    // Clip in destination coordinates (intersected with the current clip by push).
    void push_clip(const RECT& r);
    void pop_clip();
    const RECT& clip() const { return m_clip; }
    // the clip before the last push_clip (the parent's), and setting the clip outright
    const RECT& outer_clip() const { return m_clips.empty() ? m_clip : m_clips.back(); }
    void set_clip(const RECT& r) { m_clip = r; }
    // drawn by Engine::render_area: what lies outside the clip is skipped (Group::paint_children)
    bool area_render = false;

    // Draws src into dst, stretching (nearest) when sizes differ. alpha 0..255 multiplies.
    void draw(const BitmapRef& b, const RECT& dst, int alpha = 255);
    // Draws a sub-rectangle of a reference.
    void draw(const BitmapRef& b, const RECT& src_in_ref, const RECT& dst, int alpha = 255);
    // Repeats the bitmap to fill dst.
    void tile(const BitmapRef& b, const RECT& dst, int alpha = 255);
    void fill(const RECT& r, uint32_t argb_premul);
    // GDI's solid fill on a 32-bit DIB (Wasabi's Canvas::fillRect: ExtTextOut ETO_OPAQUE): the color with alpha 0, not
    // blended. Under desktop alpha such a pixel adds its color to what's behind the window.
    void fill_gdi(const RECT& r, COLORREF color);
    // Canvas::fillRectAlpha (nsutil_image_FillRectAlpha_RGB32, Intel IPP), as Winamp's <rect>: alpha 255 sets the
    // color and keeps what's below's alpha; else what's below is scaled by 255 - alpha, its alpha set to 255 - alpha
    // (ippiAlphaPremulC_8u_AC4IR), and the color times alpha added.
    void fill_rect_alpha(const RECT& r, COLORREF color, int alpha);
    // Fills behind what is there: shows only where the surface is (partly) transparent.
    void fill_under(const RECT& r, uint32_t argb_premul);
    // Blends another surface at (x, y).
    void blend(const Surface& s, int x, int y, int alpha = 255);
    // Resampled copy of src at dw x dh (a scaled window): nearest neighbour for a whole-number factor on both
    // axes, else bilinear (premultiplied pixels, so edges blend right).
    void scaled_from(const Surface& src, int dw, int dh);
    // Multiplies color channels by a tint (gamma-like colorize), for text coverage masks.
    void blend_mask(const std::vector<uint8_t>& cov, int mw, int mh, int x, int y, COLORREF color, int alpha);
    // ClearType coverage (0x00RRGGBB per pixel) as Winamp's Win32 font renderer turns it into a pixel
    // (TrueTypeFont_Win32::restoreCanvas): each channel the colour times its own coverage, alpha their average.
    void blend_mask_rgb(const std::vector<uint32_t>& cov, int mw, int mh, int x, int y, COLORREF color, int alpha);

private:
    int m_w = 0, m_h = 0;
    std::vector<uint32_t> m_px;
    RECT m_clip{};
    std::vector<RECT> m_clips;
};

inline uint32_t premul(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return (uint32_t(a) << 24) | (uint32_t(r * a / 255) << 16) | (uint32_t(g * a / 255) << 8) | uint32_t(b * a / 255);
}

// src over dst, both premultiplied; alpha multiplies src. A color channel may exceed its alpha (Winamp's
// color themes brighten premultiplied pixels, e.g. a glow): that light is added, saturating at 255.
inline uint32_t over(uint32_t dst, uint32_t src, int alpha = 255) {
    uint32_t sa = src >> 24;
    if (alpha != 255) {
        const uint32_t rb = ((src & 0x00FF00FF) * alpha >> 8) & 0x00FF00FF;
        const uint32_t ag = (((src >> 8) & 0x00FF00FF) * alpha >> 8) & 0x00FF00FF;
        src = rb | (ag << 8);
        sa = src >> 24;
    }
    if (sa == 255) return src;
    if (src == 0) return dst;
    const uint32_t ia = 255 - sa;
    const uint32_t rb = (((dst & 0x00FF00FF) * ia) >> 8) & 0x00FF00FF;
    const uint32_t ag = ((((dst >> 8) & 0x00FF00FF) * ia) >> 8) & 0x00FF00FF;
    const uint32_t d = rb | (ag << 8);
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) out |= std::min<uint32_t>(((src >> sh) & 0xFF) + ((d >> sh) & 0xFF), 255) << sh;
    return out;
}

} // namespace wsz::modern
