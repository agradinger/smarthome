#include "lamp_matrix.h"

#include <stddef.h>

bool matrix_xy_of(const matrix_layout_t *layout, uint32_t index, uint16_t *x, uint16_t *y)
{
    if (layout == NULL || x == NULL || y == NULL || layout->width == 0 || layout->height == 0 ||
        index >= (uint32_t)layout->width * layout->height) {
        return false;
    }
    uint32_t col;
    uint32_t row;
    if (layout->vertical) {
        col = index / layout->height;
        row = index % layout->height;
        if (layout->serpentine && (col % 2u) == 1u) {
            row = layout->height - 1u - row;
        }
    } else {
        row = index / layout->width;
        col = index % layout->width;
        if (layout->serpentine && (row % 2u) == 1u) {
            col = layout->width - 1u - col;
        }
    }
    *x = (uint16_t)col;
    *y = (uint16_t)row;
    return true;
}

matrix_half_t matrix_half_of(const matrix_layout_t *layout, uint32_t index)
{
    uint16_t x = 0;
    uint16_t y = 0;
    if (!matrix_xy_of(layout, index, &x, &y)) {
        return MATRIX_RIGHT;
    }
    return x < layout->width / 2u ? MATRIX_LEFT : MATRIX_RIGHT;
}
