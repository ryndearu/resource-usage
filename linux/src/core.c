#include "core.h"

typedef struct {
    char  *buf;
    size_t cap, len;
} StrBuf;

typedef struct {
    uint8_t ch;
    uint8_t rows[OVERLAY_GLYPH_H];
} Glyph;

// Crisp 5x9 monospace bitmaps (bit 4 = leftmost pixel) covering the metric charset.
static const Glyph k_glyphs[] = {
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x15, 0x19, 0x11, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x14, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F } },
    { '2', { 0x0E, 0x11, 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { '3', { 0x0E, 0x11, 0x01, 0x01, 0x06, 0x01, 0x01, 0x11, 0x0E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x12, 0x1F, 0x02, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x10, 0x1E, 0x01, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x0E, 0x11, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x01, 0x02, 0x02, 0x04, 0x04, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x11, 0x0E } },
    { 'A', { 0x04, 0x0A, 0x0A, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'G', { 0x0E, 0x11, 0x10, 0x10, 0x13, 0x11, 0x11, 0x11, 0x0E } },
    { 'M', { 0x11, 0x1B, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11, 0x11 } },
    { 'P', { 0x1E, 0x11, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10, 0x10 } },
    { 'R', { 0x1E, 0x11, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11, 0x11 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x0A, 0x04 } },
    { '%', { 0x19, 0x19, 0x02, 0x02, 0x04, 0x08, 0x08, 0x13, 0x13 } },
    { 0xB0,{ 0x0C, 0x12, 0x12, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00 } }, // Degree sign
    { '|', { 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { '/', { 0x01, 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10, 0x10 } },
    { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { '-', { 0x00, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x00, 0x00 } },
};

static void sbuf_ch(StrBuf *b, char c) {
    if (b->len + 1u < b->cap) b->buf[b->len++] = c;
}

static void sbuf_str(StrBuf *b, const char *s) {
    while (*s && b->len + 1u < b->cap) b->buf[b->len++] = *s++;
}

static void sbuf_u32(StrBuf *b, uint32_t v) {
    char digits[12];
    size_t n = 0;
    do {
        digits[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0);
    while (n > 0) sbuf_ch(b, digits[--n]);
}

static void sbuf_gb_pair(StrBuf *b, uint32_t used_mb, uint32_t total_mb) {
    uint32_t vals[2] = { used_mb, total_mb };
    for (size_t i = 0; i < 2; ++i) {
        if (i > 0) sbuf_ch(b, '/');
        uint32_t tenths = (uint32_t)(((uint64_t)vals[i] * 10u + 512u) >> 10);
        sbuf_u32(b, tenths / 10u);
        sbuf_ch(b, '.');
        sbuf_ch(b, (char)('0' + (tenths % 10u)));
    }
    sbuf_ch(b, 'G');
}

static void sbuf_temp(StrBuf *b, int16_t temp_c) {
    if (temp_c >= 0) {
        sbuf_u32(b, (uint32_t)temp_c);
    } else {
        sbuf_str(b, "--");
    }
    sbuf_str(b, "\xC2\xB0");
}

static bool has_prefix(const char *s, const char *prefix, const char **rest) {
    while (*prefix) {
        if (*s++ != *prefix++) return false;
    }
    *rest = s;
    return true;
}

static const char *parse_u64_adv(const char *s, uint64_t *out) {
    if (!s || !out) return NULL;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s < '0' || *s > '9') return NULL;
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9') {
        uint64_t d = (uint64_t)(*s - '0');
        if (v > (UINT64_MAX - d) / 10u) return NULL;
        v = v * 10u + d;
        ++s;
    }
    *out = v;
    return s;
}

uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total) {
    if (curr_total <= prev_total) return 0;
    uint64_t d_total = curr_total - prev_total;
    uint64_t d_idle = (curr_idle >= prev_idle) ? (curr_idle - prev_idle) : 0;
    if (d_idle >= d_total) return 0;
    uint64_t busy = d_total - d_idle;
    // Scale down before *100 to prevent uint64_t overflow on very large counter spans.
    while (d_total > UINT64_MAX / 100u) {
        d_total >>= 8;
        busy >>= 8;
    }
    uint64_t pct = (d_total == 0u) ? 100u : ((busy * 100u + d_total / 2u) / d_total);
    return (pct > 100u) ? 100u : (uint8_t)pct;
}

bool parse_u64(const char *s, uint64_t *out) {
    return parse_u64_adv(s, out) != NULL;
}

bool parse_i64(const char *s, int64_t *out) {
    if (!s || !out) return false;
    while (*s == ' ' || *s == '\t') ++s;
    bool neg = (*s == '-');
    if (neg || *s == '+') ++s;
    uint64_t mag = 0;
    if (!parse_u64_adv(s, &mag)) return false;
    if (neg) {
        if (mag > (uint64_t)INT64_MAX + 1u) return false;
        *out = (mag == (uint64_t)INT64_MAX + 1u) ? INT64_MIN : -(int64_t)mag;
    } else {
        if (mag > (uint64_t)INT64_MAX) return false;
        *out = (int64_t)mag;
    }
    return true;
}

int16_t millideg_to_c(int64_t milli_c) {
    if (milli_c < 0 || milli_c > 200000) return -1;
    int64_t c = (milli_c + 500) / 1000;
    return (c >= 1 && c <= 130) ? (int16_t)c : -1;
}

bool parse_proc_stat(const char *buf, uint64_t *idle, uint64_t *total) {
    const char *p = NULL;
    if (!buf || !idle || !total || !has_prefix(buf, "cpu", &p) || (*p != ' ' && *p != '\t')) {
        return false;
    }
    uint64_t cols[8] = { 0 };
    size_t n = 0;
    while (n < 8u) {
        const char *next = parse_u64_adv(p, &cols[n]);
        if (!next) break;
        p = next;
        ++n;
    }
    if (n < 4u) return false;
    // Per proc(5), guest/guest_nice (cols 9..10) are already included in user/nice.
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        if (cols[i] > UINT64_MAX - sum) return false;
        sum += cols[i];
    }
    uint64_t id = cols[3];
    if (n > 4u) {
        if (cols[4] > UINT64_MAX - id) return false;
        id += cols[4];
    }
    *idle = id;
    *total = sum;
    return true;
}

static uint32_t kb_to_mb(uint64_t kb) {
    uint64_t mb = (kb <= UINT64_MAX - 512u) ? ((kb + 512u) >> 10) : (kb >> 10);
    return (mb > UINT32_MAX) ? UINT32_MAX : (uint32_t)mb;
}

bool parse_proc_meminfo(const char *buf, uint32_t *used_mb, uint32_t *total_mb) {
    if (!buf || !used_mb || !total_mb) return false;
    uint64_t total_kb = 0, avail_kb = 0, free_kb = 0, buf_kb = 0, cache_kb = 0;
    bool has_total = false, has_avail = false;

    const char *p = buf;
    while (*p) {
        const char *rest = NULL;
        uint64_t v = 0;
        if (has_prefix(p, "MemTotal:", &rest) && parse_u64(rest, &v)) {
            total_kb = v;
            has_total = true;
        } else if (has_prefix(p, "MemAvailable:", &rest) && parse_u64(rest, &v)) {
            avail_kb = v;
            has_avail = true;
        } else if (has_prefix(p, "MemFree:", &rest) && parse_u64(rest, &v)) {
            free_kb = v;
        } else if (has_prefix(p, "Buffers:", &rest) && parse_u64(rest, &v)) {
            buf_kb = v;
        } else if (has_prefix(p, "Cached:", &rest) && parse_u64(rest, &v)) {
            cache_kb = v;
        }
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
    }
    if (!has_total || total_kb == 0u) return false;

    uint64_t avail = avail_kb;
    if (!has_avail) {
        avail = free_kb;
        avail = (buf_kb <= UINT64_MAX - avail) ? (avail + buf_kb) : UINT64_MAX;
        avail = (cache_kb <= UINT64_MAX - avail) ? (avail + cache_kb) : UINT64_MAX;
    }
    uint64_t used_kb = (avail < total_kb) ? (total_kb - avail) : 0u;
    *used_mb = kb_to_mb(used_kb);
    *total_mb = kb_to_mb(total_kb);
    return true;
}

size_t format_overlay_line(const Metrics *m, char *out, size_t cap) {
    if (!m || !out || cap == 0u) return 0;
    StrBuf b = { out, cap, 0 };

    sbuf_str(&b, "CPU ");
    sbuf_u32(&b, m->cpu_pct);
    sbuf_ch(&b, '%');
    if (m->show_cpu_temp) {
        sbuf_ch(&b, ' ');
        sbuf_temp(&b, m->cpu_temp_c);
    }

    sbuf_str(&b, " | GPU ");
    if (m->gpu_pct >= 0) {
        sbuf_u32(&b, (uint32_t)m->gpu_pct);
        sbuf_ch(&b, '%');
    } else {
        sbuf_str(&b, "--%");
    }
    sbuf_ch(&b, ' ');
    sbuf_temp(&b, m->gpu_temp_c);

    sbuf_str(&b, " | RAM ");
    sbuf_gb_pair(&b, m->ram_used_mb, m->ram_total_mb);

    sbuf_str(&b, " | VRAM ");
    if (m->vram_used_mb >= 0 && m->vram_total_mb > 0) {
        sbuf_gb_pair(&b, (uint32_t)m->vram_used_mb, (uint32_t)m->vram_total_mb);
    } else {
        sbuf_str(&b, "--");
    }

    b.buf[b.len] = '\0';
    return b.len;
}

static uint8_t next_glyph_code(const char **p) {
    const unsigned char *s = (const unsigned char *)(*p);
    if (!*s) return 0;
    if (s[0] == 0xC2u && s[1] == 0xB0u) {
        *p += 2;
        return 0xB0u;
    }
    uint8_t c = s[0];
    ++s;
    // Skip any trailing UTF-8 continuation bytes so unknown multibyte glyphs occupy 1 cell.
    while ((*s & 0xC0u) == 0x80u) ++s;
    *p = (const char *)s;
    return c;
}

static const uint8_t *find_glyph(uint8_t code) {
    for (size_t i = 0; i < sizeof(k_glyphs) / sizeof(k_glyphs[0]); ++i) {
        if (k_glyphs[i].ch == code) return k_glyphs[i].rows;
    }
    return NULL;
}

int measure_overlay_line_px(const char *utf8) {
    if (!utf8) return 0;
    int count = 0;
    const char *p = utf8;
    while (next_glyph_code(&p) != 0 && count < 4096) ++count;
    if (count <= 0) return 0;
    return count * OVERLAY_GLYPH_ADV - (OVERLAY_GLYPH_ADV - OVERLAY_GLYPH_W);
}

void render_overlay_line(uint32_t *pixels, uint8_t *row_buf, int stride, int w, int h,
                         const char *utf8, uint8_t opacity) {
    if (!pixels || !row_buf || !utf8 || stride <= 0 || w <= 0 || h <= 0) return;
    if (w > stride) w = stride;
    if ((size_t)stride > SIZE_MAX / (size_t)h / sizeof(uint32_t)) return;

    size_t s = (size_t)stride;
    size_t ww = (size_t)w;
    size_t hh = (size_t)h;
    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        for (size_t x = 0; x < ww; ++x) row[x] = 0u;
    }

    int text_w = measure_overlay_line_px(utf8);
    int x = (w > text_w) ? ((w - text_w) / 2) : 0;
    int y0 = (h > OVERLAY_GLYPH_H) ? ((h - OVERLAY_GLYPH_H) / 2) : 0;
    const char *p = utf8;
    uint8_t code;
    while ((code = next_glyph_code(&p)) != 0) {
        if (x >= w) break;
        const uint8_t *rows = find_glyph(code);
        if (rows) {
            for (int gy = 0; gy < OVERLAY_GLYPH_H; ++gy) {
                int py = y0 + gy;
                if (py < 0 || py >= h) continue;
                uint8_t bits = rows[gy];
                uint32_t *dst = pixels + (size_t)py * s;
                for (int gx = 0; gx < OVERLAY_GLYPH_W; ++gx) {
                    int px = x + gx;
                    if (px >= 0 && px < w && (bits & (1u << (OVERLAY_GLYPH_W - 1 - gx)))) {
                        dst[px] = 255u;
                    }
                }
            }
        }
        x += OVERLAY_GLYPH_ADV;
    }

    for (size_t i = 0; i < ww; ++i) row_buf[i] = 0u;
    // In-place 1-row rolling compositor: 4-neighbor rim + 1px drop shadow scaled by opacity.
    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        const uint32_t *next = (y + 1u < hh) ? (row + s) : NULL;
        uint32_t diag = 0u;
        uint32_t left = 0u;
        for (size_t ix = 0; ix < ww; ++ix) {
            uint32_t fg = row[ix];
            uint32_t up = row_buf[ix];
            uint32_t shadow = diag;
            uint32_t left_px = left;
            diag = up;
            row_buf[ix] = (uint8_t)fg;
            left = fg;

            uint32_t ortho = fg;
            if (up > ortho) ortho = up;
            if (left_px > ortho) ortho = left_px;
            if (next && next[ix] > ortho) ortho = next[ix];
            if (ix + 1u < ww && row[ix + 1u] > ortho) ortho = row[ix + 1u];

            uint32_t edge_a = (ortho * 130u) >> 8;
            uint32_t drop_a = (shadow * 215u) >> 8;
            uint32_t bg_a = (drop_a > edge_a) ? drop_a : edge_a;
            uint32_t out_a = fg + ((bg_a * (255u - fg) + 127u) / 255u);

            uint32_t a = (out_a * opacity + 127u) / 255u;
            uint32_t c = (fg * opacity + 127u) / 255u;
            row[ix] = (a << 24) | (c << 16) | (c << 8) | c;
        }
    }
}
