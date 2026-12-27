#include "collect.h"
#include <shellapi.h>
#include <string.h>

#define OVERLAY_POLL_MS       2000u
#define OVERLAY_TIMER_ID      1u
#define WM_TRAYICON           (WM_APP + 1)
#define IDM_TRAY_TOGGLE       1001
#define IDM_TRAY_EXIT         1002
#define LINE_BUF_CAP          96
#define OVERLAY_DPI_DEFAULT   96u
#define OVERLAY_DPI_MIN       72u
#define OVERLAY_DPI_MAX       480u
#define MAX_SURFACE_W         2560
#define MAX_SURFACE_H         512
#define OVERLAY_ALPHA         204u // Permanent 80% opacity.
#define OVERLAY_TOP_MARGIN_PX 4
#define OVERLAY_FONT_PX       12
#define OVERLAY_INIT_WIDTH_PX 420
#define OVERLAY_GROW_PAD_PX   32
#define TEXT_PAD              3

typedef struct {
    HDC       mem_dc;
    HBITMAP   dib;
    HBITMAP   old_bmp;
    HFONT     font;
    HFONT     old_font;
    uint32_t *pixels;
    int       dib_w;
    int       dib_h;
    UINT      dpi;
    RECT      work_area;
    bool      shown;
    uint8_t   row_buf[MAX_SURFACE_W];
} OverlaySurface;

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

static int min_int(int a, int b) {
    if (a < b) {
        return a;
    }
    return b;
}

static int max_int(int a, int b) {
    if (a > b) {
        return a;
    }
    return b;
}

static int scale_dpi(int px, UINT dpi) {
    return (int)(((int64_t)px * (int64_t)dpi + 48) / 96);
}

static bool is_valid_dpi(UINT dpi) {
    return dpi >= OVERLAY_DPI_MIN && dpi <= OVERLAY_DPI_MAX;
}

static void surface_refresh_work_area(OverlaySurface *surface) {
    POINT origin = { 0, 0 };
    HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info = { .cbSize = sizeof(info) };
    if (monitor != NULL && GetMonitorInfoA(monitor, &info)) {
        surface->work_area = info.rcWork;
    }
}

static void surface_release(OverlaySurface *surface) {
    if (surface->mem_dc != NULL) {
        if (surface->old_font != NULL) {
            SelectObject(surface->mem_dc, surface->old_font);
        }
        if (surface->old_bmp != NULL) {
            SelectObject(surface->mem_dc, surface->old_bmp);
        }
        DeleteDC(surface->mem_dc);
    }
    if (surface->dib != NULL) {
        DeleteObject(surface->dib);
    }
    if (surface->font != NULL) {
        DeleteObject(surface->font);
    }

    RECT work_area = surface->work_area;
    bool shown = surface->shown;
    memset(surface, 0, sizeof(*surface));
    surface->work_area = work_area;
    surface->shown = shown;
}

static bool surface_rebuild(OverlaySurface *surface, UINT dpi, int min_width) {
    surface_release(surface);
    surface->dpi = dpi;

    HDC screen = GetDC(NULL);
    if (!screen) {
        goto fail;
    }

    // Native 12px Consolas Regular (FW_NORMAL avoids faux-bold smearing) with ClearType-to-luma.
    surface->font = CreateFontA(-scale_dpi(OVERLAY_FONT_PX, dpi), 0, 0, 0, FW_NORMAL,
                                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY,
                                FIXED_PITCH | FF_MODERN, "Consolas");
    if (!surface->font) {
        goto fail;
    }

    surface->mem_dc = CreateCompatibleDC(screen);
    if (!surface->mem_dc) {
        goto fail;
    }

    HGDIOBJ prev_font = SelectObject(surface->mem_dc, surface->font);
    if (!prev_font || prev_font == HGDI_ERROR) {
        goto fail;
    }
    surface->old_font = (HFONT)prev_font;

    TEXTMETRICA metrics = { 0 };
    if (!GetTextMetricsA(surface->mem_dc, &metrics) || metrics.tmHeight <= 0) {
        goto fail;
    }

    int width = max_int(scale_dpi(OVERLAY_INIT_WIDTH_PX, dpi), min_width);
    int height = metrics.tmHeight + TEXT_PAD * 2;
    if (width <= 0 || height <= 0 || width > MAX_SURFACE_W || height > MAX_SURFACE_H ||
        (size_t)width > SIZE_MAX / (size_t)height / sizeof(uint32_t)) {
        goto fail;
    }

    BITMAPINFO bmi = {
        .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biWidth = width, .biHeight = -height,
            .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
        },
    };
    void *bits = NULL;
    surface->dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, screen);
    screen = NULL;
    if (!surface->dib || !bits) {
        goto fail;
    }

    HGDIOBJ prev_bmp = SelectObject(surface->mem_dc, surface->dib);
    if (!prev_bmp || prev_bmp == HGDI_ERROR) {
        goto fail;
    }
    surface->old_bmp = (HBITMAP)prev_bmp;
    surface->pixels = (uint32_t *)bits;
    surface->dib_w = width;
    surface->dib_h = height;

    if (SetBkMode(surface->mem_dc, TRANSPARENT) == 0 ||
        SetTextColor(surface->mem_dc, RGB(255, 255, 255)) == CLR_INVALID) {
        goto fail;
    }
    return true;

fail:
    if (screen != NULL) {
        ReleaseDC(NULL, screen);
    }
    surface_release(surface);
    return false;
}

static bool surface_present(OverlaySurface *surface, HWND hwnd, const wchar_t *text, size_t len) {
    if (!surface->mem_dc || !surface->pixels) {
        return false;
    }

    SIZE text_extent = { 0, 0 };
    if (!GetTextExtentPoint32W(surface->mem_dc, text, (int)len, &text_extent) ||
        text_extent.cx <= 0) {
        return false;
    }

    int active_w = min_int(text_extent.cx + TEXT_PAD * 2, MAX_SURFACE_W);
    if (active_w > surface->dib_w) {
        int grow_w = min_int(active_w + OVERLAY_GROW_PAD_PX, MAX_SURFACE_W);
        if (!surface_rebuild(surface, surface->dpi, grow_w)) {
            return false;
        }
    }

    for (int y = 0; y < surface->dib_h; ++y) {
        uint32_t *row = surface->pixels + (size_t)y * (size_t)surface->dib_w;
        memset(row, 0, (size_t)active_w * sizeof(uint32_t));
    }
    if (!TextOutW(surface->mem_dc, TEXT_PAD, TEXT_PAD, text, (int)len)) {
        return false;
    }
    composite_outlined_text(surface->pixels, surface->row_buf,
                            surface->dib_w, active_w, surface->dib_h);

    POINT src_origin = { 0, 0 };
    POINT dst_pos = {
        calc_top_center_x(surface->work_area.left, surface->work_area.right, active_w),
        surface->work_area.top + scale_dpi(OVERLAY_TOP_MARGIN_PX, surface->dpi),
    };
    SIZE win_size = { active_w, surface->dib_h };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, OVERLAY_ALPHA, AC_SRC_ALPHA };

    if (!surface->shown) {
        ShowWindow(hwnd, SW_SHOWNA);
        surface->shown = true;
    }
    return UpdateLayeredWindow(hwnd, NULL, &dst_pos, &win_size,
                               surface->mem_dc, &src_origin, 0, &blend, ULW_ALPHA) != FALSE;
}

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
    NOTIFYICONDATAA nid = { .cbSize = sizeof(nid), .hWnd = hwnd, .uID = 1u };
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
    if (!state) {
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
    if (state->taskbar_msg != 0u && msg == state->taskbar_msg) {
        state->tray_added = tray_icon_op(hwnd, NIM_ADD);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wp == OVERLAY_TIMER_ID) {
            tick_update(state, false);
        }
        return 0;
    case WM_TRAYICON:
        if (lp == WM_RBUTTONUP) {
            tray_show_menu(state);
        }
        return 0;
    case WM_COMMAND:
        handle_command(state, LOWORD(wp));
        return 0;
    case WM_DPICHANGED: {
        UINT new_dpi = HIWORD(wp);
        if (is_valid_dpi(new_dpi) && surface_rebuild(&state->surface, new_dpi, 0)) {
            render_line(state, state->last_line, state->last_len, true);
        }
        return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (msg == WM_DISPLAYCHANGE || wp == SPI_SETWORKAREA) {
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
    case WM_DESTROY: {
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
        PostQuitMessage(0);
        return 0;
    }
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

static HWND create_overlay_window(HINSTANCE inst) {
    static const char k_class[] = "RU";
    WNDCLASSEXA wc = {
        .cbSize = sizeof(wc),
        .lpfnWndProc = overlay_wndproc,
        .hInstance = inst,
        .lpszClassName = k_class,
    };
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
