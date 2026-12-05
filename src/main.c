#define WIN32_LEAN_AND_MEAN
#include "overlay.h"
#include <windows.h>

static void configure_process(void) {
    HANDLE proc = GetCurrentProcess();
    SetPriorityClass(proc, BELOW_NORMAL_PRIORITY_CLASS);

    PROCESS_POWER_THROTTLING_STATE pts;
    pts.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pts.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    SetProcessInformation(proc, ProcessPowerThrottling, &pts, sizeof(pts));

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev;
    (void)cmd;
    (void)show;

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MinimalResourceUsageOverlay");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) {
            CloseHandle(mutex);
        }
        return 0;
    }

    configure_process();
    if (!overlay_create(inst)) {
        CloseHandle(mutex);
        return 1;
    }

    // Reclaim cold startup pages once initial surface and collectors are primed.
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG msg;
    BOOL ret;
    while ((ret = GetMessageW(&msg, NULL, 0, 0)) > 0) {
        DispatchMessageW(&msg);
    }

    CloseHandle(mutex);
    return (ret == -1) ? 1 : (int)msg.wParam;
}
