#include "metrics.h"

typedef struct {
    wchar_t *buf;
    size_t   cap;
    size_t   len;
    bool     any;
} WBuf;

static void wbuf_ch(WBuf *b, wchar_t c) {
    if (b->len + 1 < b->cap) {
        b->buf[b->len++] = c;
    }
}

static void wbuf_str(WBuf *b, const wchar_t *s) {
    while (*s && b->len + 1 < b->cap) {
        b->buf[b->len++] = *s++;
    }
}

static void wbuf_sec(WBuf *b, const wchar_t *label) {
    if (b->any) {
        wbuf_str(b, L" | ");
    } else {
        b->any = true;
    }
    wbuf_str(b, label);
}

static void wbuf_u32(WBuf *b, uint32_t v) {
    wchar_t tmp[12];
    size_t n = 0;
    do {
        tmp[n++] = (wchar_t)(L'0' + (v % 10u));
        v /= 10u;
    } while (v > 0);
    while (n > 0) {
        wbuf_ch(b, tmp[--n]);
    }
}

static void wbuf_gb(WBuf *b, uint32_t mb) {
    // Max ((UINT32_MAX * 10 + 512) >> 10) = 41,943,040, which always fits in uint32_t.
    uint32_t tenths = (uint32_t)(((uint64_t)mb * 10u + 512u) >> 10);
    wbuf_u32(b, tenths / 10u);
    wbuf_ch(b, L'.');
    wbuf_u32(b, tenths % 10u);
}

static void wbuf_gb_pair(WBuf *b, uint32_t used_mb, uint32_t total_mb) {
    wbuf_gb(b, used_mb);
    wbuf_ch(b, L'/');
    wbuf_gb(b, total_mb);
    wbuf_ch(b, L'G');
}

static void wbuf_temp(WBuf *b, int16_t temp_c) {
    if (temp_c >= 0) {
        wbuf_u32(b, (uint32_t)temp_c);
    } else {
        wbuf_str(b, L"--");
    }
    wbuf_ch(b, 0x00B0);
}

static size_t rate_unit_for(uint64_t bps) {
    // Promote whenever rounding at 1 decimal reaches 100.0 so a synced down/up pair never splits units.
    for (size_t u = 0; u < 2; ++u) {
        unsigned sh = (unsigned)((u + 1u) * 10u);
        uint64_t whole = bps >> sh;
        if (whole < 99ull ||
            (whole == 99ull && (((bps & ((1ull << sh) - 1ull)) * 10ull + (1ull << (sh - 1u))) >> sh) < 10ull)) {
            return u;
        }
    }
    return 2;
}

static void wbuf_rate_unit(WBuf *b, uint64_t bps, size_t u) {
    // Fixed 5 monospace chars (D.DDu or DD.Du) prevents network spikes from shifting the line.
    static const wchar_t k_suffix[3] = { L'K', L'M', L'G' };
    unsigned sh = (unsigned)((u + 1u) * 10u);
    uint64_t whole = bps >> sh;
    uint64_t rem = bps & ((1ull << sh) - 1ull);
    uint64_t half = 1ull << (sh - 1u);
    uint32_t digits;
    size_t dot_pos;

    if (whole < 10ull) {
        digits = (uint32_t)(whole * 100ull + ((rem * 100ull + half) >> sh));
        if (digits < 1000u) {
            dot_pos = 1u;
        } else {
            // Rounded up from 9.995+ to 10.0.
            digits = 100u;
            dot_pos = 2u;
        }
    } else {
        uint64_t d = (whole >= 100ull) ? 999ull : (whole * 10ull + ((rem * 10ull + half) >> sh));
        digits = (d > 999ull) ? 999u : (uint32_t)d;
        dot_pos = 2u;
    }

    wchar_t tmp[6];
    tmp[0] = (wchar_t)(L'0' + (digits / 100u));
    tmp[dot_pos] = L'.';
    tmp[3u - dot_pos] = (wchar_t)(L'0' + ((digits / 10u) % 10u));
    tmp[3] = (wchar_t)(L'0' + (digits % 10u));
    tmp[4] = k_suffix[u];
    tmp[5] = L'\0';
    wbuf_str(b, tmp);
}

uint8_t opacity_step_to_alpha(OpacityStep step) {
    switch (step) {
    case OPACITY_70:  return 179u;
    case OPACITY_80:  return 204u;
    case OPACITY_90:  return 230u;
    case OPACITY_100: return 255u;
    }
    return 204u;
}

OverlayPos calc_overlay_pos(int32_t left, int32_t top, int32_t right, int32_t bottom,
                            int32_t win_w, int32_t win_h,
                            int32_t margin_x, int32_t margin_y,
                            AlignH align_h, AlignV align_v) {
    int64_t area_w = (int64_t)right - (int64_t)left;
    int64_t x = (int64_t)right - (int64_t)win_w - (int64_t)margin_x;
    switch (align_h) {
    case ALIGN_H_LEFT:   x = (int64_t)left + (int64_t)margin_x; break;
    case ALIGN_H_CENTER: x = (int64_t)left + ((area_w > win_w) ? ((area_w - win_w) / 2) : 0); break;
    case ALIGN_H_RIGHT:  x = (int64_t)right - (int64_t)win_w - (int64_t)margin_x; break;
    }
    int64_t y = (int64_t)top + (int64_t)margin_y;
    switch (align_v) {
    case ALIGN_V_TOP:    y = (int64_t)top + (int64_t)margin_y; break;
    case ALIGN_V_BOTTOM: y = (int64_t)bottom - (int64_t)win_h - (int64_t)margin_y; break;
    }
    OverlayPos pos = { (int32_t)(x < left ? left : x), (int32_t)(y < top ? top : y) };
    return pos;
}

uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total) {
    if (curr_total <= prev_total) {
        return 0;
    }
    uint64_t d_total = curr_total - prev_total;
    uint64_t d_idle = (curr_idle >= prev_idle) ? (curr_idle - prev_idle) : 0;
    if (d_idle >= d_total) {
        return 0;
    }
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

void format_rate_w(uint64_t bytes_per_sec, wchar_t *out, size_t cap) {
    if (cap == 0) {
        return;
    }
    WBuf b = { out, cap, 0, false };
    wbuf_rate_unit(&b, bytes_per_sec, rate_unit_for(bytes_per_sec));
    b.buf[b.len] = L'\0';
}

size_t format_overlay_line(const Metrics *m, uint32_t mask, wchar_t *out, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    WBuf b = { out, cap, 0, false };

    if (mask & METRIC_CPU) {
        wbuf_sec(&b, L"CPU ");
        wbuf_u32(&b, m->cpu_pct);
        wbuf_ch(&b, L'%');
        if (m->show_cpu_temp) {
            wbuf_ch(&b, L' ');
            wbuf_temp(&b, m->cpu_temp_c);
        }
    }
    if (mask & METRIC_GPU) {
        wbuf_sec(&b, L"GPU ");
        if (m->gpu_pct >= 0) {
            wbuf_u32(&b, (uint32_t)m->gpu_pct);
            wbuf_ch(&b, L'%');
        } else {
            wbuf_str(&b, L"--%");
        }
        wbuf_ch(&b, L' ');
        wbuf_temp(&b, m->gpu_temp_c);
    }
    if (mask & METRIC_RAM) {
        wbuf_sec(&b, L"RAM ");
        wbuf_gb_pair(&b, m->ram_used_mb, m->ram_total_mb);
    }
    if (mask & METRIC_VRAM) {
        wbuf_sec(&b, L"VRAM ");
        if (m->vram_used_mb >= 0 && m->vram_total_mb > 0) {
            wbuf_gb_pair(&b, (uint32_t)m->vram_used_mb, (uint32_t)m->vram_total_mb);
        } else {
            wbuf_str(&b, L"--");
        }
    }
    if (mask & METRIC_NET) {
        uint64_t peak = (m->net_down_bps > m->net_up_bps) ? m->net_down_bps : m->net_up_bps;
        size_t u = rate_unit_for(peak);
        wbuf_sec(&b, L"\x2193");
        wbuf_rate_unit(&b, m->net_down_bps, u);
        wbuf_str(&b, L" \x2191");
        wbuf_rate_unit(&b, m->net_up_bps, u);
    }
    if ((mask & METRIC_BAT) && m->battery_pct >= 0) {
        wbuf_sec(&b, L"BAT ");
        wbuf_u32(&b, (uint32_t)m->battery_pct);
        wbuf_ch(&b, L'%');
        if (m->ac_plugged) {
            wbuf_ch(&b, L'+');
        }
    }

    b.buf[b.len] = L'\0';
    return b.len;
}
