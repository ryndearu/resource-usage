#ifndef COLLECT_H
#define COLLECT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "core.h"
#include <windows.h>

#define MAX_GPU_NODES    64
#define MAX_GPU_SEGMENTS 32

typedef enum {
    CPU_VENDOR_UNKNOWN = 0,
    CPU_VENDOR_AMD = 1,
    CPU_VENDOR_INTEL = 2,
} CpuVendor;

typedef struct {
    HANDLE    dev;
    HANDLE    pci_mutex;
    CpuVendor vendor;
    uint8_t   intel_tj_max;
    uint8_t   retry_countdown;
    bool      elevated;
    bool      active;
} CpuTempCollector;

typedef struct {
    LUID     luid;
    int32_t  vram_total_mb;
    uint32_t h_adapter;
    uint32_t node_count;
    uint32_t ded_seg_count;
    uint32_t ded_seg_ids[MAX_GPU_SEGMENTS];
    int64_t  prev_node_rt[MAX_GPU_NODES];
    uint64_t prev_qpc;
    uint64_t qpc_freq;
    bool     has_prev_node;
    bool     ready;
} GpuCollector;

typedef struct {
    uint64_t         prev_idle;
    uint64_t         prev_total;
    bool             has_prev_cpu;
    CpuTempCollector cpu_temp;
    GpuCollector     gpu;
} Collector;

uint64_t add_u64_sat(uint64_t a, uint64_t b);

void gpu_init(GpuCollector *gpu);
void gpu_sample(GpuCollector *gpu, Metrics *out);
void gpu_shutdown(GpuCollector *gpu);

void collector_init(Collector *collector);
void collector_sample(Collector *collector, Metrics *out);
void collector_shutdown(Collector *collector);

#endif
