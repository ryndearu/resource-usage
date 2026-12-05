#include "surface.h"
#include "text_alpha.h"
#include <string.h>

#define TEXT_PAD      3
#define MAX_SURFACE_H 512

void surface_refresh_work_area(OverlaySurface *sf) {
    POINT zero = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        // rcWork matches rcMonitor on top/sides while keeping Bottom alignment above the taskbar.
        sf->work_area = mi.rcWork;
    } else {
        sf->work_area.left = 0;
        sf->work_area.top = 0;
        sf->work_area.right = GetSystemMetrics(SM_CXSCREEN);
        sf->work_area.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
}

void surface_hide(OverlaySurface *sf, HWND hwnd) {
    if (sf->shown) {
        ShowWindow(hwnd, SW_HIDE);
        sf->shown = false;
    }
}

void surface_release(OverlaySurface *sf) {
    if (sf->mem_dc) {
        if (sf->old_font) {
            SelectObject(sf->mem_dc, sf->old_font);
            sf->old_font = NULL;
        }
        if (sf->old_bmp) {
            SelectObject(sf->mem_dc, sf->old_bmp);
            sf->old_bmp = NULL;
        }
        DeleteDC(sf->mem_dc);
        sf->mem_dc = NULL;
    }
    if (sf->dib) {
        DeleteObject(sf->dib);
        sf->dib = NULL;
    }
    if (sf->font) {
        DeleteObject(sf->font);
        sf->font = NULL;
    }
    sf->pixels = NULL;
    sf->dib_w = 0;
    sf->dib_h = 0;
    sf->active_w = 0;
}

bool surface_rebuild(OverlaySurface *sf, UINT dpi, int min_w) {
    surface_release(sf);
    sf->dpi = dpi;
    sf->margin_x = MulDiv(8, (int)dpi, 96);
    sf->margin_y = MulDiv(4, (int)dpi, 96);
    surface_refresh_work_area(sf);

    HDC screen = NULL;
    // Native 12px Consolas Regular (FW_NORMAL avoids faux-bold smearing) with ClearType-to-luma.
    int font_h = -MulDiv(12, (int)dpi, 96);
    sf->font = CreateFontW(
        font_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_NATURAL_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    if (!sf->font) {
        goto fail;
    }

    screen = GetDC(NULL);
    if (!screen) {
        goto fail;
    }
    sf->mem_dc = CreateCompatibleDC(screen);
    if (!sf->mem_dc) {
        goto fail;
    }
    HGDIOBJ prev_font = SelectObject(sf->mem_dc, sf->font);
    if (!prev_font || prev_font == HGDI_ERROR) {
        goto fail;
    }
    sf->old_font = (HFONT)prev_font;

    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    if (!GetTextMetricsW(sf->mem_dc, &tm) || tm.tmHeight <= 0) {
        goto fail;
    }

    int w = MulDiv(480, (int)dpi, 96);
    if (min_w > w) {
        w = min_w;
    }
    int h = tm.tmHeight + TEXT_PAD * 2;
    if (w <= 0 || h <= 0 || w > MAX_SURFACE_W || h > MAX_SURFACE_H ||
        (size_t)w > SIZE_MAX / (size_t)h / sizeof(uint32_t)) {
        goto fail;
    }

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    sf->dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, screen);
    screen = NULL;
    if (!sf->dib || !bits) {
        goto fail;
    }

    HGDIOBJ prev_bmp = SelectObject(sf->mem_dc, sf->dib);
    if (!prev_bmp || prev_bmp == HGDI_ERROR) {
        goto fail;
    }
    sf->old_bmp = (HBITMAP)prev_bmp;
    sf->pixels = (uint32_t *)bits;
    sf->dib_w = w;
    sf->dib_h = h;
    if (SetBkMode(sf->mem_dc, TRANSPARENT) == 0 ||
        SetTextColor(sf->mem_dc, RGB(255, 255, 255)) == CLR_INVALID) {
        goto fail;
    }
    return true;

fail:
    if (screen) {
        ReleaseDC(NULL, screen);
    }
    surface_release(sf);
    return false;
}

static void surface_commit(OverlaySurface *sf, HWND hwnd,
                           uint8_t alpha, AlignH align_h, AlignV align_v,
                           bool upload_pixels) {
    if (sf->active_w <= 0 || sf->dib_h <= 0) {
        return;
    }
    OverlayPos pos = calc_overlay_pos(
        sf->work_area.left, sf->work_area.top,
        sf->work_area.right, sf->work_area.bottom,
        sf->active_w, sf->dib_h, sf->margin_x, sf->margin_y, align_h, align_v);
    POINT pt_dst = { pos.x, pos.y };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };

    bool was_shown = sf->shown;
    if (!was_shown) {
        ShowWindow(hwnd, SW_SHOWNA);
        sf->shown = true;
    }
    if (upload_pixels || !was_shown) {
        POINT zero = { 0, 0 };
        SIZE win_sz = { sf->active_w, sf->dib_h };
        UpdateLayeredWindow(hwnd, NULL, &pt_dst, &win_sz,
                            sf->mem_dc, &zero, 0, &bf, ULW_ALPHA);
    } else {
        // Move/opacity-only update skips GDI redraw and DWM bitmap upload.
        UpdateLayeredWindow(hwnd, NULL, &pt_dst, NULL,
                            NULL, NULL, 0, &bf, ULW_ALPHA);
    }
}

void surface_reposition(OverlaySurface *sf, HWND hwnd,
                        uint8_t alpha, AlignH align_h, AlignV align_v) {
    surface_commit(sf, hwnd, alpha, align_h, align_v, false);
}

void surface_present(OverlaySurface *sf, HWND hwnd,
                     const wchar_t *text, size_t len,
                     uint8_t alpha, AlignH align_h, AlignV align_v) {
    if (!sf->mem_dc || !sf->pixels || len == 0) {
        return;
    }

    SIZE ext = { 0, 0 };
    if (!GetTextExtentPoint32W(sf->mem_dc, text, (int)len, &ext) || ext.cx <= 0) {
        return;
    }
    int active_w = ext.cx + TEXT_PAD * 2;
    if (active_w > MAX_SURFACE_W) {
        active_w = MAX_SURFACE_W;
    }
    if (active_w > sf->dib_w) {
        int grow_w = (active_w <= MAX_SURFACE_W - 32) ? (active_w + 32) : MAX_SURFACE_W;
        if (!surface_rebuild(sf, sf->dpi, grow_w)) {
            return;
        }
    }

    // Only zero the active_w region read by composite_outlined_text and UpdateLayeredWindow.
    size_t row_bytes = (size_t)active_w * sizeof(uint32_t);
    for (int y = 0; y < sf->dib_h; ++y) {
        memset(sf->pixels + (size_t)y * (size_t)sf->dib_w, 0, row_bytes);
    }
    if (!TextOutW(sf->mem_dc, TEXT_PAD, TEXT_PAD, text, (int)len)) {
        return;
    }
    composite_outlined_text(sf->pixels, sf->row_buf, sf->dib_w, active_w, sf->dib_h);
    sf->active_w = active_w;
    surface_commit(sf, hwnd, alpha, align_h, align_v, true);
}
