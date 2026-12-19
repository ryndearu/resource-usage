#include "core.h"
#include <string.h>

typedef struct {
    uint8_t ch;
    uint8_t rows[OVERLAY_GLYPH_H];
} Glyph;

// Crisp 5x8 monospace bitmaps (bit 4 = leftmost pixel) covering the metric charset.
static const Glyph k_glyphs[] = {
    { '0',  { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x11, 0x0E } },
    { '1',  { 0x04, 0x0C, 0x14, 0x04, 0x04, 0x04, 0x04, 0x1F } },
    { '2',  { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { '3',  { 0x0E, 0x11, 0x01, 0x06, 0x01, 0x01, 0x11, 0x0E } },
    { '4',  { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02, 0x02 } },
    { '5',  { 0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6',  { 0x0E, 0x11, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E } },
    { '7',  { 0x1F, 0x01, 0x02, 0x02, 0x04, 0x04, 0x08, 0x08 } },
    { '8',  { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x11, 0x0E } },
    { '9',  { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x11, 0x0E } },
    { 'A',  { 0x04, 0x0A, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'C',  { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'G',  { 0x0E, 0x11, 0x10, 0x10, 0x13, 0x11, 0x11, 0x0E } },
    { 'M',  { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11, 0x11 } },
    { 'P',  { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10, 0x10 } },
    { 'R',  { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11, 0x11 } },
    { 'U',  { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V',  { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x0A, 0x04 } },
    { '%',  { 0x19, 0x19, 0x02, 0x04, 0x04, 0x08, 0x13, 0x13 } },
    { 0xB0, { 0x0C, 0x12, 0x12, 0x0C, 0x00, 0x00, 0x00, 0x00 } }, // Degree sign (U+00B0)
    { '|',  { 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { '/',  { 0x01, 0x01, 0x02, 0x04, 0x04, 0x08, 0x10, 0x10 } },
    { '.',  { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { '-',  { 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x00 } },
};

static uint8_t next_glyph_code(const char **cursor) {
    const unsigned char *bytes = (const unsigned char *)(*cursor);
    if (bytes[0] == 0u) {
        return 0u;
    }
    if (bytes[0] == 0xC2u && bytes[1] == 0xB0u) {
        *cursor += 2;
        return 0xB0u;
    }

    uint8_t code = bytes[0];
    bytes += 1;
    // Skip any trailing UTF-8 continuation bytes so unknown multibyte glyphs occupy 1 cell.
    while ((*bytes & 0xC0u) == 0x80u) {
        bytes += 1;
    }
    *cursor = (const char *)bytes;
    return code;
}

static const uint8_t *find_glyph(uint8_t code) {
    size_t glyph_count = sizeof(k_glyphs) / sizeof(k_glyphs[0]);
    for (size_t i = 0u; i < glyph_count; ++i) {
        if (k_glyphs[i].ch == code) {
            return k_glyphs[i].rows;
        }
    }
    return NULL;
}

static int center_offset(int container_size, int content_size) {
    if (container_size > content_size) {
        return (container_size - content_size) / 2;
    }
    return 0;
}

int measure_overlay_line_px(const char *utf8) {
    if (!utf8) {
        return 0;
    }
    int glyph_count = 0;
    const char *cursor = utf8;
    while (next_glyph_code(&cursor) != 0u && glyph_count < 4096) {
        glyph_count += 1;
    }
    if (glyph_count <= 0) {
        return 0;
    }
    return glyph_count * OVERLAY_GLYPH_ADV - (OVERLAY_GLYPH_ADV - OVERLAY_GLYPH_W);
}

void calc_overlay_damage(int buf_w, int buf_h, int draw_w, int draw_h,
                         const char *utf8, int *prev_x0, int *prev_x1, uint32_t damage[4]) {
    if (!prev_x0 || !prev_x1 || !damage || buf_w <= 0 || buf_h <= 0) {
        return;
    }

    bool shrunk = (draw_w < buf_w || draw_h < buf_h);
    int curr_x0 = 0;
    int curr_x1 = buf_w;
    if (!shrunk) {
        int text_w = measure_overlay_line_px(utf8);
        int text_x = center_offset(draw_w, text_w);
        curr_x0 = text_x - 1;
        if (curr_x0 < 0) {
            curr_x0 = 0;
        }
        curr_x1 = text_x + text_w + 1;
        if (curr_x1 > draw_w) {
            curr_x1 = draw_w;
        }
    }

    int damage_x0 = curr_x0;
    if (*prev_x0 < damage_x0) {
        damage_x0 = *prev_x0;
    }
    int damage_x1 = curr_x1;
    if (*prev_x1 > damage_x1) {
        damage_x1 = *prev_x1;
    }

    int damage_y0 = 0;
    int damage_y1 = buf_h;
    if (!shrunk) {
        int text_y = center_offset(buf_h, OVERLAY_GLYPH_H);
        damage_y0 = text_y - 1;
        if (damage_y0 < 0) {
            damage_y0 = 0;
        }
        damage_y1 = text_y + OVERLAY_GLYPH_H + 1;
        if (damage_y1 > buf_h) {
            damage_y1 = buf_h;
        }
    }

    damage[0] = (uint32_t)damage_x0;
    damage[1] = (uint32_t)damage_y0;
    if (damage_x1 > damage_x0) {
        damage[2] = (uint32_t)(damage_x1 - damage_x0);
    } else {
        damage[2] = 0u;
    }
    if (damage_y1 > damage_y0) {
        damage[3] = (uint32_t)(damage_y1 - damage_y0);
    } else {
        damage[3] = 0u;
    }

    *prev_x0 = curr_x0;
    *prev_x1 = curr_x1;
}

static void stamp_glyph_mask(uint32_t *pixels, size_t row_stride, int width, int height,
                             int origin_x, int origin_y, const char *utf8) {
    int pen_x = origin_x;
    const char *cursor = utf8;
    uint8_t code = next_glyph_code(&cursor);
    while (code != 0u) {
        if (pen_x >= width) {
            break;
        }
        const uint8_t *rows = find_glyph(code);
        if (rows != NULL) {
            for (int gy = 0; gy < OVERLAY_GLYPH_H; ++gy) {
                int py = origin_y + gy;
                if (py < 0 || py >= height) {
                    continue;
                }
                uint8_t row_bits = rows[gy];
                uint32_t *dst_row = pixels + (size_t)py * row_stride;
                for (int gx = 0; gx < OVERLAY_GLYPH_W; ++gx) {
                    int px = pen_x + gx;
                    uint8_t bit_mask = (uint8_t)(1u << (OVERLAY_GLYPH_W - 1 - gx));
                    if (px >= 0 && px < width && (row_bits & bit_mask) != 0u) {
                        dst_row[px] = 1u;
                    }
                }
            }
        }
        pen_x += OVERLAY_GLYPH_ADV;
        code = next_glyph_code(&cursor);
    }
}

void render_overlay_line(uint32_t *pixels, uint8_t *row_buf, int stride, int width, int height,
                         const char *utf8, uint8_t opacity) {
    if (!pixels || !row_buf || !utf8 || stride <= 0 || width <= 0 || height <= 0) {
        return;
    }
    if (width > stride) {
        width = stride;
    }
    if ((size_t)stride > SIZE_MAX / (size_t)height / sizeof(uint32_t)) {
        return;
    }

    size_t row_stride = (size_t)stride;
    size_t surface_w = (size_t)width;
    size_t surface_h = (size_t)height;
    for (size_t y = 0u; y < surface_h; ++y) {
        memset(pixels + y * row_stride, 0, surface_w * sizeof(uint32_t));
    }

    int text_w = measure_overlay_line_px(utf8);
    if (text_w <= 0) {
        return;
    }
    int origin_x = center_offset(width, text_w);
    int origin_y = center_offset(height, OVERLAY_GLYPH_H);
    stamp_glyph_mask(pixels, row_stride, width, height, origin_x, origin_y, utf8);

    // Precompute premultiplied ARGB8888 colors (white fg, 215/256 drop shadow, 130/256 rim).
    uint32_t op = opacity;
    uint32_t fg_color = (op << 24) | (op << 16) | (op << 8) | op;
    uint32_t drop_color = ((((255u * 215u) >> 8) * op + 127u) / 255u) << 24;
    uint32_t rim_color = ((((255u * 130u) >> 8) * op + 127u) / 255u) << 24;

    // Composite only the active text + 1px rim/drop-shadow bounding box.
    size_t box_x0 = 0u;
    if (origin_x > 0) {
        box_x0 = (size_t)(origin_x - 1);
    }
    size_t box_x1 = (size_t)origin_x + (size_t)text_w + 1u;
    if (box_x1 > surface_w) {
        box_x1 = surface_w;
    }

    size_t box_y0 = 0u;
    if (origin_y > 0) {
        box_y0 = (size_t)(origin_y - 1);
    }
    size_t box_y1 = (size_t)origin_y + (size_t)OVERLAY_GLYPH_H + 1u;
    if (box_y1 > surface_h) {
        box_y1 = surface_h;
    }

    memset(row_buf + box_x0, 0, box_x1 - box_x0);
    for (size_t y = box_y0; y < box_y1; ++y) {
        uint32_t *row = pixels + y * row_stride;
        const uint32_t *next_row = NULL;
        if (y + 1u < box_y1) {
            next_row = row + row_stride;
        }

        uint32_t prev_up_left = 0u;
        uint32_t prev_left = 0u;
        for (size_t x = box_x0; x < box_x1; ++x) {
            uint32_t fg = row[x];
            uint32_t up = row_buf[x];
            uint32_t shadow_src = prev_up_left;
            uint32_t left = prev_left;

            prev_up_left = up;
            row_buf[x] = (uint8_t)fg;
            prev_left = fg;

            uint32_t down = 0u;
            if (next_row != NULL) {
                down = next_row[x];
            }
            uint32_t right = 0u;
            if (x + 1u < box_x1) {
                right = row[x + 1u];
            }

            if (fg != 0u) {
                row[x] = fg_color;
            } else if (shadow_src != 0u) {
                row[x] = drop_color;
            } else if ((up | down | left | right) != 0u) {
                row[x] = rim_color;
            } else {
                row[x] = 0u;
            }
        }
    }
}
