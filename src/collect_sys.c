#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <windows.h>

static uint64_t ft_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

void sys_collect_sample(SysCollector *s, Metrics *out) {
    FILETIME idle_ft, kernel_ft, user_ft;
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = ft_to_u64(idle_ft);
        // GetSystemTimes kernel time already includes idle time.
        uint64_t total = ft_to_u64(kernel_ft) + ft_to_u64(user_ft);
        if (s->has_prev) {
            out->cpu_pct = calc_usage_pct(s->prev_idle, s->prev_total, idle, total);
        }
        s->prev_idle = idle;
        s->prev_total = total;
        s->has_prev = true;
    }

    MEMORYSTATUSEX mem;
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        uint64_t used = (mem.ullTotalPhys >= mem.ullAvailPhys)
                            ? (mem.ullTotalPhys - mem.ullAvailPhys)
                            : 0;
        out->ram_used_mb = (uint32_t)(used / (1024ull * 1024ull));
        out->ram_total_mb = (uint32_t)(mem.ullTotalPhys / (1024ull * 1024ull));
    }

    SYSTEM_POWER_STATUS pwr;
    if (GetSystemPowerStatus(&pwr)) {
        // BatteryFlag 128 indicates no system battery (desktop); 255 = unknown.
        if ((pwr.BatteryFlag & 128u) == 0 && pwr.BatteryLifePercent <= 100u) {
            out->battery_pct = (int16_t)pwr.BatteryLifePercent;
            out->ac_plugged = (pwr.ACLineStatus == 1u);
        }
    }
}
