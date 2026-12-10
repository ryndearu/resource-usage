#include "collect.h"
#include <shellapi.h>
#include <string.h>

#define OVERLAY_POLL_MS  2000u
#define OVERLAY_ALPHA    204u // Permanent 80% opacity.
#define OVERLAY_TIMER_ID 1u
#define WM_TRAYICON      (WM_APP + 1)
#define IDM_TRAY_TOGGLE  1001
#define IDM_TRAY_EXIT    1002
#define LINE_BUF_CAP     96
#define TEXT_PAD         3
#define MAX_SURFACE_W    2560
#define MAX_SURFACE_H    512

typedef struct {
    HDC       mem_dc;
    HBITMAP   dib, old_bmp;
    HFONT     font, old_font;
    uint32_t *pixels;
    int       dib_w, dib_h;
    UINT      dpi;
    RECT      work_area;
    bool      shown;
    uint8_t   row_buf[MAX_SURFACE_W];
} OverlaySurface;

typedef struct {
    HWND           hwnd;
    OverlaySurface sf;
    UINT           taskbar_msg;
    bool           visible, tray_added;
    size_t         last_len;
    wchar_t        last_line[LINE_BUF_CAP];
    Collector      collector;
} OverlayState;

static int scale_dpi(int px, UINT dpi) {
    return (int)(((int64_t)px * (int64_t)dpi + 48) / 96);
}

static bool tray_icon_op(HWND hwnd, DWORD msg) {
    static const char k_tip[] = "Resource Usage";
    NOTIFYICONDATAA nid = { .cbSize = sizeof(nid), .hWnd = hwnd, .uID = 1u };
    _Static_assert(sizeof(k_tip) <= sizeof(nid.szTip), "tray tip exceeds szTip buffer");
    if (msg == NIM_ADD) {
        HICON icon = LoadIconA(NULL, (LPCSTR)IDI_APPLICATION);
        nid.uFlags = NIF_MESSAGE | NIF_TIP | (icon ? NIF_ICON : 0u);
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = icon;
        memcpy(nid.szTip, k_tip, sizeof(k_tip));
    }
    return Shell_NotifyIconA(msg, &nid) != FALSE;
}

static void tray_show_menu(const OverlayState *st) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    bool built = AppendMenuA(menu, MF_STRING, IDM_TRAY_TOGGLE,
                             st->visible ? "Hide Overlay" : "Show Overlay") &&
                 AppendMenuA(menu, MF_SEPARATOR, 0, NULL) &&
                 AppendMenuA(menu, MF_STRING, IDM_TRAY_EXIT, "Exit");

    POINT pt = { 0, 0 };
    if (built && GetCursorPos(&pt)) {
        // Required by Win32 shell so clicking outside dismisses the tray popup menu.
        SetForegroundWindow(st->hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN,
                       pt.x, pt.y, 0, st->hwnd, NULL);
        PostMessageA(st->hwnd, WM_NULL, 0, 0);
    }
    DestroyMenu(menu);
}

static void refresh_work_area(OverlaySurface *sf) {
    POINT zero = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { .cbSize = sizeof(mi) };
    if (mon && GetMonitorInfoA(mon, &mi)) sf->work_area = mi.rcWork;
}

static void surface_release(OverlaySurface *sf) {
    if (sf->mem_dc) {
        if (sf->old_font) SelectObject(sf->mem_dc, sf->old_font);
        if (sf->old_bmp)  SelectObject(sf->mem_dc, sf->old_bmp);
        DeleteDC(sf->mem_dc);
    }
    if (sf->dib)  DeleteObject(sf->dib);
    if (sf->font) DeleteObject(sf->font);
    sf->mem_dc = NULL;
    sf->dib = sf->old_bmp = NULL;
    sf->font = sf->old_font = NULL;
    sf->pixels = NULL;
    sf->dib_w = sf->dib_h = 0;
    sf->dpi = 0u;
}

static bool surface_rebuild(OverlaySurface *sf, UINT dpi, int min_w) {
    surface_release(sf);
    sf->dpi = dpi;
    HDC screen = GetDC(NULL);
    // Native 12px Consolas Regular (FW_NORMAL avoids faux-bold smearing) with ClearType-to-luma.
    sf->font = CreateFontA(-scale_dpi(12, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_NATURAL_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
    HGDIOBJ prev = (screen && sf->font && (sf->mem_dc = CreateCompatibleDC(screen)))
                       ? SelectObject(sf->mem_dc, sf->font)
                       : NULL;
    if (!prev || prev == HGDI_ERROR) goto fail;
    sf->old_font = (HFONT)prev;

    TEXTMETRICA tm = { 0 };
    if (!GetTextMetricsA(sf->mem_dc, &tm) || tm.tmHeight <= 0) goto fail;

    int w = scale_dpi(420, dpi);
    if (min_w > w) w = min_w;
    int h = tm.tmHeight + TEXT_PAD * 2;
    if (w <= 0 || h <= 0 || w > MAX_SURFACE_W || h > MAX_SURFACE_H ||
        (size_t)w > SIZE_MAX / (size_t)h / sizeof(uint32_t)) {
        goto fail;
    }

    BITMAPINFO bmi = { .bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER),
        .biWidth = w,
        .biHeight = -h, // top-down BGRA
        .biPlanes = 1,
        .biBitCount = 32,
        .biCompression = BI_RGB,
    } };
    void *bits = NULL;
    sf->dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, screen);
    screen = NULL;
    if (!sf->dib || !bits) goto fail;

    prev = SelectObject(sf->mem_dc, sf->dib);
    if (!prev || prev == HGDI_ERROR) goto fail;
    sf->old_bmp = (HBITMAP)prev;
    sf->pixels = (uint32_t *)bits;
    sf->dib_w = w;
    sf->dib_h = h;
    if (SetBkMode(sf->mem_dc, TRANSPARENT) == 0 ||
        SetTextColor(sf->mem_dc, RGB(255, 255, 255)) == CLR_INVALID) {
        goto fail;
    }
    return true;

fail:
    if (screen) ReleaseDC(NULL, screen);
    surface_release(sf);
    return false;
}

static void render_line(OverlayState *st, const wchar_t *text, size_t len, bool force) {
    if (!st->visible) return;
    size_t n = (len < LINE_BUF_CAP - 1) ? len : (LINE_BUF_CAP - 1);
    if (n == 0) return;
    if (!force && n == st->last_len) {
        size_t i = 0;
        while (i < n && text[i] == st->last_line[i]) ++i;
        if (i == n) return;
    }

    OverlaySurface *sf = &st->sf;
    SIZE ext = { 0, 0 };
    if (!sf->mem_dc || !sf->pixels ||
        !GetTextExtentPoint32W(sf->mem_dc, text, (int)n, &ext) || ext.cx <= 0) {
        return;
    }
    int aw = ext.cx + TEXT_PAD * 2;
    if (aw > MAX_SURFACE_W) aw = MAX_SURFACE_W;
    if (aw > sf->dib_w) {
        int grow_w = (aw <= MAX_SURFACE_W - 32) ? (aw + 32) : MAX_SURFACE_W;
        if (!surface_rebuild(sf, sf->dpi, grow_w)) return;
    }

    for (int y = 0; y < sf->dib_h; ++y) {
        memset(sf->pixels + (size_t)y * (size_t)sf->dib_w, 0, (size_t)aw * sizeof(uint32_t));
    }
    if (!TextOutW(sf->mem_dc, TEXT_PAD, TEXT_PAD, text, (int)n)) return;
    composite_outlined_text(sf->pixels, sf->row_buf, sf->dib_w, aw, sf->dib_h);

    POINT zero = { 0, 0 };
    POINT dst = {
        calc_top_center_x(sf->work_area.left, sf->work_area.right, aw),
        sf->work_area.top + scale_dpi(4, sf->dpi),
    };
    SIZE sz = { aw, sf->dib_h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, OVERLAY_ALPHA, AC_SRC_ALPHA };
    if (!sf->shown) {
        ShowWindow(st->hwnd, SW_SHOWNA);
        sf->shown = true;
    }
    if (!UpdateLayeredWindow(st->hwnd, NULL, &dst, &sz, sf->mem_dc, &zero, 0, &bf, ULW_ALPHA)) {
        return;
    }
    if (text != st->last_line) {
        memcpy(st->last_line, text, n * sizeof(wchar_t));
        st->last_line[n] = L'\0';
        st->last_len = n;
    }
}

static void tick_update(OverlayState *st, bool force_draw) {
    Metrics m;
    wchar_t line[LINE_BUF_CAP];
    collector_sample(&st->collector, &m);
    size_t len = format_overlay_line(&m, line, LINE_BUF_CAP);
    render_line(st, line, len, force_draw);
}

static void handle_command(OverlayState *st, WORD id) {
    if (id == IDM_TRAY_EXIT) {
        DestroyWindow(st->hwnd);
        return;
    }
    if (id != IDM_TRAY_TOGGLE) return;

    st->visible = !st->visible;
    if (st->visible) {
        SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (!SetTimer(st->hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL)) {
            st->visible = false;
            st->sf.shown = false;
            ShowWindow(st->hwnd, SW_HIDE);
            return;
        }
        tick_update(st, true);
    } else {
        KillTimer(st->hwnd, OVERLAY_TIMER_ID);
        st->sf.shown = false;
        ShowWindow(st->hwnd, SW_HIDE);
    }
}

static LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OverlayState *st = (OverlayState *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
    if (st && st->taskbar_msg && msg == st->taskbar_msg) {
        st->tray_added = tray_icon_op(hwnd, NIM_ADD);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (st && wp == OVERLAY_TIMER_ID) tick_update(st, false);
        return 0;
    case WM_TRAYICON:
        if (st && lp == WM_RBUTTONUP) tray_show_menu(st);
        return 0;
    case WM_COMMAND:
        if (st) handle_command(st, LOWORD(wp));
        return 0;
    case WM_DPICHANGED:
        if (st && HIWORD(wp) >= 72u && HIWORD(wp) <= 480u &&
            surface_rebuild(&st->sf, HIWORD(wp), 0)) {
            render_line(st, st->last_line, st->last_len, true);
        }
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (st && (msg == WM_DISPLAYCHANGE || wp == SPI_SETWORKAREA)) {
            refresh_work_area(&st->sf);
            if (st->visible) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                if (st->last_len > 0) render_line(st, st->last_line, st->last_len, true);
            }
        }
        return 0;
    case WM_DESTROY:
        if (st) {
            KillTimer(hwnd, OVERLAY_TIMER_ID);
            if (st->tray_added) (void)tray_icon_op(hwnd, NIM_DELETE);
            collector_shutdown(&st->collector);
            surface_release(&st->sf);
            SetWindowLongPtrA(hwnd, GWLP_USERDATA, 0);
            HANDLE heap = GetProcessHeap();
            if (heap) HeapFree(heap, 0, st);
        }
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
}

int app_main(HINSTANCE inst) {
    HANDLE mutex = CreateMutexA(NULL, TRUE, "Local\\RU");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static const char k_class[] = "RU";
    WNDCLASSEXA wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = k_class;
    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    HWND hwnd = (RegisterClassExA(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS)
                    ? CreateWindowExA(ex, k_class, "Resource Usage", WS_POPUP,
                                      0, 0, 1, 1, NULL, NULL, inst, NULL)
                    : NULL;

    HANDLE heap = hwnd ? GetProcessHeap() : NULL;
    OverlayState *st = heap
                           ? (OverlayState *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(OverlayState))
                           : NULL;
    if (!st) {
        if (hwnd) DestroyWindow(hwnd);
        CloseHandle(mutex);
        return 1;
    }

    st->hwnd = hwnd;
    st->visible = true;
    SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)st);

    UINT dpi = GetDpiForWindow(hwnd);
    refresh_work_area(&st->sf);
    bool ok = surface_rebuild(&st->sf, (dpi >= 72u && dpi <= 480u) ? dpi : 96u, 0);
    if (ok) {
        collector_init(&st->collector);
        st->taskbar_msg = RegisterWindowMessageA("TaskbarCreated");
        st->tray_added = tray_icon_op(hwnd, NIM_ADD);
        tick_update(st, true);
        ok = SetTimer(hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL) != 0;
    }
    if (!ok) {
        DestroyWindow(hwnd);
        CloseHandle(mutex);
        return 1;
    }
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG msg;
    BOOL ret;
    while ((ret = GetMessageA(&msg, NULL, 0, 0)) > 0) DispatchMessageA(&msg);
    CloseHandle(mutex);
    return (ret == -1) ? 1 : (int)msg.wParam;
}
