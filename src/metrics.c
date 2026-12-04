#include "metrics.h"

typedef struct {
    wchar_t *buf;
    size_t   cap;
    size_t   len;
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

static void wbuf_u64(WBuf *b, uint64_t v) {
    wchar_t tmp[24];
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
    uint64_t tenths = ((uint64_t)mb * 10u + 512u) / 1024u;
    wbuf_u64(b, tenths / 10u);
    wbuf_ch(b, L'.');
    wbuf_u64(b, tenths % 10u);
}

static void wbuf_temp(WBuf *b, int16_t temp_c) {
    if (temp_c >= 0) {
        wbuf_u64(b, (uint64_t)temp_c);
    } else {
        wbuf_str(b, L"--");
    }
    wbuf_ch(b, 0x00B0);
}

static const uint64_t k_rate_unit[3] = {
    1024ull,
    1024ull * 1024ull,
    1024ull * 1024ull * 1024ull,
};

static size_t rate_unit_for(uint64_t bps) {
    // Promote whenever rounding at 1 decimal reaches 100.0 so a synced down/up pair never splits units.
    for (size_t u = 0; u < 2; ++u) {
        uint64_t div = k_rate_unit[u];
        uint64_t whole = bps / div;
        if (whole < 99ull) {
            return u;
        }
        if (whole == 99ull && ((bps % div) * 10ull + div / 2ull) / div < 10ull) {
            return u;
        }
    }
    return 2;
}

static void wbuf_rate_unit(WBuf *b, uint64_t bps, size_t u) {
    // Fixed 5 monospace chars (D.DDu or DD.Du) prevents network spikes from shifting the line.
    static const wchar_t k_suffix[3] = { L'K', L'M', L'G' };
    uint64_t div = k_rate_unit[u];
    uint64_t whole = bps / div;
    uint64_t rem = bps % div;

    if (whole < 10ull) {
        uint64_t hundredths = (rem * 100ull + div / 2ull) / div;
        if (hundredths >= 100ull) {
            whole += 1ull;
            hundredths = 0ull;
            if (whole == 10ull) {
                wbuf_str(b, L"10.0");
                wbuf_ch(b, k_suffix[u]);
                return;
            }
        }
        wbuf_u64(b, whole);
        wbuf_ch(b, L'.');
        wbuf_ch(b, (wchar_t)(L'0' + (hundredths / 10ull)));
        wbuf_ch(b, (wchar_t)(L'0' + (hundredths % 10ull)));
        wbuf_ch(b, k_suffix[u]);
        return;
    }

    uint64_t tenths = (rem * 10ull + div / 2ull) / div;
    if (tenths >= 10ull) {
        whole += 1ull;
        tenths = 0ull;
    }
    if (whole >= 100ull) {
        whole = 99ull;
        tenths = 9ull;
    }
    wbuf_u64(b, whole);
    wbuf_ch(b, L'.');
    wbuf_u64(b, tenths);
    wbuf_ch(b, k_suffix[u]);
}

static void wbuf_sep(WBuf *b, bool *any) {
    if (*any) {
        wbuf_str(b, L" | ");
    } else {
        *any = true;
    }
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
    case ALIGN_H_LEFT:
        x = (int64_t)left + (int64_t)margin_x;
        break;
    case ALIGN_H_CENTER:
        x = (int64_t)left + ((area_w > (int64_t)win_w) ? ((area_w - (int64_t)win_w) / 2) : 0);
        break;
    case ALIGN_H_RIGHT:
        x = (int64_t)right - (int64_t)win_w - (int64_t)margin_x;
        break;
    }

    int64_t y = (int64_t)top + (int64_t)margin_y;
    switch (align_v) {
    case ALIGN_V_TOP:
        y = (int64_t)top + (int64_t)margin_y;
        break;
    case ALIGN_V_BOTTOM:
        y = (int64_t)bottom - (int64_t)win_h - (int64_t)margin_y;
        break;
    }

    if (x < (int64_t)left) x = (int64_t)left;
    if (y < (int64_t)top)  y = (int64_t)top;
    OverlayPos pos = { (int32_t)x, (int32_t)y };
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
    if (d_total == 0u) {
        return 100u;
    }
    uint64_t pct = (busy * 100u + d_total / 2u) / d_total;
    return (pct > 100u) ? 100u : (uint8_t)pct;
}

int16_t decode_amd_smn_temp(uint32_t raw) {
    // THM_TCON_CUR_TMP (0x00059800): bits [31:21] in 0.125 C steps; bit 19 shifts scale by -49 C.
    int32_t milli_c = (int32_t)((raw >> 21) * 125u);
    if (raw & 0x00080000u) {
        milli_c -= 49000;
    }
    int32_t c = (milli_c + 500) / 1000;
    if (c < 1 || c > 130) {
        return -1;
    }
    return (int16_t)c;
}

void format_rate_w(uint64_t bytes_per_sec, wchar_t *out, size_t cap) {
    if (cap == 0) {
        return;
    }
    WBuf b = { out, cap, 0 };
    wbuf_rate_unit(&b, bytes_per_sec, rate_unit_for(bytes_per_sec));
    b.buf[b.len] = L'\0';
}

size_t format_overlay_line(const Metrics *m, uint32_t mask, wchar_t *out, size_t cap) {
    if (cap == 0) {
        return 0;
    }
    WBuf b = { out, cap, 0 };
    bool any = false;

    if (mask & METRIC_CPU) {
        wbuf_sep(&b, &any);
        wbuf_str(&b, L"CPU ");
        wbuf_u64(&b, m->cpu_pct);
        wbuf_ch(&b, L'%');
        if (m->show_cpu_temp) {
            wbuf_ch(&b, L' ');
            wbuf_temp(&b, m->cpu_temp_c);
        }
    }

    if (mask & METRIC_GPU) {
        wbuf_sep(&b, &any);
        wbuf_str(&b, L"GPU ");
        if (m->gpu_pct >= 0) {
            wbuf_u64(&b, (uint64_t)m->gpu_pct);
            wbuf_ch(&b, L'%');
        } else {
            wbuf_str(&b, L"--%");
        }
        wbuf_ch(&b, L' ');
        wbuf_temp(&b, m->gpu_temp_c);
    }

    if (mask & METRIC_RAM) {
        wbuf_sep(&b, &any);
        wbuf_str(&b, L"RAM ");
        wbuf_gb(&b, m->ram_used_mb);
        wbuf_ch(&b, L'/');
        wbuf_gb(&b, m->ram_total_mb);
        wbuf_ch(&b, L'G');
    }

    if (mask & METRIC_VRAM) {
        wbuf_sep(&b, &any);
        wbuf_str(&b, L"VRAM ");
        if (m->vram_used_mb >= 0 && m->vram_total_mb > 0) {
            wbuf_gb(&b, (uint32_t)m->vram_used_mb);
            wbuf_ch(&b, L'/');
            wbuf_gb(&b, (uint32_t)m->vram_total_mb);
            wbuf_ch(&b, L'G');
        } else {
            wbuf_str(&b, L"--");
        }
    }

    if (mask & METRIC_NET) {
        uint64_t peak = (m->net_down_bps > m->net_up_bps) ? m->net_down_bps : m->net_up_bps;
        size_t u = rate_unit_for(peak);
        wbuf_sep(&b, &any);
        wbuf_ch(&b, 0x2193);
        wbuf_rate_unit(&b, m->net_down_bps, u);
        wbuf_ch(&b, L' ');
        wbuf_ch(&b, 0x2191);
        wbuf_rate_unit(&b, m->net_up_bps, u);
    }

    if ((mask & METRIC_BAT) && m->battery_pct >= 0) {
        wbuf_sep(&b, &any);
        wbuf_str(&b, L"BAT ");
        wbuf_u64(&b, (uint64_t)m->battery_pct);
        wbuf_ch(&b, L'%');
        if (m->ac_plugged) {
            wbuf_ch(&b, L'+');
        }
    }

    b.buf[b.len] = L'\0';
    return b.len;
}
