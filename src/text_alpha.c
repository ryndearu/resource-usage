#include "text_alpha.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static void extract_luma_row(const uint32_t *src, uint8_t *dst, size_t w) {
    for (size_t i = 0; i < w; ++i) {
        uint32_t p = src[i];
        if (p == 0u) {
            dst[i] = 0u;
        } else {
            // Rec.601 luma folds ClearType RGB subpixel coverage into monochrome alpha.
            uint32_t r = (p >> 16) & 0xFFu;
            uint32_t g = (p >> 8) & 0xFFu;
            uint32_t b = p & 0xFFu;
            dst[i] = (uint8_t)((r * 77u + g * 150u + b * 29u + 128u) >> 8);
        }
    }
}

void composite_outlined_rect(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int x0, int x1, int h) {
    if (!pixels || !row_buf || stride <= 0 || h <= 0) {
        return;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (x1 > stride) {
        x1 = stride;
    }
    if (x0 >= x1 || (size_t)stride > SIZE_MAX / (size_t)h / sizeof(uint32_t)) {
        return;
    }

    size_t s = (size_t)stride;
    size_t w = (size_t)(x1 - x0);
    size_t hh = (size_t)h;
    uint8_t *prev = row_buf;
    uint8_t *curr = row_buf + w;
    uint8_t *next = row_buf + 2u * w;

    memset(prev, 0, w);
    extract_luma_row(pixels + (size_t)x0, curr, w);

    // Single streaming pass over pixels using 3 rolling L1-resident luma rows.
    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s + (size_t)x0;
        bool has_next = (y + 1u < hh);
        if (has_next) {
            extract_luma_row(row + s, next, w);
        }
        for (size_t i = 0; i < w; ++i) {
            uint32_t fg = curr[i];
            if (fg == 255u) {
                row[i] = 0xFFFFFFFFu;
                continue;
            }
            uint32_t up = prev[i];
            uint32_t down = has_next ? next[i] : 0u;
            uint32_t left = (i > 0u) ? curr[i - 1u] : 0u;
            uint32_t right = (i + 1u < w) ? curr[i + 1u] : 0u;
            uint32_t shadow = (i > 0u) ? prev[i - 1u] : 0u;
            if ((fg | up | down | left | right | shadow) == 0u) {
                row[i] = 0u;
                continue;
            }
            // Gamma-like lift keeps thin 1px antialiased stems crisp white over dark backgrounds.
            uint32_t fg_out = fg + ((255u - fg) * fg) / 510u;
            // Orthogonal 4-neighbor rim + 1px bottom-right shadow avoids blocky 3x3 corner bloat.
            uint32_t ortho = fg;
            if (up > ortho) ortho = up;
            if (left > ortho) ortho = left;
            if (down > ortho) ortho = down;
            if (right > ortho) ortho = right;

            uint32_t edge_a = (ortho * 130u) >> 8;
            uint32_t drop_a = (shadow * 215u) >> 8;
            uint32_t bg_a = (drop_a > edge_a) ? drop_a : edge_a;
            uint32_t out_a = fg_out + ((bg_a * (255u - fg_out) + 127u) / 255u);
            row[i] = (out_a << 24) | (fg_out << 16) | (fg_out << 8) | fg_out;
        }
        uint8_t *tmp = prev;
        prev = curr;
        curr = next;
        next = tmp;
    }
}
