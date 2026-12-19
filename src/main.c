#include "collect.h"
#include "surface.h"
#include <shellapi.h>
#include <string.h>

#define OVERLAY_POLL_MS  2000u
#define OVERLAY_TIMER_ID 1u
#define WM_TRAYICON      (WM_APP + 1)
#define IDM_TRAY_TOGGLE  1001
#define IDM_TRAY_EXIT    1002
#define LINE_BUF_CAP     96

typedef struct {
    HWND           hwnd;
    OverlaySurface surface;
    UINT           taskbar_msg;
    bool           visible;
    bool           tray_added;
    size_t         last_len;
    wchar_t        last_line[LINE_BUF_CAP];
    Collector      collector;
} OverlayState;

static bool wide_lines_equal(const wchar_t *a, const wchar_t *b, size_t len) {
    // Inline compare avoids CRT memcmp/wcscmp dependency under -nostdlib.
    for (size_t i = 0u; i < len; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static bool tray_icon_op(HWND hwnd, DWORD msg) {
    static const char k_tip[] = "Resource Usage";
    NOTIFYICONDATAA nid = {
        .cbSize = sizeof(nid),
        .hWnd = hwnd,
        .uID = 1u,
    };
    _Static_assert(sizeof(k_tip) <= sizeof(nid.szTip), "tray tip exceeds szTip buffer");

    if (msg == NIM_ADD) {
        HICON icon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
        nid.uFlags = NIF_MESSAGE | NIF_TIP;
        if (icon != NULL) {
            nid.uFlags |= NIF_ICON;
        }
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = icon;
        memcpy(nid.szTip, k_tip, sizeof(k_tip));
    }
    return Shell_NotifyIconA(msg, &nid) != FALSE;
}

static void tray_show_menu(const OverlayState *state) {
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }

    const char *toggle_label = "Show Overlay";
    if (state->visible) {
        toggle_label = "Hide Overlay";
    }

    bool built = AppendMenuA(menu, MF_STRING, IDM_TRAY_TOGGLE, toggle_label) &&
                 AppendMenuA(menu, MF_SEPARATOR, 0, NULL) &&
                 AppendMenuA(menu, MF_STRING, IDM_TRAY_EXIT, "Exit");

    POINT cursor = { 0, 0 };
    if (built && GetCursorPos(&cursor)) {
        // Required by Win32 shell so clicking outside dismisses the tray popup menu.
        SetForegroundWindow(state->hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                       cursor.x, cursor.y, 0, state->hwnd, NULL);
        PostMessageA(state->hwnd, WM_NULL, 0, 0);
    }
    DestroyMenu(menu);
}

static void render_line(OverlayState *state, const wchar_t *text, size_t len, bool force) {
    if (!state->visible) {
        return;
    }

    size_t draw_len = len;
    if (draw_len >= LINE_BUF_CAP) {
        draw_len = LINE_BUF_CAP - 1u;
    }
    if (draw_len == 0u) {
        return;
    }
    if (!force && draw_len == state->last_len &&
        wide_lines_equal(text, state->last_line, draw_len)) {
        return;
    }

    if (!surface_present(&state->surface, state->hwnd, text, draw_len)) {
        return;
    }
    if (text != state->last_line) {
        memcpy(state->last_line, text, draw_len * sizeof(wchar_t));
        state->last_line[draw_len] = L'\0';
        state->last_len = draw_len;
    }
}

static void tick_update(OverlayState *state, bool force_draw) {
    Metrics metrics;
    wchar_t line[LINE_BUF_CAP];
    collector_sample(&state->collector, &metrics);
    size_t len = format_overlay_line(&metrics, line, LINE_BUF_CAP);
    render_line(state, line, len, force_draw);
}

static void handle_command(OverlayState *state, WORD command_id) {
    if (command_id == IDM_TRAY_EXIT) {
        DestroyWindow(state->hwnd);
        return;
    }
    if (command_id != IDM_TRAY_TOGGLE) {
        return;
    }

    state->visible = !state->visible;
    if (state->visible) {
        SetWindowPos(state->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (!SetTimer(state->hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL)) {
            state->visible = false;
            state->surface.shown = false;
            ShowWindow(state->hwnd, SW_HIDE);
            return;
        }
        tick_update(state, true);
    } else {
        KillTimer(state->hwnd, OVERLAY_TIMER_ID);
        state->surface.shown = false;
        ShowWindow(state->hwnd, SW_HIDE);
    }
}

static LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayState *state = (OverlayState *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
    if (state && state->taskbar_msg != 0u && msg == state->taskbar_msg) {
        state->tray_added = tray_icon_op(hwnd, NIM_ADD);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (state && wp == OVERLAY_TIMER_ID) {
            tick_update(state, false);
        }
        return 0;

    case WM_TRAYICON:
        if (state && lp == WM_RBUTTONUP) {
            tray_show_menu(state);
        }
        return 0;

    case WM_COMMAND:
        if (state) {
            handle_command(state, LOWORD(wp));
        }
        return 0;

    case WM_DPICHANGED:
        if (state) {
            UINT new_dpi = HIWORD(wp);
            if (is_valid_dpi(new_dpi) && surface_rebuild(&state->surface, new_dpi, 0)) {
                render_line(state, state->last_line, state->last_len, true);
            }
        }
        return 0;

    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (state && (msg == WM_DISPLAYCHANGE || wp == SPI_SETWORKAREA)) {
            surface_refresh_work_area(&state->surface);
            if (state->visible) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                if (state->last_len > 0u) {
                    render_line(state, state->last_line, state->last_len, true);
                }
            }
        }
        return 0;

    case WM_DESTROY:
        if (state) {
            KillTimer(hwnd, OVERLAY_TIMER_ID);
            if (state->tray_added) {
                (void)tray_icon_op(hwnd, NIM_DELETE);
            }
            collector_shutdown(&state->collector);
            surface_release(&state->surface);
            SetWindowLongPtrA(hwnd, GWLP_USERDATA, 0);
            HANDLE heap = GetProcessHeap();
            if (heap != NULL) {
                HeapFree(heap, 0, state);
            }
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static HWND create_overlay_window(HINSTANCE inst) {
    static const char k_class[] = "RU";
    WNDCLASSEXA wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = k_class;

    if (!RegisterClassExA(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return NULL;
    }

    DWORD ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
                     WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    return CreateWindowExA(ex_style, k_class, "Resource Usage", WS_POPUP,
                           0, 0, 1, 1, NULL, NULL, inst, NULL);
}

int app_main(HINSTANCE inst) {
    HANDLE mutex = CreateMutexA(NULL, TRUE, "Local\\RU");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex != NULL) {
            CloseHandle(mutex);
        }
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HWND hwnd = create_overlay_window(inst);
    if (!hwnd) {
        CloseHandle(mutex);
        return 1;
    }

    HANDLE heap = GetProcessHeap();
    OverlayState *state = NULL;
    if (heap != NULL) {
        state = (OverlayState *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(OverlayState));
    }
    if (!state) {
        DestroyWindow(hwnd);
        CloseHandle(mutex);
        return 1;
    }

    state->hwnd = hwnd;
    state->visible = true;
    SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)state);

    UINT dpi = GetDpiForWindow(hwnd);
    if (!is_valid_dpi(dpi)) {
        dpi = OVERLAY_DPI_DEFAULT;
    }
    surface_refresh_work_area(&state->surface);

    bool initialized = surface_rebuild(&state->surface, dpi, 0);
    if (initialized) {
        collector_init(&state->collector);
        state->taskbar_msg = RegisterWindowMessageA("TaskbarCreated");
        state->tray_added = tray_icon_op(hwnd, NIM_ADD);
        tick_update(state, true);
        initialized = SetTimer(hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL) != 0;
    }
    if (!initialized) {
        DestroyWindow(hwnd);
        CloseHandle(mutex);
        return 1;
    }

    // Trim one-time startup pages so steady-state working set stays minimal.
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG msg;
    BOOL ret;
    while ((ret = GetMessageA(&msg, NULL, 0, 0)) > 0) {
        DispatchMessageA(&msg);
    }

    CloseHandle(mutex);
    if (ret == -1) {
        return 1;
    }
    return (int)msg.wParam;
}
