#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

// A window's size without the fully transparent columns on its right and rows at its bottom, down to at least
// TRIM_MIN_W x TRIM_MIN_H (or its size, if smaller): a skin's huge transparent canvas (Scattershot's 4000x3000 sheet for
// its scattered buttons) is captured and compared only where it has something. px: premultiplied or straight
// BGRA; a pixel counts unless it's all zero (a premultiplied one can add light at alpha 0); stride in pixels.
// min_w, min_h: another least size (0: the content's exact extent).
constexpr int TRIM_MIN_W = 1024, TRIM_MIN_H = 768;
inline void trimmed_size(const uint32_t* px, int stride, int w, int h, int& tw, int& th, int min_w = TRIM_MIN_W, int min_h = TRIM_MIN_H) {
    tw = w, th = h;
    if (w <= min_w && h <= min_h) return;
    int r = 0, b = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (px[size_t(y) * stride + x]) r = (std::max)(r, x + 1), b = y + 1;
    tw = (std::max)(r, (std::min)(w, min_w));
    th = (std::max)(b, (std::min)(h, min_h));
}
