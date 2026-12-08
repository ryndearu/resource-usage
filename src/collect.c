#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <string.h>
#include <windows.h>

static uint64_t ft_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static void sys_collect_sample(SysCollector *s, uint32_t mask, Metrics *out) {
    if (mask & METRIC_CPU) {
        FILETIME idle_ft, kernel_ft, user_ft;
        if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
            uint64_t idle = ft_to_u64(idle_ft);
            uint64_t kernel = ft_to_u64(kernel_ft);
            uint64_t user = ft_to_u64(user_ft);
            // GetSystemTimes kernel time already includes idle time.
            uint64_t total = (kernel > UINT64_MAX - user) ? UINT64_MAX : (kernel + user);
            if (s->has_prev) {
                out->cpu_pct = calc_usage_pct(s->prev_idle, s->prev_total, idle, total);
            }
            s->prev_idle = idle;
            s->prev_total = total;
            s->has_prev = true;
        }
    } else {
        s->has_prev = false;
    }

    if (mask & METRIC_RAM) {
        MEMORYSTATUSEX mem;
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem)) {
            uint64_t used = (mem.ullTotalPhys >= mem.ullAvailPhys)
                                ? (mem.ullTotalPhys - mem.ullAvailPhys)
                                : 0;
            out->ram_used_mb = (uint32_t)(used >> 20);
            out->ram_total_mb = (uint32_t)(mem.ullTotalPhys >> 20);
        }
    }

    if (mask & METRIC_BAT) {
        SYSTEM_POWER_STATUS pwr;
        if (GetSystemPowerStatus(&pwr) &&
            (pwr.BatteryFlag & 128u) == 0 && pwr.BatteryLifePercent <= 100u) {
            out->battery_pct = (int16_t)pwr.BatteryLifePercent;
            out->ac_plugged = (pwr.ACLineStatus == 1u);
        }
    }
}

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
}

void collector_sample(Collector *c, uint64_t now_ms, uint32_t mask, Metrics *out) {
    memset(out, 0, sizeof(*out));
    out->cpu_temp_c = -1;
    out->gpu_pct = -1;
    out->gpu_temp_c = -1;
    out->vram_used_mb = -1;
    out->vram_total_mb = -1;
    out->battery_pct = -1;

    if (mask & (METRIC_CPU | METRIC_RAM | METRIC_BAT)) {
        sys_collect_sample(&c->sys, mask, out);
    } else {
        c->sys.has_prev = false;
    }

    if (mask & METRIC_CPU) {
        if (!c->cpu_temp.initialized) {
            cpu_temp_init(&c->cpu_temp);
        }
        out->show_cpu_temp = c->cpu_temp.elevated;
        if (c->cpu_temp.elevated) {
            out->cpu_temp_c = cpu_temp_read(&c->cpu_temp);
        }
    }

    if (mask & (METRIC_GPU | METRIC_VRAM)) {
        if (!c->gpu.initialized) {
            gpu_collect_init(&c->gpu);
        }
        gpu_collect_sample(&c->gpu, mask, out);
    } else {
        c->gpu.has_prev_node = false;
    }

    if (mask & METRIC_NET) {
        net_collect_sample(&c->net, now_ms, out);
    } else if (c->net.iphlp_mod || c->net.has_prev) {
        net_collect_shutdown(&c->net);
    }
}

void collector_shutdown(Collector *c) {
    net_collect_shutdown(&c->net);
    gpu_collect_shutdown(&c->gpu);
    cpu_temp_shutdown(&c->cpu_temp);
}
