#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include "config.h"
#include <intrin.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>

// Upstream PawnIO ABI (namazso/PawnIO PawnIO/include/pawnio_um.h).
#define PAWNIO_DEVICE_TYPE    41394u
#define IOCTL_PIO_LOAD_BINARY CTL_CODE(PAWNIO_DEVICE_TYPE, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_PIO_EXECUTE_FN  CTL_CODE(PAWNIO_DEVICE_TYPE, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define PAWNIO_FN_NAME_LEN    32u
#define PAWNIO_MAX_MODULE_LEN (256u * 1024u)
#define PAWNIO_RETRY_TICKS    15u // Retry every ~30s at 2000ms poll if PawnIO starts later.

typedef struct {
    char     fn[PAWNIO_FN_NAME_LEN];
    uint64_t arg0;
} PawnIoExec1;

_Static_assert(sizeof(PawnIoExec1) == 40, "PawnIO IOCTL_PIO_EXECUTE_FN 1-arg layout mismatch");

typedef BOOL (WINAPI *FnOpenProcessToken)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *FnGetTokenInformation)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, PDWORD);

static CpuVendor detect_cpu_vendor(void) {
    int r[4] = { 0 };
    __cpuid(r, 0);
    unsigned b = (unsigned)r[1], c = (unsigned)r[2], d = (unsigned)r[3];
    // CPUID leaf 0 vendor strings: "AuthenticAMD" and "GenuineIntel".
    if (b == 0x68747541u && d == 0x69746E65u && c == 0x444D4163u) return CPU_VENDOR_AMD;
    if (b == 0x756E6547u && d == 0x49656E69u && c == 0x6C65746Eu) return CPU_VENDOR_INTEL;
    return CPU_VENDOR_UNKNOWN;
}

static bool file_exists(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static const wchar_t *resolve_module_path(CpuVendor vendor, wchar_t *buf, size_t cap) {
    const wchar_t *mod = NULL;
    const wchar_t *pf = NULL;
    switch (vendor) {
    case CPU_VENDOR_AMD:
        mod = L"AMDFamily17.bin";
        pf = L"C:\\Program Files\\PawnIO\\modules\\AMDFamily17.bin";
        break;
    case CPU_VENDOR_INTEL:
        mod = L"IntelMSR.bin";
        pf = L"C:\\Program Files\\PawnIO\\modules\\IntelMSR.bin";
        break;
    case CPU_VENDOR_UNKNOWN:
        return NULL;
    }
    if (!mod) return NULL;

    // Inline subdirectory array avoids pointer tables in .rdata (keeps PE .reloc empty).
    static const wchar_t k_subs[3][12] = { L"modules\\", L"", L"..\\modules\\" };
    for (size_t i = 0; i < 3; ++i) {
        if (exe_dir_join(buf, cap, k_subs[i][0] ? k_subs[i] : NULL, mod) && file_exists(buf)) {
            return buf;
        }
    }
    return (pf && file_exists(pf)) ? pf : NULL;
}

static bool load_signed_module(HANDLE dev, const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    HANDLE heap = GetProcessHeap();
    DWORD len = 0;
    uint8_t *buf = NULL;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 &&
        (uint64_t)sz.QuadPart <= PAWNIO_MAX_MODULE_LEN && heap) {
        len = (DWORD)sz.QuadPart;
        buf = (uint8_t *)HeapAlloc(heap, 0, len);
    }
    DWORD read_n = 0, ret = 0;
    bool ok = buf && ReadFile(f, buf, len, &read_n, NULL) != FALSE && read_n == len &&
              DeviceIoControl(dev, IOCTL_PIO_LOAD_BINARY, buf, len,
                              NULL, 0, &ret, NULL) != FALSE;
    CloseHandle(f);
    if (buf) HeapFree(heap, 0, buf);
    return ok;
}

static bool pawnio_exec1(HANDLE dev, const char *fn_name, uint64_t arg0, uint64_t *out) {
    PawnIoExec1 req;
    memset(&req, 0, sizeof(req));
    for (size_t i = 0; fn_name[i] && i + 1 < PAWNIO_FN_NAME_LEN; ++i) req.fn[i] = fn_name[i];
    req.arg0 = arg0;
    DWORD ret = 0;
    return DeviceIoControl(dev, IOCTL_PIO_EXECUTE_FN, &req, sizeof(req),
                           out, sizeof(*out), &ret, NULL) != FALSE && ret == sizeof(*out);
}

static void disconnect_device(CpuTempCollector *t) {
    if (t->dev) {
        CloseHandle((HANDLE)t->dev);
        t->dev = NULL;
    }
    t->active = false;
    t->retry_countdown = PAWNIO_RETRY_TICKS;
}

static bool try_connect(CpuTempCollector *t) {
    // Check driver availability before probing module paths on disk.
    HANDLE dev = CreateFileW(L"\\\\.\\GlobalRoot\\Device\\PawnIO",
                             GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (dev == INVALID_HANDLE_VALUE) return false;
    wchar_t buf[MAX_PATH];
    const wchar_t *path = resolve_module_path(t->vendor, buf, MAX_PATH);
    if (!path || !load_signed_module(dev, path)) {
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

static bool is_process_elevated(void) {
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (!kb) return false;
    FnOpenProcessToken open_tok = (FnOpenProcessToken)(GenericFn)GetProcAddress(kb, "OpenProcessToken");
    FnGetTokenInformation get_info = (FnGetTokenInformation)(GenericFn)GetProcAddress(kb, "GetTokenInformation");
    HANDLE tok = NULL;
    if (!open_tok || !get_info || !open_tok(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION elev;
    DWORD len = 0;
    bool elevated = get_info(tok, TokenElevation, &elev, sizeof(elev), &len) != FALSE &&
                    elev.TokenIsElevated != 0;
    CloseHandle(tok);
    return elevated;
}

void cpu_temp_init(CpuTempCollector *t) {
    t->initialized = true;
    t->vendor = detect_cpu_vendor();
    t->intel_tj_max = 100;
    t->elevated = is_process_elevated();
    // PawnIO restricts \Device\PawnIO to SYSTEM and Administrators; skip when non-elevated.
    if (!t->elevated || t->vendor == CPU_VENDOR_UNKNOWN) return;
    if (t->vendor == CPU_VENDOR_AMD) {
        // Shared with HWiNFO / LibreHardwareMonitor to serialize SMN index/data (0x60/0x64) pairs.
        t->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
        if (!t->pci_mutex) t->pci_mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\Access_PCI");
    }
    if (!try_connect(t)) t->retry_countdown = PAWNIO_RETRY_TICKS;
}

int16_t cpu_temp_read(CpuTempCollector *t) {
    if (!t->elevated || t->vendor == CPU_VENDOR_UNKNOWN) return -1;
    if (!t->active) {
        if (t->retry_countdown > 0) {
            --t->retry_countdown;
            return -1;
        }
        if (!try_connect(t)) {
            t->retry_countdown = PAWNIO_RETRY_TICKS;
            return -1;
        }
    }

    HANDLE dev = (HANDLE)t->dev;
    switch (t->vendor) {
    case CPU_VENDOR_AMD: {
        bool locked = false;
        if (t->pci_mutex) {
            DWORD w = WaitForSingleObject((HANDLE)t->pci_mutex, 50);
            if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) return -1;
            locked = true;
        }
        uint64_t raw = 0;
        bool ok = pawnio_exec1(dev, "ioctl_read_smn", 0x00059800ull, &raw);
        if (locked) ReleaseMutex((HANDLE)t->pci_mutex);
        if (!ok) {
            disconnect_device(t);
            return -1;
        }
        return decode_amd_smn_temp((uint32_t)raw);
    }
    case CPU_VENDOR_INTEL: {
        uint64_t msr = 0;
        if (!pawnio_exec1(dev, "ioctl_read_msr", 0x19Cull, &msr)) {
            disconnect_device(t);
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

void cpu_temp_shutdown(CpuTempCollector *t) {
    if (t->pci_mutex) {
        CloseHandle((HANDLE)t->pci_mutex);
        t->pci_mutex = NULL;
    }
    if (t->dev) {
        CloseHandle((HANDLE)t->dev);
        t->dev = NULL;
    }
    t->active = false;
}
