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

typedef struct {
    int      fd;
    size_t   pos;
    size_t   len;
    uint64_t buf[128];
} DirIter;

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

// Protocol values used by both wl_wire.c and wayland.c.
enum {
    WL_DISPLAY_ID           = 1,
    EV_DISPLAY_ERROR        = 0,
};

typedef struct {
    int       fd;
    uint32_t  next_id;
    uint32_t  registry_id;
    uint32_t  sync_cb_id;
    uint32_t  comp_name;
    uint32_t  shm_name;
    uint32_t  shell_name;
    uint32_t  comp_id;
    uint32_t  shm_id;
    uint32_t  shell_id;
    uint32_t  surf_id;
    uint32_t  layer_id;
    uint32_t  pool_id;
    uint32_t  buf_id[2];
    bool      buf_busy[2];
    uint32_t *shm_pixels;
    int       draw_w;
    int       draw_h;
    int       dmg_x0;
    int       dmg_x1;
    bool      sync_done;
    bool      visible;
    bool      configured;
    bool      needs_redraw;
    bool      closed;
    bool      failed;
    size_t    rx_len;
    size_t    tx_len;
    bool      tx_err;
    uint32_t  tx_buf[48];
    uint8_t   rx_buf[2048];
    uint8_t   row_buf[OVERLAY_W];
} WlOverlay;

bool sys_join(char *out, size_t cap, const char *a, const char *b);
bool sys_join3(char *out, size_t cap, const char *a, const char *b, const char *c);
void close_fd(int *fd);
int sys_open_sub(const char *dir, const char *sub);
bool sys_read_sub(const char *dir, const char *sub, char *buf, size_t cap);
bool sys_read_u64_fd(int fd, uint64_t *out);
int16_t read_temp_fd(int fd);
bool dir_open(DirIter *iter, const char *path);
const char *dir_next(DirIter *iter);
void dir_close(DirIter *iter);

void gpu_init(GpuCollector *gpu);
void gpu_sample(GpuCollector *gpu, Metrics *metrics);
void gpu_shutdown(GpuCollector *gpu);

void collector_init(Collector *collector);
void collector_sample(Collector *collector, Metrics *metrics);
void collector_shutdown(Collector *collector);

int wl_connect_socket(void);
void wl_pack(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
             const uint32_t *args, size_t arg_count);
void wl_pack_empty(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode);
void wl_pack_u32(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode, uint32_t value);
size_t wl_pack_string(uint32_t *dst, size_t max_words, const char *str);
bool wl_flush(WlOverlay *overlay, int pass_fd);
bool wl_read_events(WlOverlay *overlay, bool blocking);
void wl_handle_event(WlOverlay *overlay, uint32_t obj_id, uint16_t opcode,
                     const uint32_t *args, size_t word_count);

bool wl_overlay_init(WlOverlay *overlay);
bool wl_overlay_dispatch(WlOverlay *overlay);
bool wl_overlay_set_visible(WlOverlay *overlay, bool show);
bool wl_overlay_present(WlOverlay *overlay, const char *utf8);
void wl_overlay_shutdown(WlOverlay *overlay);

#endif
