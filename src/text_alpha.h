#ifndef TEXT_ALPHA_H
#define TEXT_ALPHA_H

#include <stdint.h>

// Converts ClearType white-on-black text in [x0, x1) x [0, h) into premultiplied BGRA
// with a 4-neighbor rim and 1px drop shadow. row_buf must hold at least 3 * (x1 - x0) bytes.
void composite_outlined_rect(uint32_t *pixels, uint8_t *row_buf,
                             int stride, int x0, int x1, int h);

#endif
