#include "surface.h"
#include <string.h>

#define OVERLAY_ALPHA         204u // Permanent 80% opacity.
#define OVERLAY_TOP_MARGIN_PX 4
#define OVERLAY_FONT_PX       12
#define OVERLAY_INIT_WIDTH_PX 420
#define OVERLAY_GROW_PAD_PX   32
#define TEXT_PAD              3

static int scale_dpi(int px, UINT dpi) {
    return (int)(((int64_t)px * (int64_t)dpi + 48) / 96);
}

bool is_valid_dpi(UINT dpi) {
    return dpi >= OVERLAY_DPI_MIN && dpi <= OVERLAY_DPI_MAX;
}

void surface_refresh_work_area(OverlaySurface *surface) {
    POINT origin = { 0, 0 };
    HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info = { .cbSize = sizeof(info) };
    if (monitor != NULL && GetMonitorInfoA(monitor, &info)) {
        surface->work_area = info.rcWork;
    }
}

void surface_release(OverlaySurface *surface) {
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

    surface->mem_dc = NULL;
    surface->dib = NULL;
    surface->old_bmp = NULL;
    surface->font = NULL;
    surface->old_font = NULL;
    surface->pixels = NULL;
    surface->dib_w = 0;
    surface->dib_h = 0;
    surface->dpi = 0u;
}

bool surface_rebuild(OverlaySurface *surface, UINT dpi, int min_width) {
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

    int width = scale_dpi(OVERLAY_INIT_WIDTH_PX, dpi);
    if (min_width > width) {
        width = min_width;
    }
    int height = metrics.tmHeight + TEXT_PAD * 2;
    if (width <= 0 || height <= 0 || width > MAX_SURFACE_W || height > MAX_SURFACE_H ||
        (size_t)width > SIZE_MAX / (size_t)height / sizeof(uint32_t)) {
        goto fail;
    }

    BITMAPINFO bmi = {
        .bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER),
            .biWidth = width,
            .biHeight = -height, // top-down BGRA
            .biPlanes = 1,
            .biBitCount = 32,
            .biCompression = BI_RGB,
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

bool surface_present(OverlaySurface *surface, HWND hwnd, const wchar_t *text, size_t len) {
    if (!surface->mem_dc || !surface->pixels) {
        return false;
    }

    SIZE text_extent = { 0, 0 };
    if (!GetTextExtentPoint32W(surface->mem_dc, text, (int)len, &text_extent) ||
        text_extent.cx <= 0) {
        return false;
    }

    int active_w = text_extent.cx + TEXT_PAD * 2;
    if (active_w > MAX_SURFACE_W) {
        active_w = MAX_SURFACE_W;
    }
    if (active_w > surface->dib_w) {
        int grow_w = MAX_SURFACE_W;
        if (active_w <= MAX_SURFACE_W - OVERLAY_GROW_PAD_PX) {
            grow_w = active_w + OVERLAY_GROW_PAD_PX;
        }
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
