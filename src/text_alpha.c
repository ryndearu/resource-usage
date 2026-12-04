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
            dst[x] = (uint8_t)(src[x] & 0xFFu);
        }
    }

    for (size_t y = 0; y < hh; ++y) {
        size_t y0 = (y > 0) ? (y - 1) : 0;
        size_t y1 = (y + 1 < hh) ? (y + 1) : (hh - 1);
        uint32_t *row = pixels + y * s;
        for (size_t x = 0; x < aw; ++x) {
            uint32_t fg = scratch[y * aw + x];
            if (fg == 255u) {
                row[x] = 0xFFFFFFFFu;
                continue;
            }
            size_t x0 = (x > 0) ? (x - 1) : 0;
            size_t x1 = (x + 1 < aw) ? (x + 1) : (aw - 1);
            uint32_t max_nb = fg;
            for (size_t ny = y0; ny <= y1; ++ny) {
                const uint8_t *nrow = scratch + ny * aw;
                for (size_t nx = x0; nx <= x1; ++nx) {
                    if (nrow[nx] > max_nb) {
                        max_nb = nrow[nx];
                    }
                }
            }
            if (max_nb == 0u) {
                row[x] = 0u;
                continue;
            }
            uint32_t outline_a = (max_nb * 220u) >> 8;
            uint32_t out_a = fg + ((outline_a * (255u - fg) + 127u) / 255u);
            row[x] = (out_a << 24) | (fg << 16) | (fg << 8) | fg;
        }
    }
}
