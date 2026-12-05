#ifndef TEXT_ALPHA_H
#define TEXT_ALPHA_H

#include <stdint.h>

// Converts ClearType/grayscale white text on a zeroed BGRA buffer into premultiplied white glyphs
// with a 1px dark rim and drop shadow. row_buf must hold at least min(active_w, stride) bytes.
void composite_outlined_text(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int active_w, int h);

#endif
