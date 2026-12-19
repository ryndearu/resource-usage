#include "collect.h"
#include <intrin.h>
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

static bool append_wstr(wchar_t *dst, size_t *pos, size_t cap, const wchar_t *src) {
    while (*src != L'\0') {
        if (*pos + 1u >= cap) {
            return false;
        }
        dst[*pos] = *src;
        *pos += 1u;
        src += 1;
    }
    dst[*pos] = L'\0';
    return true;
}

static bool file_exists(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return (attr & FILE_ATTRIBUTE_DIRECTORY) == 0u;
}

static CpuVendor detect_cpu_vendor(void) {
    int regs[4] = { 0 };
    __cpuid(regs, 0);
    unsigned ebx = (unsigned)regs[1];
    unsigned ecx = (unsigned)regs[2];
    unsigned edx = (unsigned)regs[3];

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
        dir_len -= 1u;
    }

    if (dir_len > 0u) {
        // Inline subdirectory array avoids pointer tables in .rdata (keeps PE .reloc empty).
        static const wchar_t k_sub_dirs[3][12] = { L"modules\\", L"", L"..\\modules\\" };
        for (size_t i = 0u; i < 3u; ++i) {
            size_t pos = dir_len;
            if (k_sub_dirs[i][0] != L'\0') {
                if (!append_wstr(buf, &pos, cap, k_sub_dirs[i])) {
                    continue;
                }
            }
            if (append_wstr(buf, &pos, cap, module_name) && file_exists(buf)) {
                return true;
            }
        }
    }

    size_t pos = 0u;
    if (!append_wstr(buf, &pos, cap, L"C:\\Program Files\\PawnIO\\modules\\")) {
        return false;
    }
    if (!append_wstr(buf, &pos, cap, module_name)) {
        return false;
    }
    return file_exists(buf);
}

static bool pawnio_exec1(HANDLE dev, const char *fn_name, uint64_t arg0, uint64_t *out) {
    PawnIoExec1 req;
    memset(&req, 0, sizeof(req));
    for (size_t i = 0u; fn_name[i] != '\0' && i + 1u < sizeof(req.fn); ++i) {
        req.fn[i] = fn_name[i];
    }
    req.arg0 = arg0;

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
    if (GetFileSizeEx(file, &file_size) && file_size.QuadPart > 0 &&
        (uint64_t)file_size.QuadPart <= PAWNIO_MAX_MODULE_LEN && heap != NULL) {
        DWORD byte_len = (DWORD)file_size.QuadPart;
        uint8_t *buf = (uint8_t *)HeapAlloc(heap, 0, byte_len);
        if (buf != NULL) {
            DWORD bytes_read = 0u;
            DWORD bytes_returned = 0u;
            if (ReadFile(file, buf, byte_len, &bytes_read, NULL) != FALSE &&
                bytes_read == byte_len) {
                loaded = DeviceIoControl(dev, IOCTL_PIO_LOAD_BINARY, buf, byte_len,
                                         NULL, 0, &bytes_returned, NULL) != FALSE;
            }
            HeapFree(heap, 0, buf);
        }
    }

    CloseHandle(file);
    return loaded;
}

static void pawnio_disconnect(CpuTempCollector *temp) {
    if (temp->dev != NULL) {
        CloseHandle(temp->dev);
        temp->dev = NULL;
    }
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
        .cpu_temp_c = -1,
        .gpu_pct = -1,
        .gpu_temp_c = -1,
        .vram_used_mb = -1,
        .vram_total_mb = -1,
    };

    FILETIME idle_ft;
    FILETIME kernel_ft;
    FILETIME user_ft;
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = filetime_to_u64(idle_ft);
        uint64_t kernel = filetime_to_u64(kernel_ft);
        uint64_t user = filetime_to_u64(user_ft);
        // GetSystemTimes kernel time already includes idle time.
        uint64_t total = add_u64_sat(kernel, user);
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
    if (collector->cpu_temp.pci_mutex != NULL) {
        CloseHandle(collector->cpu_temp.pci_mutex);
        collector->cpu_temp.pci_mutex = NULL;
    }
    pawnio_disconnect(&collector->cpu_temp);
}
