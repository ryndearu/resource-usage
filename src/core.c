#include "core.h"

typedef struct {
    wchar_t *buf;
    size_t   cap;
    size_t   len;
} WideBuf;

static void wbuf_push_char(WideBuf *wb, wchar_t ch) {
    if (wb->len + 1u < wb->cap) {
        wb->buf[wb->len] = ch;
        wb->len += 1u;
    }
}

static void wbuf_push_ascii(WideBuf *wb, const char *text) {
    while (*text != '\0' && wb->len + 1u < wb->cap) {
        wb->buf[wb->len] = (unsigned char)(*text);
        wb->len += 1u;
        text += 1;
    }
}

static void wbuf_push_u32(WideBuf *wb, uint32_t value) {
    wchar_t digits[12];
    size_t count = 0u;
    do {
        digits[count] = (wchar_t)(L'0' + (value % 10u));
        count += 1u;
        value /= 10u;
    } while (value > 0u);

    while (count > 0u) {
        count -= 1u;
        wbuf_push_char(wb, digits[count]);
    }
}

static void wbuf_push_gib(WideBuf *wb, uint32_t mb) {
    // Convert MiB to tenths of GiB with half-up rounding: (mb * 10 + 512) / 1024.
    uint32_t tenths = (uint32_t)(((uint64_t)mb * 10u + 512u) >> 10);
    wbuf_push_u32(wb, tenths / 10u);
    wbuf_push_char(wb, L'.');
    wbuf_push_char(wb, (wchar_t)(L'0' + (tenths % 10u)));
}

static void wbuf_push_gb_pair(WideBuf *wb, uint32_t used_mb, uint32_t total_mb) {
    wbuf_push_gib(wb, used_mb);
    wbuf_push_char(wb, L'/');
    wbuf_push_gib(wb, total_mb);
    wbuf_push_char(wb, L'G');
}

static void wbuf_push_temp(WideBuf *wb, int16_t temp_c) {
    if (temp_c >= 0) {
        wbuf_push_u32(wb, (uint32_t)temp_c);
    } else {
        wbuf_push_ascii(wb, "--");
    }
    wbuf_push_char(wb, 0x00B0); // U+00B0 degree sign
}

int32_t calc_top_center_x(int32_t left, int32_t right, int32_t win_w) {
    int64_t area_w = (int64_t)right - (int64_t)left;
    int64_t offset = 0;
    if (area_w > win_w) {
        offset = (area_w - win_w) / 2;
    }
    return (int32_t)((int64_t)left + offset);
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

int16_t decode_amd_smn_temp(uint32_t raw) {
    // THM_TCON_CUR_TMP (0x00059800): bits [31:21] in 0.125 C steps; bit 19 shifts scale by -49 C.
    int32_t milli_c = (int32_t)((raw >> 21) * 125u);
    if ((raw & 0x00080000u) != 0u) {
        milli_c -= 49000;
    }
    int32_t celsius = (milli_c + 500) / 1000;
    if (celsius < 1 || celsius > 130) {
        return -1;
    }
    return (int16_t)celsius;
}

size_t format_overlay_line(const Metrics *metrics, wchar_t *out, size_t cap) {
    if (!metrics || !out || cap == 0u) {
        return 0u;
    }
    WideBuf wb = { .buf = out, .cap = cap, .len = 0u };

    wbuf_push_ascii(&wb, "CPU ");
    wbuf_push_u32(&wb, metrics->cpu_pct);
    wbuf_push_char(&wb, L'%');
    if (metrics->show_cpu_temp) {
        wbuf_push_char(&wb, L' ');
        wbuf_push_temp(&wb, metrics->cpu_temp_c);
    }

    wbuf_push_ascii(&wb, " | GPU ");
    if (metrics->gpu_pct >= 0) {
        wbuf_push_u32(&wb, (uint32_t)metrics->gpu_pct);
        wbuf_push_char(&wb, L'%');
    } else {
        wbuf_push_ascii(&wb, "--%");
    }
    wbuf_push_char(&wb, L' ');
    wbuf_push_temp(&wb, metrics->gpu_temp_c);

    wbuf_push_ascii(&wb, " | RAM ");
    wbuf_push_gb_pair(&wb, metrics->ram_used_mb, metrics->ram_total_mb);

    wbuf_push_ascii(&wb, " | VRAM ");
    if (metrics->vram_used_mb >= 0 && metrics->vram_total_mb > 0) {
        wbuf_push_gb_pair(&wb, (uint32_t)metrics->vram_used_mb, (uint32_t)metrics->vram_total_mb);
    } else {
        wbuf_push_ascii(&wb, "--");
    }

    wb.buf[wb.len] = L'\0';
    return wb.len;
}

void composite_outlined_text(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int active_w, int height) {
    if (!pixels || !row_buf || stride <= 0 || active_w <= 0 || height <= 0) {
        return;
    }
    if (active_w > stride) {
        active_w = stride;
    }
    if ((size_t)stride > SIZE_MAX / (size_t)height / sizeof(uint32_t)) {
        return;
    }

    size_t row_stride = (size_t)stride;
    size_t width = (size_t)active_w;
    size_t rows = (size_t)height;

    // Pass 1: fold ClearType RGB subpixel coverage into monochrome Rec.601 luma.
    for (size_t y = 0u; y < rows; ++y) {
        uint32_t *row = pixels + y * row_stride;
        for (size_t x = 0u; x < width; ++x) {
            uint32_t pixel = row[x];
            uint32_t red = (pixel >> 16) & 0xFFu;
            uint32_t green = (pixel >> 8) & 0xFFu;
            uint32_t blue = pixel & 0xFFu;
            row[x] = (red * 77u + green * 150u + blue * 29u + 128u) >> 8;
        }
    }

    for (size_t x = 0u; x < width; ++x) {
        row_buf[x] = 0u;
    }

    // Pass 2 in place: row_buf carries row (y - 1) luma while row[x + 1] and next_row[x]
    // still hold untouched pass-1 luma.
    for (size_t y = 0u; y < rows; ++y) {
        uint32_t *row = pixels + y * row_stride;
        const uint32_t *next_row = NULL;
        if (y + 1u < rows) {
            next_row = row + row_stride;
        }

        uint32_t prev_up_left = 0u;
        uint32_t prev_left = 0u;
        for (size_t x = 0u; x < width; ++x) {
            uint32_t fg = row[x];
            uint32_t up = row_buf[x];
            uint32_t shadow_src = prev_up_left;
            uint32_t left = prev_left;

            prev_up_left = up;
            row_buf[x] = (uint8_t)fg;
            prev_left = fg;

            // Gamma lift keeps thin 1px stems crisp; 4-neighbor rim + 1px drop shadow adds contrast.
            uint32_t fg_alpha = fg + ((255u - fg) * fg) / 510u;
            uint32_t rim_src = fg;
            if (up > rim_src) {
                rim_src = up;
            }
            if (left > rim_src) {
                rim_src = left;
            }
            if (next_row && next_row[x] > rim_src) {
                rim_src = next_row[x];
            }
            if (x + 1u < width && row[x + 1u] > rim_src) {
                rim_src = row[x + 1u];
            }

            uint32_t rim_alpha = (rim_src * 130u) >> 8;
            uint32_t drop_alpha = (shadow_src * 215u) >> 8;
            uint32_t bg_alpha = rim_alpha;
            if (drop_alpha > bg_alpha) {
                bg_alpha = drop_alpha;
            }

            uint32_t out_alpha = fg_alpha + ((bg_alpha * (255u - fg_alpha) + 127u) / 255u);
            row[x] = (out_alpha << 24) | (fg_alpha << 16) | (fg_alpha << 8) | fg_alpha;
        }
    }
}
