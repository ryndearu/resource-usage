#ifndef LINUX_CORE_H
#define LINUX_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OVERLAY_GLYPH_W   5
#define OVERLAY_GLYPH_H   8
#define OVERLAY_GLYPH_ADV 7
#define OVERLAY_ALPHA     191u // Permanent 75% opacity.

typedef struct {
    uint8_t  cpu_pct;
    bool     show_cpu_temp; // false when no CPU thermal sensor exists
    int16_t  cpu_temp_c;    // -1 renders "--" when show_cpu_temp is true
    uint32_t ram_used_mb;
    uint32_t ram_total_mb;
    int16_t  gpu_pct;       // -1 when unavailable
    int16_t  gpu_temp_c;    // -1 when unavailable
    int32_t  vram_used_mb;  // -1 when unavailable
    int32_t  vram_total_mb; // -1 when unavailable
} Metrics;

uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total);
bool parse_u64(const char *str, uint64_t *out);
int16_t millideg_to_c(uint64_t milli_c);
bool parse_proc_stat(const char *buf, uint64_t *idle, uint64_t *total);
bool parse_proc_meminfo(const char *buf, uint32_t *used_mb, uint32_t *total_mb);
size_t format_overlay_line(const Metrics *metrics, char *out, size_t cap);

int measure_overlay_line_px(const char *utf8);

// Computes [x, y, w, h] damage covering previous and current text spans; updates *prev_x0/*prev_x1.
void calc_overlay_damage(int buf_w, int buf_h, int draw_w, int draw_h,
                         const char *utf8, int *prev_x0, int *prev_x1, uint32_t damage[4]);

// Clears [0, w) x [0, h), draws centered 5x8 monospace glyphs + outline/shadow into premultiplied ARGB8888.
void render_overlay_line(uint32_t *pixels, uint8_t *row_buf, int stride, int width, int height,
                         const char *utf8, uint8_t opacity);

#endif
