#include "overlay.h"
#include "collect.h"
#include "config.h"
#include "metrics.h"
#include "surface.h"
#include "tray.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define OVERLAY_TIMER_ID           1u
#define OVERLAY_TIMER_TOLERANCE_MS 250u
#define LINE_BUF_CAP               160

typedef struct {
    HWND           hwnd;
    OverlaySurface surface;
    bool           visible;
    OverlayConfig  cfg;
    wchar_t        config_path[MAX_PATH];
    size_t         last_len;
    wchar_t        last_line[LINE_BUF_CAP];
    Collector      collector;
    Tray           tray;
} OverlayState;

static void render_line(OverlayState *st, const wchar_t *text, size_t len, bool force) {
    if (!st->visible) {
        return;
    }
    size_t n = (len < LINE_BUF_CAP - 1) ? len : (LINE_BUF_CAP - 1);
    if (n == 0) {
        st->last_len = 0;
        st->last_line[0] = L'\0';
        surface_hide(&st->surface, st->hwnd);
        return;
    }

    size_t c0 = 0;
    size_t c1 = n;
    bool full = force || n != st->last_len;
    if (!full) {
        while (c0 < n && text[c0] == st->last_line[c0]) {
            ++c0;
        }
        if (c0 == n) {
            return;
        }
        while (c1 > c0 && text[c1 - 1] == st->last_line[c1 - 1]) {
            --c1;
        }
        memcpy(st->last_line + c0, text + c0, (c1 - c0) * sizeof(wchar_t));
    } else if (text != st->last_line) {
        memcpy(st->last_line, text, n * sizeof(wchar_t));
        st->last_line[n] = L'\0';
        st->last_len = n;
    }

    surface_present(&st->surface, st->hwnd, st->last_line, st->last_len,
                    c0, c1, full,
                    opacity_step_to_alpha(st->cfg.opacity), st->cfg.align_h, st->cfg.align_v);
}

static void tick_update(OverlayState *st, bool force_draw) {
    Metrics m;
    uint64_t now_ms = (st->cfg.metric_mask & METRIC_NET) ? GetTickCount64() : 0u;
    collector_sample(&st->collector, now_ms, st->cfg.metric_mask, &m);
    wchar_t line[LINE_BUF_CAP];
    size_t len = format_overlay_line(&m, st->cfg.metric_mask, line, LINE_BUF_CAP);
    render_line(st, line, len, force_draw);
}

static void toggle_visibility(OverlayState *st) {
    st->visible = !st->visible;
    if (st->visible) {
        SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (!SetCoalescableTimer(st->hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS,
                                 NULL, OVERLAY_TIMER_TOLERANCE_MS)) {
            st->visible = false;
            surface_hide(&st->surface, st->hwnd);
            return;
        }
        tick_update(st, true);
    } else {
        KillTimer(st->hwnd, OVERLAY_TIMER_ID);
        surface_hide(&st->surface, st->hwnd);
    }
}

static void handle_command(OverlayState *st, WORD id) {
    _Static_assert(IDM_METRIC_GPU == IDM_METRIC_CPU + 1 &&
                   IDM_METRIC_RAM == IDM_METRIC_CPU + 2 &&
                   IDM_METRIC_VRAM == IDM_METRIC_CPU + 3 &&
                   IDM_METRIC_NET == IDM_METRIC_CPU + 4 &&
                   IDM_METRIC_BAT == IDM_METRIC_CPU + 5,
                   "metric menu IDs must be contiguous");

    if (id == IDM_TRAY_TOGGLE) {
        toggle_visibility(st);
        return;
    }
    if (id == IDM_TRAY_EXIT) {
        DestroyWindow(st->hwnd);
        return;
    }
    if (id >= IDM_METRIC_CPU && id <= IDM_METRIC_BAT) {
        st->cfg.metric_mask ^= 1u << (id - IDM_METRIC_CPU);
        config_save(st->config_path, &st->cfg);
        if (st->visible) {
            tick_update(st, true);
        } else if ((st->cfg.metric_mask & METRIC_NET) == 0) {
            net_collect_shutdown(&st->collector.net);
        }
        return;
    }
    if (id >= IDM_OPACITY_70 && id <= IDM_OPACITY_100) {
        st->cfg.opacity = (OpacityStep)(id - IDM_OPACITY_70);
    } else if (id >= IDM_ALIGN_TOP && id <= IDM_ALIGN_BOTTOM) {
        st->cfg.align_v = (AlignV)(id - IDM_ALIGN_TOP);
    } else if (id >= IDM_ALIGN_LEFT && id <= IDM_ALIGN_RIGHT) {
        st->cfg.align_h = (AlignH)(id - IDM_ALIGN_LEFT);
    } else {
        return;
    }
    config_save(st->config_path, &st->cfg);
    if (st->visible && st->last_len > 0) {
        surface_reposition(&st->surface, st->hwnd,
                           opacity_step_to_alpha(st->cfg.opacity),
                           st->cfg.align_h, st->cfg.align_v);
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
        if (st && lp == WM_RBUTTONUP) {
            tray_show_menu(&st->tray, st->visible, st->cfg.metric_mask,
                           st->cfg.opacity, st->cfg.align_h, st->cfg.align_v);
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
            surface_refresh_work_area(&st->surface);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (st->last_len > 0) {
                surface_reposition(&st->surface, st->hwnd,
                                   opacity_step_to_alpha(st->cfg.opacity),
                                   st->cfg.align_h, st->cfg.align_v);
            }
        }
        return 0;

    case WM_DESTROY:
        if (st) {
            KillTimer(hwnd, OVERLAY_TIMER_ID);
            tray_remove(&st->tray);
            collector_shutdown(&st->collector);
            surface_release(&st->surface);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            HANDLE heap = GetProcessHeap();
            if (heap) {
                HeapFree(heap, 0, st);
            }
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

    HANDLE heap = GetProcessHeap();
    OverlayState *st = heap
                           ? (OverlayState *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(OverlayState))
                           : NULL;
    if (!st) {
        DestroyWindow(hwnd);
        return NULL;
    }
    st->hwnd = hwnd;
    st->visible = true;
    config_init_path(st->config_path, MAX_PATH);
    config_load(st->config_path, &st->cfg);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);

    UINT dpi = GetDpiForWindow(hwnd);
    if (!surface_rebuild(&st->surface, (dpi >= 72u && dpi <= 480u) ? dpi : 96u, 0)) {
        DestroyWindow(hwnd);
        return NULL;
    }

    collector_init(&st->collector);
    tray_init(&st->tray, hwnd);

    // Prime baseline deltas immediately; coalesced 250ms tolerance lets the OS batch wakeups.
    tick_update(st, true);
    if (!SetCoalescableTimer(hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS,
                             NULL, OVERLAY_TIMER_TOLERANCE_MS)) {
        DestroyWindow(hwnd);
        return NULL;
    }
    return hwnd;
}
