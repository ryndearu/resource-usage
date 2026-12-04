#ifndef TEXT_ALPHA_H
#define TEXT_ALPHA_H

#include <stdint.h>

// Converts grayscale white text on a zeroed BGRA buffer into premultiplied white glyphs
// with a 1px dark outline so text remains legible on both light and dark backgrounds.
void composite_outlined_text(uint32_t *pixels, uint8_t *scratch,
                             int stride, int active_w, int h);

#endif
