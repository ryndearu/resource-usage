#define _GNU_SOURCE
#include "collect.h"
#include <dlfcn.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int32_t bytes_to_mb_i32(uint64_t bytes) {
    uint64_t mb = (bytes <= UINT64_MAX - 524288u) ? ((bytes + 524288u) >> 20) : (bytes >> 20);
    return (mb > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)mb;
}

static bool monotonic_ms(uint64_t *out) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0) return false;
    *out = (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    return true;
}

static bool is_drm_card_name(const char *name) {
    if (strncmp(name, "card", 4) != 0 || name[4] < '0' || name[4] > '9') return false;
    for (size_t i = 5; name[i]; ++i) {
        if (name[i] < '0' || name[i] > '9') return false;
    }
    return true;
}

static int open_drm_hwmon_temp(const char *dev_dir) {
    char hroot[256];
    DirIter dir;
    if (!sys_join(hroot, sizeof(hroot), dev_dir, "/hwmon") || !dir_open(&dir, hroot)) return -1;

    int fd = -1;
    const char *dname;
    while ((dname = dir_next(&dir)) != NULL) {
        if (strncmp(dname, "hwmon", 5) != 0) continue;
        char path[256];
        if (sys_join3(path, sizeof(path), hroot, "/", dname)) {
            char t1[256];
            if (sys_join(t1, sizeof(t1), path, "/temp1_input")) fd = sys_open_ro(t1);
            if (fd < 0 && sys_join(t1, sizeof(t1), path, "/temp2_input")) fd = sys_open_ro(t1);
            if (fd >= 0) break;
        }
    }
    dir_close(&dir);
    return fd;
}

typedef int (*FnNvmlInit)(void);
typedef int (*FnNvmlDevCount)(unsigned int *);
typedef int (*FnNvmlDevHandle)(unsigned int, void **);

static bool try_init_nvml(GpuCollector *g) {
    _Static_assert(sizeof(FnNvmlInit) == sizeof(void *), "function pointer size mismatch");
    // Skip dlopen on non-NVIDIA hosts so ld.so does not probe/allocate for a missing library.
    if (access("/dev/nvidiactl", F_OK) != 0 && access("/sys/module/nvidia", F_OK) != 0) {
        return false;
    }
    void *lib = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) return false;

    FnNvmlInit init_fn = NULL;
    FnNvmlDevCount count_fn = NULL;
    FnNvmlDevHandle handle_fn = NULL;
    FnNvmlShutdown shut_fn = NULL;
    FnNvmlUtil util_fn = NULL;
    FnNvmlTemp temp_fn = NULL;
    FnNvmlMem mem_fn = NULL;

    const struct { const char *name, *alt; void *dst; } syms[] = {
        { "nvmlInit_v2", "nvmlInit", &init_fn },
        { "nvmlShutdown", NULL, &shut_fn },
        { "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount", &count_fn },
        { "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex", &handle_fn },
        { "nvmlDeviceGetUtilizationRates", NULL, &util_fn },
        { "nvmlDeviceGetTemperature", NULL, &temp_fn },
        { "nvmlDeviceGetMemoryInfo", NULL, &mem_fn },
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); ++i) {
        void *sym = dlsym(lib, syms[i].name);
        if (!sym && syms[i].alt) sym = dlsym(lib, syms[i].alt);
        if (!sym) { ok = false; break; }
        // memcpy avoids ISO C forbidden object-to-function pointer casts under -Wpedantic.
        memcpy(syms[i].dst, &sym, sizeof(sym));
    }
    if (!ok || init_fn() != 0) {
        dlclose(lib);
        return false;
    }

    unsigned int count = 0;
    void *best_dev = NULL;
    unsigned long long best_vram = 0;
    if (count_fn(&count) == 0 && count > 0u) {
        for (unsigned int i = 0; i < count && i < 16u; ++i) {
            void *dev = NULL;
            if (handle_fn(i, &dev) != 0 || !dev) continue;
            NvmlMemory mem = { 0 };
            unsigned long long total = (mem_fn(dev, &mem) == 0) ? mem.total : 0u;
            if (!best_dev || total > best_vram) {
                best_dev = dev;
                best_vram = total;
            }
        }
    }
    if (!best_dev) {
        shut_fn();
        dlclose(lib);
        return false;
    }

    g->kind = GPU_NVML;
    g->nvml_lib = lib;
    g->nvml_dev = best_dev;
    g->nvml_shutdown = shut_fn;
    g->nvml_util = util_fn;
    g->nvml_temp = temp_fn;
    g->nvml_mem = mem_fn;
    return true;
}

static int open_intel_idle_fd(const char *card_dir) {
    static const char k_rel[3][44] = {
        "/device/tile0/gt0/gtidle/idle_residency_ms",
        "/gt/gt0/rc6_residency_ms",
        "/power/rc6_residency_ms",
    };
    for (size_t i = 0; i < sizeof(k_rel) / sizeof(k_rel[0]); ++i) {
        char path[256];
        if (!sys_join(path, sizeof(path), card_dir, k_rel[i])) continue;
        int fd = sys_open_ro(path);
        if (fd >= 0) return fd;
    }
    return -1;
}

static bool try_init_drm(GpuCollector *g) {
    DirIter dir;
    if (!dir_open(&dir, "/sys/class/drm")) return false;

    char amd_dev[256] = { 0 }, intel_dev[256] = { 0 };
    uint64_t best_vram = 0;
    bool found_amd = false;
    int intel_fd = -1;

    const char *dname;
    while ((dname = dir_next(&dir)) != NULL) {
        if (!is_drm_card_name(dname)) continue;
        char card[256], dev[256], path[256], tmp[64];
        if (!sys_join(card, sizeof(card), "/sys/class/drm/", dname) ||
            !sys_join(dev, sizeof(dev), card, "/device")) {
            continue;
        }
        if (sys_join(path, sizeof(path), dev, "/gpu_busy_percent") &&
            sys_read_path(path, tmp, sizeof(tmp))) {
            uint64_t vram = 0;
            if (sys_join(path, sizeof(path), dev, "/mem_info_vram_total") &&
                sys_read_path(path, tmp, sizeof(tmp))) {
                (void)parse_u64(tmp, &vram);
            }
            // Prefer discrete Radeon GPUs (largest VRAM) over integrated Ryzen APUs.
            if (!found_amd || vram > best_vram) {
                found_amd = true;
                best_vram = vram;
                memcpy(amd_dev, dev, sizeof(amd_dev));
            }
        } else if (!found_amd && intel_fd < 0) {
            intel_fd = open_intel_idle_fd(card);
            if (intel_fd >= 0) memcpy(intel_dev, dev, sizeof(intel_dev));
        }
    }
    dir_close(&dir);

    if (found_amd) {
        if (intel_fd >= 0) close(intel_fd);
        char path[256];
        if (!sys_join(path, sizeof(path), amd_dev, "/gpu_busy_percent")) return false;
        g->busy_fd = sys_open_ro(path);
        if (g->busy_fd < 0) return false;
        g->temp_fd = open_drm_hwmon_temp(amd_dev);
        if (best_vram > 0u && sys_join(path, sizeof(path), amd_dev, "/mem_info_vram_used")) {
            g->vram_used_fd = sys_open_ro(path);
            if (g->vram_used_fd >= 0) g->vram_total_mb = bytes_to_mb_i32(best_vram);
        }
        g->kind = GPU_AMD;
        return true;
    }
    if (intel_fd < 0) return false;

    g->busy_fd = intel_fd;
    g->temp_fd = open_drm_hwmon_temp(intel_dev);
    uint64_t idle_ms = 0, wall_ms = 0;
    if (sys_read_u64_fd(g->busy_fd, &idle_ms) && monotonic_ms(&wall_ms)) {
        g->prev_idle_ms = idle_ms;
        g->prev_wall_ms = wall_ms;
        g->has_prev_intel = true;
    }
    g->kind = GPU_INTEL;
    return true;
}

void gpu_init(GpuCollector *g) {
    memset(g, 0, sizeof(*g));
    g->busy_fd = -1;
    g->temp_fd = -1;
    g->vram_used_fd = -1;
    g->vram_total_mb = -1;

    if (try_init_nvml(g)) return;
    (void)try_init_drm(g);
}

void gpu_sample(GpuCollector *g, Metrics *m) {
    switch (g->kind) {
    case GPU_NONE:
        return;
    case GPU_NVML: {
        NvmlUtil util = { 0 };
        if (g->nvml_util(g->nvml_dev, &util) == 0) {
            m->gpu_pct = (util.gpu > 100u) ? 100 : (int16_t)util.gpu;
        }
        unsigned int temp = 0;
        if (g->nvml_temp(g->nvml_dev, 0u, &temp) == 0 && temp >= 1u && temp <= 130u) {
            m->gpu_temp_c = (int16_t)temp;
        }
        NvmlMemory mem = { 0 };
        if (g->nvml_mem(g->nvml_dev, &mem) == 0 && mem.total > 0u) {
            m->vram_used_mb = bytes_to_mb_i32(mem.used);
            m->vram_total_mb = bytes_to_mb_i32(mem.total);
        }
        return;
    }
    case GPU_AMD: {
        uint64_t busy = 0;
        if (sys_read_u64_fd(g->busy_fd, &busy)) {
            m->gpu_pct = (busy > 100u) ? 100 : (int16_t)busy;
        }
        uint64_t temp_raw = 0;
        if (g->temp_fd >= 0 && sys_read_u64_fd(g->temp_fd, &temp_raw)) {
            m->gpu_temp_c = millideg_to_c(temp_raw);
        }
        uint64_t used_bytes = 0;
        if (g->vram_used_fd >= 0 && g->vram_total_mb > 0 &&
            sys_read_u64_fd(g->vram_used_fd, &used_bytes)) {
            m->vram_used_mb = bytes_to_mb_i32(used_bytes);
            m->vram_total_mb = g->vram_total_mb;
        }
        return;
    }
    case GPU_INTEL: {
        uint64_t idle_ms = 0, wall_ms = 0;
        if (sys_read_u64_fd(g->busy_fd, &idle_ms) && monotonic_ms(&wall_ms)) {
            if (g->has_prev_intel) {
                m->gpu_pct = (int16_t)calc_usage_pct(g->prev_idle_ms, g->prev_wall_ms,
                                                     idle_ms, wall_ms);
            }
            g->prev_idle_ms = idle_ms;
            g->prev_wall_ms = wall_ms;
            g->has_prev_intel = true;
        }
        uint64_t temp_raw = 0;
        if (g->temp_fd >= 0 && sys_read_u64_fd(g->temp_fd, &temp_raw)) {
            m->gpu_temp_c = millideg_to_c(temp_raw);
        }
        return;
    }
    }
}

void gpu_shutdown(GpuCollector *g) {
    if (g->kind == GPU_NVML) {
        if (g->nvml_shutdown) (void)g->nvml_shutdown();
        if (g->nvml_lib) dlclose(g->nvml_lib);
    }
    if (g->busy_fd >= 0) close(g->busy_fd);
    if (g->temp_fd >= 0) close(g->temp_fd);
    if (g->vram_used_fd >= 0) close(g->vram_used_fd);
    memset(g, 0, sizeof(*g));
    g->busy_fd = -1;
    g->temp_fd = -1;
    g->vram_used_fd = -1;
    g->vram_total_mb = -1;
}
