#include "overlay.h"
#include "collect.h"
#include "metrics.h"
#include "tray.h"
#include <stdlib.h>
#include <string.h>

#define OVERLAY_TIMER_ID 1u
#define LINE_BUF_CAP     160
#define TEXT_PAD         3

typedef UINT (WINAPI *FnGetDpiForWindow)(HWND);

typedef struct {
    HWND      hwnd;
    HDC       mem_dc;
    HBITMAP   dib;
    HBITMAP   old_bmp;
    HFONT     font;
    HFONT     old_font;
    uint32_t *pixels;
    uint8_t  *scratch;
    int       dib_w;
    int       dib_h;
    UINT      dpi;
    bool      visible;
    wchar_t   last_line[LINE_BUF_CAP];
    Collector collector;
    Tray      tray;
} OverlayState;

void composite_outlined_text(uint32_t *pixels, uint8_t *scratch,
                             int stride, int active_w, int h) {
    if (!pixels || !scratch || stride <= 0 || active_w <= 0 || h <= 0) {
        return;
    }
    if (active_w > stride) {
        active_w = stride;
    }

    for (int y = 0; y < h; ++y) {
        const uint32_t *src = pixels + y * stride;
        uint8_t *dst = scratch + y * active_w;
        for (int x = 0; x < active_w; ++x) {
            dst[x] = (uint8_t)(src[x] & 0xFFu);
        }
    }

    for (int y = 0; y < h; ++y) {
        int y0 = (y > 0) ? (y - 1) : 0;
        int y1 = (y + 1 < h) ? (y + 1) : (h - 1);
        uint32_t *row = pixels + y * stride;
        for (int x = 0; x < active_w; ++x) {
            uint32_t fg = scratch[y * active_w + x];
            if (fg == 255u) {
                row[x] = 0xFFFFFFFFu;
                continue;
            }
            int x0 = (x > 0) ? (x - 1) : 0;
            int x1 = (x + 1 < active_w) ? (x + 1) : (active_w - 1);
            uint32_t max_nb = fg;
            for (int ny = y0; ny <= y1; ++ny) {
                const uint8_t *nrow = scratch + ny * active_w;
                for (int nx = x0; nx <= x1; ++nx) {
                    if (nrow[nx] > max_nb) {
                        max_nb = nrow[nx];
                    }
                }
            }
            if (max_nb == 0u) {
                row[x] = 0u;
                continue;
            }
            uint32_t outline_a = (max_nb * 220u) >> 8;
            uint32_t out_a = fg + ((outline_a * (255u - fg) + 127u) / 255u);
            row[x] = (out_a << 24) | (fg << 16) | (fg << 8) | fg;
        }
    }
}

static UINT query_window_dpi(HWND hwnd) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        FnGetDpiForWindow fn = (FnGetDpiForWindow)(void *)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(hwnd);
            if (d >= 72u && d <= 480u) {
                return d;
            }
        }
    }
    return 96u;
}

static void release_surface(OverlayState *st) {
    if (st->mem_dc) {
        if (st->old_font) {
            SelectObject(st->mem_dc, st->old_font);
            st->old_font = NULL;
        }
        if (st->old_bmp) {
            SelectObject(st->mem_dc, st->old_bmp);
            st->old_bmp = NULL;
        }
        DeleteDC(st->mem_dc);
        st->mem_dc = NULL;
    }
    if (st->dib) {
        DeleteObject(st->dib);
        st->dib = NULL;
    }
    if (st->font) {
        DeleteObject(st->font);
        st->font = NULL;
    }
    free(st->scratch);
    st->scratch = NULL;
    st->pixels = NULL;
    st->dib_w = 0;
    st->dib_h = 0;
}

static bool rebuild_surface(OverlayState *st, UINT dpi, int min_w) {
    release_surface(st);
    st->dpi = dpi;

    int font_h = -MulDiv(9, (int)dpi, 72); // 9pt Consolas scales cleanly across 100%-200% DPI.
    st->font = CreateFontW(
        font_h, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (!st->font) {
        return false;
    }

    HDC screen = GetDC(NULL);
    st->mem_dc = CreateCompatibleDC(screen);
    if (!st->mem_dc) {
        ReleaseDC(NULL, screen);
        return false;
    }
    st->old_font = (HFONT)SelectObject(st->mem_dc, st->font);

    TEXTMETRICW tm;
    GetTextMetricsW(st->mem_dc, &tm);
    int w = MulDiv(680, (int)dpi, 96);
    if (min_w > w) {
        w = min_w;
    }
    int h = tm.tmHeight + TEXT_PAD * 2;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    st->dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, screen);
    if (!st->dib || !bits) {
        release_surface(st);
        return false;
    }

    st->scratch = (uint8_t *)malloc((size_t)w * (size_t)h);
    if (!st->scratch) {
        release_surface(st);
        return false;
    }

    st->old_bmp = (HBITMAP)SelectObject(st->mem_dc, st->dib);
    st->pixels = (uint32_t *)bits;
    st->dib_w = w;
    st->dib_h = h;
    SetBkMode(st->mem_dc, TRANSPARENT);
    SetTextColor(st->mem_dc, RGB(255, 255, 255));
    return true;
}

static void render_line(OverlayState *st, const wchar_t *text, size_t len, bool force) {
    if (!st->visible || !st->mem_dc || !st->pixels) {
        return;
    }
    if (!force && wcscmp(text, st->last_line) == 0) {
        return;
    }
    wcsncpy(st->last_line, text, LINE_BUF_CAP - 1);
    st->last_line[LINE_BUF_CAP - 1] = L'\0';

    SIZE ext = { 0, 0 };
    GetTextExtentPoint32W(st->mem_dc, text, (int)len, &ext);
    int active_w = ext.cx + TEXT_PAD * 2;
    if (active_w > st->dib_w) {
        if (!rebuild_surface(st, st->dpi, active_w + 32)) {
            return;
        }
    }

    memset(st->pixels, 0, (size_t)st->dib_w * (size_t)st->dib_h * sizeof(uint32_t));
    TextOutW(st->mem_dc, TEXT_PAD, TEXT_PAD, text, (int)len);
    composite_outlined_text(st->pixels, st->scratch, st->dib_w, active_w, st->dib_h);

    POINT zero = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT mr = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (mon && GetMonitorInfoW(mon, &mi)) {
        mr = mi.rcMonitor;
    }

    int margin_x = MulDiv(8, (int)st->dpi, 96);
    int margin_y = MulDiv(4, (int)st->dpi, 96);
    POINT pt_dst = { mr.right - active_w - margin_x, mr.top + margin_y };
    SIZE win_sz = { active_w, st->dib_h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };

    HDC screen = GetDC(NULL);
    UpdateLayeredWindow(st->hwnd, screen, &pt_dst, &win_sz,
                        st->mem_dc, &zero, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, screen);
}

static void tick_update(OverlayState *st, bool force_draw) {
    Metrics m;
    collector_sample(&st->collector, GetTickCount64(), &m);
    wchar_t line[LINE_BUF_CAP];
    size_t len = format_overlay_line(&m, line, LINE_BUF_CAP);
    render_line(st, line, len, force_draw);
}

static void toggle_visibility(OverlayState *st) {
    st->visible = !st->visible;
    if (st->visible) {
        ShowWindow(st->hwnd, SW_SHOWNA);
        SetWindowPos(st->hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetTimer(st->hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL);
        tick_update(st, true);
    } else {
        KillTimer(st->hwnd, OVERLAY_TIMER_ID);
        ShowWindow(st->hwnd, SW_HIDE);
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
                tray_show_menu(&st->tray, st->visible);
            } else if (lp == WM_LBUTTONUP) {
                toggle_visibility(st);
            }
        }
        return 0;

    case WM_COMMAND:
        if (st) {
            WORD id = LOWORD(wp);
            if (id == IDM_TRAY_TOGGLE) {
                toggle_visibility(st);
            } else if (id == IDM_TRAY_EXIT) {
                DestroyWindow(hwnd);
            }
        }
        return 0;

    case WM_DPICHANGED:
        if (st) {
            UINT dpi = HIWORD(wp);
            if (dpi >= 72u && dpi <= 480u && rebuild_surface(st, dpi, 0)) {
                render_line(st, st->last_line, wcslen(st->last_line), true);
            }
        }
        return 0;

    case WM_DISPLAYCHANGE:
        if (st && st->visible) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            render_line(st, st->last_line, wcslen(st->last_line), true);
        }
        return 0;

    case WM_DESTROY:
        if (st) {
            KillTimer(hwnd, OVERLAY_TIMER_ID);
            tray_remove(&st->tray);
            collector_shutdown(&st->collector);
            release_surface(st);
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
    RegisterClassExW(&wc);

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
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);

    if (!rebuild_surface(st, query_window_dpi(hwnd), 0)) {
        DestroyWindow(hwnd);
        return NULL;
    }

    collector_init(&st->collector);
    tray_init(&st->tray, hwnd);

    ShowWindow(hwnd, SW_SHOWNA);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // Prime baseline deltas immediately; first timer tick supplies live rate deltas.
    tick_update(st, true);
    SetTimer(hwnd, OVERLAY_TIMER_ID, OVERLAY_POLL_MS, NULL);
    return hwnd;
}
