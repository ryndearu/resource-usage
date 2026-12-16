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
    GPU_INTEL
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

typedef struct {
    GpuKind        kind;
    void          *nvml_lib;
    void          *nvml_dev;
    FnNvmlShutdown nvml_shutdown;
    FnNvmlUtil     nvml_util;
    FnNvmlTemp     nvml_temp;
    FnNvmlMem      nvml_mem;
    int            busy_fd;
    int            temp_fd;
    int            vram_used_fd;
    int32_t        vram_total_mb;
    uint64_t       prev_idle_ms;
    uint64_t       prev_wall_ms;
    bool           has_prev_intel;
} GpuCollector;

typedef struct {
    int          stat_fd;
    int          meminfo_fd;
    int          cpu_temp_fd;
    uint64_t     prev_idle;
    uint64_t     prev_total;
    bool         has_prev_cpu;
    GpuCollector gpu;
} Collector;

typedef struct {
    int      fd;
    size_t   pos, len;
    uint64_t buf[128];
} DirIter;

typedef struct {
    int       fd;
    uint32_t  next_id;
    uint32_t  registry_id, sync_cb_id;
    uint32_t  comp_name, shm_name, shell_name;
    uint32_t  comp_id, shm_id, shell_id;
    uint32_t  surf_id, layer_id, pool_id;
    uint32_t  buf_id[2];
    bool      buf_busy[2];
    uint32_t *shm_pixels;
    int       draw_w, draw_h;
    int       dmg_x0, dmg_x1;
    bool      sync_done;
    bool      visible, configured, needs_redraw;
    bool      closed, failed;
    size_t    rx_len, tx_len;
    bool      tx_err;
    uint32_t  tx_buf[48];
    uint8_t   rx_buf[2048];
    uint8_t   row_buf[OVERLAY_W];
} WlOverlay;

bool dir_open(DirIter *it, const char *path);
const char *dir_next(DirIter *it);
void dir_close(DirIter *it);

bool sys_join(char *out, size_t cap, const char *a, const char *b);
bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c);
int  sys_open_ro(const char *path);
bool sys_read_fd(int fd, char *buf, size_t cap);
bool sys_read_path(const char *path, char *buf, size_t cap);
bool sys_read_u64_fd(int fd, uint64_t *out);

void gpu_init(GpuCollector *g);
void gpu_sample(GpuCollector *g, Metrics *m);
void gpu_shutdown(GpuCollector *g);

void collector_init(Collector *c);
void collector_sample(Collector *c, Metrics *m);
void collector_shutdown(Collector *c);

bool wl_overlay_init(WlOverlay *wl);
bool wl_overlay_dispatch(WlOverlay *wl);
bool wl_overlay_set_visible(WlOverlay *wl, bool show);
bool wl_overlay_present(WlOverlay *wl, const char *utf8);
void wl_overlay_shutdown(WlOverlay *wl);

#endif
