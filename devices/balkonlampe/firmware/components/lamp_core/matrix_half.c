#include "lamp_matrix.h"

#include <stddef.h>

matrix_half_t matrix_half_of(const matrix_layout_t *layout, uint32_t index)
{
    if (layout == NULL || layout->width == 0 || layout->height == 0 ||
        index >= (uint32_t)layout->width * layout->height) {
        return MATRIX_RIGHT;
    }
    uint32_t column;
    if (layout->vertical) {
        /* serpentine only reverses the direction inside a column, the column stays the same */
        column = index / layout->height;
    } else {
        const uint32_t row = index / layout->width;
        column = index % layout->width;
        if (layout->serpentine && (row % 2) == 1) {
            column = layout->width - 1u - column;
        }
    }
    return column < layout->width / 2u ? MATRIX_LEFT : MATRIX_RIGHT;
}
