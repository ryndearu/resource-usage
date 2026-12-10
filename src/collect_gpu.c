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
    ULONG    query_id, _pad;
} KmtQueryStatistics;

_Static_assert(sizeof(KmtAdapterInfo) == 20, "D3DKMT_ADAPTERINFO x64 layout mismatch");
_Static_assert(sizeof(KmtEnumAdapters2) == 16, "D3DKMT_ENUMADAPTERS2 x64 layout mismatch");
_Static_assert(sizeof(KmtAdapterPerfData) == 64, "D3DKMT_ADAPTER_PERFDATA x64 layout mismatch");
_Static_assert(sizeof(KmtQueryStatistics) == 808, "D3DKMT_QUERYSTATISTICS x64 layout mismatch");

extern NTSTATUS WINAPI D3DKMTEnumAdapters2(KmtEnumAdapters2 *);
extern NTSTATUS WINAPI D3DKMTCloseAdapter(const KmtCloseAdapter *);
extern NTSTATUS WINAPI D3DKMTQueryAdapterInfo(const KmtQueryAdapterInfo *);
extern NTSTATUS WINAPI D3DKMTQueryStatistics(KmtQueryStatistics *);

static int32_t bytes_to_mb(uint64_t bytes) {
    uint64_t mb = bytes >> 20;
    return (mb > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)mb;
}

static void qs_init(KmtQueryStatistics *qs, ULONG type, LUID luid) {
    memset(qs, 0, sizeof(*qs));
    qs->type = type;
    qs->adapter_luid = luid;
}

static uint64_t scan_gpu_segments(LUID luid, uint32_t *out_nodes,
                                  uint32_t *seg_ids, uint32_t *seg_count) {
    *out_nodes = 0;
    *seg_count = 0;
    KmtQueryStatistics qs;
    qs_init(&qs, D3DKMT_QS_ADAPTER, luid);
    if (D3DKMTQueryStatistics(&qs) != 0) return 0;

    uint32_t hdr[2];
    memcpy(hdr, qs.result_words, sizeof(hdr));
    uint32_t nb_seg = hdr[0];
    *out_nodes = (hdr[1] > MAX_GPU_NODES) ? MAX_GPU_NODES : hdr[1];

    uint64_t total_ded = 0;
    qs_init(&qs, D3DKMT_QS_SEGMENT, luid);
    for (uint32_t i = 0; i < nb_seg && *seg_count < MAX_GPU_SEGMENTS; ++i) {
        qs.query_id = i;
        if (D3DKMTQueryStatistics(&qs) != 0) continue;
        const uint8_t *rb = (const uint8_t *)qs.result_words;
        uint64_t commit = 0;
        uint32_t aperture = 1;
        memcpy(&commit, rb, sizeof(commit));
        memcpy(&aperture, rb + D3DKMT_SEGMENT_APERTURE_OFFSET, sizeof(aperture));
        if (aperture == 0 && commit > 0) {
            seg_ids[(*seg_count)++] = i;
            total_ded = (total_ded > UINT64_MAX - commit) ? UINT64_MAX : (total_ded + commit);
        }
    }
    return total_ded;
}

void gpu_init(GpuCollector *g) {
    KmtAdapterInfo list[MAX_ENUM_ADAPTERS];
    KmtEnumAdapters2 ea = { MAX_ENUM_ADAPTERS, list };
    if (D3DKMTEnumAdapters2(&ea) != 0 || ea.num_adapters == 0) return;

    uint32_t best = UINT32_MAX;
    uint64_t best_vram = 0;
    for (ULONG i = 0; i < ea.num_adapters; ++i) {
        UINT atype = 0;
        KmtQueryAdapterInfo qi = { list[i].h_adapter, KMTQAITYPE_ADAPTERTYPE, &atype, sizeof(atype) };
        if (D3DKMTQueryAdapterInfo(&qi) == 0 &&
            ((atype & ADAPTERTYPE_SOFTWARE) != 0 || (atype & ADAPTERTYPE_RENDER) == 0)) {
            continue;
        }
        uint32_t nodes = 0, seg_n = 0;
        uint32_t seg_ids[MAX_GPU_SEGMENTS];
        uint64_t ded = scan_gpu_segments(list[i].adapter_luid, &nodes, seg_ids, &seg_n);
        if (best == UINT32_MAX || ded > best_vram) {
            best = (uint32_t)i;
            best_vram = ded;
            g->luid = list[i].adapter_luid;
            g->h_adapter = list[i].h_adapter;
            g->node_count = nodes;
            g->ded_seg_count = seg_n;
            if (seg_n > 0) memcpy(g->ded_seg_ids, seg_ids, seg_n * sizeof(uint32_t));
            g->vram_total_mb = (ded > 0) ? bytes_to_mb(ded) : -1;
        }
    }

    // D3DKMTEnumAdapters2 opens every returned handle; close all non-selected adapters.
    for (ULONG i = 0; i < ea.num_adapters; ++i) {
        if ((uint32_t)i != best) {
            KmtCloseAdapter ca = { list[i].h_adapter };
            D3DKMTCloseAdapter(&ca);
        }
    }
    if (best == UINT32_MAX) return;

    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) g->qpc_freq = (uint64_t)freq.QuadPart;
    g->ready = true;
}

void gpu_sample(GpuCollector *g, Metrics *out) {
    if (!g->ready) return;
    KmtQueryStatistics qs;

    KmtAdapterPerfData perf = { 0 };
    KmtQueryAdapterInfo qi = { g->h_adapter, KMTQAITYPE_ADAPTERPERFDATA, &perf, sizeof(perf) };
    if (g->h_adapter && D3DKMTQueryAdapterInfo(&qi) == 0 && perf.temperature != 0) {
        // WDDM reports deci-Celsius (e.g. 485 = 48.5 C); guard drivers that return whole Celsius.
        uint32_t c = (perf.temperature > 150u) ? ((perf.temperature + 5u) / 10u) : perf.temperature;
        if (c >= 1u && c <= 130u) out->gpu_temp_c = (int16_t)c;
    }

    LARGE_INTEGER now_li;
    if (g->node_count > 0 && g->qpc_freq > 0 &&
        QueryPerformanceCounter(&now_li) && now_li.QuadPart >= 0) {
        uint64_t now_qpc = (uint64_t)now_li.QuadPart;
        uint64_t elapsed_100ns = 0;
        if (g->has_prev_node && now_qpc > g->prev_qpc) {
            uint64_t dt = now_qpc - g->prev_qpc;
            uint64_t whole = dt / g->qpc_freq;
            if (whole <= UINT64_MAX / 10000000ull) {
                elapsed_100ns = whole * 10000000ull + ((dt % g->qpc_freq) * 10000000ull) / g->qpc_freq;
            }
        }
        uint64_t max_delta = 0;
        bool any = false;
        qs_init(&qs, D3DKMT_QS_NODE, g->luid);
        for (uint32_t i = 0; i < g->node_count; ++i) {
            qs.result_words[0] = 0;
            qs.query_id = i;
            if (D3DKMTQueryStatistics(&qs) != 0) continue;
            int64_t rt = 0;
            memcpy(&rt, qs.result_words, sizeof(rt));
            if (g->has_prev_node && elapsed_100ns > 0 && rt >= g->prev_node_rt[i]) {
                uint64_t delta = (uint64_t)(rt - g->prev_node_rt[i]);
                if (delta > max_delta) max_delta = delta;
                any = true;
            }
            g->prev_node_rt[i] = rt;
        }
        g->prev_qpc = now_qpc;
        g->has_prev_node = true;
        if (any) {
            uint64_t idle = (max_delta >= elapsed_100ns) ? 0ull : (elapsed_100ns - max_delta);
            out->gpu_pct = (int16_t)calc_usage_pct(0u, 0u, idle, elapsed_100ns);
        }
    }

    out->vram_total_mb = g->vram_total_mb;
    if (g->ded_seg_count > 0) {
        uint64_t resident = 0;
        bool any = false;
        qs_init(&qs, D3DKMT_QS_SEGMENT, g->luid);
        for (uint32_t i = 0; i < g->ded_seg_count; ++i) {
            qs.result_words[2] = 0;
            qs.query_id = g->ded_seg_ids[i];
            if (D3DKMTQueryStatistics(&qs) != 0) continue;
            uint64_t bytes = 0;
            memcpy(&bytes, (const uint8_t *)qs.result_words + D3DKMT_SEGMENT_RESIDENT_OFFSET,
                   sizeof(bytes));
            resident = (resident > UINT64_MAX - bytes) ? UINT64_MAX : (resident + bytes);
            any = true;
        }
        if (any) out->vram_used_mb = bytes_to_mb(resident);
    }
}

void gpu_shutdown(GpuCollector *g) {
    if (g->h_adapter) {
        KmtCloseAdapter ca = { g->h_adapter };
        D3DKMTCloseAdapter(&ca);
        g->h_adapter = 0;
    }
    g->ready = false;
}
