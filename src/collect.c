#include "collect.h"
#include <intrin.h>
#include <limits.h>
#include <string.h>
#include <winioctl.h>

// Upstream PawnIO ABI (namazso/PawnIO PawnIO/include/pawnio_um.h).
#define IOCTL_PIO_LOAD_BINARY        CTL_CODE(41394u, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_PIO_EXECUTE_FN         CTL_CODE(41394u, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define PAWNIO_MAX_MODULE_LEN        (256u * 1024u)
#define PAWNIO_RETRY_TICKS           15u // Retry every ~30s at 2000ms poll if PawnIO starts later.
#define PAWNIO_PCI_MUTEX_TIMEOUT_MS  50u
#define AMD_SMN_THM_TCON_CUR_TMP     0x00059800ull
#define INTEL_MSR_THERM_STATUS       0x19Cull
#define INTEL_MSR_TEMPERATURE_TARGET 0x1A2ull
#define INTEL_THERM_VALID_BIT        0x80000000ull
#define INTEL_DEFAULT_TJ_MAX         100u
#define MAX_WIN32_MODULE_PATH        32768u

typedef void (*GenericFn)(void);
typedef BOOL (WINAPI *FnOpenProcessToken)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *FnGetTokenInformation)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);

typedef struct {
    char     fn[32];
    uint64_t arg0;
} PawnIoExec1;

_Static_assert(sizeof(PawnIoExec1) == 40, "PawnIO IOCTL_PIO_EXECUTE_FN layout mismatch");

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static uint64_t add_u64_sat(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static void close_handle(HANDLE *handle) {
    if (*handle != NULL) {
        CloseHandle(*handle);
        *handle = NULL;
    }
}

static bool append_wstr(wchar_t *dst, size_t *pos, size_t cap, const wchar_t *src) {
    while (*src != L'\0') {
        if (*pos + 1u >= cap) {
            return false;
        }
        dst[(*pos)++] = *src++;
    }
    dst[*pos] = L'\0';
    return true;
}

static bool file_exists(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0u;
}

static CpuVendor detect_cpu_vendor(void) {
    int regs[4] = { 0 };
    __cpuid(regs, 0);
    unsigned ebx = (unsigned)regs[1], ecx = (unsigned)regs[2], edx = (unsigned)regs[3];

    // CPUID leaf 0 vendor strings: "AuthenticAMD" and "GenuineIntel".
    if (ebx == 0x68747541u && edx == 0x69746E65u && ecx == 0x444D4163u) {
        return CPU_VENDOR_AMD;
    }
    if (ebx == 0x756E6547u && edx == 0x49656E69u && ecx == 0x6C65746Eu) {
        return CPU_VENDOR_INTEL;
    }
    return CPU_VENDOR_UNKNOWN;
}

static bool resolve_module_path(CpuVendor vendor, wchar_t *buf, size_t cap) {
    const wchar_t *module_name = NULL;
    switch (vendor) {
    case CPU_VENDOR_AMD:
        module_name = L"AMDFamily17.bin";
        break;
    case CPU_VENDOR_INTEL:
        module_name = L"IntelMSR.bin";
        break;
    case CPU_VENDOR_UNKNOWN:
        return false;
    }
    if (!module_name) {
        return false;
    }

    DWORD query_cap = MAX_WIN32_MODULE_PATH;
    if (cap < MAX_WIN32_MODULE_PATH) {
        query_cap = (DWORD)cap;
    }
    DWORD exe_len = GetModuleFileNameW(NULL, buf, query_cap);
    size_t dir_len = 0u;
    if (exe_len > 0u && (size_t)exe_len < cap) {
        dir_len = (size_t)exe_len;
    }
    while (dir_len > 0u && buf[dir_len - 1u] != L'\\' && buf[dir_len - 1u] != L'/') {
        --dir_len;
    }

    if (dir_len > 0u) {
        // Inline subdirectory array avoids pointer tables in .rdata (keeps PE .reloc empty).
        static const wchar_t k_sub_dirs[3][12] = { L"modules\\", L"", L"..\\modules\\" };
        for (size_t i = 0u; i < 3u; ++i) {
            size_t pos = dir_len;
            if (append_wstr(buf, &pos, cap, k_sub_dirs[i]) &&
                append_wstr(buf, &pos, cap, module_name) &&
                file_exists(buf)) {
                return true;
            }
        }
    }

    size_t pos = 0u;
    return append_wstr(buf, &pos, cap, L"C:\\Program Files\\PawnIO\\modules\\") &&
           append_wstr(buf, &pos, cap, module_name) &&
           file_exists(buf);
}

static bool pawnio_exec1(HANDLE dev, const char *fn_name, uint64_t arg0, uint64_t *out) {
    PawnIoExec1 req = { .arg0 = arg0 };
    for (size_t i = 0u; fn_name[i] != '\0' && i + 1u < sizeof(req.fn); ++i) {
        req.fn[i] = fn_name[i];
    }

    DWORD bytes_returned = 0u;
    BOOL ok = DeviceIoControl(dev, IOCTL_PIO_EXECUTE_FN, &req, sizeof(req),
                              out, sizeof(*out), &bytes_returned, NULL);
    return ok != FALSE && bytes_returned == sizeof(*out);
}

static bool pawnio_load_module_file(HANDLE dev, CpuVendor vendor) {
    wchar_t path[MAX_PATH];
    if (!resolve_module_path(vendor, path, MAX_PATH)) {
        return false;
    }

    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool loaded = false;
    LARGE_INTEGER file_size;
    HANDLE heap = GetProcessHeap();
    uint8_t *buf = NULL;
    if (GetFileSizeEx(file, &file_size) && file_size.QuadPart > 0 &&
        (uint64_t)file_size.QuadPart <= PAWNIO_MAX_MODULE_LEN && heap != NULL) {
        DWORD byte_len = (DWORD)file_size.QuadPart;
        buf = (uint8_t *)HeapAlloc(heap, 0, byte_len);
        DWORD bytes_read = 0u;
        DWORD bytes_returned = 0u;
        if (buf != NULL &&
            ReadFile(file, buf, byte_len, &bytes_read, NULL) != FALSE &&
            bytes_read == byte_len) {
            loaded = DeviceIoControl(dev, IOCTL_PIO_LOAD_BINARY, buf, byte_len,
                                     NULL, 0, &bytes_returned, NULL) != FALSE;
        }
    }
    if (buf != NULL) {
        HeapFree(heap, 0, buf);
    }
    CloseHandle(file);
    return loaded;
}

static void pawnio_disconnect(CpuTempCollector *temp) {
    close_handle(&temp->dev);
    temp->active = false;
    temp->retry_countdown = PAWNIO_RETRY_TICKS;
}

static bool pawnio_connect(CpuTempCollector *temp) {
    HANDLE dev = CreateFileW(L"\\\\.\\GlobalRoot\\Device\\PawnIO",
                             GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (dev == INVALID_HANDLE_VALUE) {
        return false;
    }

    if (!pawnio_load_module_file(dev, temp->vendor)) {
        CloseHandle(dev);
        return false;
    }

    temp->dev = dev;
    temp->active = true;
    temp->retry_countdown = 0u;

    if (temp->vendor == CPU_VENDOR_INTEL) {
        uint64_t msr = 0u;
        if (pawnio_exec1(dev, "ioctl_read_msr", INTEL_MSR_TEMPERATURE_TARGET, &msr)) {
            uint8_t tj_max = (uint8_t)((msr >> 16) & 0xFFu);
            if (tj_max >= 60u && tj_max <= 125u) {
                temp->intel_tj_max = tj_max;
            }
        }
    }
    return true;
}

static bool is_elevated(void) {
    // Resolve from kernelbase.dll (already loaded) to avoid importing advapi32.dll.
    HMODULE kernelbase = GetModuleHandleA("kernelbase.dll");
    if (!kernelbase) {
        return false;
    }

    FnOpenProcessToken open_token =
        (FnOpenProcessToken)(GenericFn)GetProcAddress(kernelbase, "OpenProcessToken");
    FnGetTokenInformation get_token_info =
        (FnGetTokenInformation)(GenericFn)GetProcAddress(kernelbase, "GetTokenInformation");
    if (!open_token || !get_token_info) {
        return false;
    }

    HANDLE token = NULL;
    if (!open_token(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }

    TOKEN_ELEVATION elevation;
    DWORD info_len = 0u;
    bool elevated = get_token_info(token, TokenElevation, &elevation,
                                   sizeof(elevation), &info_len) != FALSE &&
                    elevation.TokenIsElevated != 0u;
    CloseHandle(token);
    return elevated;
}

static int16_t read_amd_temp(CpuTempCollector *temp) {
    bool locked = false;
    if (temp->pci_mutex != NULL) {
        DWORD wait = WaitForSingleObject(temp->pci_mutex, PAWNIO_PCI_MUTEX_TIMEOUT_MS);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            return -1;
        }
        locked = true;
    }

    uint64_t raw = 0u;
    bool ok = pawnio_exec1(temp->dev, "ioctl_read_smn", AMD_SMN_THM_TCON_CUR_TMP, &raw);
    if (locked) {
        ReleaseMutex(temp->pci_mutex);
    }
    if (!ok) {
        pawnio_disconnect(temp);
        return -1;
    }
    return decode_amd_smn_temp((uint32_t)raw);
}

static int16_t read_intel_temp(CpuTempCollector *temp) {
    uint64_t msr = 0u;
    if (!pawnio_exec1(temp->dev, "ioctl_read_msr", INTEL_MSR_THERM_STATUS, &msr)) {
        pawnio_disconnect(temp);
        return -1;
    }
    if ((msr & INTEL_THERM_VALID_BIT) == 0u) {
        return -1;
    }

    int16_t digital_readout = (int16_t)((msr >> 16) & 0x7Fu);
    int16_t celsius = (int16_t)temp->intel_tj_max - digital_readout;
    if (celsius < 1 || celsius > 130) {
        return -1;
    }
    return celsius;
}

static int16_t cpu_temp_read(CpuTempCollector *temp) {
    if (!temp->elevated || temp->vendor == CPU_VENDOR_UNKNOWN) {
        return -1;
    }
    if (!temp->active) {
        if (temp->retry_countdown > 0u) {
            temp->retry_countdown -= 1u;
            return -1;
        }
        if (!pawnio_connect(temp)) {
            temp->retry_countdown = PAWNIO_RETRY_TICKS;
            return -1;
        }
    }

    switch (temp->vendor) {
    case CPU_VENDOR_AMD:
        return read_amd_temp(temp);
    case CPU_VENDOR_INTEL:
        return read_intel_temp(temp);
    case CPU_VENDOR_UNKNOWN:
        return -1;
    }
    return -1;
}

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

static bool kmt_query_info(D3DKMT_HANDLE h_adapter, UINT type, void *data, UINT size) {
    KmtQueryAdapterInfo query = {
        .h_adapter = h_adapter,
        .type = type,
        .private_data = data,
        .private_data_size = size,
    };
    return D3DKMTQueryAdapterInfo(&query) == 0;
}

static void kmt_close_adapter(D3DKMT_HANDLE h_adapter) {
    KmtCloseAdapter req = { .h_adapter = h_adapter };
    D3DKMTCloseAdapter(&req);
}

static bool is_hardware_render_adapter(D3DKMT_HANDLE h_adapter) {
    UINT adapter_type = 0u;
    if (!kmt_query_info(h_adapter, KMTQAITYPE_ADAPTERTYPE, &adapter_type, sizeof(adapter_type))) {
        return true;
    }
    return (adapter_type & ADAPTERTYPE_SOFTWARE) == 0u &&
           (adapter_type & ADAPTERTYPE_RENDER) != 0u;
}

static void gpu_init(GpuCollector *gpu) {
    KmtAdapterInfo adapters[MAX_ENUM_ADAPTERS];
    KmtEnumAdapters2 enum_info = { .num_adapters = MAX_ENUM_ADAPTERS, .adapters = adapters };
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
            gpu->vram_total_mb = -1;
            if (dedicated > 0u) {
                gpu->vram_total_mb = bytes_to_mb(dedicated);
            }
        }
    }

    // D3DKMTEnumAdapters2 opens every returned handle; close all non-selected adapters.
    for (ULONG i = 0u; i < enum_info.num_adapters; ++i) {
        if (!found_best || (uint32_t)i != best_index) {
            kmt_close_adapter(adapters[i].h_adapter);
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
    KmtAdapterPerfData perf = { 0 };
    if (gpu->h_adapter == 0u ||
        !kmt_query_info(gpu->h_adapter, KMTQAITYPE_ADAPTERPERFDATA, &perf, sizeof(perf)) ||
        perf.temperature == 0u) {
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

static void gpu_sample(GpuCollector *gpu, Metrics *out) {
    if (!gpu->ready) {
        return;
    }
    sample_gpu_temperature(gpu, out);
    sample_gpu_utilization(gpu, out);
    sample_gpu_vram(gpu, out);
}

static void gpu_shutdown(GpuCollector *gpu) {
    if (gpu->h_adapter != 0u) {
        kmt_close_adapter(gpu->h_adapter);
        gpu->h_adapter = 0u;
    }
    gpu->ready = false;
}

void collector_init(Collector *collector) {
    memset(collector, 0, sizeof(*collector));

    CpuTempCollector *temp = &collector->cpu_temp;
    temp->vendor = detect_cpu_vendor();
    temp->intel_tj_max = INTEL_DEFAULT_TJ_MAX;
    temp->elevated = is_elevated();

    // PawnIO restricts \Device\PawnIO to SYSTEM and Administrators; skip when non-elevated.
    if (temp->elevated && temp->vendor != CPU_VENDOR_UNKNOWN) {
        if (temp->vendor == CPU_VENDOR_AMD) {
            // Shared with HWiNFO / LibreHardwareMonitor to serialize SMN 0x60/0x64 pairs.
            temp->pci_mutex = CreateMutexA(NULL, FALSE, "Global\\Access_PCI");
            if (temp->pci_mutex == NULL) {
                temp->pci_mutex = OpenMutexA(SYNCHRONIZE, FALSE, "Global\\Access_PCI");
            }
        }
        if (!pawnio_connect(temp)) {
            temp->retry_countdown = PAWNIO_RETRY_TICKS;
        }
    }

    gpu_init(&collector->gpu);
}

void collector_sample(Collector *collector, Metrics *out) {
    *out = (Metrics){
        .cpu_temp_c = -1, .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = -1,
    };

    FILETIME idle_ft, kernel_ft, user_ft;
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = filetime_to_u64(idle_ft);
        // GetSystemTimes kernel time already includes idle time.
        uint64_t total = add_u64_sat(filetime_to_u64(kernel_ft), filetime_to_u64(user_ft));
        if (collector->has_prev_cpu) {
            out->cpu_pct = calc_usage_pct(collector->prev_idle, collector->prev_total, idle, total);
        }
        collector->prev_idle = idle;
        collector->prev_total = total;
        collector->has_prev_cpu = true;
    }

    out->show_cpu_temp = collector->cpu_temp.elevated;
    if (collector->cpu_temp.elevated) {
        out->cpu_temp_c = cpu_temp_read(&collector->cpu_temp);
    }

    MEMORYSTATUSEX mem = { .dwLength = sizeof(mem) };
    if (GlobalMemoryStatusEx(&mem)) {
        uint64_t used_bytes = 0u;
        if (mem.ullTotalPhys >= mem.ullAvailPhys) {
            used_bytes = mem.ullTotalPhys - mem.ullAvailPhys;
        }
        out->ram_used_mb = (uint32_t)(used_bytes >> 20);
        out->ram_total_mb = (uint32_t)(mem.ullTotalPhys >> 20);
    }

    gpu_sample(&collector->gpu, out);
}

void collector_shutdown(Collector *collector) {
    gpu_shutdown(&collector->gpu);
    close_handle(&collector->cpu_temp.pci_mutex);
    pawnio_disconnect(&collector->cpu_temp);
}
