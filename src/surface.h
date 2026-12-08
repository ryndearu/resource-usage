#ifndef SURFACE_H
#define SURFACE_H

#define WIN32_LEAN_AND_MEAN
#include "metrics.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <windows.h>

#define MAX_SURFACE_W 3584

typedef struct {
    HDC       mem_dc;
    HBITMAP   dib;
    HBITMAP   old_bmp;
    HFONT     font;
    HFONT     old_font;
    uint32_t *pixels;
    int       dib_w;
    int       dib_h;
    int       active_w;
    int       mono_w;
    int       margin_x;
    int       margin_y;
    UINT      dpi;
    RECT      work_area;
    bool      shown;
    uint8_t   row_buf[3 * MAX_SURFACE_W];
} OverlaySurface;

void surface_release(OverlaySurface *sf);
void surface_refresh_work_area(OverlaySurface *sf);
void surface_hide(OverlaySurface *sf, HWND hwnd);
bool surface_rebuild(OverlaySurface *sf, UINT dpi, int min_w);
void surface_reposition(OverlaySurface *sf, HWND hwnd,
                        uint8_t alpha, AlignH align_h, AlignV align_v);
void surface_present(OverlaySurface *sf, HWND hwnd,
                     const wchar_t *text, size_t len,
                     size_t diff_c0, size_t diff_c1, bool full_redraw,
                     uint8_t alpha, AlignH align_h, AlignV align_v);

#endif
