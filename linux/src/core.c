#include "core.h"

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} StrBuf;

static uint64_t add_u64_sat(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static void sbuf_push_char(StrBuf *sb, char ch) {
    if (sb->len + 1u < sb->cap) {
        sb->buf[sb->len] = ch;
        sb->len += 1u;
    }
}

static void sbuf_push_str(StrBuf *sb, const char *text) {
    while (*text != '\0' && sb->len + 1u < sb->cap) {
        sb->buf[sb->len] = *text;
        sb->len += 1u;
        text += 1;
    }
}

static void sbuf_push_u32(StrBuf *sb, uint32_t value) {
    char digits[12];
    size_t count = 0u;
    do {
        digits[count] = (char)('0' + (value % 10u));
        count += 1u;
        value /= 10u;
    } while (value > 0u);

    while (count > 0u) {
        count -= 1u;
        sbuf_push_char(sb, digits[count]);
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
        if (*str != *prefix) {
            return false;
        }
        str += 1;
        prefix += 1;
    }
    *rest = str;
    return true;
}

static const char *parse_u64_advance(const char *str, uint64_t *out) {
    if (!str || !out) {
        return NULL;
    }
    while (*str == ' ' || *str == '\t') {
        str += 1;
    }
    if (*str < '0' || *str > '9') {
        return NULL;
    }

    uint64_t value = 0u;
    while (*str >= '0' && *str <= '9') {
        uint64_t digit = (uint64_t)(*str - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return NULL;
        }
        value = value * 10u + digit;
        str += 1;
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
    enum {
        MEM_TOTAL = 0,
        MEM_AVAIL,
        MEM_FREE,
        MEM_BUFFERS,
        MEM_CACHED,
        MEM_KEY_COUNT,
    };

    // Fixed-width char array keeps keys in pure .rodata with zero PIE .rela.dyn entries.
    static const char k_keys[MEM_KEY_COUNT][14] = {
        "MemTotal:",
        "MemAvailable:",
        "MemFree:",
        "Buffers:",
        "Cached:",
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
