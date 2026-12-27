#ifndef LINUX_COLLECT_H
#define LINUX_COLLECT_H

#include "core.h"

#define OVERLAY_W          464
#define OVERLAY_H          12
#define OVERLAY_STRIDE     (OVERLAY_W * 4)
#define OVERLAY_SLOT_BYTES (OVERLAY_STRIDE * OVERLAY_H)
#define OVERLAY_POOL_BYTES (OVERLAY_SLOT_BYTES * 2)

typedef enum {
    GPU_NONE = 0,
    GPU_NVML,
    GPU_AMD,
    GPU_INTEL,
} GpuKind;

typedef struct {
    unsigned int gpu;
    unsigned int memory;
} NvmlUtil;

typedef struct {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
} NvmlMemory;

typedef int (*FnNvmlShutdown)(void);
typedef int (*FnNvmlUtil)(void *, NvmlUtil *);
typedef int (*FnNvmlTemp)(void *, unsigned int, unsigned int *);
typedef int (*FnNvmlMem)(void *, NvmlMemory *);

struct stat_info;
struct meminfo_info;
struct sensors_chip_name;
struct amdgpu_device;

typedef struct {
    const struct sensors_chip_name *chip;
    int                             subfeature_nr;
} SensorHandle;

typedef struct {
    GpuKind               kind;
    void                 *nvml_lib;
    void                 *nvml_dev;
    FnNvmlShutdown        nvml_shutdown;
    FnNvmlUtil            nvml_util;
    FnNvmlTemp            nvml_temp;
    FnNvmlMem             nvml_mem;
    struct amdgpu_device *amd_dev;
    int                   intel_idle_fd;
    SensorHandle          temp_sensor;
    uint64_t              prev_idle_ms;
    uint64_t              prev_wall_ms;
    bool                  has_prev_intel;
} GpuCollector;

typedef struct {
    struct stat_info    *stat_info;
    struct meminfo_info *mem_info;
    bool                 sensors_ready;
    SensorHandle         cpu_temp_sensor;
    uint64_t             prev_idle;
    uint64_t             prev_total;
    bool                 has_prev_cpu;
    GpuCollector         gpu;
} Collector;

struct wl_display;
struct wl_compositor;
struct wl_shm;
struct wl_surface;
struct wl_buffer;
struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;

typedef struct {
    struct wl_display            *display;
    struct wl_compositor         *compositor;
    struct wl_shm                *shm;
    struct zwlr_layer_shell_v1   *layer_shell;
    struct wl_surface            *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_buffer             *buffers[2];
    bool                          buf_busy[2];
    uint32_t                     *shm_pixels;
    int                           fd;
    int                           draw_w;
    int                           draw_h;
    int                           dmg_x0;
    int                           dmg_x1;
    bool                          visible;
    bool                          configured;
    bool                          needs_redraw;
    bool                          closed;
    bool                          failed;
    uint8_t                       row_buf[OVERLAY_W];
} WlOverlay;

bool sys_join(char *out, size_t cap, const char *a, const char *b);
bool pick_chip_temp_subfeature(const struct sensors_chip_name *chip, int *out_subfeature);
int16_t read_sensor_temp_c(const SensorHandle *sensor);

void gpu_init(GpuCollector *gpu, bool sensors_ready);
void gpu_sample(GpuCollector *gpu, Metrics *metrics);
void gpu_shutdown(GpuCollector *gpu);

void collector_init(Collector *collector);
void collector_sample(Collector *collector, Metrics *metrics);
void collector_shutdown(Collector *collector);

bool wl_overlay_init(WlOverlay *overlay);
bool wl_overlay_prepare_poll(WlOverlay *overlay, short *events);
void wl_overlay_cancel_poll(WlOverlay *overlay);
bool wl_overlay_finish_poll(WlOverlay *overlay, short revents);
bool wl_overlay_set_visible(WlOverlay *overlay, bool show);
bool wl_overlay_present(WlOverlay *overlay, const char *utf8);
void wl_overlay_shutdown(WlOverlay *overlay);

#endif
