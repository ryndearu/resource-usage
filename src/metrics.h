#ifndef METRICS_H
#define METRICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef enum {
    METRIC_CPU     = 1u << 0,
    METRIC_GPU     = 1u << 1,
    METRIC_RAM     = 1u << 2,
    METRIC_VRAM    = 1u << 3,
    METRIC_NET     = 1u << 4,
    METRIC_BAT     = 1u << 5,
    METRIC_DEFAULT = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3),
    METRIC_ALL     = 0x3Fu
} MetricFlags;

typedef enum {
    OPACITY_70  = 0,
    OPACITY_80  = 1,
    OPACITY_90  = 2,
    OPACITY_100 = 3
} OpacityStep;

typedef struct {
    uint8_t  cpu_pct;
    bool     show_cpu_temp; // false when non-elevated (omits CPU temp token instead of "--")
    int16_t  cpu_temp_c;    // -1 when sensor unavailable while elevated (renders "--")
    uint32_t ram_used_mb;
    uint32_t ram_total_mb;
    int16_t  gpu_pct;       // -1 when GPU telemetry unavailable
    int16_t  gpu_temp_c;    // -1 when sensor unavailable
    int32_t  vram_used_mb;  // -1 when unavailable
    int32_t  vram_total_mb; // -1 when unavailable
    int16_t  battery_pct;   // -1 when no system battery (segment omitted)
    bool     ac_plugged;
    uint64_t net_down_bps;
    uint64_t net_up_bps;
} Metrics;

uint8_t opacity_step_to_alpha(OpacityStep step);
uint8_t calc_usage_pct(uint64_t prev_idle, uint64_t prev_total,
                       uint64_t curr_idle, uint64_t curr_total);
int16_t decode_amd_smn_temp(uint32_t raw);
void format_rate_w(uint64_t bytes_per_sec, wchar_t *out, size_t cap);
size_t format_overlay_line(const Metrics *m, uint32_t mask, wchar_t *out, size_t cap);

#endif
