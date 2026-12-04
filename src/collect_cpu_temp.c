#define WIN32_LEAN_AND_MEAN
#include "collect.h"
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

typedef struct {
    FnInitOls      init;
    FnDeinitOls    deinit;
    FnGetDllStatus status;
    FnWritePciEx   write_pci;
    FnReadPciEx    read_pci;
    FnRdmsr        rdmsr;
} WinRingFns;

static WinRingFns g_ols;

static int detect_cpu_vendor(void) {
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
        return 1; // AuthenticAMD
    }
    if (ebx == 0x756E6547u && edx == 0x49656E69u && ecx == 0x6C65746Eu) {
        return 2; // GenuineIntel
    }
    return 0;
}

static bool join_path(wchar_t *dst, size_t cap, const wchar_t *dir, const wchar_t *file) {
    size_t dlen = wcslen(dir);
    size_t flen = wcslen(file);
    bool need_sep = (dlen > 0 && dir[dlen - 1] != L'\\' && dir[dlen - 1] != L'/');
    if (dlen + (need_sep ? 1u : 0u) + flen + 1u > cap) {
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
    } else {
        ChangeServiceConfigW(
            svc, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
            sys_path, NULL, NULL, NULL, NULL, NULL, NULL);
    }
    bool ok = false;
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

    g_ols.init      = (FnInitOls)(void *)GetProcAddress(h, "InitializeOls");
    g_ols.deinit    = (FnDeinitOls)(void *)GetProcAddress(h, "DeinitializeOls");
    g_ols.status    = (FnGetDllStatus)(void *)GetProcAddress(h, "GetDllStatus");
    g_ols.write_pci = (FnWritePciEx)(void *)GetProcAddress(h, "WritePciConfigDwordEx");
    g_ols.read_pci  = (FnReadPciEx)(void *)GetProcAddress(h, "ReadPciConfigDwordEx");
    g_ols.rdmsr     = (FnRdmsr)(void *)GetProcAddress(h, "Rdmsr");

    if (!g_ols.init || !g_ols.deinit || !g_ols.status || !g_ols.write_pci || !g_ols.read_pci) {
        FreeLibrary(h);
        return false;
    }

    // Classic WinRing0x64.dll checks next to the host .exe for WinRing0x64.sys;
    // start the service directly from sys_path first so no duplicate .sys copy is needed.
    bool ok = (g_ols.init() && g_ols.status() == 0);
    if (!ok && file_exists(sys_path) && ensure_winring_service(sys_path)) {
        g_ols.deinit();
        ok = (g_ols.init() && g_ols.status() == 0);
    }

    if (!ok) {
        g_ols.deinit();
        FreeLibrary(h);
        return false;
    }

    t->dll = h;
    t->active = true;
    return true;
}

void cpu_temp_init(CpuTempCollector *t) {
    t->vendor = detect_cpu_vendor();
    t->intel_tj_max = 100;
    if (t->vendor == 0) {
        return;
    }

    wchar_t dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"WINRING0_DIR", dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH && try_dir(t, dir)) {
        goto ready;
    }

    n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        for (DWORD i = n; i > 0; --i) {
            if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') {
                dir[i - 1] = L'\0';
                break;
            }
        }
        if (try_dir(t, dir)) {
            goto ready;
        }
    }

    if (!try_dir(t, L"C:\\Users\\Nireous\\apps\\ryzenadj-win64")) {
        return;
    }

ready:
    // Shared with ryzenadj / HWiNFO to serialize PCI SMN index/data (0x60/0x64) pairs.
    t->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
    if (!t->pci_mutex) {
        t->pci_mutex = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\Access_PCI");
    }
    if (t->vendor == 2 && g_ols.rdmsr) {
        DWORD eax = 0, edx = 0;
        if (g_ols.rdmsr(0x1A2u, &eax, &edx)) {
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
    if (t->vendor == 1) {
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
        BOOL ok = g_ols.write_pci(0u, 0x60u, 0x00059800u) &&
                  g_ols.read_pci(0u, 0x64u, &raw);
        if (locked) {
            ReleaseMutex((HANDLE)t->pci_mutex);
        }
        return ok ? decode_amd_smn_temp(raw) : -1;
    }
    if (t->vendor == 2 && g_ols.rdmsr) {
        DWORD eax = 0, edx = 0;
        if (g_ols.rdmsr(0x19Cu, &eax, &edx) && (eax & 0x80000000u)) {
            uint8_t delta = (uint8_t)((eax >> 16) & 0x7Fu);
            int16_t c = (int16_t)t->intel_tj_max - (int16_t)delta;
            return (c >= 1 && c <= 130) ? c : -1;
        }
    }
    return -1;
}

void cpu_temp_shutdown(CpuTempCollector *t) {
    if (t->active && g_ols.deinit) {
        g_ols.deinit();
    }
    if (t->pci_mutex) {
        CloseHandle((HANDLE)t->pci_mutex);
        t->pci_mutex = NULL;
    }
    if (t->dll) {
        FreeLibrary((HMODULE)t->dll);
        t->dll = NULL;
    }
    t->active = false;
}
