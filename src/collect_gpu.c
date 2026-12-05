#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <windows.h>
#include <limits.h>
#include <string.h>

typedef LONG NTSTATUS;
typedef UINT D3DKMT_HANDLE;

#define KMTQAITYPE_ADAPTERTYPE         15u
#define KMTQAITYPE_ADAPTERPERFDATA     62u
#define D3DKMT_QS_ADAPTER              0u
#define D3DKMT_QS_SEGMENT              3u
#define D3DKMT_QS_NODE                 5u
#define D3DKMT_SEGMENT_RESIDENT_OFFSET 16u
#define D3DKMT_SEGMENT_APERTURE_OFFSET 40u
#define ADAPTERTYPE_RENDER             0x01u
#define ADAPTERTYPE_SOFTWARE           0x04u
#define MAX_ENUM_ADAPTERS              32u

typedef struct {
    D3DKMT_HANDLE h_adapter;
    LUID          adapter_luid;
    ULONG         num_sources;
    BOOL          present_move_preferred;
} KmtAdapterInfo;

typedef struct {
    ULONG           num_adapters;
    KmtAdapterInfo *adapters;
} KmtEnumAdapters2;

typedef struct {
    D3DKMT_HANDLE h_adapter;
} KmtCloseAdapter;

typedef struct {
    D3DKMT_HANDLE h_adapter;
    UINT          type;
    void         *private_data;
    UINT          private_data_size;
} KmtQueryAdapterInfo;

typedef struct {
    UINT32    physical_adapter_index;
    ULONGLONG memory_frequency;
    ULONGLONG max_memory_frequency;
    ULONGLONG max_memory_frequency_oc;
    ULONGLONG memory_bandwidth;
    ULONGLONG pcie_bandwidth;
    ULONG     fan_rpm;
    ULONG     power;
    ULONG     temperature;
    UCHAR     power_state_override;
} KmtAdapterPerfData;

typedef struct {
    ULONG    type;
    LUID     adapter_luid;
    HANDLE   h_process;
    // WDDM x64 D3DKMT_QUERYSTATISTICS_RESULT union is 776 bytes; input union sits at offset 800.
    uint64_t result_words[97];
    ULONG    query_id;
    ULONG    _pad;
} KmtQueryStatistics;

_Static_assert(sizeof(KmtAdapterInfo) == 20, "D3DKMT_ADAPTERINFO x64 layout mismatch");
_Static_assert(sizeof(KmtEnumAdapters2) == 16, "D3DKMT_ENUMADAPTERS2 x64 layout mismatch");
_Static_assert(sizeof(KmtQueryStatistics) == 808, "D3DKMT_QUERYSTATISTICS x64 layout mismatch");

// WDDM 2.0+ gdi32.dll exports (present on all Windows 10/11 x64 builds).
extern NTSTATUS WINAPI D3DKMTEnumAdapters2(KmtEnumAdapters2 *);
extern NTSTATUS WINAPI D3DKMTCloseAdapter(const KmtCloseAdapter *);
extern NTSTATUS WINAPI D3DKMTQueryAdapterInfo(const KmtQueryAdapterInfo *);
extern NTSTATUS WINAPI D3DKMTQueryStatistics(KmtQueryStatistics *);

static int32_t bytes_to_mb_clamped(uint64_t bytes) {
    uint64_t mb = bytes / (1024ull * 1024ull);
    return (mb > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)mb;
}

static uint64_t scan_adapter_stats(LUID luid, uint32_t *out_nodes,
                                   uint32_t *out_seg_ids, uint32_t *out_seg_count) {
    *out_nodes = 0;
    *out_seg_count = 0;
    KmtQueryStatistics qs;
    memset(&qs, 0, sizeof(qs));
    qs.type = D3DKMT_QS_ADAPTER;
    qs.adapter_luid = luid;
    if (D3DKMTQueryStatistics(&qs) != 0) {
        return 0;
    }

    const uint32_t *u32 = (const uint32_t *)qs.result_words;
    uint32_t nb_segments = u32[0];
    uint32_t node_count = u32[1];
    *out_nodes = (node_count > MAX_GPU_NODES) ? MAX_GPU_NODES : node_count;

    uint64_t total_ded = 0;
    memset(&qs, 0, sizeof(qs));
    qs.type = D3DKMT_QS_SEGMENT;
    qs.adapter_luid = luid;
    for (uint32_t i = 0; i < nb_segments && *out_seg_count < MAX_GPU_SEGMENTS; ++i) {
        qs.query_id = i;
        if (D3DKMTQueryStatistics(&qs) == 0) {
            const uint8_t *rb = (const uint8_t *)qs.result_words;
            uint64_t commit_limit = 0;
            uint32_t aperture = 1;
            memcpy(&commit_limit, rb + 0, sizeof(commit_limit));
            memcpy(&aperture, rb + D3DKMT_SEGMENT_APERTURE_OFFSET, sizeof(aperture));
            if (aperture == 0 && commit_limit > 0) {
                out_seg_ids[(*out_seg_count)++] = i;
                total_ded = (total_ded > UINT64_MAX - commit_limit)
                                ? UINT64_MAX
                                : (total_ded + commit_limit);
            }
        }
    }
    return total_ded;
}

void gpu_collect_init(GpuCollector *g) {
    g->initialized = true;
    KmtAdapterInfo list[MAX_ENUM_ADAPTERS];
    KmtEnumAdapters2 ea = { MAX_ENUM_ADAPTERS, list };
    if (D3DKMTEnumAdapters2(&ea) != 0 || ea.num_adapters == 0) {
        return;
    }

    uint32_t best_idx = UINT32_MAX;
    uint64_t best_vram = 0;
    for (ULONG i = 0; i < ea.num_adapters; ++i) {
        UINT atype = 0;
        KmtQueryAdapterInfo qi = { list[i].h_adapter, KMTQAITYPE_ADAPTERTYPE, &atype, sizeof(atype) };
        if (D3DKMTQueryAdapterInfo(&qi) == 0) {
            if ((atype & ADAPTERTYPE_SOFTWARE) != 0 || (atype & ADAPTERTYPE_RENDER) == 0) {
                continue;
            }
        }

        uint32_t nodes = 0;
        uint32_t seg_ids[MAX_GPU_SEGMENTS];
        uint32_t seg_count = 0;
        uint64_t ded_bytes = scan_adapter_stats(list[i].adapter_luid, &nodes, seg_ids, &seg_count);
        if (best_idx == UINT32_MAX || ded_bytes > best_vram) {
            best_idx = (uint32_t)i;
            best_vram = ded_bytes;
            g->luid_low = list[i].adapter_luid.LowPart;
            g->luid_high = list[i].adapter_luid.HighPart;
            g->h_adapter = list[i].h_adapter;
            g->node_count = nodes;
            g->ded_seg_count = seg_count;
            if (seg_count > 0) {
                memcpy(g->ded_seg_ids, seg_ids, seg_count * sizeof(uint32_t));
            }
            g->vram_total_mb = (ded_bytes > 0) ? bytes_to_mb_clamped(ded_bytes) : -1;
        }
    }

    // D3DKMTEnumAdapters2 opens every returned handle; close all non-selected adapters.
    for (ULONG i = 0; i < ea.num_adapters; ++i) {
        if ((uint32_t)i != best_idx) {
            KmtCloseAdapter ca = { list[i].h_adapter };
            D3DKMTCloseAdapter(&ca);
        }
    }
    if (best_idx == UINT32_MAX) {
        return;
    }

    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        g->qpc_freq = (uint64_t)freq.QuadPart;
    }
    g->ready = true;
}

static int16_t read_gpu_temp(const GpuCollector *g) {
    if (!g->h_adapter) {
        return -1;
    }
    KmtAdapterPerfData perf;
    memset(&perf, 0, sizeof(perf));
    KmtQueryAdapterInfo qi = { g->h_adapter, KMTQAITYPE_ADAPTERPERFDATA, &perf, sizeof(perf) };
    if (D3DKMTQueryAdapterInfo(&qi) != 0 || perf.temperature == 0) {
        return -1;
    }
    // WDDM reports deci-Celsius (e.g. 485 = 48.5 C); guard drivers that return whole Celsius.
    uint32_t c = (perf.temperature > 150u) ? ((perf.temperature + 5u) / 10u) : perf.temperature;
    return (c >= 1u && c <= 130u) ? (int16_t)c : -1;
}

void gpu_collect_sample(GpuCollector *g, uint32_t mask, Metrics *out) {
    if (!g->ready) {
        return;
    }

    LUID luid = { g->luid_low, g->luid_high };

    if (mask & METRIC_GPU) {
        out->gpu_temp_c = read_gpu_temp(g);
        if (g->node_count > 0 && g->qpc_freq > 0) {
            LARGE_INTEGER now_li;
            if (QueryPerformanceCounter(&now_li) && now_li.QuadPart >= 0) {
                uint64_t now_qpc = (uint64_t)now_li.QuadPart;
                uint64_t elapsed_100ns = 0;
                if (g->has_prev_node && now_qpc > g->prev_qpc) {
                    uint64_t dt = now_qpc - g->prev_qpc;
                    uint64_t whole = dt / g->qpc_freq;
                    uint64_t rem = dt % g->qpc_freq;
                    if (whole <= UINT64_MAX / 10000000ull) {
                        elapsed_100ns = whole * 10000000ull + (rem * 10000000ull) / g->qpc_freq;
                    }
                }

                uint8_t max_pct = 0;
                bool any_ok = false;
                KmtQueryStatistics qs;
                memset(&qs, 0, sizeof(qs));
                qs.type = D3DKMT_QS_NODE;
                qs.adapter_luid = luid;
                for (uint32_t i = 0; i < g->node_count; ++i) {
                    qs.result_words[0] = 0;
                    qs.query_id = i;
                    if (D3DKMTQueryStatistics(&qs) == 0) {
                        int64_t rt = 0;
                        memcpy(&rt, qs.result_words, sizeof(rt));
                        if (g->has_prev_node && elapsed_100ns > 0 && rt >= g->prev_node_rt[i]) {
                            uint64_t delta = (uint64_t)(rt - g->prev_node_rt[i]);
                            uint64_t idle = (delta >= elapsed_100ns) ? 0ull : (elapsed_100ns - delta);
                            uint8_t pct = calc_usage_pct(0u, 0u, idle, elapsed_100ns);
                            if (pct > max_pct) {
                                max_pct = pct;
                            }
                            any_ok = true;
                        }
                        g->prev_node_rt[i] = rt;
                    }
                }
                g->prev_qpc = now_qpc;
                g->has_prev_node = true;
                if (any_ok) {
                    out->gpu_pct = (int16_t)max_pct;
                }
            }
        }
    } else {
        g->has_prev_node = false;
    }

    if (mask & METRIC_VRAM) {
        out->vram_total_mb = g->vram_total_mb;
        if (g->ded_seg_count > 0) {
            uint64_t resident = 0;
            bool any_ok = false;
            KmtQueryStatistics qs;
            memset(&qs, 0, sizeof(qs));
            qs.type = D3DKMT_QS_SEGMENT;
            qs.adapter_luid = luid;
            for (uint32_t i = 0; i < g->ded_seg_count; ++i) {
                qs.result_words[2] = 0;
                qs.query_id = g->ded_seg_ids[i];
                if (D3DKMTQueryStatistics(&qs) == 0) {
                    uint64_t bytes = 0;
                    memcpy(&bytes, (const uint8_t *)qs.result_words + D3DKMT_SEGMENT_RESIDENT_OFFSET,
                           sizeof(bytes));
                    resident = (resident > UINT64_MAX - bytes) ? UINT64_MAX : (resident + bytes);
                    any_ok = true;
                }
            }
            if (any_ok) {
                out->vram_used_mb = bytes_to_mb_clamped(resident);
            }
        }
    }
}

void gpu_collect_shutdown(GpuCollector *g) {
    if (g->h_adapter) {
        KmtCloseAdapter ca = { g->h_adapter };
        D3DKMTCloseAdapter(&ca);
        g->h_adapter = 0;
    }
    g->ready = false;
}
