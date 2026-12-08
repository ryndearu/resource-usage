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
        if (sf->old_font) SelectObject(sf->mem_dc, sf->old_font);
        if (sf->old_bmp)  SelectObject(sf->mem_dc, sf->old_bmp);
        DeleteDC(sf->mem_dc);
    }
    if (sf->dib)  DeleteObject(sf->dib);
    if (sf->font) DeleteObject(sf->font);
    sf->mem_dc = NULL;
    sf->old_font = NULL;
    sf->old_bmp = NULL;
    sf->dib = NULL;
    sf->font = NULL;
    sf->pixels = NULL;
    sf->dib_w = 0;
    sf->dib_h = 0;
    sf->active_w = 0;
    sf->mono_w = 0;
}

bool surface_rebuild(OverlaySurface *sf, UINT dpi, int min_w) {
    surface_release(sf);
    sf->dpi = dpi;
    sf->margin_x = MulDiv(8, (int)dpi, 96);
    sf->margin_y = MulDiv(4, (int)dpi, 96);
    surface_refresh_work_area(sf);

    HDC screen = GetDC(NULL);
    // Native 12px Consolas Regular (FW_NORMAL avoids faux-bold smearing) with ClearType-to-luma.
    sf->font = CreateFontW(
        -MulDiv(12, (int)dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_NATURAL_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    HGDIOBJ prev = (screen && sf->font && (sf->mem_dc = CreateCompatibleDC(screen)))
                       ? SelectObject(sf->mem_dc, sf->font)
                       : NULL;
    if (!prev || prev == HGDI_ERROR) goto fail;
    sf->old_font = (HFONT)prev;

    TEXTMETRICW tm;
    memset(&tm, 0, sizeof(tm));
    if (!GetTextMetricsW(sf->mem_dc, &tm) || tm.tmHeight <= 0) goto fail;

    int w = MulDiv(480, (int)dpi, 96);
    if (min_w > w) w = min_w;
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

    // Verify all rendered glyph classes share fixed monospace advance before enabling dirty-span redraws.
    static const wchar_t k_probe[4] = { L'0', 0x00B0, 0x2193, 0x2191 };
    int mono = (tm.tmAveCharWidth >= 5) ? tm.tmAveCharWidth : 0;
    for (size_t i = 0; mono > 0 && i < 4; ++i) {
        SIZE ext = { 0, 0 };
        if (!GetTextExtentPoint32W(sf->mem_dc, &k_probe[i], 1, &ext) || ext.cx != mono) mono = 0;
    }
    sf->mono_w = mono;
    return true;

fail:
    if (screen) ReleaseDC(NULL, screen);
    surface_release(sf);
    return false;
}

static void surface_commit(OverlaySurface *sf, HWND hwnd,
                           uint8_t alpha, AlignH align_h, AlignV align_v,
                           bool upload_pixels, const RECT *dirty) {
    if (sf->active_w <= 0 || sf->dib_h <= 0) return;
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
    POINT zero = { 0, 0 };
    SIZE win_sz = { sf->active_w, sf->dib_h };
    UPDATELAYEREDWINDOWINFO info;
    memset(&info, 0, sizeof(info));
    info.cbSize = sizeof(info);
    info.pptDst = &pt_dst;
    info.pblend = &bf;
    info.dwFlags = ULW_ALPHA;
    if (upload_pixels || !was_shown) {
        info.psize = &win_sz;
        info.hdcSrc = sf->mem_dc;
        info.pptSrc = &zero;
        info.prcDirty = was_shown ? dirty : NULL;
    }
    UpdateLayeredWindowIndirect(hwnd, &info);
}

void surface_reposition(OverlaySurface *sf, HWND hwnd,
                        uint8_t alpha, AlignH align_h, AlignV align_v) {
    surface_commit(sf, hwnd, alpha, align_h, align_v, false, NULL);
}

void surface_present(OverlaySurface *sf, HWND hwnd,
                     const wchar_t *text, size_t len,
                     size_t diff_c0, size_t diff_c1, bool full_redraw,
                     uint8_t alpha, AlignH align_h, AlignV align_v) {
    if (!sf->mem_dc || !sf->pixels || len == 0) return;

    int active_w;
    if (sf->mono_w > 0 && len <= (size_t)((MAX_SURFACE_W - TEXT_PAD * 2) / sf->mono_w)) {
        active_w = (int)len * sf->mono_w + TEXT_PAD * 2;
    } else {
        SIZE ext = { 0, 0 };
        if (!GetTextExtentPoint32W(sf->mem_dc, text, (int)len, &ext) || ext.cx <= 0) return;
        active_w = ext.cx + TEXT_PAD * 2;
        full_redraw = true;
    }
    if (active_w > MAX_SURFACE_W) {
        active_w = MAX_SURFACE_W;
        full_redraw = true;
    }
    if (active_w > sf->dib_w) {
        int grow_w = (active_w <= MAX_SURFACE_W - 32) ? (active_w + 32) : MAX_SURFACE_W;
        if (!surface_rebuild(sf, sf->dpi, grow_w)) return;
        full_redraw = true;
    }

    bool partial = !full_redraw && sf->shown && sf->mono_w > 0 &&
                   active_w == sf->active_w && diff_c0 < diff_c1 && diff_c1 <= len;
    size_t s0 = 0, s1 = len;
    int x0 = 0, x1 = active_w;
    if (partial) {
        s0 = diff_c0;
        s1 = diff_c1;
        // Snap outward to space cells so >=2px empty margin isolates ClearType + 1px rim/shadow.
        while (s0 > 0 && text[s0 - 1] != L' ') --s0;
        while (s1 < len && text[s1] != L' ') ++s1;
        x0 = (s0 == 0) ? 0 : (TEXT_PAD + (int)(s0 - 1) * sf->mono_w + sf->mono_w / 2);
        x1 = (s1 == len) ? active_w : (TEXT_PAD + (int)s1 * sf->mono_w + sf->mono_w / 2);
        if (x0 < 0 || x1 > active_w || x0 >= x1) {
            partial = false;
            s0 = 0; s1 = len; x0 = 0; x1 = active_w;
        }
    }

    size_t span_bytes = (size_t)(x1 - x0) * sizeof(uint32_t);
    for (int y = 0; y < sf->dib_h; ++y) {
        memset(sf->pixels + (size_t)y * (size_t)sf->dib_w + (size_t)x0, 0, span_bytes);
    }
    RECT clip = { x0, 0, x1, sf->dib_h };
    int draw_x = TEXT_PAD + (partial ? ((int)s0 * sf->mono_w) : 0);
    if (!ExtTextOutW(sf->mem_dc, draw_x, TEXT_PAD, ETO_CLIPPED, &clip,
                     text + s0, (UINT)(s1 - s0), NULL)) {
        return;
    }
    composite_outlined_rect(sf->pixels, sf->row_buf, sf->dib_w, x0, x1, sf->dib_h);
    sf->active_w = active_w;
    surface_commit(sf, hwnd, alpha, align_h, align_v, true, partial ? &clip : NULL);
}
