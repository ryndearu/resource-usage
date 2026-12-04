#ifndef OVERLAY_H
#define OVERLAY_H

#define WIN32_LEAN_AND_MEAN
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>

#define OVERLAY_POLL_MS 2000u

// Converts grayscale white text drawn on a zeroed BGRA DIB into premultiplied white glyphs
// with a 1px dark outline so text remains legible on both light and dark backgrounds.
void composite_outlined_text(uint32_t *pixels, uint8_t *scratch,
                             int stride, int active_w, int h);

HWND overlay_create(HINSTANCE inst);

#endif
