#include "modern/surface.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace wsz::modern {

namespace {

IWICImagingFactory* wic() {
    static ComPtr<IWICImagingFactory> f;
    if (!f) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    return f.Get();
}

RECT intersect(const RECT& a, const RECT& b) {
    RECT r{std::max(a.left, b.left), std::max(a.top, b.top), std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    return r;
}

} // namespace

Bitmap decode_bitmap(const void* data, size_t size) {
    Bitmap out;
    IWICImagingFactory* f = wic();
    if (!f || !data || size == 0 || size > 64u * 1024 * 1024) return out;
    ComPtr<IWICStream> stream;
    if (FAILED(f->CreateStream(&stream))) return out;
    if (FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(data)), static_cast<DWORD>(size)))) return out;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(f->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return out;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return out;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(f->CreateFormatConverter(&conv))) return out;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
        return out;
    UINT w = 0, h = 0;
    // Long animation strips are common (The_Official_Slither_Winamp5_Skin's slugs: 335 x 19000, Winamp loads them):
    // limited by the pixel count (256 MB decoded), not a side.
    if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0 || uint64_t(w) * h > (uint64_t(64) << 20)) return out;
    out.w = int(w);
    out.h = int(h);
    out.px.resize(size_t(w) * h);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(out.px.size() * 4), reinterpret_cast<BYTE*>(out.px.data())))) return {};
    // Premultiplied as Winamp's PNG loader (premultiplyARGB32): c * a >> 8, opaque pixels as they are, so
    // semi-transparent ones come out a little darker than with rounding (CD_Amp's antialiased rim).
    for (auto& p : out.px) {
        const uint32_t a = p >> 24;
        if (a == 255) continue;
        p = (a << 24) | ((((p >> 16) & 0xFF) * a >> 8) << 16) | ((((p >> 8) & 0xFF) * a >> 8) << 8) | ((p & 0xFF) * a >> 8);
    }
    return out;
}

void key_magenta(Bitmap& b) {
    for (auto& p : b.px)
        if ((p & 0x00FFFFFF) == 0x00FF00FF) p = 0;
}

uint32_t BitmapRef::pixel(int x, int y) const {
    if (!img || x < 0 || y < 0 || x >= width() || y >= height()) return 0;
    const int sx = src.left + x, sy = src.top + y;
    if (sx < 0 || sy < 0 || sx >= img->w || sy >= img->h) return 0;
    return img->at(sx, sy);
}

void Surface::resize(int w, int h) {
    m_w = std::max(w, 0);
    m_h = std::max(h, 0);
    m_px.assign(size_t(m_w) * m_h, 0);
    m_clip = {0, 0, m_w, m_h};
    m_clips.clear();
}

void Surface::clear(uint32_t argb) { std::fill(m_px.begin(), m_px.end(), argb); }

void Surface::push_clip(const RECT& r) {
    m_clips.push_back(m_clip);
    m_clip = intersect(m_clip, r);
}

void Surface::pop_clip() {
    if (m_clips.empty()) return;
    m_clip = m_clips.back();
    m_clips.pop_back();
}

void Surface::draw(const BitmapRef& b, const RECT& dst, int alpha) {
    if (!b) return;
    draw(b, RECT{0, 0, b.width(), b.height()}, dst, alpha);
}

namespace {

// A bitmap pixel blitted as Winamp's (32-bit, MMX) SkinBitmap::blitAlpha / stretchToRectAlpha: Blenders::
// BLEND_ADJ2_MMX (no global alpha) dst * (255 - a) >> 8 + src, BLEND_ADJ3_MMX (global alpha w) (dst * (256 - e) +
// src * w) >> 8 with e = ((a + 1) * w >> 8) + 1, saturating. Every pixel of the image's rectangle is blended, the
// transparent ones too: they take 1 off each channel of what's below, alpha included (Shark_by_HH's overlays
// leave its window slightly see-through).
inline uint32_t blit_px(uint32_t d, uint32_t s, int w) {
    const uint32_t sa = s >> 24;
    uint32_t out = 0;
    if (w == 255) {
        if (sa == 255) return s;
        const uint32_t v = 255 - sa;
        for (int sh = 0; sh < 32; sh += 8)
            out |= std::min<uint32_t>((((d >> sh) & 0xFF) * v >> 8) + ((s >> sh) & 0xFF), 255) << sh;
    } else {
        const uint32_t v = 256 - ((((sa + 1) * uint32_t(w)) >> 8) + 1);
        for (int sh = 0; sh < 32; sh += 8)
            out |= std::min<uint32_t>(std::min<uint32_t>(((d >> sh) & 0xFF) * v + ((s >> sh) & 0xFF) * uint32_t(w), 0xFFFF) >> 8, 255) << sh;
    }
    return out;
}

} // namespace

void Surface::draw(const BitmapRef& b, const RECT& sr, const RECT& dst, int alpha) {
    if (!b || alpha <= 0) return;
    const int sw = sr.right - sr.left, sh = sr.bottom - sr.top;
    const int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    const RECT c = intersect(m_clip, dst);
    if (c.right <= c.left || c.bottom <= c.top) return;
    const Bitmap& img = *b.img;
    const int ox = b.src.left + sr.left, oy = b.src.top + sr.top;
    // Stretched as Wasabi (SkinBitmap::stretchToRectAlpha): 16.16 fixed-point steps, truncated, so a source row
    // or column can come one earlier than y * sh / dh (FlipClock's 4-row clock light in 6 rows: 0 0 1 1 2 3).
    const int64_t dyv = (int64_t(sh) << 16) / dh, dxv = (int64_t(sw) << 16) / dw;
    for (int y = c.top; y < c.bottom; ++y) {
        const int sy = oy + (dh == sh ? (y - dst.top) : int((int64_t(y - dst.top) * dyv) >> 16));
        if (sy < 0 || sy >= img.h || sy >= b.src.bottom) continue;
        uint32_t* row = &m_px[size_t(y) * m_w];
        const uint32_t* srow = &img.px[size_t(sy) * img.w];
        for (int x = c.left; x < c.right; ++x) {
            const int sx = ox + (dw == sw ? (x - dst.left) : int((int64_t(x - dst.left) * dxv) >> 16));
            if (sx < 0 || sx >= img.w || sx >= b.src.right) continue;
            row[x] = blit_px(row[x], srow[sx], std::min(alpha, 255));
        }
    }
}

void Surface::tile(const BitmapRef& b, const RECT& dst, int alpha) {
    if (!b) return;
    const int bw = b.width(), bh = b.height();
    push_clip(dst);
    for (int y = dst.top; y < dst.bottom; y += bh)
        for (int x = dst.left; x < dst.right; x += bw) draw(b, RECT{x, y, x + bw, y + bh}, alpha);
    pop_clip();
}

void Surface::fill(const RECT& r, uint32_t argb) {
    const RECT c = intersect(m_clip, r);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) m_px[size_t(y) * m_w + x] = over(m_px[size_t(y) * m_w + x], argb);
}

void Surface::fill_gdi(const RECT& r, COLORREF color) {
    const RECT c = intersect(m_clip, r);
    const uint32_t v = (uint32_t(GetRValue(color)) << 16) | (uint32_t(GetGValue(color)) << 8) | GetBValue(color);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) m_px[size_t(y) * m_w + x] = v;
}

void Surface::fill_rect_alpha(const RECT& r, COLORREF color, int alpha) {
    const RECT c = intersect(m_clip, r);
    alpha = std::clamp(alpha, 0, 255);
    const uint32_t cr = GetRValue(color), cg = GetGValue(color), cb = GetBValue(color);
    const uint32_t keep = uint32_t(255 - alpha);
    const uint32_t add = ((cr * alpha / 255) << 16) | ((cg * alpha / 255) << 8) | (cb * alpha / 255);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) {
            uint32_t& p = m_px[size_t(y) * m_w + x];
            if (alpha == 255) {
                p = (p & 0xFF000000u) | (cr << 16) | (cg << 8) | cb;
                continue;
            }
            uint32_t out = keep << 24;
            for (int sh = 0; sh < 24; sh += 8)
                out |= std::min<uint32_t>((((p >> sh) & 0xFF) * keep + 127) / 255 + ((add >> sh) & 0xFF), 255) << sh;
            p = out;
        }
}

void Surface::fill_under(const RECT& r, uint32_t argb) {
    const RECT c = intersect(m_clip, r);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) {
            uint32_t& p = m_px[size_t(y) * m_w + x];
            p = over(argb, p);
        }
}

void Surface::blend(const Surface& s, int x0, int y0, int alpha) {
    const RECT c = intersect(m_clip, RECT{x0, y0, x0 + s.m_w, y0 + s.m_h});
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x)
            m_px[size_t(y) * m_w + x] = over(m_px[size_t(y) * m_w + x], s.m_px[size_t(y - y0) * s.m_w + (x - x0)], alpha);
}

void Surface::blend_mask(const std::vector<uint8_t>& cov, int mw, int mh, int x0, int y0, COLORREF color, int alpha) {
    const RECT c = intersect(m_clip, RECT{x0, y0, x0 + mw, y0 + mh});
    const uint8_t r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) {
            const int a = cov[size_t(y - y0) * mw + (x - x0)] * alpha / 255;
            if (!a) continue;
            m_px[size_t(y) * m_w + x] = over(m_px[size_t(y) * m_w + x], premul(uint8_t(a), r, g, b));
        }
}

void Surface::blend_mask_rgb(const std::vector<uint32_t>& cov, int mw, int mh, int x0, int y0, COLORREF color, int alpha) {
    const RECT c = intersect(m_clip, RECT{x0, y0, x0 + mw, y0 + mh});
    const uint32_t r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
    for (int y = c.top; y < c.bottom; ++y)
        for (int x = c.left; x < c.right; ++x) {
            const uint32_t p = cov[size_t(y - y0) * mw + (x - x0)];
            if (!p) continue;
            const uint32_t rc = (p >> 16) & 0xFF, gc = (p >> 8) & 0xFF, bc = p & 0xFF;
            const uint32_t a = (rc + gc + bc) / 3;
            const uint32_t src = (a << 24) | (((r * rc + 128) / 255) << 16) | (((g * gc + 128) / 255) << 8) | ((b * bc + 128) / 255);
            m_px[size_t(y) * m_w + x] = over(m_px[size_t(y) * m_w + x], src, alpha);
        }
}

void Surface::scaled_from(const Surface& src, int dw, int dh) {
    resize(dw, dh);
    const int sw = src.width(), sh = src.height();
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (dw % sw == 0 && dh % sh == 0 && dw / sw == dh / sh) { // a whole factor: each pixel k x k
        const int k = dw / sw;
        for (int y = 0; y < dh; ++y) {
            const uint32_t* s = src.data() + size_t(y / k) * sw;
            uint32_t* d = m_px.data() + size_t(y) * dw;
            for (int x = 0; x < dw; ++x) d[x] = s[x / k];
        }
        return;
    }
    // Bilinear, pixel centres mapped onto each other; edges clamped.
    const double fx = double(sw) / dw, fy = double(sh) / dh;
    std::vector<int> x0(dw), x1(dw), wx(dw);
    for (int x = 0; x < dw; ++x) {
        const double p = std::clamp((x + 0.5) * fx - 0.5, 0.0, double(sw - 1));
        x0[x] = int(p);
        x1[x] = std::min(x0[x] + 1, sw - 1);
        wx[x] = int((p - x0[x]) * 256 + 0.5);
    }
    for (int y = 0; y < dh; ++y) {
        const double p = std::clamp((y + 0.5) * fy - 0.5, 0.0, double(sh - 1));
        const int y0 = int(p), y1 = std::min(y0 + 1, sh - 1), wy = int((p - y0) * 256 + 0.5);
        const uint32_t* r0 = src.data() + size_t(y0) * sw;
        const uint32_t* r1 = src.data() + size_t(y1) * sw;
        uint32_t* d = m_px.data() + size_t(y) * dw;
        for (int x = 0; x < dw; ++x) {
            const uint32_t a = r0[x0[x]], b = r0[x1[x]], c = r1[x0[x]], e = r1[x1[x]];
            const int w = wx[x];
            uint32_t out = 0;
            for (int sh8 = 0; sh8 < 32; sh8 += 8) {
                const int top = ((a >> sh8) & 255) * (256 - w) + ((b >> sh8) & 255) * w;
                const int bot = ((c >> sh8) & 255) * (256 - w) + ((e >> sh8) & 255) * w;
                const int v = (top * (256 - wy) + bot * wy + 32768) >> 16;
                out |= uint32_t(std::min(v, 255)) << sh8;
            }
            d[x] = out;
        }
    }
}

} // namespace wsz::modern
