#ifndef COLLECT_H
#define COLLECT_H

#include "metrics.h"
#include <stdbool.h>
#include <stdint.h>

#define MAX_GPU_NODES    64
#define MAX_GPU_SEGMENTS 32

typedef void (*GenericFn)(void);

typedef enum {
    CPU_VENDOR_UNKNOWN = 0,
    CPU_VENDOR_AMD     = 1,
    CPU_VENDOR_INTEL   = 2
} CpuVendor;

typedef struct {
    uint64_t prev_idle;
    uint64_t prev_total;
    bool     has_prev;
} SysCollector;

typedef struct {
    void      *dll;
    void      *pci_mutex;
    GenericFn  fn_init;
    GenericFn  fn_deinit;
    GenericFn  fn_status;
    GenericFn  fn_write_pci;
    GenericFn  fn_read_pci;
    GenericFn  fn_rdmsr;
    CpuVendor  vendor;
    uint8_t    intel_tj_max;
    bool       active;
} CpuTempCollector;

typedef struct {
    uint64_t prev_in;
    uint64_t prev_out;
    uint64_t prev_ms;
    bool     has_prev;
} NetCollector;

typedef struct {
    uint32_t  luid_low;
    int32_t   luid_high;
    int32_t   vram_total_mb;
    uint32_t  h_adapter;
    uint32_t  node_count;
    uint32_t  ded_seg_ids[MAX_GPU_SEGMENTS];
    uint32_t  ded_seg_count;
    int64_t   prev_node_rt[MAX_GPU_NODES];
    uint64_t  prev_qpc;
    uint64_t  qpc_freq;
    bool      has_prev_node;
    bool      ready;
    void     *pdh_dll;
    void     *pdh_query;
    void     *pdh_vram_counter;
    GenericFn fn_open_luid;
    GenericFn fn_close_adapter;
    GenericFn fn_query_info;
    GenericFn fn_query_stats;
    GenericFn fn_pdh_collect;
    GenericFn fn_pdh_get;
    GenericFn fn_pdh_close;
} GpuCollector;

typedef struct {
    SysCollector     sys;
    CpuTempCollector cpu_temp;
    NetCollector     net;
    GpuCollector     gpu;
} Collector;

void collector_init(Collector *c);
void collector_sample(Collector *c, uint64_t now_ms, Metrics *out);
void collector_shutdown(Collector *c);

void sys_collect_sample(SysCollector *s, Metrics *out);
void cpu_temp_init(CpuTempCollector *t);
int16_t cpu_temp_read(CpuTempCollector *t);
void cpu_temp_shutdown(CpuTempCollector *t);
void net_collect_sample(NetCollector *n, uint64_t now_ms, Metrics *out);
void gpu_collect_init(GpuCollector *g);
void gpu_collect_sample(GpuCollector *g, Metrics *out);
void gpu_collect_shutdown(GpuCollector *g);

#endif
