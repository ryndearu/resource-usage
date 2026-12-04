#define WIN32_LEAN_AND_MEAN
#include "collect.h"
#include <string.h>
#include <windows.h>

#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif

typedef BOOL  (WINAPI *FnInitOls)(void);
typedef void  (WINAPI *FnDeinitOls)(void);
typedef DWORD (WINAPI *FnGetDllStatus)(void);
typedef BOOL  (WINAPI *FnWritePciEx)(DWORD pci_addr, DWORD reg_addr, DWORD value);
typedef BOOL  (WINAPI *FnReadPciEx)(DWORD pci_addr, DWORD reg_addr, PDWORD value);
typedef BOOL  (WINAPI *FnRdmsr)(DWORD index, PDWORD eax, PDWORD edx);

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

static bool try_dir(CpuTempCollector *t, const wchar_t *dir) {
    wchar_t dll_path[MAX_PATH];
    wchar_t sys_path[MAX_PATH];
    if (!join_path(dll_path, MAX_PATH, dir, L"WinRing0x64.dll") || !file_exists(dll_path)) {
        return false;
    }
    if (!join_path(sys_path, MAX_PATH, dir, L"WinRing0x64.sys")) {
        return false;
    }

    HMODULE h = LoadLibraryW(dll_path);
    if (!h) {
        return false;
    }

    t->fn_init      = (GenericFn)GetProcAddress(h, "InitializeOls");
    t->fn_deinit    = (GenericFn)GetProcAddress(h, "DeinitializeOls");
    t->fn_status    = (GenericFn)GetProcAddress(h, "GetDllStatus");
    t->fn_write_pci = (GenericFn)GetProcAddress(h, "WritePciConfigDwordEx");
    t->fn_read_pci  = (GenericFn)GetProcAddress(h, "ReadPciConfigDwordEx");
    t->fn_rdmsr     = (GenericFn)GetProcAddress(h, "Rdmsr");

    if (!t->fn_init || !t->fn_deinit || !t->fn_status || !t->fn_write_pci || !t->fn_read_pci) {
        FreeLibrary(h);
        t->fn_init = t->fn_deinit = t->fn_status = t->fn_write_pci = t->fn_read_pci = t->fn_rdmsr = NULL;
        return false;
    }

    FnInitOls fn_init = (FnInitOls)t->fn_init;
    FnDeinitOls fn_deinit = (FnDeinitOls)t->fn_deinit;
    FnGetDllStatus fn_status = (FnGetDllStatus)t->fn_status;

    // Classic WinRing0x64.dll checks next to the host .exe for WinRing0x64.sys;
    // start the service directly from sys_path first so no duplicate .sys copy is needed.
    bool ok = (fn_init() && fn_status() == 0);
    if (!ok && file_exists(sys_path) && ensure_winring_service(sys_path)) {
        fn_deinit();
        ok = (fn_init() && fn_status() == 0);
    }

    if (!ok) {
        fn_deinit();
        FreeLibrary(h);
        t->fn_init = t->fn_deinit = t->fn_status = t->fn_write_pci = t->fn_read_pci = t->fn_rdmsr = NULL;
        return false;
    }

    t->dll = h;
    t->active = true;
    return true;
}

void cpu_temp_init(CpuTempCollector *t) {
    t->vendor = detect_cpu_vendor();
    t->intel_tj_max = 100;
    if (t->vendor == CPU_VENDOR_UNKNOWN) {
        return;
    }

    wchar_t dir[MAX_PATH];
    bool loaded = false;
    DWORD n = GetEnvironmentVariableW(L"WINRING0_DIR", dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        loaded = try_dir(t, dir);
    }

    if (!loaded) {
        n = GetModuleFileNameW(NULL, dir, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            for (DWORD i = n; i > 0; --i) {
                if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') {
                    dir[i - 1] = L'\0';
                    break;
                }
            }
            loaded = try_dir(t, dir);
        }
    }

    if (!loaded) {
        wchar_t profile[MAX_PATH];
        n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
        if (n > 0 && n < MAX_PATH && join_path(dir, MAX_PATH, profile, L"apps\\ryzenadj-win64")) {
            loaded = try_dir(t, dir);
        }
    }
    if (!loaded) {
        return;
    }

    // Shared with ryzenadj / HWiNFO to serialize PCI SMN index/data (0x60/0x64) pairs.
    t->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
    if (!t->pci_mutex) {
        t->pci_mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\Access_PCI");
    }
    if (t->vendor == CPU_VENDOR_INTEL && t->fn_rdmsr) {
        FnRdmsr fn_rdmsr = (FnRdmsr)t->fn_rdmsr;
        DWORD eax = 0, edx = 0;
        if (fn_rdmsr(0x1A2u, &eax, &edx)) {
            uint8_t tj = (uint8_t)((eax >> 16) & 0xFFu);
            if (tj >= 60 && tj <= 125) {
                t->intel_tj_max = tj;
            }
        }
    }
}

int16_t cpu_temp_read(CpuTempCollector *t) {
    if (!t->active) {
        return -1;
    }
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
        FnWritePciEx fn_write = (FnWritePciEx)t->fn_write_pci;
        FnReadPciEx fn_read = (FnReadPciEx)t->fn_read_pci;
        DWORD raw = 0;
        BOOL ok = fn_write(0u, 0x60u, 0x00059800u) && fn_read(0u, 0x64u, &raw);
        if (locked) {
            ReleaseMutex((HANDLE)t->pci_mutex);
        }
        return ok ? decode_amd_smn_temp(raw) : -1;
    }
    case CPU_VENDOR_INTEL: {
        if (!t->fn_rdmsr) {
            return -1;
        }
        FnRdmsr fn_rdmsr = (FnRdmsr)t->fn_rdmsr;
        DWORD eax = 0, edx = 0;
        if (fn_rdmsr(0x19Cu, &eax, &edx) && (eax & 0x80000000u)) {
            uint8_t delta = (uint8_t)((eax >> 16) & 0x7Fu);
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
    if (t->active && t->fn_deinit) {
        ((FnDeinitOls)t->fn_deinit)();
    }
    if (t->pci_mutex) {
        CloseHandle((HANDLE)t->pci_mutex);
        t->pci_mutex = NULL;
    }
    if (t->dll) {
        FreeLibrary((HMODULE)t->dll);
        t->dll = NULL;
    }
    t->fn_init = t->fn_deinit = t->fn_status = t->fn_write_pci = t->fn_read_pci = t->fn_rdmsr = NULL;
    t->active = false;
}
