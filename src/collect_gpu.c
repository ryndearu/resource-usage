#include "collect.h"
#include <limits.h>
#include <string.h>

// WDDM 2.0+ D3DKMT constants and x64 ABI structs (gdi32.dll on all Windows 10/11 x64 builds).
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
#define TICKS_PER_SECOND_100NS         10000000ull

typedef LONG NTSTATUS;
typedef UINT D3DKMT_HANDLE;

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
    // WDDM x64 D3DKMT_ADAPTER_PERFDATA: Temperature sits at offset 56 in deci-Celsius.
    uint8_t pad[56];
    ULONG   temperature;
    UCHAR   power_state_override;
} KmtAdapterPerfData;

typedef struct {
    ULONG    type;
    LUID     adapter_luid;
    HANDLE   h_process;
    // WDDM x64 D3DKMT_QUERYSTATISTICS_RESULT union is 776 bytes; input union sits at offset 800.
    uint64_t result_words[97];
    ULONG    query_id;
    ULONG    reserved_pad;
} KmtQueryStatistics;

_Static_assert(sizeof(KmtAdapterInfo) == 20, "D3DKMT_ADAPTERINFO x64 layout mismatch");
_Static_assert(sizeof(KmtEnumAdapters2) == 16, "D3DKMT_ENUMADAPTERS2 x64 layout mismatch");
_Static_assert(sizeof(KmtAdapterPerfData) == 64, "D3DKMT_ADAPTER_PERFDATA x64 layout mismatch");
_Static_assert(sizeof(KmtQueryStatistics) == 808, "D3DKMT_QUERYSTATISTICS x64 layout mismatch");

extern NTSTATUS WINAPI D3DKMTEnumAdapters2(KmtEnumAdapters2 *);
extern NTSTATUS WINAPI D3DKMTCloseAdapter(const KmtCloseAdapter *);
extern NTSTATUS WINAPI D3DKMTQueryAdapterInfo(const KmtQueryAdapterInfo *);
extern NTSTATUS WINAPI D3DKMTQueryStatistics(KmtQueryStatistics *);

static uint64_t add_u64_sat(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static int32_t bytes_to_mb(uint64_t bytes) {
    uint64_t mb = bytes >> 20;
    if (mb > (uint64_t)INT32_MAX) {
        return INT32_MAX;
    }
    return (int32_t)mb;
}

static void stats_init(KmtQueryStatistics *stats, ULONG type, LUID luid) {
    memset(stats, 0, sizeof(*stats));
    stats->type = type;
    stats->adapter_luid = luid;
}

static uint64_t scan_gpu_segments(LUID luid, uint32_t *out_nodes,
                                  uint32_t *seg_ids, uint32_t *seg_count) {
    *out_nodes = 0u;
    *seg_count = 0u;

    KmtQueryStatistics stats;
    stats_init(&stats, D3DKMT_QS_ADAPTER, luid);
    if (D3DKMTQueryStatistics(&stats) != 0) {
        return 0u;
    }

    uint32_t header[2];
    memcpy(header, stats.result_words, sizeof(header));
    uint32_t nb_segments = header[0];
    uint32_t nb_nodes = header[1];
    if (nb_nodes > MAX_GPU_NODES) {
        nb_nodes = MAX_GPU_NODES;
    }
    *out_nodes = nb_nodes;

    uint64_t total_dedicated = 0u;
    stats_init(&stats, D3DKMT_QS_SEGMENT, luid);
    for (uint32_t i = 0u; i < nb_segments && *seg_count < MAX_GPU_SEGMENTS; ++i) {
        stats.query_id = i;
        if (D3DKMTQueryStatistics(&stats) != 0) {
            continue;
        }

        const uint8_t *result_bytes = (const uint8_t *)stats.result_words;
        uint64_t commit_limit = 0u;
        uint32_t is_aperture = 1u;
        memcpy(&commit_limit, result_bytes, sizeof(commit_limit));
        memcpy(&is_aperture, result_bytes + D3DKMT_SEGMENT_APERTURE_OFFSET, sizeof(is_aperture));

        if (is_aperture == 0u && commit_limit > 0u) {
            seg_ids[*seg_count] = i;
            *seg_count += 1u;
            total_dedicated = add_u64_sat(total_dedicated, commit_limit);
        }
    }
    return total_dedicated;
}

static bool is_hardware_render_adapter(D3DKMT_HANDLE h_adapter) {
    UINT adapter_type = 0u;
    KmtQueryAdapterInfo query = {
        .h_adapter = h_adapter,
        .type = KMTQAITYPE_ADAPTERTYPE,
        .private_data = &adapter_type,
        .private_data_size = sizeof(adapter_type),
    };
    if (D3DKMTQueryAdapterInfo(&query) != 0) {
        return true;
    }
    if ((adapter_type & ADAPTERTYPE_SOFTWARE) != 0u) {
        return false;
    }
    return (adapter_type & ADAPTERTYPE_RENDER) != 0u;
}

void gpu_init(GpuCollector *gpu) {
    KmtAdapterInfo adapters[MAX_ENUM_ADAPTERS];
    KmtEnumAdapters2 enum_info = {
        .num_adapters = MAX_ENUM_ADAPTERS,
        .adapters = adapters,
    };
    if (D3DKMTEnumAdapters2(&enum_info) != 0 || enum_info.num_adapters == 0u) {
        return;
    }

    bool found_best = false;
    uint32_t best_index = 0u;
    uint64_t best_vram = 0u;

    for (ULONG i = 0u; i < enum_info.num_adapters; ++i) {
        if (!is_hardware_render_adapter(adapters[i].h_adapter)) {
            continue;
        }

        uint32_t nodes = 0u;
        uint32_t seg_count = 0u;
        uint32_t seg_ids[MAX_GPU_SEGMENTS];
        uint64_t dedicated = scan_gpu_segments(adapters[i].adapter_luid,
                                               &nodes, seg_ids, &seg_count);
        if (!found_best || dedicated > best_vram) {
            found_best = true;
            best_index = (uint32_t)i;
            best_vram = dedicated;

            gpu->luid = adapters[i].adapter_luid;
            gpu->h_adapter = adapters[i].h_adapter;
            gpu->node_count = nodes;
            gpu->ded_seg_count = seg_count;
            if (seg_count > 0u) {
                memcpy(gpu->ded_seg_ids, seg_ids, seg_count * sizeof(uint32_t));
            }
            if (dedicated > 0u) {
                gpu->vram_total_mb = bytes_to_mb(dedicated);
            } else {
                gpu->vram_total_mb = -1;
            }
        }
    }

    // D3DKMTEnumAdapters2 opens every returned handle; close all non-selected adapters.
    for (ULONG i = 0u; i < enum_info.num_adapters; ++i) {
        if (!found_best || (uint32_t)i != best_index) {
            KmtCloseAdapter close_req = { .h_adapter = adapters[i].h_adapter };
            D3DKMTCloseAdapter(&close_req);
        }
    }
    if (!found_best) {
        return;
    }

    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        gpu->qpc_freq = (uint64_t)freq.QuadPart;
    }
    gpu->ready = true;
}

static void sample_gpu_temperature(const GpuCollector *gpu, Metrics *out) {
    if (gpu->h_adapter == 0u) {
        return;
    }
    KmtAdapterPerfData perf = { 0 };
    KmtQueryAdapterInfo query = {
        .h_adapter = gpu->h_adapter,
        .type = KMTQAITYPE_ADAPTERPERFDATA,
        .private_data = &perf,
        .private_data_size = sizeof(perf),
    };
    if (D3DKMTQueryAdapterInfo(&query) != 0 || perf.temperature == 0u) {
        return;
    }

    // WDDM reports deci-Celsius (e.g. 485 = 48.5 C); guard drivers that return whole Celsius.
    uint32_t celsius = perf.temperature;
    if (celsius > 150u) {
        celsius = (celsius + 5u) / 10u;
    }
    if (celsius >= 1u && celsius <= 130u) {
        out->gpu_temp_c = (int16_t)celsius;
    }
}

static void sample_gpu_utilization(GpuCollector *gpu, Metrics *out) {
    if (gpu->node_count == 0u || gpu->qpc_freq == 0u) {
        return;
    }

    LARGE_INTEGER now_li;
    if (!QueryPerformanceCounter(&now_li) || now_li.QuadPart < 0) {
        return;
    }

    uint64_t now_qpc = (uint64_t)now_li.QuadPart;
    uint64_t elapsed_100ns = 0u;
    if (gpu->has_prev_node && now_qpc > gpu->prev_qpc) {
        uint64_t delta_qpc = now_qpc - gpu->prev_qpc;
        uint64_t whole_secs = delta_qpc / gpu->qpc_freq;
        if (whole_secs <= UINT64_MAX / TICKS_PER_SECOND_100NS) {
            uint64_t rem_qpc = delta_qpc % gpu->qpc_freq;
            elapsed_100ns = whole_secs * TICKS_PER_SECOND_100NS +
                            (rem_qpc * TICKS_PER_SECOND_100NS) / gpu->qpc_freq;
        }
    }

    uint64_t max_delta = 0u;
    bool has_sample = false;
    KmtQueryStatistics stats;
    stats_init(&stats, D3DKMT_QS_NODE, gpu->luid);

    for (uint32_t i = 0u; i < gpu->node_count; ++i) {
        stats.result_words[0] = 0u; // Clear RunningTime (offset 0) before reusing stats.
        stats.query_id = i;
        if (D3DKMTQueryStatistics(&stats) != 0) {
            continue;
        }

        int64_t running_time = 0;
        memcpy(&running_time, stats.result_words, sizeof(running_time));
        if (gpu->has_prev_node && elapsed_100ns > 0u && running_time >= gpu->prev_node_rt[i]) {
            uint64_t delta = (uint64_t)(running_time - gpu->prev_node_rt[i]);
            if (delta > max_delta) {
                max_delta = delta;
            }
            has_sample = true;
        }
        gpu->prev_node_rt[i] = running_time;
    }

    gpu->prev_qpc = now_qpc;
    gpu->has_prev_node = true;
    if (!has_sample) {
        return;
    }

    uint64_t idle_100ns = 0u;
    if (max_delta < elapsed_100ns) {
        idle_100ns = elapsed_100ns - max_delta;
    }
    out->gpu_pct = (int16_t)calc_usage_pct(0u, 0u, idle_100ns, elapsed_100ns);
}

static void sample_gpu_vram(const GpuCollector *gpu, Metrics *out) {
    out->vram_total_mb = gpu->vram_total_mb;
    if (gpu->ded_seg_count == 0u) {
        return;
    }

    uint64_t resident_bytes = 0u;
    bool has_sample = false;
    KmtQueryStatistics stats;
    stats_init(&stats, D3DKMT_QS_SEGMENT, gpu->luid);

    for (uint32_t i = 0u; i < gpu->ded_seg_count; ++i) {
        stats.result_words[2] = 0u; // Clear BytesResident (offset 16) before reusing stats.
        stats.query_id = gpu->ded_seg_ids[i];
        if (D3DKMTQueryStatistics(&stats) != 0) {
            continue;
        }

        uint64_t seg_bytes = 0u;
        const uint8_t *result_bytes = (const uint8_t *)stats.result_words;
        memcpy(&seg_bytes, result_bytes + D3DKMT_SEGMENT_RESIDENT_OFFSET, sizeof(seg_bytes));
        resident_bytes = add_u64_sat(resident_bytes, seg_bytes);
        has_sample = true;
    }

    if (has_sample) {
        out->vram_used_mb = bytes_to_mb(resident_bytes);
    }
}

void gpu_sample(GpuCollector *gpu, Metrics *out) {
    if (!gpu->ready) {
        return;
    }
    sample_gpu_temperature(gpu, out);
    sample_gpu_utilization(gpu, out);
    sample_gpu_vram(gpu, out);
}

void gpu_shutdown(GpuCollector *gpu) {
    if (gpu->h_adapter != 0u) {
        KmtCloseAdapter close_req = { .h_adapter = gpu->h_adapter };
        D3DKMTCloseAdapter(&close_req);
        gpu->h_adapter = 0u;
    }
    gpu->ready = false;
}
