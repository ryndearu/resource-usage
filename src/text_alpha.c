#include "text_alpha.h"
#include <stddef.h>

void composite_outlined_text(uint32_t *pixels, uint8_t *scratch,
                             int stride, int active_w, int h) {
    if (!pixels || !scratch || stride <= 0 || active_w <= 0 || h <= 0) {
        return;
    }
    if (active_w > stride) {
        active_w = stride;
    }
    if ((size_t)stride > SIZE_MAX / (size_t)h / sizeof(uint32_t)) {
        return;
    }

    size_t s = (size_t)stride;
    size_t aw = (size_t)active_w;
    size_t hh = (size_t)h;

    for (size_t y = 0; y < hh; ++y) {
        const uint32_t *src = pixels + y * s;
        uint8_t *dst = scratch + y * aw;
        for (size_t x = 0; x < aw; ++x) {
            // Rec.601 luma folds ClearType RGB subpixel coverage into smooth monochrome alpha.
            uint32_t p = src[x];
            uint32_t r = (p >> 16) & 0xFFu;
            uint32_t g = (p >> 8) & 0xFFu;
            uint32_t b = p & 0xFFu;
            dst[x] = (uint8_t)((r * 77u + g * 150u + b * 29u + 128u) >> 8);
        }
    }

    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        for (size_t x = 0; x < aw; ++x) {
            uint32_t fg = scratch[y * aw + x];
            // Gamma-like lift keeps thin 1px antialiased stems crisp white over dark backgrounds.
            uint32_t fg_out = (fg == 0u) ? 0u : (fg + ((255u - fg) * fg) / 510u);
            if (fg_out >= 255u) {
                row[x] = 0xFFFFFFFFu;
                continue;
            }
            // Orthogonal 4-neighbor rim + 1px bottom-right shadow avoids blocky 3x3 corner bloat.
            uint32_t ortho = fg;
            if (y > 0 && scratch[(y - 1) * aw + x] > ortho) ortho = scratch[(y - 1) * aw + x];
            if (y + 1 < hh && scratch[(y + 1) * aw + x] > ortho) ortho = scratch[(y + 1) * aw + x];
            if (x > 0 && scratch[y * aw + (x - 1)] > ortho) ortho = scratch[y * aw + (x - 1)];
            if (x + 1 < aw && scratch[y * aw + (x + 1)] > ortho) ortho = scratch[y * aw + (x + 1)];

            uint32_t shadow = (y > 0 && x > 0) ? scratch[(y - 1) * aw + (x - 1)] : 0u;
            uint32_t edge_a = (ortho * 130u) >> 8;
            uint32_t drop_a = (shadow * 215u) >> 8;
            uint32_t bg_a = (drop_a > edge_a) ? drop_a : edge_a;
            if (fg_out == 0u && bg_a == 0u) {
                row[x] = 0u;
                continue;
            }
            uint32_t out_a = fg_out + ((bg_a * (255u - fg_out) + 127u) / 255u);
            row[x] = (out_a << 24) | (fg_out << 16) | (fg_out << 8) | fg_out;
        }
    }
}
