#ifndef CORE_H
#define CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef struct {
    uint8_t  cpu_pct;
    bool     show_cpu_temp; // false when non-elevated (omits CPU temp)
    int16_t  cpu_temp_c;    // -1 renders "--" while elevated
    uint32_t ram_used_mb;
    uint32_t ram_total_mb;
    int16_t  gpu_pct;       // -1 when unavailable
    int16_t  gpu_temp_c;    // -1 when unavailable
    int32_t  vram_used_mb;  // -1 when unavailable
    int32_t  vram_total_mb; // -1 when unavailable
} Metrics;

int32_t calc_top_center_x(int32_t left, int32_t right, int32_t win_w);
uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total);
int16_t decode_amd_smn_temp(uint32_t raw);
size_t format_overlay_line(const Metrics *metrics, wchar_t *out, size_t cap);

// Converts [0, active_w) x [0, height) ClearType text to premultiplied BGRA.
// Caller must supply row_buf with at least active_w bytes.
void composite_outlined_text(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int active_w, int height);

#endif
