/*
 * LED matrix layout: which LED index belongs to the left or right half. Pure C.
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
 * Half of the LED with this index (position on the data line). Columns 0..width/2-1 are left.
 * Indices beyond width * height and an invalid layout (width or height 0) count as right.
 */
matrix_half_t matrix_half_of(const matrix_layout_t *layout, uint32_t index);

#ifdef __cplusplus
}
#endif
