#include "text_alpha.h"
#include <stddef.h>

void composite_outlined_text(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int active_w, int h) {
    if (!pixels || !row_buf || stride <= 0 || active_w <= 0 || h <= 0) {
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
        uint32_t *row = pixels + y * s;
        for (size_t x = 0; x < aw; ++x) {
            // Rec.601 luma folds ClearType RGB subpixel coverage into smooth monochrome alpha.
            uint32_t p = row[x];
            uint32_t r = (p >> 16) & 0xFFu;
            uint32_t g = (p >> 8) & 0xFFu;
            uint32_t b = p & 0xFFu;
            row[x] = (r * 77u + g * 150u + b * 29u + 128u) >> 8;
        }
    }

    for (size_t x = 0; x < aw; ++x) {
        row_buf[x] = 0u;
    }

    // In-place pass 2: row_buf holds row y-1 luma, left_fg/diag_fg hold (x-1, y)/(x-1, y-1),
    // while row[x+1] and next[x] still hold unmodified pass-1 luma.
    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        const uint32_t *next = (y + 1 < hh) ? (row + s) : NULL;
        uint32_t diag_fg = 0u;
        uint32_t left_fg = 0u;
        for (size_t x = 0; x < aw; ++x) {
            uint32_t fg = row[x];
            uint32_t up = row_buf[x];
            uint32_t shadow = diag_fg;
            uint32_t left = left_fg;
            diag_fg = up;
            row_buf[x] = (uint8_t)fg;
            left_fg = fg;

            // Gamma-like lift keeps thin 1px antialiased stems crisp white over dark backgrounds.
            uint32_t fg_out = fg + ((255u - fg) * fg) / 510u;
            if (fg_out >= 255u) {
                row[x] = 0xFFFFFFFFu;
                continue;
            }
            // Orthogonal 4-neighbor rim + 1px bottom-right shadow avoids blocky 3x3 corner bloat.
            uint32_t ortho = fg;
            if (up > ortho) ortho = up;
            if (left > ortho) ortho = left;
            if (next && next[x] > ortho) ortho = next[x];
            if (x + 1 < aw && row[x + 1] > ortho) ortho = row[x + 1];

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
