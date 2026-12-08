#include "core.h"

typedef struct {
    wchar_t *buf;
    size_t   cap, len;
} WBuf;

static void wbuf_ch(WBuf *b, wchar_t c) {
    if (b->len + 1 < b->cap) b->buf[b->len++] = c;
}

static void wbuf_str(WBuf *b, const char *s) {
    while (*s && b->len + 1 < b->cap) b->buf[b->len++] = (unsigned char)*s++;
}

static void wbuf_u32(WBuf *b, uint32_t v) {
    wchar_t digits[12];
    size_t n = 0;
    do {
        digits[n++] = (wchar_t)(L'0' + (v % 10u));
        v /= 10u;
    } while (v > 0);
    while (n > 0) wbuf_ch(b, digits[--n]);
}

static void wbuf_gb_pair(WBuf *b, uint32_t used_mb, uint32_t total_mb) {
    uint32_t vals[2] = { used_mb, total_mb };
    for (size_t i = 0; i < 2; ++i) {
        if (i > 0) wbuf_ch(b, L'/');
        uint32_t tenths = (uint32_t)(((uint64_t)vals[i] * 10u + 512u) >> 10);
        wbuf_u32(b, tenths / 10u);
        wbuf_ch(b, L'.');
        wbuf_ch(b, (wchar_t)(L'0' + (tenths % 10u)));
    }
    wbuf_ch(b, L'G');
}

static void wbuf_temp(WBuf *b, int16_t temp_c) {
    if (temp_c >= 0) {
        wbuf_u32(b, (uint32_t)temp_c);
    } else {
        wbuf_str(b, "--");
    }
    wbuf_ch(b, 0x00B0);
}

int32_t calc_top_center_x(int32_t left, int32_t right, int32_t win_w) {
    int64_t area_w = (int64_t)right - (int64_t)left;
    int64_t offset = (area_w > win_w) ? ((area_w - win_w) / 2) : 0;
    return (int32_t)((int64_t)left + offset);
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

int16_t decode_amd_smn_temp(uint32_t raw) {
    // THM_TCON_CUR_TMP (0x00059800): bits [31:21] in 0.125 C steps; bit 19 shifts scale by -49 C.
    int32_t milli_c = (int32_t)((raw >> 21) * 125u) - ((raw & 0x00080000u) ? 49000 : 0);
    int32_t c = (milli_c + 500) / 1000;
    return (c >= 1 && c <= 130) ? (int16_t)c : -1;
}

size_t format_overlay_line(const Metrics *m, wchar_t *out, size_t cap) {
    if (cap == 0) return 0;
    WBuf b = { out, cap, 0 };

    wbuf_str(&b, "CPU ");
    wbuf_u32(&b, m->cpu_pct);
    wbuf_ch(&b, L'%');
    if (m->show_cpu_temp) {
        wbuf_ch(&b, L' ');
        wbuf_temp(&b, m->cpu_temp_c);
    }

    wbuf_str(&b, " | GPU ");
    if (m->gpu_pct >= 0) {
        wbuf_u32(&b, (uint32_t)m->gpu_pct);
        wbuf_ch(&b, L'%');
    } else {
        wbuf_str(&b, "--%");
    }
    wbuf_ch(&b, L' ');
    wbuf_temp(&b, m->gpu_temp_c);

    wbuf_str(&b, " | RAM ");
    wbuf_gb_pair(&b, m->ram_used_mb, m->ram_total_mb);

    wbuf_str(&b, " | VRAM ");
    if (m->vram_used_mb >= 0 && m->vram_total_mb > 0) {
        wbuf_gb_pair(&b, (uint32_t)m->vram_used_mb, (uint32_t)m->vram_total_mb);
    } else {
        wbuf_str(&b, "--");
    }

    b.buf[b.len] = L'\0';
    return b.len;
}

void composite_outlined_text(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int active_w, int h) {
    if (!pixels || !row_buf || stride <= 0 || active_w <= 0 || h <= 0) return;
    if (active_w > stride) active_w = stride;
    if ((size_t)stride > SIZE_MAX / (size_t)h / sizeof(uint32_t)) return;

    size_t s = (size_t)stride;
    size_t aw = (size_t)active_w;
    size_t hh = (size_t)h;

    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        for (size_t x = 0; x < aw; ++x) {
            // Rec.601 luma folds ClearType RGB subpixel coverage into monochrome alpha.
            uint32_t p = row[x];
            uint32_t r = (p >> 16) & 0xFFu;
            uint32_t g = (p >> 8) & 0xFFu;
            uint32_t b = p & 0xFFu;
            row[x] = (r * 77u + g * 150u + b * 29u + 128u) >> 8;
        }
    }
    for (size_t x = 0; x < aw; ++x) row_buf[x] = 0u;

    // Pass 2 in place: row_buf holds row y-1 luma while row[x+1] and next[x] hold pass-1 luma.
    for (size_t y = 0; y < hh; ++y) {
        uint32_t *row = pixels + y * s;
        const uint32_t *next = (y + 1u < hh) ? (row + s) : NULL;
        uint32_t diag = 0u;
        uint32_t left = 0u;
        for (size_t x = 0; x < aw; ++x) {
            uint32_t fg = row[x];
            uint32_t up = row_buf[x];
            uint32_t shadow = diag;
            uint32_t left_px = left;
            diag = up;
            row_buf[x] = (uint8_t)fg;
            left = fg;

            // Gamma lift keeps thin 1px stems crisp; 4-neighbor rim + 1px drop shadow adds contrast.
            uint32_t fg_out = fg + ((255u - fg) * fg) / 510u;
            uint32_t ortho = fg;
            if (up > ortho) ortho = up;
            if (left_px > ortho) ortho = left_px;
            if (next && next[x] > ortho) ortho = next[x];
            if (x + 1u < aw && row[x + 1u] > ortho) ortho = row[x + 1u];

            uint32_t edge_a = (ortho * 130u) >> 8;
            uint32_t drop_a = (shadow * 215u) >> 8;
            uint32_t bg_a = (drop_a > edge_a) ? drop_a : edge_a;
            uint32_t out_a = fg_out + ((bg_a * (255u - fg_out) + 127u) / 255u);
            row[x] = (out_a << 24) | (fg_out << 16) | (fg_out << 8) | fg_out;
        }
    }
}
