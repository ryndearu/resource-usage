#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include "collect.h"
#include <windows.h>
#include <dxgi.h>
#include <limits.h>
#include <string.h>
#include <wchar.h>

typedef LONG NTSTATUS;
typedef UINT D3DKMT_HANDLE;

#define KMTQAITYPE_ADAPTERPERFDATA 62u
#define D3DKMT_QS_ADAPTER 0u
#define D3DKMT_QS_SEGMENT 3u
#define D3DKMT_QS_NODE    5u

typedef struct {
    LUID          adapter_luid;
    D3DKMT_HANDLE h_adapter;
} KmtOpenAdapterFromLuid;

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

_Static_assert(sizeof(KmtQueryStatistics) == 808, "D3DKMT_QUERYSTATISTICS x64 layout mismatch");

typedef NTSTATUS (WINAPI *FnOpenAdapterFromLuid)(KmtOpenAdapterFromLuid *);
typedef NTSTATUS (WINAPI *FnCloseAdapter)(const KmtCloseAdapter *);
typedef NTSTATUS (WINAPI *FnQueryAdapterInfo)(const KmtQueryAdapterInfo *);
typedef NTSTATUS (WINAPI *FnQueryStatistics)(KmtQueryStatistics *);
typedef HRESULT  (WINAPI *FnCreateDXGIFactory1)(REFIID, void **);

typedef LONG (WINAPI *FnPdhOpenQueryW)(LPCWSTR, DWORD_PTR, HANDLE *);
typedef LONG (WINAPI *FnPdhAddEnglishCounterW)(HANDLE, LPCWSTR, DWORD_PTR, HANDLE *);
typedef LONG (WINAPI *FnPdhCollectQueryData)(HANDLE);
typedef LONG (WINAPI *FnPdhGetFormattedCounterValue)(HANDLE, DWORD, LPDWORD, void *);
typedef LONG (WINAPI *FnPdhCloseQuery)(HANDLE);

typedef struct {
    DWORD   c_status;
    int64_t large_value;
} PdhFmtCounterValue;

#define PDH_FMT_LARGE 0x00000400u

static const GUID k_iid_dxgi_factory1 = {
    0x770aae78u, 0xf26fu, 0x4dbau, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 }
};

static int32_t bytes_to_mb_clamped(uint64_t bytes) {
    uint64_t mb = bytes / (1024ull * 1024ull);
    return (mb > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)mb;
}

static bool discover_primary_gpu(GpuCollector *g) {
    HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dxgi) {
        return false;
    }
    FnCreateDXGIFactory1 create_factory =
        (FnCreateDXGIFactory1)(GenericFn)GetProcAddress(dxgi, "CreateDXGIFactory1");
    IDXGIFactory1 *factory = NULL;
    bool found = false;

    if (create_factory && SUCCEEDED(create_factory(&k_iid_dxgi_factory1, (void **)&factory)) && factory) {
        SIZE_T best_vram = 0;
        for (UINT i = 0; ; ++i) {
            IDXGIAdapter1 *adapter = NULL;
            if (FAILED(IDXGIFactory1_EnumAdapters1(factory, i, &adapter)) || !adapter) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc;
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) {
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                    if (!found || desc.DedicatedVideoMemory > best_vram) {
                        best_vram = desc.DedicatedVideoMemory;
                        g->luid_low = desc.AdapterLuid.LowPart;
                        g->luid_high = desc.AdapterLuid.HighPart;
                        g->vram_total_mb = bytes_to_mb_clamped(desc.DedicatedVideoMemory);
                        found = true;
                    }
                }
            }
            IDXGIAdapter1_Release(adapter);
        }
        IDXGIFactory1_Release(factory);
    }
    FreeLibrary(dxgi);
    return found;
}

static void init_pdh_vram_fallback(GpuCollector *g) {
    HMODULE pdh = LoadLibraryExW(L"pdh.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!pdh) {
        return;
    }
    FnPdhOpenQueryW open_q = (FnPdhOpenQueryW)(GenericFn)GetProcAddress(pdh, "PdhOpenQueryW");
    FnPdhAddEnglishCounterW add_c =
        (FnPdhAddEnglishCounterW)(GenericFn)GetProcAddress(pdh, "PdhAddEnglishCounterW");
    g->fn_pdh_collect = (GenericFn)GetProcAddress(pdh, "PdhCollectQueryData");
    g->fn_pdh_get     = (GenericFn)GetProcAddress(pdh, "PdhGetFormattedCounterValue");
    g->fn_pdh_close   = (GenericFn)GetProcAddress(pdh, "PdhCloseQuery");

    wchar_t path[128];
    int written = swprintf(path, sizeof(path) / sizeof(path[0]),
                           L"\\GPU Adapter Memory(luid_0x%08lX_0x%08lX_phys_0)\\Dedicated Usage",
                           (unsigned long)(uint32_t)g->luid_high, (unsigned long)g->luid_low);
    if (written <= 0 || (size_t)written >= sizeof(path) / sizeof(path[0])) {
        g->fn_pdh_collect = g->fn_pdh_get = g->fn_pdh_close = NULL;
        FreeLibrary(pdh);
        return;
    }

    HANDLE q = NULL, c = NULL;
    if (open_q && add_c && g->fn_pdh_collect && g->fn_pdh_get && g->fn_pdh_close &&
        open_q(NULL, 0, &q) == 0 && add_c(q, path, 0, &c) == 0) {
        g->pdh_dll = pdh;
        g->pdh_query = q;
        g->pdh_vram_counter = c;
        return;
    }
    if (q && g->fn_pdh_close) {
        ((FnPdhCloseQuery)g->fn_pdh_close)(q);
    }
    g->fn_pdh_collect = g->fn_pdh_get = g->fn_pdh_close = NULL;
    FreeLibrary(pdh);
}

void gpu_collect_init(GpuCollector *g) {
    if (!discover_primary_gpu(g)) {
        return;
    }

    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) {
        return;
    }
    g->fn_open_luid     = (GenericFn)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
    g->fn_close_adapter = (GenericFn)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    g->fn_query_info    = (GenericFn)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    g->fn_query_stats   = (GenericFn)GetProcAddress(gdi, "D3DKMTQueryStatistics");

    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        g->qpc_freq = (uint64_t)freq.QuadPart;
    }

    LUID luid = { g->luid_low, g->luid_high };
    if (g->fn_open_luid) {
        KmtOpenAdapterFromLuid oa;
        memset(&oa, 0, sizeof(oa));
        oa.adapter_luid = luid;
        if (((FnOpenAdapterFromLuid)g->fn_open_luid)(&oa) == 0) {
            g->h_adapter = oa.h_adapter;
        }
    }

    if (g->fn_query_stats) {
        FnQueryStatistics query_stats = (FnQueryStatistics)g->fn_query_stats;
        KmtQueryStatistics qs;
        memset(&qs, 0, sizeof(qs));
        qs.type = D3DKMT_QS_ADAPTER;
        qs.adapter_luid = luid;
        if (query_stats(&qs) == 0) {
            const uint32_t *u32 = (const uint32_t *)qs.result_words;
            uint32_t nb_segments = u32[0];
            uint32_t node_count = u32[1];
            g->node_count = (node_count > MAX_GPU_NODES) ? MAX_GPU_NODES : node_count;

            uint64_t seg_total_bytes = 0;
            for (uint32_t i = 0; i < nb_segments && g->ded_seg_count < MAX_GPU_SEGMENTS; ++i) {
                memset(&qs, 0, sizeof(qs));
                qs.type = D3DKMT_QS_SEGMENT;
                qs.adapter_luid = luid;
                qs.query_id = i;
                if (query_stats(&qs) == 0) {
                    const uint8_t *rb = (const uint8_t *)qs.result_words;
                    uint64_t commit_limit = 0;
                    uint32_t aperture = 1;
                    memcpy(&commit_limit, rb + 0, sizeof(commit_limit));
                    // SegmentInformation: CommitLimit(0), BytesCommitted(8), BytesResident(16),
                    // Memory{TotalBytesEvicted(24..32), AllocsCommitted(32), AllocsResident(36)}, Aperture(40).
                    memcpy(&aperture, rb + 40, sizeof(aperture));
                    if (aperture == 0 && commit_limit > 0) {
                        g->ded_seg_ids[g->ded_seg_count++] = i;
                        seg_total_bytes = (seg_total_bytes > UINT64_MAX - commit_limit)
                                              ? UINT64_MAX
                                              : (seg_total_bytes + commit_limit);
                    }
                }
            }
            if (g->vram_total_mb <= 0 && seg_total_bytes > 0) {
                g->vram_total_mb = bytes_to_mb_clamped(seg_total_bytes);
            }
        }
    }

    if (g->ded_seg_count == 0) {
        init_pdh_vram_fallback(g);
    }
    g->ready = true;
}

static int16_t read_gpu_temp(const GpuCollector *g) {
    if (!g->h_adapter || !g->fn_query_info) {
        return -1;
    }
    KmtAdapterPerfData perf;
    memset(&perf, 0, sizeof(perf));
    KmtQueryAdapterInfo qi;
    qi.h_adapter = g->h_adapter;
    qi.type = KMTQAITYPE_ADAPTERPERFDATA;
    qi.private_data = &perf;
    qi.private_data_size = sizeof(perf);
    if (((FnQueryAdapterInfo)g->fn_query_info)(&qi) != 0 || perf.temperature == 0) {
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
    FnQueryStatistics query_stats = (FnQueryStatistics)g->fn_query_stats;

    if (mask & METRIC_GPU) {
        out->gpu_temp_c = read_gpu_temp(g);
        if (query_stats && g->node_count > 0 && g->qpc_freq > 0) {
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
                for (uint32_t i = 0; i < g->node_count; ++i) {
                    KmtQueryStatistics qs;
                    memset(&qs, 0, sizeof(qs));
                    qs.type = D3DKMT_QS_NODE;
                    qs.adapter_luid = luid;
                    qs.query_id = i;
                    if (query_stats(&qs) == 0) {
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
        if (query_stats && g->ded_seg_count > 0) {
            uint64_t resident = 0;
            bool any_ok = false;
            for (uint32_t i = 0; i < g->ded_seg_count; ++i) {
                KmtQueryStatistics qs;
                memset(&qs, 0, sizeof(qs));
                qs.type = D3DKMT_QS_SEGMENT;
                qs.adapter_luid = luid;
                qs.query_id = g->ded_seg_ids[i];
                if (query_stats(&qs) == 0) {
                    uint64_t bytes = 0;
                    memcpy(&bytes, (const uint8_t *)qs.result_words + 16, sizeof(bytes));
                    resident = (resident > UINT64_MAX - bytes) ? UINT64_MAX : (resident + bytes);
                    any_ok = true;
                }
            }
            if (any_ok) {
                out->vram_used_mb = bytes_to_mb_clamped(resident);
            }
        } else if (g->pdh_query && g->pdh_vram_counter && g->fn_pdh_collect && g->fn_pdh_get) {
            if (((FnPdhCollectQueryData)g->fn_pdh_collect)((HANDLE)g->pdh_query) == 0) {
                PdhFmtCounterValue val;
                memset(&val, 0, sizeof(val));
                if (((FnPdhGetFormattedCounterValue)g->fn_pdh_get)(
                        (HANDLE)g->pdh_vram_counter, PDH_FMT_LARGE, NULL, &val) == 0 &&
                    val.large_value >= 0) {
                    out->vram_used_mb = bytes_to_mb_clamped((uint64_t)val.large_value);
                }
            }
        }
    }
}

void gpu_collect_shutdown(GpuCollector *g) {
    if (g->h_adapter && g->fn_close_adapter) {
        KmtCloseAdapter ca = { g->h_adapter };
        ((FnCloseAdapter)g->fn_close_adapter)(&ca);
        g->h_adapter = 0;
    }
    if (g->pdh_query && g->fn_pdh_close) {
        ((FnPdhCloseQuery)g->fn_pdh_close)((HANDLE)g->pdh_query);
        g->pdh_query = NULL;
    }
    if (g->pdh_dll) {
        FreeLibrary((HMODULE)g->pdh_dll);
        g->pdh_dll = NULL;
    }
    g->ready = false;
}
