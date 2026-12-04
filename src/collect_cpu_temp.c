#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <string.h>
#include <windows.h>
#include <winioctl.h>

#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif

#define OLS_TYPE 40000u
#define IOCTL_OLS_READ_MSR         CTL_CODE(OLS_TYPE, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_OLS_READ_PCI_CONFIG  CTL_CODE(OLS_TYPE, 0x851, METHOD_BUFFERED, FILE_READ_ACCESS)
#define IOCTL_OLS_WRITE_PCI_CONFIG CTL_CODE(OLS_TYPE, 0x852, METHOD_BUFFERED, FILE_WRITE_ACCESS)

typedef struct {
    ULONG pci_addr;
    ULONG pci_offset;
} OlsReadPciIn;

typedef struct {
    ULONG pci_addr;
    ULONG pci_offset;
    DWORD value;
} OlsWritePciIn;

static CpuVendor detect_cpu_vendor(void) {
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
#ifdef _MSC_VER
    int regs[4] = { 0 };
    __cpuid(regs, 0);
    ebx = (unsigned int)regs[1];
    ecx = (unsigned int)regs[2];
    edx = (unsigned int)regs[3];
#else
    __get_cpuid(0, &eax, &ebx, &ecx, &edx);
#endif
    (void)eax;
    if (ebx == 0x68747541u && edx == 0x69746E65u && ecx == 0x444D4163u) {
        return CPU_VENDOR_AMD;
    }
    if (ebx == 0x756E6547u && edx == 0x49656E69u && ecx == 0x6C65746Eu) {
        return CPU_VENDOR_INTEL;
    }
    return CPU_VENDOR_UNKNOWN;
}

static bool join_path(wchar_t *dst, size_t cap, const wchar_t *dir, const wchar_t *file) {
    size_t dlen = wcslen(dir);
    size_t flen = wcslen(file);
    bool need_sep = (dlen > 0 && dir[dlen - 1] != L'\\' && dir[dlen - 1] != L'/');
    if (dlen > cap || flen > cap - dlen || dlen + (need_sep ? 1u : 0u) + flen + 1u > cap) {
        return false;
    }
    memcpy(dst, dir, dlen * sizeof(wchar_t));
    size_t pos = dlen;
    if (need_sep) {
        dst[pos++] = L'\\';
    }
    memcpy(dst + pos, file, (flen + 1u) * sizeof(wchar_t));
    return true;
}

static bool file_exists(const wchar_t *path) {
    DWORD attr = GetFileAttributesW(path);
    return (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static bool resolve_sys_path(wchar_t *out, size_t cap) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"WINRING0_DIR", dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH && join_path(out, cap, dir, L"WinRing0x64.sys") && file_exists(out)) {
        return true;
    }

    n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        for (DWORD i = n; i > 0; --i) {
            if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') {
                dir[i - 1] = L'\0';
                break;
            }
        }
        if (join_path(out, cap, dir, L"WinRing0x64.sys") && file_exists(out)) {
            return true;
        }
    }

    wchar_t profile[MAX_PATH];
    n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (n > 0 && n < MAX_PATH && join_path(dir, MAX_PATH, profile, L"apps\\ryzenadj-win64") &&
        join_path(out, cap, dir, L"WinRing0x64.sys") && file_exists(out)) {
        return true;
    }
    return false;
}

static bool ensure_winring_service(const wchar_t *sys_path) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        return false;
    }
    bool ok = false;
    SC_HANDLE svc = OpenServiceW(scm, L"WinRing0_1_2_0", SERVICE_START | SERVICE_CHANGE_CONFIG);
    if (!svc) {
        svc = CreateServiceW(
            scm,
            L"WinRing0_1_2_0",
            L"WinRing0_1_2_0",
            SERVICE_ALL_ACCESS,
            SERVICE_KERNEL_DRIVER,
            SERVICE_DEMAND_START,
            SERVICE_ERROR_NORMAL,
            sys_path,
            NULL, NULL, NULL, NULL, NULL);
    } else if (!ChangeServiceConfigW(
                   svc, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
                   sys_path, NULL, NULL, NULL, NULL, NULL, NULL)) {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return false;
    }
    if (svc) {
        ok = StartServiceW(svc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return ok;
}

static HANDLE open_winring_device(void) {
    return CreateFileW(L"\\\\.\\WinRing0_1_2_0", GENERIC_READ | GENERIC_WRITE,
                       0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

static bool ols_read_pci(HANDLE dev, ULONG addr, ULONG off, DWORD *out) {
    OlsReadPciIn in = { addr, off };
    DWORD ret = 0;
    return DeviceIoControl(dev, IOCTL_OLS_READ_PCI_CONFIG, &in, sizeof(in),
                           out, sizeof(*out), &ret, NULL) != FALSE &&
           ret == sizeof(*out);
}

static bool ols_write_pci(HANDLE dev, ULONG addr, ULONG off, DWORD val) {
    OlsWritePciIn in = { addr, off, val };
    DWORD ret = 0;
    return DeviceIoControl(dev, IOCTL_OLS_WRITE_PCI_CONFIG, &in, sizeof(in),
                           NULL, 0, &ret, NULL) != FALSE;
}

static bool ols_read_msr(HANDLE dev, ULONG index, uint64_t *out) {
    DWORD ret = 0;
    return DeviceIoControl(dev, IOCTL_OLS_READ_MSR, &index, sizeof(index),
                           out, sizeof(*out), &ret, NULL) != FALSE &&
           ret == sizeof(*out);
}

void cpu_temp_init(CpuTempCollector *t) {
    t->vendor = detect_cpu_vendor();
    t->intel_tj_max = 100;
    if (t->vendor == CPU_VENDOR_UNKNOWN) {
        return;
    }

    // Talk directly to \\.\WinRing0_1_2_0 instead of WinRing0x64.dll, which requires
    // WinRing0x64.sys next to the host .exe even when the driver service is already running.
    HANDLE dev = open_winring_device();
    if (dev == INVALID_HANDLE_VALUE) {
        wchar_t sys_path[MAX_PATH];
        if (resolve_sys_path(sys_path, MAX_PATH) && ensure_winring_service(sys_path)) {
            dev = open_winring_device();
        }
    }
    if (dev == INVALID_HANDLE_VALUE) {
        return;
    }

    t->dev = dev;
    t->active = true;

    // Shared with ryzenadj / HWiNFO to serialize PCI SMN index/data (0x60/0x64) pairs.
    t->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
    if (!t->pci_mutex) {
        t->pci_mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\Access_PCI");
    }

    if (t->vendor == CPU_VENDOR_INTEL) {
        uint64_t msr = 0;
        if (ols_read_msr(dev, 0x1A2u, &msr)) {
            uint8_t tj = (uint8_t)((msr >> 16) & 0xFFu);
            if (tj >= 60 && tj <= 125) {
                t->intel_tj_max = tj;
            }
        }
    }
}

int16_t cpu_temp_read(CpuTempCollector *t) {
    if (!t->active || !t->dev) {
        return -1;
    }
    HANDLE dev = (HANDLE)t->dev;
    switch (t->vendor) {
    case CPU_VENDOR_AMD: {
        bool locked = false;
        if (t->pci_mutex) {
            DWORD w = WaitForSingleObject((HANDLE)t->pci_mutex, 50);
            if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) {
                locked = true;
            } else {
                return -1;
            }
        }
        DWORD raw = 0;
        bool ok = ols_write_pci(dev, 0u, 0x60u, 0x00059800u) &&
                  ols_read_pci(dev, 0u, 0x64u, &raw);
        if (locked) {
            ReleaseMutex((HANDLE)t->pci_mutex);
        }
        return ok ? decode_amd_smn_temp(raw) : -1;
    }
    case CPU_VENDOR_INTEL: {
        uint64_t msr = 0;
        if (ols_read_msr(dev, 0x19Cu, &msr) && (msr & 0x80000000ull)) {
            uint8_t delta = (uint8_t)((msr >> 16) & 0x7Fu);
            int16_t c = (int16_t)t->intel_tj_max - (int16_t)delta;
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
