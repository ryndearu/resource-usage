#ifndef SURFACE_H
#define SURFACE_H

#define WIN32_LEAN_AND_MEAN
#include "metrics.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <windows.h>

typedef struct {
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
} OverlaySurface;

void surface_release(OverlaySurface *sf);
bool surface_rebuild(OverlaySurface *sf, UINT dpi, int min_w);
void surface_present(OverlaySurface *sf, HWND hwnd,
                     const wchar_t *text, size_t len,
                     uint8_t alpha, AlignH align_h, AlignV align_v);

#endif
