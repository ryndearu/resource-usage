#define _GNU_SOURCE
#include "collect.h"
#include <amdgpu.h>
#include <amdgpu_drm.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc2/meminfo.h>
#include <libproc2/stat.h>
#include <sensors/sensors.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

enum {
    NVML_TEMPERATURE_GPU = 0,
    NVML_MAX_DEVICES     = 16,
    DRM_MAX_DEVICES      = 16,
    PCI_VENDOR_AMD       = 0x1002,
    PCI_VENDOR_INTEL     = 0x8086,
};

typedef int (*FnNvmlInit)(void);
typedef int (*FnNvmlDevCount)(unsigned int *);
typedef int (*FnNvmlDevHandle)(unsigned int, void **);

typedef struct {
    char    name[15];
    uint8_t rank;
} NameRank;

static void close_fd(int *fd) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

bool sys_join(char *out, size_t cap, const char *a, const char *b) {
    if (out == NULL || cap == 0u || a == NULL || b == NULL) {
        return false;
    }
    size_t len_a = strlen(a);
    size_t len_b = strlen(b);
    if (len_a >= cap || len_b > cap - 1u - len_a) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, a, len_a);
    memcpy(out + len_a, b, len_b);
    out[len_a + len_b] = '\0';
    return true;
}

static int sys_open_ro(const char *path) {
    if (path == NULL) {
        return -1;
    }
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

static int sys_open_sub(const char *dir, const char *sub) {
    char path[256];
    if (!sys_join(path, sizeof(path), dir, sub)) {
        return -1;
    }
    return sys_open_ro(path);
}

static bool sys_read_u64_fd(int fd, uint64_t *out) {
    if (fd < 0 || out == NULL) {
        return false;
    }
    char buf[64];
    ssize_t bytes_read;
    do {
        bytes_read = pread(fd, buf, sizeof(buf) - 1u, 0);
    } while (bytes_read < 0 && errno == EINTR);
    if (bytes_read <= 0) {
        return false;
    }
    buf[(size_t)bytes_read] = '\0';
    return parse_u64(buf, out);
}

static int lookup_rank(const char *name, const NameRank *table, size_t count, int fallback_rank) {
    for (size_t i = 0u; i < count; ++i) {
        if (strcmp(name, table[i].name) == 0) {
            return (int)table[i].rank;
        }
    }
    return fallback_rank;
}

static int16_t clamp_temp_double(double raw_c) {
    // Reject NaN and out-of-range readings via negated range check.
    if (!(raw_c >= 0.5 && raw_c <= 130.4)) {
        return -1;
    }
    return (int16_t)(raw_c + 0.5);
}

static int16_t read_sensor_temp_c(const SensorHandle *sensor) {
    if (sensor->chip == NULL || sensor->subfeature_nr < 0) {
        return -1;
    }
    double raw_c = 0.0;
    if (sensors_get_value(sensor->chip, sensor->subfeature_nr, &raw_c) != 0) {
        return -1;
    }
    return clamp_temp_double(raw_c);
}

static bool pick_chip_temp_subfeature(const sensors_chip_name *chip, int *out_subfeature) {
    enum { LABEL_RANK_DEFAULT = 1, LABEL_RANK_CPU = 2, LABEL_RANK_TDIE = 3 };
    static const NameRank k_labels[] = {
        { "Tdie",         LABEL_RANK_TDIE },
        { "Tctl",         LABEL_RANK_CPU },
        { "Package id 0", LABEL_RANK_CPU },
        { "CPU",          LABEL_RANK_CPU },
    };
    const size_t label_count = sizeof(k_labels) / sizeof(k_labels[0]);

    int best_rank = 0;
    int best_nr = -1;
    int feat_nr = 0;
    const sensors_feature *feat = NULL;
    while ((feat = sensors_get_features(chip, &feat_nr)) != NULL) {
        if (feat->type != SENSORS_FEATURE_TEMP) {
            continue;
        }
        const sensors_subfeature *sub =
            sensors_get_subfeature(chip, feat, SENSORS_SUBFEATURE_TEMP_INPUT);
        if (sub == NULL) {
            continue;
        }

        int rank = LABEL_RANK_DEFAULT;
        char *label = sensors_get_label(chip, feat);
        if (label != NULL) {
            rank = lookup_rank(label, k_labels, label_count, LABEL_RANK_DEFAULT);
            free(label);
        }
        if (rank <= best_rank) {
            continue;
        }

        double sample_c = 0.0;
        if (sensors_get_value(chip, sub->number, &sample_c) != 0 ||
            clamp_temp_double(sample_c) < 0) {
            continue;
        }

        best_rank = rank;
        best_nr = sub->number;
        if (best_rank == LABEL_RANK_TDIE) {
            break;
        }
    }

    if (best_rank <= 0) {
        return false;
    }
    *out_subfeature = best_nr;
    return true;
}

static void find_cpu_temp_sensor(SensorHandle *out) {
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

    int best_prio = 0;
    int chip_nr = 0;
    const sensors_chip_name *chip = NULL;
    while ((chip = sensors_get_detected_chips(NULL, &chip_nr)) != NULL) {
        if (chip->prefix == NULL) {
            continue;
        }
        int prio = lookup_rank(chip->prefix, k_drivers, driver_count, 0);
        if (prio <= best_prio) {
            continue;
        }
        int sub_nr = -1;
        if (pick_chip_temp_subfeature(chip, &sub_nr)) {
            best_prio = prio;
            out->chip = chip;
            out->subfeature_nr = sub_nr;
        }
    }
}

static void find_pci_temp_sensor(const drmPciBusInfo *pci, SensorHandle *out) {
    int target_addr = ((int)pci->bus << 8) | ((int)pci->dev << 3) | (int)pci->func;
    int chip_nr = 0;
    const sensors_chip_name *chip = NULL;
    while ((chip = sensors_get_detected_chips(NULL, &chip_nr)) != NULL) {
        if (chip->bus.type != SENSORS_BUS_TYPE_PCI ||
            chip->bus.nr != (short)pci->domain ||
            chip->addr != target_addr) {
            continue;
        }
        int sub_nr = -1;
        if (pick_chip_temp_subfeature(chip, &sub_nr)) {
            out->chip = chip;
            out->subfeature_nr = sub_nr;
            return;
        }
    }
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

static int16_t clamp_pct_u64(uint64_t pct) {
    if (pct > 100u) {
        return 100;
    }
    return (int16_t)pct;
}

static bool try_init_nvml(GpuCollector *gpu) {
    _Static_assert(sizeof(FnNvmlInit) == sizeof(void *), "function pointer size mismatch");

    // Skip dlopen on non-NVIDIA hosts so ld.so does not probe for a missing library.
    if (access("/dev/nvidiactl", F_OK) != 0 && access("/sys/module/nvidia", F_OK) != 0) {
        return false;
    }

    void *lib = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (lib == NULL) {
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
        { "nvmlInit_v2",                   "nvmlInit",                   &init_fn },
        { "nvmlShutdown",                  NULL,                         &gpu->nvml_shutdown },
        { "nvmlDeviceGetCount_v2",         "nvmlDeviceGetCount",         &count_fn },
        { "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex", &handle_fn },
        { "nvmlDeviceGetUtilizationRates", NULL,                         &gpu->nvml_util },
        { "nvmlDeviceGetTemperature",      NULL,                         &gpu->nvml_temp },
        { "nvmlDeviceGetMemoryInfo",       NULL,                         &gpu->nvml_mem },
    };

    for (size_t i = 0u; i < sizeof(symbols) / sizeof(symbols[0]); ++i) {
        void *sym = dlsym(lib, symbols[i].name);
        if (sym == NULL && symbols[i].fallback_name != NULL) {
            sym = dlsym(lib, symbols[i].fallback_name);
        }
        if (sym == NULL) {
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
        for (unsigned int i = 0u; i < device_count && i < (unsigned int)NVML_MAX_DEVICES; ++i) {
            void *dev = NULL;
            if (handle_fn(i, &dev) != 0 || dev == NULL) {
                continue;
            }
            NvmlMemory mem = { 0 };
            unsigned long long total = 0u;
            if (gpu->nvml_mem(dev, &mem) == 0) {
                total = mem.total;
            }
            if (best_dev == NULL || total > best_vram) {
                best_dev = dev;
                best_vram = total;
            }
        }
    }

    if (best_dev == NULL) {
        (void)gpu->nvml_shutdown();
        dlclose(lib);
        return false;
    }

    gpu->kind = GPU_NVML;
    gpu->nvml_lib = lib;
    gpu->nvml_dev = best_dev;
    return true;
}

static bool try_open_amd_device(const drmDevice *dev,
                                amdgpu_device_handle *out_handle, uint64_t *out_vram) {
    if ((dev->available_nodes & (1 << DRM_NODE_RENDER)) == 0) {
        return false;
    }

    int fd;
    do {
        fd = open(dev->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return false;
    }

    uint32_t major = 0u;
    uint32_t minor = 0u;
    amdgpu_device_handle handle = NULL;
    int rc = amdgpu_device_initialize(fd, &major, &minor, &handle);
    // libdrm_amdgpu duplicates the fd internally; close our copy immediately.
    close(fd);
    if (rc != 0 || handle == NULL) {
        return false;
    }

    uint32_t load = 0u;
    if (amdgpu_query_sensor_info(handle, AMDGPU_INFO_SENSOR_GPU_LOAD, sizeof(load), &load) != 0) {
        (void)amdgpu_device_deinitialize(handle);
        return false;
    }

    uint64_t total_vram = 0u;
    struct drm_amdgpu_memory_info mem = { 0 };
    if (amdgpu_query_info(handle, AMDGPU_INFO_MEMORY, sizeof(mem), &mem) == 0) {
        total_vram = (uint64_t)mem.vram.total_heap_size;
    }

    *out_handle = handle;
    *out_vram = total_vram;
    return true;
}

static int open_intel_idle_fd(const drmDevice *dev) {
    if ((dev->available_nodes & (1 << DRM_NODE_PRIMARY)) == 0) {
        return -1;
    }
    const char *node = dev->nodes[DRM_NODE_PRIMARY];
    const char *slash = strrchr(node, '/');
    if (slash == NULL || slash[1] == '\0') {
        return -1;
    }

    char card_dir[256];
    if (!sys_join(card_dir, sizeof(card_dir), "/sys/class/drm/", slash + 1)) {
        return -1;
    }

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

static bool try_init_drm(GpuCollector *gpu, bool sensors_ready) {
    drmDevicePtr devices[DRM_MAX_DEVICES];
    int count = drmGetDevices2(0u, devices, DRM_MAX_DEVICES);
    if (count <= 0) {
        return false;
    }

    amdgpu_device_handle best_amd = NULL;
    uint64_t best_vram = 0u;
    drmPciBusInfo amd_pci = { 0 };

    int intel_fd = -1;
    drmPciBusInfo intel_pci = { 0 };

    for (int i = 0; i < count; ++i) {
        const drmDevice *dev = devices[i];
        if (dev->bustype != DRM_BUS_PCI || dev->deviceinfo.pci == NULL || dev->businfo.pci == NULL) {
            continue;
        }

        uint16_t vendor = dev->deviceinfo.pci->vendor_id;
        if (vendor == (uint16_t)PCI_VENDOR_AMD) {
            amdgpu_device_handle handle = NULL;
            uint64_t vram = 0u;
            if (!try_open_amd_device(dev, &handle, &vram)) {
                continue;
            }
            // Prefer discrete Radeon GPUs (largest VRAM) over integrated Ryzen APUs.
            if (best_amd == NULL || vram > best_vram) {
                if (best_amd != NULL) {
                    (void)amdgpu_device_deinitialize(best_amd);
                }
                best_amd = handle;
                best_vram = vram;
                amd_pci = *dev->businfo.pci;
            } else {
                (void)amdgpu_device_deinitialize(handle);
            }
        } else if (vendor == (uint16_t)PCI_VENDOR_INTEL && best_amd == NULL && intel_fd < 0) {
            intel_fd = open_intel_idle_fd(dev);
            if (intel_fd >= 0) {
                intel_pci = *dev->businfo.pci;
            }
        }
    }
    drmFreeDevices(devices, count);

    if (best_amd != NULL) {
        close_fd(&intel_fd);
        gpu->kind = GPU_AMD;
        gpu->amd_dev = best_amd;
        if (sensors_ready) {
            find_pci_temp_sensor(&amd_pci, &gpu->temp_sensor);
        }
        return true;
    }

    if (intel_fd >= 0) {
        gpu->kind = GPU_INTEL;
        gpu->intel_idle_fd = intel_fd;
        if (sensors_ready) {
            find_pci_temp_sensor(&intel_pci, &gpu->temp_sensor);
        }
        uint64_t idle_ms = 0u;
        uint64_t wall_ms = 0u;
        if (sys_read_u64_fd(gpu->intel_idle_fd, &idle_ms) && read_monotonic_ms(&wall_ms)) {
            gpu->prev_idle_ms = idle_ms;
            gpu->prev_wall_ms = wall_ms;
            gpu->has_prev_intel = true;
        }
        return true;
    }
    return false;
}

static void gpu_reset_fields(GpuCollector *gpu) {
    *gpu = (GpuCollector){
        .intel_idle_fd = -1,
        .temp_sensor = { .chip = NULL, .subfeature_nr = -1 },
    };
}

static void gpu_init(GpuCollector *gpu, bool sensors_ready) {
    gpu_reset_fields(gpu);
    if (!try_init_nvml(gpu)) {
        gpu_reset_fields(gpu);
        (void)try_init_drm(gpu, sensors_ready);
    }
}

static void sample_nvml(const GpuCollector *gpu, Metrics *metrics) {
    NvmlUtil util = { 0 };
    if (gpu->nvml_util(gpu->nvml_dev, &util) == 0) {
        metrics->gpu_pct = clamp_pct_u64(util.gpu);
    }

    unsigned int temp = 0u;
    if (gpu->nvml_temp(gpu->nvml_dev, (unsigned int)NVML_TEMPERATURE_GPU, &temp) == 0 &&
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
    uint32_t load = 0u;
    if (amdgpu_query_sensor_info(gpu->amd_dev, AMDGPU_INFO_SENSOR_GPU_LOAD,
                                 sizeof(load), &load) == 0) {
        metrics->gpu_pct = clamp_pct_u64(load);
    }

    uint32_t temp_milli = 0u;
    if (amdgpu_query_sensor_info(gpu->amd_dev, AMDGPU_INFO_SENSOR_GPU_TEMP,
                                 sizeof(temp_milli), &temp_milli) == 0) {
        metrics->gpu_temp_c = millideg_to_c(temp_milli);
    } else {
        metrics->gpu_temp_c = read_sensor_temp_c(&gpu->temp_sensor);
    }

    struct drm_amdgpu_memory_info mem = { 0 };
    if (amdgpu_query_info(gpu->amd_dev, AMDGPU_INFO_MEMORY, sizeof(mem), &mem) == 0 &&
        mem.vram.total_heap_size > 0u) {
        metrics->vram_used_mb = bytes_to_mb_i32((uint64_t)mem.vram.heap_usage);
        metrics->vram_total_mb = bytes_to_mb_i32((uint64_t)mem.vram.total_heap_size);
    }
}

static void sample_intel(GpuCollector *gpu, Metrics *metrics) {
    uint64_t idle_ms = 0u;
    uint64_t wall_ms = 0u;
    if (sys_read_u64_fd(gpu->intel_idle_fd, &idle_ms) && read_monotonic_ms(&wall_ms)) {
        if (gpu->has_prev_intel) {
            metrics->gpu_pct = (int16_t)calc_usage_pct(gpu->prev_idle_ms, gpu->prev_wall_ms,
                                                       idle_ms, wall_ms);
        }
        gpu->prev_idle_ms = idle_ms;
        gpu->prev_wall_ms = wall_ms;
        gpu->has_prev_intel = true;
    }
    metrics->gpu_temp_c = read_sensor_temp_c(&gpu->temp_sensor);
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
    if (gpu->amd_dev != NULL) {
        (void)amdgpu_device_deinitialize(gpu->amd_dev);
    }
    close_fd(&gpu->intel_idle_fd);
    gpu_reset_fields(gpu);
}

static bool sample_cpu_ticks(struct stat_info *stat_info, uint64_t *idle, uint64_t *total) {
    if (stat_info == NULL) {
        return false;
    }
    enum stat_item items[2] = { STAT_TIC_SUM_IDLE, STAT_TIC_SUM_TOTAL };
    struct stat_stack *stack = procps_stat_select(stat_info, items, 2);
    if (stack == NULL) {
        return false;
    }
    *idle = (uint64_t)stack->head[0].result.ull_int;
    *total = (uint64_t)stack->head[1].result.ull_int;
    return true;
}

static void sample_ram_mb(struct meminfo_info *mem_info,
                          uint32_t *used_mb, uint32_t *total_mb) {
    if (mem_info == NULL) {
        return;
    }
    enum meminfo_item items[2] = { MEMINFO_MEM_USED, MEMINFO_MEM_TOTAL };
    struct meminfo_stack *stack = procps_meminfo_select(mem_info, items, 2);
    if (stack == NULL) {
        return;
    }
    *used_mb = kb_to_mb((uint64_t)stack->head[0].result.ul_int);
    *total_mb = kb_to_mb((uint64_t)stack->head[1].result.ul_int);
}

void collector_init(Collector *collector) {
    memset(collector, 0, sizeof(*collector));
    collector->cpu_temp_sensor.subfeature_nr = -1;

    if (procps_stat_new(&collector->stat_info) == 0 &&
        sample_cpu_ticks(collector->stat_info, &collector->prev_idle, &collector->prev_total)) {
        collector->has_prev_cpu = true;
    }
    (void)procps_meminfo_new(&collector->mem_info);

    if (sensors_init(NULL) == 0) {
        collector->sensors_ready = true;
        find_cpu_temp_sensor(&collector->cpu_temp_sensor);
    }
    gpu_init(&collector->gpu, collector->sensors_ready);
}

void collector_sample(Collector *collector, Metrics *metrics) {
    *metrics = (Metrics){
        .show_cpu_temp = (collector->cpu_temp_sensor.chip != NULL),
        .cpu_temp_c = -1, .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = -1,
    };

    uint64_t idle = 0u;
    uint64_t total = 0u;
    if (sample_cpu_ticks(collector->stat_info, &idle, &total)) {
        if (collector->has_prev_cpu) {
            metrics->cpu_pct = calc_usage_pct(collector->prev_idle, collector->prev_total,
                                              idle, total);
        }
        collector->prev_idle = idle;
        collector->prev_total = total;
        collector->has_prev_cpu = true;
    }

    sample_ram_mb(collector->mem_info, &metrics->ram_used_mb, &metrics->ram_total_mb);
    metrics->cpu_temp_c = read_sensor_temp_c(&collector->cpu_temp_sensor);
    gpu_sample(&collector->gpu, metrics);
}

void collector_shutdown(Collector *collector) {
    gpu_shutdown(&collector->gpu);
    collector->cpu_temp_sensor = (SensorHandle){ .chip = NULL, .subfeature_nr = -1 };
    if (collector->sensors_ready) {
        sensors_cleanup();
        collector->sensors_ready = false;
    }
    if (collector->mem_info != NULL) {
        (void)procps_meminfo_unref(&collector->mem_info);
    }
    if (collector->stat_info != NULL) {
        (void)procps_stat_unref(&collector->stat_info);
    }
}
