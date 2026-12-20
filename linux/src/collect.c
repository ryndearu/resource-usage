#define _GNU_SOURCE
#include "collect.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NVML_TEMPERATURE_GPU 0u
#define NVML_MAX_DEVICES     16u

typedef int (*FnNvmlInit)(void);
typedef int (*FnNvmlDevCount)(unsigned int *);
typedef int (*FnNvmlDevHandle)(unsigned int, void **);

typedef struct {
    int      fd;
    size_t   pos;
    size_t   len;
    uint64_t buf[128];
} DirIter;

typedef struct {
    char    name[15];
    uint8_t rank;
} NameRank;

// Stack-buffered getdents64 iterator avoids glibc opendir() heap allocations.
static bool dir_open(DirIter *iter, const char *path) {
    if (!iter || !path) {
        return false;
    }
    iter->pos = 0u;
    iter->len = 0u;
    do {
        iter->fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (iter->fd < 0 && errno == EINTR);
    return iter->fd >= 0;
}

static const char *dir_next(DirIter *iter) {
    const size_t name_off = offsetof(struct dirent64, d_name);
    for (;;) {
        if (iter->pos >= iter->len) {
            ssize_t bytes_read;
            do {
                bytes_read = getdents64(iter->fd, iter->buf, sizeof(iter->buf));
            } while (bytes_read < 0 && errno == EINTR);
            if (bytes_read <= 0) {
                iter->pos = 0u;
                iter->len = 0u;
                return NULL;
            }
            iter->pos = 0u;
            iter->len = (size_t)bytes_read;
        }

        if (iter->len - iter->pos <= name_off) {
            iter->pos = iter->len;
            continue;
        }

        const uint8_t *entry = (const uint8_t *)iter->buf + iter->pos;
        uint16_t reclen = 0u;
        memcpy(&reclen, entry + offsetof(struct dirent64, d_reclen), sizeof(reclen));
        if (reclen <= name_off || reclen > iter->len - iter->pos) {
            iter->pos = iter->len;
            return NULL;
        }

        iter->pos += reclen;
        const char *name = (const char *)(entry + name_off);
        if (memchr(name, '\0', reclen - name_off) != NULL) {
            return name;
        }
    }
}

static void close_fd(int *fd) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

static void dir_close(DirIter *iter) {
    if (iter != NULL) {
        close_fd(&iter->fd);
    }
}

bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c) {
    if (!out || cap == 0u || !a || !b || !c) {
        return false;
    }
    const char *parts[3] = { a, b, c };
    size_t pos = 0u;
    for (size_t i = 0u; i < 3u; ++i) {
        size_t part_len = strlen(parts[i]);
        if (part_len > cap - 1u - pos) {
            out[0] = '\0';
            return false;
        }
        memcpy(out + pos, parts[i], part_len);
        pos += part_len;
    }
    out[pos] = '\0';
    return true;
}

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    return sys_join3(out, cap, a, b, "");
}

static int sys_open_ro(const char *path) {
    if (!path) {
        return -1;
    }
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static bool sys_read_fd(int fd, char *buf, size_t cap) {
    if (fd < 0 || !buf || cap < 2u) {
        return false;
    }
    ssize_t bytes_read;
    do {
        bytes_read = pread(fd, buf, cap - 1u, 0);
    } while (bytes_read < 0 && errno == EINTR);
    if (bytes_read <= 0) {
        buf[0] = '\0';
        return false;
    }
    buf[(size_t)bytes_read] = '\0';
    return true;
}

static bool sys_read_path(const char *path, char *buf, size_t cap) {
    int fd = sys_open_ro(path);
    if (fd < 0) {
        return false;
    }
    bool ok = sys_read_fd(fd, buf, cap);
    close(fd);
    return ok;
}

static int sys_open_sub(const char *dir, const char *sub) {
    char path[256];
    if (!sys_join(path, sizeof(path), dir, sub)) {
        return -1;
    }
    return sys_open_ro(path);
}

static bool sys_read_sub(const char *dir, const char *sub, char *buf, size_t cap) {
    char path[256];
    return sys_join(path, sizeof(path), dir, sub) && sys_read_path(path, buf, cap);
}

static bool sys_read_u64_fd(int fd, uint64_t *out) {
    char buf[64];
    return sys_read_fd(fd, buf, sizeof(buf)) && parse_u64(buf, out);
}

static int16_t read_temp_fd(int fd) {
    uint64_t raw = 0u;
    if (fd >= 0 && sys_read_u64_fd(fd, &raw)) {
        return millideg_to_c(raw);
    }
    return -1;
}

static void trim_trailing_eol(char *str) {
    size_t len = strlen(str);
    while (len > 0u) {
        char last = str[len - 1u];
        if (last != '\n' && last != '\r' && last != ' ') {
            break;
        }
        len -= 1u;
        str[len] = '\0';
    }
}

static int lookup_rank(const char *name, const NameRank *table, size_t count, int fallback_rank) {
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(name, table[i].name) == 0) {
            return (int)table[i].rank;
        }
    }
    return fallback_rank;
}

static bool pick_hwmon_temp_path(const char *hwmon_dir, char *best_path, size_t cap) {
    enum { LABEL_RANK_DEFAULT = 1, LABEL_RANK_CPU = 2, LABEL_RANK_TDIE = 3 };
    static const NameRank k_labels[] = {
        { "Tdie",         LABEL_RANK_TDIE },
        { "Tctl",         LABEL_RANK_CPU },
        { "Package id 0", LABEL_RANK_CPU },
        { "CPU",          LABEL_RANK_CPU },
    };
    const size_t label_count = sizeof(k_labels) / sizeof(k_labels[0]);

    int best_rank = 0;
    for (int idx = 1; idx <= 8; ++idx) {
        char label_rel[16] = "/temp0_label";
        char input_rel[16] = "/temp0_input";
        label_rel[5] = (char)('0' + idx);
        input_rel[5] = (char)('0' + idx);

        char path[256];
        char text[64];
        int rank = LABEL_RANK_DEFAULT;
        if (sys_read_sub(hwmon_dir, label_rel, text, sizeof(text))) {
            trim_trailing_eol(text);
            rank = lookup_rank(text, k_labels, label_count, LABEL_RANK_DEFAULT);
        }
        if (rank <= best_rank) {
            continue;
        }

        uint64_t raw_millideg = 0u;
        if (!sys_join(path, sizeof(path), hwmon_dir, input_rel) ||
            !sys_read_path(path, text, sizeof(text)) ||
            !parse_u64(text, &raw_millideg) ||
            millideg_to_c(raw_millideg) < 0) {
            continue;
        }

        best_rank = rank;
        if (!sys_join(best_path, cap, path, "")) {
            return false;
        }
        if (best_rank == LABEL_RANK_TDIE) {
            break;
        }
    }
    return best_rank > 0;
}

static int open_hwmon_cpu_temp_fd(void) {
    static const NameRank k_drivers[] = {
        { "k10temp",      5 },
        { "zenpower",     5 },
        { "zenpower3",    5 },
        { "coretemp",     5 },
        { "cpu_thermal",  4 },
        { "amdcpu",       4 },
        { "x86_pkg_temp", 4 },
        { "thinkpad",     2 },
        { "dell_smm",     2 },
        { "acpitz",       1 },
    };
    const size_t driver_count = sizeof(k_drivers) / sizeof(k_drivers[0]);

    DirIter dir;
    if (!dir_open(&dir, "/sys/class/hwmon")) {
        return -1;
    }

    char best_path[256] = { 0 };
    int best_prio = 0;

    for (const char *entry = dir_next(&dir); entry != NULL; entry = dir_next(&dir)) {
        if (strncmp(entry, "hwmon", 5) != 0) {
            continue;
        }
        char hwmon_dir[256];
        char driver_name[64];
        if (!sys_join(hwmon_dir, sizeof(hwmon_dir), "/sys/class/hwmon/", entry) ||
            !sys_read_sub(hwmon_dir, "/name", driver_name, sizeof(driver_name))) {
            continue;
        }
        trim_trailing_eol(driver_name);
        int prio = lookup_rank(driver_name, k_drivers, driver_count, 0);
        char candidate[256];
        if (prio > best_prio && pick_hwmon_temp_path(hwmon_dir, candidate, sizeof(candidate))) {
            best_prio = prio;
            memcpy(best_path, candidate, sizeof(best_path));
        }
    }
    dir_close(&dir);

    if (best_prio > 0) {
        return sys_open_ro(best_path);
    }
    return -1;
}

static int open_thermal_zone_cpu_temp_fd(void) {
    DirIter dir;
    if (!dir_open(&dir, "/sys/class/thermal")) {
        return -1;
    }

    int fd = -1;
    for (const char *entry = dir_next(&dir); entry != NULL; entry = dir_next(&dir)) {
        if (strncmp(entry, "thermal_zone", 12) != 0) {
            continue;
        }
        char zone_dir[256];
        char zone_type[64];
        if (!sys_join(zone_dir, sizeof(zone_dir), "/sys/class/thermal/", entry) ||
            !sys_read_sub(zone_dir, "/type", zone_type, sizeof(zone_type))) {
            continue;
        }
        trim_trailing_eol(zone_type);
        if (strcmp(zone_type, "x86_pkg_temp") == 0) {
            fd = sys_open_sub(zone_dir, "/temp");
            if (fd >= 0) {
                break;
            }
        }
    }

    dir_close(&dir);
    return fd;
}

static int open_cpu_temp_fd(void) {
    int fd = open_hwmon_cpu_temp_fd();
    if (fd >= 0) {
        return fd;
    }
    // Fallback to x86_pkg_temp thermal zone when hwmon exposes no CPU driver.
    return open_thermal_zone_cpu_temp_fd();
}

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
    if (strncmp(name, "card", 4) != 0 || name[4] == '\0') {
        return false;
    }
    for (size_t i = 4u; name[i] != '\0'; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return false;
        }
    }
    return true;
}

static int open_drm_hwmon_temp(const char *dev_dir) {
    char hwmon_root[256];
    DirIter dir;
    if (!sys_join(hwmon_root, sizeof(hwmon_root), dev_dir, "/hwmon") || !dir_open(&dir, hwmon_root)) {
        return -1;
    }

    int fd = -1;
    for (const char *entry = dir_next(&dir); entry != NULL; entry = dir_next(&dir)) {
        if (strncmp(entry, "hwmon", 5) != 0) {
            continue;
        }
        char hwmon_dir[256];
        if (!sys_join3(hwmon_dir, sizeof(hwmon_dir), hwmon_root, "/", entry)) {
            continue;
        }
        fd = sys_open_sub(hwmon_dir, "/temp1_input");
        if (fd < 0) {
            fd = sys_open_sub(hwmon_dir, "/temp2_input");
        }
        if (fd >= 0) {
            break;
        }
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

    const struct {
        const char *name;
        const char *fallback_name;
        void       *dst;
    } symbols[] = {
        { "nvmlInit_v2",                  "nvmlInit",                  &init_fn },
        { "nvmlShutdown",                 NULL,                        &gpu->nvml_shutdown },
        { "nvmlDeviceGetCount_v2",        "nvmlDeviceGetCount",        &count_fn },
        { "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex", &handle_fn },
        { "nvmlDeviceGetUtilizationRates", NULL,                       &gpu->nvml_util },
        { "nvmlDeviceGetTemperature",     NULL,                        &gpu->nvml_temp },
        { "nvmlDeviceGetMemoryInfo",      NULL,                        &gpu->nvml_mem },
    };

    for (size_t i = 0u; i < sizeof(symbols) / sizeof(symbols[0]); ++i) {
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
            if (gpu->nvml_mem(dev, &mem) == 0) {
                total = mem.total;
            }
            if (!best_dev || total > best_vram) {
                best_dev = dev;
                best_vram = total;
            }
        }
    }

    if (!best_dev) {
        gpu->nvml_shutdown();
        dlclose(lib);
        return false;
    }

    gpu->kind = GPU_NVML;
    gpu->nvml_lib = lib;
    gpu->nvml_dev = best_dev;
    return true;
}

static int open_intel_idle_fd(const char *card_dir) {
    // Fixed-width char array keeps paths in .rodata with zero PIE .rela.dyn entries.
    static const char k_intel_idle_paths[3][44] = {
        "/device/tile0/gt0/gtidle/idle_residency_ms",
        "/gt/gt0/rc6_residency_ms",
        "/power/rc6_residency_ms",
    };
    for (size_t i = 0u; i < 3u; ++i) {
        int fd = sys_open_sub(card_dir, k_intel_idle_paths[i]);
        if (fd >= 0) {
            return fd;
        }
    }
    return -1;
}

static bool init_amd_gpu(GpuCollector *gpu, const char *amd_dev, uint64_t total_vram) {
    gpu->busy_fd = sys_open_sub(amd_dev, "/gpu_busy_percent");
    if (gpu->busy_fd < 0) {
        return false;
    }
    gpu->temp_fd = open_drm_hwmon_temp(amd_dev);
    if (total_vram > 0u) {
        gpu->vram_used_fd = sys_open_sub(amd_dev, "/mem_info_vram_used");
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

    for (const char *entry = dir_next(&dir); entry != NULL; entry = dir_next(&dir)) {
        if (!is_drm_card_name(entry)) {
            continue;
        }
        char card_dir[256];
        char dev_dir[256];
        char tmp[64];
        if (!sys_join(card_dir, sizeof(card_dir), "/sys/class/drm/", entry) ||
            !sys_join(dev_dir, sizeof(dev_dir), card_dir, "/device")) {
            continue;
        }
        if (sys_read_sub(dev_dir, "/gpu_busy_percent", tmp, sizeof(tmp))) {
            uint64_t vram = 0u;
            if (sys_read_sub(dev_dir, "/mem_info_vram_total", tmp, sizeof(tmp))) {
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
    dir_close(&dir);

    if (found_amd) {
        close_fd(&intel_fd);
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

static void gpu_reset_fields(GpuCollector *gpu) {
    *gpu = (GpuCollector){ .busy_fd = -1, .temp_fd = -1, .vram_used_fd = -1, .vram_total_mb = -1 };
}

static void gpu_init(GpuCollector *gpu) {
    gpu_reset_fields(gpu);
    if (!try_init_nvml(gpu)) {
        gpu_reset_fields(gpu);
        (void)try_init_drm(gpu);
    }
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
    metrics->gpu_temp_c = read_temp_fd(gpu->temp_fd);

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
    metrics->gpu_temp_c = read_temp_fd(gpu->temp_fd);
}

static void gpu_sample(GpuCollector *gpu, Metrics *metrics) {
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

static void gpu_shutdown(GpuCollector *gpu) {
    if (gpu->kind == GPU_NVML) {
        if (gpu->nvml_shutdown != NULL) {
            (void)gpu->nvml_shutdown();
        }
        if (gpu->nvml_lib != NULL) {
            dlclose(gpu->nvml_lib);
        }
    }
    close_fd(&gpu->busy_fd);
    close_fd(&gpu->temp_fd);
    close_fd(&gpu->vram_used_fd);
    gpu_reset_fields(gpu);
}

void collector_init(Collector *collector) {
    memset(collector, 0, sizeof(*collector));
    collector->stat_fd = sys_open_ro("/proc/stat");
    collector->meminfo_fd = sys_open_ro("/proc/meminfo");
    collector->cpu_temp_fd = open_cpu_temp_fd();

    char stat_buf[256];
    if (sys_read_fd(collector->stat_fd, stat_buf, sizeof(stat_buf)) &&
        parse_proc_stat(stat_buf, &collector->prev_idle, &collector->prev_total)) {
        collector->has_prev_cpu = true;
    }
    gpu_init(&collector->gpu);
}

void collector_sample(Collector *collector, Metrics *metrics) {
    *metrics = (Metrics){
        .show_cpu_temp = (collector->cpu_temp_fd >= 0),
        .cpu_temp_c = -1, .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = -1,
    };

    char stat_buf[256];
    uint64_t idle = 0u;
    uint64_t total = 0u;
    if (sys_read_fd(collector->stat_fd, stat_buf, sizeof(stat_buf)) &&
        parse_proc_stat(stat_buf, &idle, &total)) {
        if (collector->has_prev_cpu) {
            metrics->cpu_pct = calc_usage_pct(collector->prev_idle, collector->prev_total,
                                              idle, total);
        }
        collector->prev_idle = idle;
        collector->prev_total = total;
        collector->has_prev_cpu = true;
    }

    char mem_buf[256];
    if (sys_read_fd(collector->meminfo_fd, mem_buf, sizeof(mem_buf))) {
        (void)parse_proc_meminfo(mem_buf, &metrics->ram_used_mb, &metrics->ram_total_mb);
    }

    metrics->cpu_temp_c = read_temp_fd(collector->cpu_temp_fd);
    gpu_sample(&collector->gpu, metrics);
}

void collector_shutdown(Collector *collector) {
    gpu_shutdown(&collector->gpu);
    close_fd(&collector->stat_fd);
    close_fd(&collector->meminfo_fd);
    close_fd(&collector->cpu_temp_fd);
}
