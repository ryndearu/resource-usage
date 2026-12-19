#ifndef SURFACE_H
#define SURFACE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "core.h"
#include <windows.h>

#define OVERLAY_DPI_DEFAULT 96u
#define OVERLAY_DPI_MIN     72u
#define OVERLAY_DPI_MAX     480u
#define MAX_SURFACE_W       2560
#define MAX_SURFACE_H       512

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

bool is_valid_dpi(UINT dpi);
void surface_refresh_work_area(OverlaySurface *surface);
void surface_release(OverlaySurface *surface);
bool surface_rebuild(OverlaySurface *surface, UINT dpi, int min_width);
bool surface_present(OverlaySurface *surface, HWND hwnd, const wchar_t *text, size_t len);

#endif
