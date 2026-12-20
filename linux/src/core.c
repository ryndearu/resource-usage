#include "core.h"
#include <string.h>

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} StrBuf;

static int min_int(int a, int b) {
    if (a < b) {
        return a;
    }
    return b;
}

static int max_int(int a, int b) {
    if (a > b) {
        return a;
    }
    return b;
}

static int clamp_int(int value, int lo, int hi) {
    return min_int(max_int(value, lo), hi);
}

static size_t min_size(size_t a, size_t b) {
    if (a < b) {
        return a;
    }
    return b;
}

static uint64_t add_u64_sat(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static void sbuf_push_char(StrBuf *sb, char ch) {
    if (sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = ch;
    }
}

static void sbuf_push_str(StrBuf *sb, const char *text) {
    while (*text != '\0' && sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = *text++;
    }
}

static void sbuf_push_u32(StrBuf *sb, uint32_t value) {
    char digits[12];
    size_t count = 0u;
    do {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value > 0u);

    while (count > 0u) {
        sbuf_push_char(sb, digits[--count]);
    }
}

static void sbuf_push_gib(StrBuf *sb, uint32_t mb) {
    // Convert MiB to tenths of GiB with half-up rounding: (mb * 10 + 512) / 1024.
    uint32_t tenths = (uint32_t)(((uint64_t)mb * 10u + 512u) >> 10);
    sbuf_push_u32(sb, tenths / 10u);
    sbuf_push_char(sb, '.');
    sbuf_push_char(sb, (char)('0' + (tenths % 10u)));
}

static void sbuf_push_gb_pair(StrBuf *sb, uint32_t used_mb, uint32_t total_mb) {
    sbuf_push_gib(sb, used_mb);
    sbuf_push_char(sb, '/');
    sbuf_push_gib(sb, total_mb);
    sbuf_push_char(sb, 'G');
}

static void sbuf_push_temp(StrBuf *sb, int16_t temp_c) {
    if (temp_c >= 0) {
        sbuf_push_u32(sb, (uint32_t)temp_c);
    } else {
        sbuf_push_str(sb, "--");
    }
    sbuf_push_str(sb, "\xC2\xB0"); // UTF-8 degree sign (U+00B0)
}

static bool has_prefix(const char *str, const char *prefix, const char **rest) {
    while (*prefix != '\0') {
        if (*str++ != *prefix++) {
            return false;
        }
    }
    *rest = str;
    return true;
}

static const char *parse_u64_advance(const char *str, uint64_t *out) {
    if (!str || !out) {
        return NULL;
    }
    while (*str == ' ' || *str == '\t') {
        ++str;
    }
    if (*str < '0' || *str > '9') {
        return NULL;
    }

    uint64_t value = 0u;
    while (*str >= '0' && *str <= '9') {
        uint64_t digit = (uint64_t)(*str++ - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return NULL;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return str;
}

static uint32_t kb_to_mb(uint64_t kb) {
    uint64_t mb = kb >> 10;
    if (kb <= UINT64_MAX - 512u) {
        mb = (kb + 512u) >> 10;
    }
    if (mb > UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)mb;
}

uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total) {
    if (curr_total <= prev_total) {
        return 0u;
    }
    uint64_t delta_total = curr_total - prev_total;
    uint64_t delta_idle = 0u;
    if (curr_idle >= prev_idle) {
        delta_idle = curr_idle - prev_idle;
    }
    if (delta_idle >= delta_total) {
        return 0u;
    }

    uint64_t busy = delta_total - delta_idle;
    // Scale down before *100 to prevent uint64_t overflow on very large counter spans.
    while (delta_total > UINT64_MAX / 100u) {
        delta_total >>= 8;
        busy >>= 8;
    }
    if (delta_total == 0u) {
        return 100u;
    }

    uint64_t pct = (busy * 100u + delta_total / 2u) / delta_total;
    if (pct > 100u) {
        return 100u;
    }
    return (uint8_t)pct;
}

bool parse_u64(const char *str, uint64_t *out) {
    return parse_u64_advance(str, out) != NULL;
}

int16_t millideg_to_c(uint64_t milli_c) {
    if (milli_c > 200000u) {
        return -1;
    }
    uint64_t celsius = (milli_c + 500u) / 1000u;
    if (celsius < 1u || celsius > 130u) {
        return -1;
    }
    return (int16_t)celsius;
}

bool parse_proc_stat(const char *buf, uint64_t *idle, uint64_t *total) {
    const char *cursor = NULL;
    if (!buf || !idle || !total) {
        return false;
    }
    if (!has_prefix(buf, "cpu", &cursor) || (*cursor != ' ' && *cursor != '\t')) {
        return false;
    }

    uint64_t cols[8] = { 0 };
    size_t count = 0u;
    while (count < 8u) {
        const char *next = parse_u64_advance(cursor, &cols[count]);
        if (!next) {
            break;
        }
        cursor = next;
        count += 1u;
    }
    if (count < 4u) {
        return false;
    }

    // Per proc(5), guest/guest_nice (cols 9..10) are already included in user/nice.
    uint64_t sum = 0u;
    for (size_t i = 0u; i < count; ++i) {
        if (cols[i] > UINT64_MAX - sum) {
            return false;
        }
        sum += cols[i];
    }

    // Per proc(5): cols[3] = idle, cols[4] = iowait.
    uint64_t idle_ticks = cols[3];
    if (count > 4u) {
        if (cols[4] > UINT64_MAX - idle_ticks) {
            return false;
        }
        idle_ticks += cols[4];
    }

    *idle = idle_ticks;
    *total = sum;
    return true;
}

bool parse_proc_meminfo(const char *buf, uint32_t *used_mb, uint32_t *total_mb) {
    enum { MEM_TOTAL = 0, MEM_AVAIL, MEM_FREE, MEM_BUFFERS, MEM_CACHED, MEM_KEY_COUNT };

    // Fixed-width char array keeps keys in pure .rodata with zero PIE .rela.dyn entries.
    static const char k_keys[MEM_KEY_COUNT][14] = {
        "MemTotal:", "MemAvailable:", "MemFree:", "Buffers:", "Cached:",
    };

    if (!buf || !used_mb || !total_mb) {
        return false;
    }

    uint64_t values[MEM_KEY_COUNT] = { 0 };
    uint8_t seen_mask = 0u;
    const uint8_t fast_exit_mask = (uint8_t)((1u << MEM_TOTAL) | (1u << MEM_AVAIL));

    const char *cursor = buf;
    while (*cursor != '\0') {
        for (size_t i = 0u; i < MEM_KEY_COUNT; ++i) {
            const char *rest = NULL;
            if (has_prefix(cursor, k_keys[i], &rest) && parse_u64(rest, &values[i])) {
                seen_mask |= (uint8_t)(1u << i);
                break;
            }
        }
        if ((seen_mask & fast_exit_mask) == fast_exit_mask) {
            break;
        }
        while (*cursor != '\0' && *cursor != '\n') {
            cursor += 1;
        }
        if (*cursor == '\n') {
            cursor += 1;
        }
    }

    if ((seen_mask & (1u << MEM_TOTAL)) == 0u || values[MEM_TOTAL] == 0u) {
        return false;
    }

    uint64_t avail_kb = values[MEM_AVAIL];
    if ((seen_mask & (1u << MEM_AVAIL)) == 0u) {
        avail_kb = add_u64_sat(values[MEM_FREE], values[MEM_BUFFERS]);
        avail_kb = add_u64_sat(avail_kb, values[MEM_CACHED]);
    }

    uint64_t used_kb = 0u;
    if (avail_kb < values[MEM_TOTAL]) {
        used_kb = values[MEM_TOTAL] - avail_kb;
    }
    *used_mb = kb_to_mb(used_kb);
    *total_mb = kb_to_mb(values[MEM_TOTAL]);
    return true;
}

size_t format_overlay_line(const Metrics *metrics, char *out, size_t cap) {
    if (!metrics || !out || cap == 0u) {
        return 0u;
    }
    StrBuf sb = { .buf = out, .cap = cap, .len = 0u };

    sbuf_push_str(&sb, "CPU ");
    sbuf_push_u32(&sb, metrics->cpu_pct);
    sbuf_push_char(&sb, '%');
    if (metrics->show_cpu_temp) {
        sbuf_push_char(&sb, ' ');
        sbuf_push_temp(&sb, metrics->cpu_temp_c);
    }

    sbuf_push_str(&sb, " | GPU ");
    if (metrics->gpu_pct >= 0) {
        sbuf_push_u32(&sb, (uint32_t)metrics->gpu_pct);
        sbuf_push_char(&sb, '%');
    } else {
        sbuf_push_str(&sb, "--%");
    }
    sbuf_push_char(&sb, ' ');
    sbuf_push_temp(&sb, metrics->gpu_temp_c);

    sbuf_push_str(&sb, " | RAM ");
    sbuf_push_gb_pair(&sb, metrics->ram_used_mb, metrics->ram_total_mb);

    sbuf_push_str(&sb, " | VRAM ");
    if (metrics->vram_used_mb >= 0 && metrics->vram_total_mb > 0) {
        sbuf_push_gb_pair(&sb, (uint32_t)metrics->vram_used_mb, (uint32_t)metrics->vram_total_mb);
    } else {
        sbuf_push_str(&sb, "--");
    }

    sb.buf[sb.len] = '\0';
    return sb.len;
}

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

    uint8_t code = *bytes++;
    // Skip any trailing UTF-8 continuation bytes so unknown multibyte glyphs occupy 1 cell.
    while ((*bytes & 0xC0u) == 0x80u) {
        ++bytes;
    }
    *cursor = (const char *)bytes;
    return code;
}

static const uint8_t *find_glyph(uint8_t code) {
    for (size_t i = 0u; i < sizeof(k_glyphs) / sizeof(k_glyphs[0]); ++i) {
        if (k_glyphs[i].ch == code) {
            return k_glyphs[i].rows;
        }
    }
    return NULL;
}

static int center_offset(int container_size, int content_size) {
    return max_int((container_size - content_size) / 2, 0);
}

int measure_overlay_line_px(const char *utf8) {
    if (!utf8) {
        return 0;
    }
    int glyph_count = 0;
    const char *cursor = utf8;
    while (next_glyph_code(&cursor) != 0u && glyph_count < 4096) {
        ++glyph_count;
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
    int damage_y0 = 0;
    int damage_y1 = buf_h;
    if (!shrunk) {
        int text_w = measure_overlay_line_px(utf8);
        int text_x = center_offset(draw_w, text_w);
        int text_y = center_offset(buf_h, OVERLAY_GLYPH_H);
        curr_x0 = clamp_int(text_x - 1, 0, draw_w);
        curr_x1 = clamp_int(text_x + text_w + 1, 0, draw_w);
        damage_y0 = clamp_int(text_y - 1, 0, buf_h);
        damage_y1 = clamp_int(text_y + OVERLAY_GLYPH_H + 1, 0, buf_h);
    }

    int damage_x0 = min_int(curr_x0, *prev_x0);
    int damage_x1 = max_int(curr_x1, *prev_x1);

    damage[0] = (uint32_t)damage_x0;
    damage[1] = (uint32_t)damage_y0;
    damage[2] = 0u;
    if (damage_x1 > damage_x0) {
        damage[2] = (uint32_t)(damage_x1 - damage_x0);
    }
    damage[3] = 0u;
    if (damage_y1 > damage_y0) {
        damage[3] = (uint32_t)(damage_y1 - damage_y0);
    }

    *prev_x0 = curr_x0;
    *prev_x1 = curr_x1;
}

static void stamp_glyph_mask(uint32_t *pixels, size_t row_stride, int width, int height,
                             int origin_x, int origin_y, const char *utf8) {
    int pen_x = origin_x;
    const char *cursor = utf8;
    for (uint8_t code = next_glyph_code(&cursor); code != 0u && pen_x < width;
         code = next_glyph_code(&cursor)) {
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
    size_t box_x0 = (size_t)max_int(origin_x - 1, 0);
    size_t box_x1 = min_size((size_t)origin_x + (size_t)text_w + 1u, surface_w);
    size_t box_y0 = (size_t)max_int(origin_y - 1, 0);
    size_t box_y1 = min_size((size_t)origin_y + (size_t)OVERLAY_GLYPH_H + 1u, surface_h);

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
