#define _GNU_SOURCE
#include "collect.h"
#include <dlfcn.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NVML_TEMPERATURE_GPU 0u
#define NVML_MAX_DEVICES     16u

typedef int (*FnNvmlInit)(void);
typedef int (*FnNvmlDevCount)(unsigned int *);
typedef int (*FnNvmlDevHandle)(unsigned int, void **);

static int32_t bytes_to_mb_i32(uint64_t bytes) {
    const uint64_t half_mb = 1ull << 19;
    uint64_t mb = bytes >> 20;
    if (bytes <= UINT64_MAX - half_mb) {
        mb = (bytes + half_mb) >> 20;
    }
    if (mb > (uint64_t)INT32_MAX) {
        return INT32_MAX;
    }
    return (int32_t)mb;
}

static bool read_monotonic_ms(uint64_t *out_ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0) {
        return false;
    }
    *out_ms = (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    return true;
}

static bool is_drm_card_name(const char *name) {
    if (strncmp(name, "card", 4) != 0) {
        return false;
    }
    if (name[4] < '0' || name[4] > '9') {
        return false;
    }
    for (size_t i = 5u; name[i] != '\0'; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return true;
}

static int open_drm_hwmon_temp(const char *dev_dir) {
    char hwmon_root[256];
    if (!sys_join(hwmon_root, sizeof(hwmon_root), dev_dir, "/hwmon")) {
        return -1;
    }

    DirIter dir;
    if (!dir_open(&dir, hwmon_root)) {
        return -1;
    }

    int fd = -1;
    const char *entry_name = dir_next(&dir);
    while (entry_name != NULL) {
        if (strncmp(entry_name, "hwmon", 5) == 0) {
            char hwmon_dir[256];
            if (sys_join3(hwmon_dir, sizeof(hwmon_dir), hwmon_root, "/", entry_name)) {
                char temp_path[256];
                if (sys_join(temp_path, sizeof(temp_path), hwmon_dir, "/temp1_input")) {
                    fd = sys_open_ro(temp_path);
                }
                if (fd < 0 &&
                    sys_join(temp_path, sizeof(temp_path), hwmon_dir, "/temp2_input")) {
                    fd = sys_open_ro(temp_path);
                }
                if (fd >= 0) {
                    break;
                }
            }
        }
        entry_name = dir_next(&dir);
    }

    dir_close(&dir);
    return fd;
}

static bool try_init_nvml(GpuCollector *gpu) {
    _Static_assert(sizeof(FnNvmlInit) == sizeof(void *), "function pointer size mismatch");

    // Skip dlopen on non-NVIDIA hosts so ld.so does not probe/allocate for a missing library.
    if (access("/dev/nvidiactl", F_OK) != 0 && access("/sys/module/nvidia", F_OK) != 0) {
        return false;
    }

    void *lib = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) {
        return false;
    }

    FnNvmlInit init_fn = NULL;
    FnNvmlDevCount count_fn = NULL;
    FnNvmlDevHandle handle_fn = NULL;
    FnNvmlShutdown shutdown_fn = NULL;
    FnNvmlUtil util_fn = NULL;
    FnNvmlTemp temp_fn = NULL;
    FnNvmlMem mem_fn = NULL;

    const struct {
        const char *name;
        const char *fallback_name;
        void       *dst;
    } symbols[] = {
        { "nvmlInit_v2",                  "nvmlInit",                  &init_fn },
        { "nvmlShutdown",                 NULL,                        &shutdown_fn },
        { "nvmlDeviceGetCount_v2",        "nvmlDeviceGetCount",        &count_fn },
        { "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex", &handle_fn },
        { "nvmlDeviceGetUtilizationRates", NULL,                       &util_fn },
        { "nvmlDeviceGetTemperature",     NULL,                        &temp_fn },
        { "nvmlDeviceGetMemoryInfo",      NULL,                        &mem_fn },
    };

    const size_t symbol_count = sizeof(symbols) / sizeof(symbols[0]);
    for (size_t i = 0u; i < symbol_count; ++i) {
        void *sym = dlsym(lib, symbols[i].name);
        if (!sym && symbols[i].fallback_name != NULL) {
            sym = dlsym(lib, symbols[i].fallback_name);
        }
        if (!sym) {
            dlclose(lib);
            return false;
        }
        // memcpy avoids ISO C forbidden object-to-function pointer casts under -Wpedantic.
        memcpy(symbols[i].dst, &sym, sizeof(sym));
    }

    if (init_fn() != 0) {
        dlclose(lib);
        return false;
    }

    unsigned int device_count = 0u;
    void *best_dev = NULL;
    unsigned long long best_vram = 0u;
    if (count_fn(&device_count) == 0 && device_count > 0u) {
        for (unsigned int i = 0u; i < device_count && i < NVML_MAX_DEVICES; ++i) {
            void *dev = NULL;
            if (handle_fn(i, &dev) != 0 || !dev) {
                continue;
            }
            NvmlMemory mem = { 0 };
            unsigned long long total = 0u;
            if (mem_fn(dev, &mem) == 0) {
                total = mem.total;
            }
            if (!best_dev || total > best_vram) {
                best_dev = dev;
                best_vram = total;
            }
        }
    }

    if (!best_dev) {
        shutdown_fn();
        dlclose(lib);
        return false;
    }

    gpu->kind = GPU_NVML;
    gpu->nvml_lib = lib;
    gpu->nvml_dev = best_dev;
    gpu->nvml_shutdown = shutdown_fn;
    gpu->nvml_util = util_fn;
    gpu->nvml_temp = temp_fn;
    gpu->nvml_mem = mem_fn;
    return true;
}

static int open_intel_idle_fd(const char *card_dir) {
    // Fixed-width char array keeps paths in .rodata with zero PIE .rela.dyn entries.
    static const char k_intel_idle_paths[3][44] = {
        "/device/tile0/gt0/gtidle/idle_residency_ms",
        "/gt/gt0/rc6_residency_ms",
        "/power/rc6_residency_ms",
    };
    const size_t path_count = sizeof(k_intel_idle_paths) / sizeof(k_intel_idle_paths[0]);

    for (size_t i = 0u; i < path_count; ++i) {
        char path[256];
        if (!sys_join(path, sizeof(path), card_dir, k_intel_idle_paths[i])) {
            continue;
        }
        int fd = sys_open_ro(path);
        if (fd >= 0) {
            return fd;
        }
    }
    return -1;
}

static bool init_amd_gpu(GpuCollector *gpu, const char *amd_dev, uint64_t total_vram) {
    char path[256];
    if (!sys_join(path, sizeof(path), amd_dev, "/gpu_busy_percent")) {
        return false;
    }
    gpu->busy_fd = sys_open_ro(path);
    if (gpu->busy_fd < 0) {
        return false;
    }

    gpu->temp_fd = open_drm_hwmon_temp(amd_dev);
    if (total_vram > 0u && sys_join(path, sizeof(path), amd_dev, "/mem_info_vram_used")) {
        gpu->vram_used_fd = sys_open_ro(path);
        if (gpu->vram_used_fd >= 0) {
            gpu->vram_total_mb = bytes_to_mb_i32(total_vram);
        }
    }
    gpu->kind = GPU_AMD;
    return true;
}

static bool init_intel_gpu(GpuCollector *gpu, int intel_fd, const char *intel_dev) {
    gpu->busy_fd = intel_fd;
    gpu->temp_fd = open_drm_hwmon_temp(intel_dev);

    uint64_t idle_ms = 0u;
    uint64_t wall_ms = 0u;
    if (sys_read_u64_fd(gpu->busy_fd, &idle_ms) && read_monotonic_ms(&wall_ms)) {
        gpu->prev_idle_ms = idle_ms;
        gpu->prev_wall_ms = wall_ms;
        gpu->has_prev_intel = true;
    }
    gpu->kind = GPU_INTEL;
    return true;
}

static bool try_init_drm(GpuCollector *gpu) {
    DirIter dir;
    if (!dir_open(&dir, "/sys/class/drm")) {
        return false;
    }

    char amd_dev[256] = { 0 };
    char intel_dev[256] = { 0 };
    uint64_t best_vram = 0u;
    bool found_amd = false;
    int intel_fd = -1;

    const char *entry_name = dir_next(&dir);
    while (entry_name != NULL) {
        if (is_drm_card_name(entry_name)) {
            char card_dir[256];
            char dev_dir[256];
            char path[256];
            char tmp[64];
            if (sys_join(card_dir, sizeof(card_dir), "/sys/class/drm/", entry_name) &&
                sys_join(dev_dir, sizeof(dev_dir), card_dir, "/device")) {
                if (sys_join(path, sizeof(path), dev_dir, "/gpu_busy_percent") &&
                    sys_read_path(path, tmp, sizeof(tmp))) {
                    uint64_t vram = 0u;
                    if (sys_join(path, sizeof(path), dev_dir, "/mem_info_vram_total") &&
                        sys_read_path(path, tmp, sizeof(tmp))) {
                        (void)parse_u64(tmp, &vram);
                    }
                    // Prefer discrete Radeon GPUs (largest VRAM) over integrated Ryzen APUs.
                    if (!found_amd || vram > best_vram) {
                        found_amd = true;
                        best_vram = vram;
                        memcpy(amd_dev, dev_dir, sizeof(amd_dev));
                    }
                } else if (!found_amd && intel_fd < 0) {
                    intel_fd = open_intel_idle_fd(card_dir);
                    if (intel_fd >= 0) {
                        memcpy(intel_dev, dev_dir, sizeof(intel_dev));
                    }
                }
            }
        }
        entry_name = dir_next(&dir);
    }
    dir_close(&dir);

    if (found_amd) {
        if (intel_fd >= 0) {
            close(intel_fd);
        }
        return init_amd_gpu(gpu, amd_dev, best_vram);
    }
    if (intel_fd >= 0) {
        return init_intel_gpu(gpu, intel_fd, intel_dev);
    }
    return false;
}

static int16_t clamp_pct_u64(uint64_t pct) {
    if (pct > 100u) {
        return 100;
    }
    return (int16_t)pct;
}

void gpu_init(GpuCollector *gpu) {
    memset(gpu, 0, sizeof(*gpu));
    gpu->busy_fd = -1;
    gpu->temp_fd = -1;
    gpu->vram_used_fd = -1;
    gpu->vram_total_mb = -1;

    if (try_init_nvml(gpu)) {
        return;
    }
    (void)try_init_drm(gpu);
}

static void sample_nvml(const GpuCollector *gpu, Metrics *metrics) {
    NvmlUtil util = { 0 };
    if (gpu->nvml_util(gpu->nvml_dev, &util) == 0) {
        metrics->gpu_pct = clamp_pct_u64(util.gpu);
    }

    unsigned int temp = 0u;
    if (gpu->nvml_temp(gpu->nvml_dev, NVML_TEMPERATURE_GPU, &temp) == 0 &&
        temp >= 1u && temp <= 130u) {
        metrics->gpu_temp_c = (int16_t)temp;
    }

    NvmlMemory mem = { 0 };
    if (gpu->nvml_mem(gpu->nvml_dev, &mem) == 0 && mem.total > 0u) {
        metrics->vram_used_mb = bytes_to_mb_i32(mem.used);
        metrics->vram_total_mb = bytes_to_mb_i32(mem.total);
    }
}

static void sample_amd(const GpuCollector *gpu, Metrics *metrics) {
    uint64_t busy = 0u;
    if (sys_read_u64_fd(gpu->busy_fd, &busy)) {
        metrics->gpu_pct = clamp_pct_u64(busy);
    }

    uint64_t temp_raw = 0u;
    if (gpu->temp_fd >= 0 && sys_read_u64_fd(gpu->temp_fd, &temp_raw)) {
        metrics->gpu_temp_c = millideg_to_c(temp_raw);
    }

    uint64_t used_bytes = 0u;
    if (gpu->vram_used_fd >= 0 && gpu->vram_total_mb > 0 &&
        sys_read_u64_fd(gpu->vram_used_fd, &used_bytes)) {
        metrics->vram_used_mb = bytes_to_mb_i32(used_bytes);
        metrics->vram_total_mb = gpu->vram_total_mb;
    }
}

static void sample_intel(GpuCollector *gpu, Metrics *metrics) {
    uint64_t idle_ms = 0u;
    uint64_t wall_ms = 0u;
    if (sys_read_u64_fd(gpu->busy_fd, &idle_ms) && read_monotonic_ms(&wall_ms)) {
        if (gpu->has_prev_intel) {
            metrics->gpu_pct = (int16_t)calc_usage_pct(gpu->prev_idle_ms, gpu->prev_wall_ms,
                                                       idle_ms, wall_ms);
        }
        gpu->prev_idle_ms = idle_ms;
        gpu->prev_wall_ms = wall_ms;
        gpu->has_prev_intel = true;
    }

    uint64_t temp_raw = 0u;
    if (gpu->temp_fd >= 0 && sys_read_u64_fd(gpu->temp_fd, &temp_raw)) {
        metrics->gpu_temp_c = millideg_to_c(temp_raw);
    }
}

void gpu_sample(GpuCollector *gpu, Metrics *metrics) {
    switch (gpu->kind) {
    case GPU_NONE:
        return;
    case GPU_NVML:
        sample_nvml(gpu, metrics);
        return;
    case GPU_AMD:
        sample_amd(gpu, metrics);
        return;
    case GPU_INTEL:
        sample_intel(gpu, metrics);
        return;
    }
}

void gpu_shutdown(GpuCollector *gpu) {
    if (gpu->kind == GPU_NVML) {
        if (gpu->nvml_shutdown != NULL) {
            (void)gpu->nvml_shutdown();
        }
        if (gpu->nvml_lib != NULL) {
            dlclose(gpu->nvml_lib);
        }
    }
    if (gpu->busy_fd >= 0) {
        close(gpu->busy_fd);
    }
    if (gpu->temp_fd >= 0) {
        close(gpu->temp_fd);
    }
    if (gpu->vram_used_fd >= 0) {
        close(gpu->vram_used_fd);
    }

    memset(gpu, 0, sizeof(*gpu));
    gpu->busy_fd = -1;
    gpu->temp_fd = -1;
    gpu->vram_used_fd = -1;
    gpu->vram_total_mb = -1;
}
