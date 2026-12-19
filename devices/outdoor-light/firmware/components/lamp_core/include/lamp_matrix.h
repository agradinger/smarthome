/*
 * LED matrix layout: position of an LED on the data line in the matrix, and which half it belongs to. Pure C.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width;  /**< columns, e.g. 32 */
    uint16_t height; /**< rows, e.g. 8 */
    bool vertical;   /**< true: wired in columns of `height` LEDs, false: in rows of `width` LEDs */
    bool serpentine; /**< every second column/row runs backwards */
} matrix_layout_t;

typedef enum {
    MATRIX_LEFT = 0,
    MATRIX_RIGHT = 1,
} matrix_half_t;

/**
 * Column x (0..width-1) and row y (0..height-1) of the LED with this index (position on the data line).
 * Vertical: index runs down column 0, then column 1 (upwards if serpentine), ... Horizontal: along row 0,
 * then row 1 (backwards if serpentine), ... Row 0 is the row where the data line enters.
 * @return false for an index beyond width * height, an invalid layout (NULL, width or height 0) or x/y NULL
 */
bool matrix_xy_of(const matrix_layout_t *layout, uint32_t index, uint16_t *x, uint16_t *y);

/**
 * Half of the LED with this index (position on the data line). Columns 0..width/2-1 are left.
 * Indices beyond width * height and an invalid layout (width or height 0) count as right.
 */
matrix_half_t matrix_half_of(const matrix_layout_t *layout, uint32_t index);

#ifdef __cplusplus
}
#endif
