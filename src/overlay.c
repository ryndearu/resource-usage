#include "overlay.h"
#include "collect.h"
#include "metrics.h"
#include "surface.h"
#include "tray.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OVERLAY_TIMER_ID 1u
#define LINE_BUF_CAP     160

typedef UINT (WINAPI *FnGetDpiForWindow)(HWND);

typedef struct {
    HWND           hwnd;
    OverlaySurface surface;
    bool           visible;
    uint32_t       metric_mask;
    OpacityStep    opacity;
    AlignH         align_h;
    AlignV         align_v;
    size_t         last_len;
    wchar_t        last_line[LINE_BUF_CAP];
    Collector      collector;
    Tray           tray;
} OverlayState;

static UINT query_window_dpi(HWND hwnd) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        FnGetDpiForWindow fn = (FnGetDpiForWindow)(GenericFn)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(hwnd);
            if (d >= 72u && d <= 480u) {
                return d;
            }
        }
    }
    return 96u;
}

static void render_line(OverlayState *st, const wchar_t *text, size_t len, bool force) {
    if (!st->visible) {
        return;
    }
    size_t clamped = (len < LINE_BUF_CAP - 1) ? len : (LINE_BUF_CAP - 1);
    if (clamped == 0) {
        st->last_len = 0;
        st->last_line[0] = L'\0';
        ShowWindow(st->hwnd, SW_HIDE);
        return;
    }
    if (!force && clamped == st->last_len &&
        memcmp(text, st->last_line, clamped * sizeof(wchar_t)) == 0) {
        return;
    }
    if (text != st->last_line) {
        memcpy(st->last_line, text, clamped * sizeof(wchar_t));
        st->last_line[clamped] = L'\0';
        st->last_len = clamped;
    }
    surface_present(&st->surface, st->hwnd, st->last_line, st->last_len,
                    opacity_step_to_alpha(st->opacity), st->align_h, st->align_v);
}

static void tick_update(OverlayState *st, bool force_draw) {
    Metrics m;
    uint64_t now_ms = (st->metric_mask & METRIC_NET) ? GetTickCount64() : 0u;
    collector_sample(&st->collector, now_ms, st->metric_mask, &m);
    wchar_t line[LINE_BUF_CAP];
    size_t len = format_overlay_line(&m, st->metric_mask, line, LINE_BUF_CAP);
    render_line(st, line, len, force_draw);
}

static void toggle_visibility(OverlayState *st) {
    st->visible = !st->visible;
    if (st->visible) {
        SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (!SetTimer(st->hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL)) {
            st->visible = false;
            ShowWindow(st->hwnd, SW_HIDE);
            return;
        }
        tick_update(st, true);
    } else {
        KillTimer(st->hwnd, OVERLAY_TIMER_ID);
        ShowWindow(st->hwnd, SW_HIDE);
    }
}

static void handle_command(OverlayState *st, WORD id) {
    static const struct {
        WORD     id;
        uint32_t flag;
    } metric_cmds[] = {
        { IDM_METRIC_CPU,  METRIC_CPU },
        { IDM_METRIC_GPU,  METRIC_GPU },
        { IDM_METRIC_RAM,  METRIC_RAM },
        { IDM_METRIC_VRAM, METRIC_VRAM },
        { IDM_METRIC_NET,  METRIC_NET },
        { IDM_METRIC_BAT,  METRIC_BAT },
    };

    if (id == IDM_TRAY_TOGGLE) {
        toggle_visibility(st);
        return;
    }
    if (id == IDM_TRAY_EXIT) {
        DestroyWindow(st->hwnd);
        return;
    }
    for (size_t i = 0; i < sizeof(metric_cmds) / sizeof(metric_cmds[0]); ++i) {
        if (id == metric_cmds[i].id) {
            st->metric_mask ^= metric_cmds[i].flag;
            if (st->visible) {
                tick_update(st, true);
            }
            return;
        }
    }
    if (id >= IDM_OPACITY_70 && id <= IDM_OPACITY_100) {
        st->opacity = (OpacityStep)(id - IDM_OPACITY_70);
    } else if (id >= IDM_ALIGN_TOP && id <= IDM_ALIGN_BOTTOM) {
        st->align_v = (AlignV)(id - IDM_ALIGN_TOP);
    } else if (id >= IDM_ALIGN_LEFT && id <= IDM_ALIGN_RIGHT) {
        st->align_h = (AlignH)(id - IDM_ALIGN_LEFT);
    } else {
        return;
    }
    if (st->visible && st->last_len > 0) {
        render_line(st, st->last_line, st->last_len, true);
    }
}

static LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayState *st = (OverlayState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (st && st->tray.taskbar_msg && msg == st->tray.taskbar_msg) {
        tray_restore(&st->tray);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (st && wp == OVERLAY_TIMER_ID) {
            tick_update(st, false);
        }
        return 0;

    case WM_TRAYICON:
        if (st) {
            if (lp == WM_RBUTTONUP) {
                tray_show_menu(&st->tray, st->visible, st->metric_mask,
                               st->opacity, st->align_h, st->align_v);
            } else if (lp == WM_LBUTTONUP) {
                toggle_visibility(st);
            }
        }
        return 0;

    case WM_COMMAND:
        if (st) {
            handle_command(st, LOWORD(wp));
        }
        return 0;

    case WM_DPICHANGED:
        if (st) {
            UINT dpi = HIWORD(wp);
            if (dpi >= 72u && dpi <= 480u && surface_rebuild(&st->surface, dpi, 0)) {
                render_line(st, st->last_line, st->last_len, true);
            }
        }
        return 0;

    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (st && st->visible && (msg == WM_DISPLAYCHANGE || wp == SPI_SETWORKAREA)) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            render_line(st, st->last_line, st->last_len, true);
        }
        return 0;

    case WM_ENDSESSION:
        if (wp) {
            DestroyWindow(hwnd);
        }
        return 0;

    case WM_DESTROY:
        if (st) {
            KillTimer(hwnd, OVERLAY_TIMER_ID);
            tray_remove(&st->tray);
            collector_shutdown(&st->collector);
            surface_release(&st->surface);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            free(st);
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

HWND overlay_create(HINSTANCE inst) {
    static const wchar_t k_class[] = L"MinimalResourceUsageOverlayWnd";
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = k_class;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return NULL;
    }

    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    HWND hwnd = CreateWindowExW(
        ex, k_class, L"Resource Usage", WS_POPUP,
        0, 0, 1, 1, NULL, NULL, inst, NULL);
    if (!hwnd) {
        return NULL;
    }

    OverlayState *st = (OverlayState *)calloc(1, sizeof(OverlayState));
    if (!st) {
        DestroyWindow(hwnd);
        return NULL;
    }
    st->hwnd = hwnd;
    st->visible = true;
    st->metric_mask = METRIC_DEFAULT;
    st->opacity = OPACITY_80;
    st->align_h = ALIGN_H_RIGHT;
    st->align_v = ALIGN_V_TOP;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);

    if (!surface_rebuild(&st->surface, query_window_dpi(hwnd), 0)) {
        DestroyWindow(hwnd);
        return NULL;
    }

    collector_init(&st->collector);
    tray_init(&st->tray, hwnd);

    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // Prime baseline deltas immediately; first timer tick supplies live rate deltas.
    tick_update(st, true);
    if (!SetTimer(hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL)) {
        DestroyWindow(hwnd);
        return NULL;
    }
    return hwnd;
}
