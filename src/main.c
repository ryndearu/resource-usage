#define WIN32_LEAN_AND_MEAN
#include "overlay.h"
#include <stdint.h>
#include <windows.h>

typedef void (*GenericFn)(void);
typedef BOOL (WINAPI *FnSetProcessDpiAwarenessContext)(HANDLE);

static void enable_dpi_awareness(void) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) {
        return;
    }
    FnSetProcessDpiAwarenessContext fn =
        (FnSetProcessDpiAwarenessContext)(GenericFn)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
    if (fn) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4
        fn((HANDLE)(intptr_t)-4);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev;
    (void)cmd;
    (void)show;

    // Suppress modal OS error dialogs, block CWD DLL hijacking, and yield CPU to foreground apps.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetDllDirectoryW(L"");
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MinimalResourceUsageOverlay");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) {
            CloseHandle(mutex);
        }
        return 0;
    }

    enable_dpi_awareness();
    if (!overlay_create(inst)) {
        CloseHandle(mutex);
        return 1;
    }

    MSG msg;
    BOOL ret;
    while ((ret = GetMessageW(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CloseHandle(mutex);
    return (ret == -1) ? 1 : (int)msg.wParam;
}
