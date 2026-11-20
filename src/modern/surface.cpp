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
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)))
        return out;
    UINT w = 0, h = 0;
    if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) return out;
    out.w = int(w);
    out.h = int(h);
    out.px.resize(size_t(w) * h);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(out.px.size() * 4), reinterpret_cast<BYTE*>(out.px.data())))) return {};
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
            row[x] = over(row[x], srow[sx], alpha);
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

} // namespace wsz::modern
