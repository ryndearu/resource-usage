#include "collect.h"
#include <intrin.h>
#include <string.h>
#include <winioctl.h>

// Upstream PawnIO ABI (namazso/PawnIO PawnIO/include/pawnio_um.h).
#define IOCTL_PIO_LOAD_BINARY CTL_CODE(41394u, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_PIO_EXECUTE_FN  CTL_CODE(41394u, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define PAWNIO_MAX_MODULE_LEN (256u * 1024u)
#define PAWNIO_RETRY_TICKS    15u // Retry every ~30s at 2000ms poll if PawnIO starts later.

typedef void (*GenericFn)(void);
typedef BOOL (WINAPI *FnOpenProcessToken)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *FnGetTokenInformation)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);

typedef struct {
    char     fn[32];
    uint64_t arg0;
} PawnIoExec1;

_Static_assert(sizeof(PawnIoExec1) == 40, "PawnIO IOCTL_PIO_EXECUTE_FN layout mismatch");

static uint64_t ft_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static bool append_wstr(wchar_t *dst, size_t *pos, size_t cap, const wchar_t *s) {
    while (*s) {
        if (*pos + 1u >= cap) return false;
        dst[(*pos)++] = *s++;
    }
    dst[*pos] = L'\0';
    return true;
}

static bool file_exists(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static CpuVendor detect_cpu_vendor(void) {
    int regs[4] = { 0 };
    __cpuid(regs, 0);
    unsigned ebx = (unsigned)regs[1];
    unsigned ecx = (unsigned)regs[2];
    unsigned edx = (unsigned)regs[3];
    // CPUID leaf 0 vendor strings: "AuthenticAMD" and "GenuineIntel".
    if (ebx == 0x68747541u && edx == 0x69746E65u && ecx == 0x444D4163u) return CPU_VENDOR_AMD;
    if (ebx == 0x756E6547u && edx == 0x49656E69u && ecx == 0x6C65746Eu) return CPU_VENDOR_INTEL;
    return CPU_VENDOR_UNKNOWN;
}

static bool resolve_module_path(CpuVendor vendor, wchar_t *buf, size_t cap) {
    const wchar_t *mod = NULL;
    switch (vendor) {
    case CPU_VENDOR_AMD:     mod = L"AMDFamily17.bin"; break;
    case CPU_VENDOR_INTEL:   mod = L"IntelMSR.bin"; break;
    case CPU_VENDOR_UNKNOWN: return false;
    }
    if (!mod) return false;

    DWORD exe_n = GetModuleFileNameW(NULL, buf, (cap > 32768u) ? 32768u : (DWORD)cap);
    size_t dir_len = (exe_n > 0 && (size_t)exe_n < cap) ? (size_t)exe_n : 0u;
    while (dir_len > 0 && buf[dir_len - 1] != L'\\' && buf[dir_len - 1] != L'/') --dir_len;
    if (dir_len > 0) {
        // Inline subdirectory array avoids pointer tables in .rdata (keeps PE .reloc empty).
        static const wchar_t k_subs[3][12] = { L"modules\\", L"", L"..\\modules\\" };
        for (size_t i = 0; i < 3; ++i) {
            size_t pos = dir_len;
            if ((!k_subs[i][0] || append_wstr(buf, &pos, cap, k_subs[i])) &&
                append_wstr(buf, &pos, cap, mod) && file_exists(buf)) {
                return true;
            }
        }
    }
    size_t pos = 0;
    return append_wstr(buf, &pos, cap, L"C:\\Program Files\\PawnIO\\modules\\") &&
           append_wstr(buf, &pos, cap, mod) && file_exists(buf);
}

static bool pawnio_exec1(HANDLE dev, const char *fn_name, uint64_t arg0, uint64_t *out) {
    PawnIoExec1 req;
    memset(&req, 0, sizeof(req));
    for (size_t i = 0; fn_name[i] && i + 1 < sizeof(req.fn); ++i) req.fn[i] = fn_name[i];
    req.arg0 = arg0;
    DWORD ret = 0;
    return DeviceIoControl(dev, IOCTL_PIO_EXECUTE_FN, &req, sizeof(req),
                           out, sizeof(*out), &ret, NULL) != FALSE &&
           ret == sizeof(*out);
}

static void pawnio_disconnect(CpuTempCollector *t) {
    if (t->dev) {
        CloseHandle(t->dev);
        t->dev = NULL;
    }
    t->active = false;
    t->retry_countdown = PAWNIO_RETRY_TICKS;
}

static bool pawnio_connect(CpuTempCollector *t) {
    HANDLE dev = CreateFileW(L"\\\\.\\GlobalRoot\\Device\\PawnIO",
                             GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (dev == INVALID_HANDLE_VALUE) return false;

    wchar_t path[MAX_PATH];
    HANDLE f = resolve_module_path(t->vendor, path, MAX_PATH)
                   ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL)
                   : INVALID_HANDLE_VALUE;
    bool loaded = false;
    if (f != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz;
        HANDLE heap = GetProcessHeap();
        if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 &&
            (uint64_t)sz.QuadPart <= PAWNIO_MAX_MODULE_LEN && heap) {
            DWORD len = (DWORD)sz.QuadPart;
            DWORD read_n = 0, ret = 0;
            uint8_t *buf = (uint8_t *)HeapAlloc(heap, 0, len);
            if (buf) {
                loaded = ReadFile(f, buf, len, &read_n, NULL) != FALSE && read_n == len &&
                         DeviceIoControl(dev, IOCTL_PIO_LOAD_BINARY, buf, len,
                                         NULL, 0, &ret, NULL) != FALSE;
                HeapFree(heap, 0, buf);
            }
        }
        CloseHandle(f);
    }
    if (!loaded) {
        CloseHandle(dev);
        return false;
    }

    t->dev = dev;
    t->active = true;
    t->retry_countdown = 0;
    if (t->vendor == CPU_VENDOR_INTEL) {
        uint64_t msr = 0;
        if (pawnio_exec1(dev, "ioctl_read_msr", 0x1A2ull, &msr)) {
            uint8_t tj = (uint8_t)((msr >> 16) & 0xFFu);
            if (tj >= 60 && tj <= 125) t->intel_tj_max = tj;
        }
    }
    return true;
}

static bool is_elevated(void) {
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    if (!kb) return false;
    FnOpenProcessToken open_tok = (FnOpenProcessToken)(GenericFn)GetProcAddress(kb, "OpenProcessToken");
    FnGetTokenInformation get_info = (FnGetTokenInformation)(GenericFn)GetProcAddress(kb, "GetTokenInformation");
    HANDLE tok = NULL;
    if (!open_tok || !get_info || !open_tok(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION elev;
    DWORD len = 0;
    bool ok = get_info(tok, TokenElevation, &elev, sizeof(elev), &len) != FALSE &&
              elev.TokenIsElevated != 0;
    CloseHandle(tok);
    return ok;
}

static int16_t cpu_temp_read(CpuTempCollector *t) {
    if (!t->elevated || t->vendor == CPU_VENDOR_UNKNOWN) return -1;
    if (!t->active) {
        if (t->retry_countdown > 0) {
            --t->retry_countdown;
            return -1;
        }
        if (!pawnio_connect(t)) {
            t->retry_countdown = PAWNIO_RETRY_TICKS;
            return -1;
        }
    }

    switch (t->vendor) {
    case CPU_VENDOR_AMD: {
        bool locked = false;
        if (t->pci_mutex) {
            DWORD w = WaitForSingleObject(t->pci_mutex, 50);
            if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) return -1;
            locked = true;
        }
        uint64_t raw = 0;
        bool ok = pawnio_exec1(t->dev, "ioctl_read_smn", 0x00059800ull, &raw);
        if (locked) ReleaseMutex(t->pci_mutex);
        if (!ok) {
            pawnio_disconnect(t);
            return -1;
        }
        return decode_amd_smn_temp((uint32_t)raw);
    }
    case CPU_VENDOR_INTEL: {
        uint64_t msr = 0;
        if (!pawnio_exec1(t->dev, "ioctl_read_msr", 0x19Cull, &msr)) {
            pawnio_disconnect(t);
            return -1;
        }
        if (msr & 0x80000000ull) {
            int16_t c = (int16_t)t->intel_tj_max - (int16_t)((msr >> 16) & 0x7Fu);
            return (c >= 1 && c <= 130) ? c : -1;
        }
        return -1;
    }
    case CPU_VENDOR_UNKNOWN:
        return -1;
    }
    return -1;
}

void collector_init(Collector *c) {
    memset(c, 0, sizeof(*c));
    CpuTempCollector *t = &c->cpu_temp;
    t->vendor = detect_cpu_vendor();
    t->intel_tj_max = 100;
    t->elevated = is_elevated();
    // PawnIO restricts \Device\PawnIO to SYSTEM and Administrators; skip when non-elevated.
    if (t->elevated && t->vendor != CPU_VENDOR_UNKNOWN) {
        if (t->vendor == CPU_VENDOR_AMD) {
            // Shared with HWiNFO / LibreHardwareMonitor to serialize SMN 0x60/0x64 pairs.
            t->pci_mutex = CreateMutexA(NULL, FALSE, "Global\\Access_PCI");
            if (!t->pci_mutex) t->pci_mutex = OpenMutexA(SYNCHRONIZE, FALSE, "Global\\Access_PCI");
        }
        if (!pawnio_connect(t)) t->retry_countdown = PAWNIO_RETRY_TICKS;
    }
    gpu_init(&c->gpu);
}

void collector_sample(Collector *c, Metrics *out) {
    *out = (Metrics){
        .cpu_temp_c = -1, .gpu_pct = -1, .gpu_temp_c = -1,
        .vram_used_mb = -1, .vram_total_mb = -1,
    };

    FILETIME idle_ft, kernel_ft, user_ft;
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = ft_to_u64(idle_ft);
        uint64_t kernel = ft_to_u64(kernel_ft);
        uint64_t user = ft_to_u64(user_ft);
        // GetSystemTimes kernel time already includes idle time.
        uint64_t total = (kernel > UINT64_MAX - user) ? UINT64_MAX : (kernel + user);
        if (c->has_prev_cpu) out->cpu_pct = calc_usage_pct(c->prev_idle, c->prev_total, idle, total);
        c->prev_idle = idle;
        c->prev_total = total;
        c->has_prev_cpu = true;
    }
    out->show_cpu_temp = c->cpu_temp.elevated;
    if (c->cpu_temp.elevated) out->cpu_temp_c = cpu_temp_read(&c->cpu_temp);

    MEMORYSTATUSEX mem = { .dwLength = sizeof(mem) };
    if (GlobalMemoryStatusEx(&mem)) {
        uint64_t used = (mem.ullTotalPhys >= mem.ullAvailPhys)
                            ? (mem.ullTotalPhys - mem.ullAvailPhys)
                            : 0;
        out->ram_used_mb = (uint32_t)(used >> 20);
        out->ram_total_mb = (uint32_t)(mem.ullTotalPhys >> 20);
    }

    gpu_sample(&c->gpu, out);
}

void collector_shutdown(Collector *c) {
    gpu_shutdown(&c->gpu);
    if (c->cpu_temp.pci_mutex) {
        CloseHandle(c->cpu_temp.pci_mutex);
        c->cpu_temp.pci_mutex = NULL;
    }
    pawnio_disconnect(&c->cpu_temp);
}
