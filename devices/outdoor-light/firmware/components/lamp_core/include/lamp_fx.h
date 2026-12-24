/*
 * Light modes: the picture of one frame per LED, from the light state and the matrix layout. Pure C, static tables
 * only, no allocation. The colour of an LED depends only on its column x (0 = the left side, the red side of the
 * matrix test).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lamp_core.h"
#include "lamp_matrix.h"

#ifdef __cplusplus
extern "C" {
#endif

/** True for LIGHT_MODE_COLOR .. LIGHT_MODE_CHRISTMAS, false from LIGHT_MODE_COUNT on. */
bool light_mode_valid(uint8_t mode);

/**
 * True if the picture changes with time, so it must be redrawn again and again: gradient and christmas at a speed
 * above 0, rainbow too in fade (fade 1). Colour never moves, rainbow in spread stands still, speed 0 always stands
 * still.
 */
bool light_mode_moves(uint8_t mode, uint8_t speed, uint8_t fade);

/**
 * Raw colours of one frame, before on/off, brightness and the current limit (see light_pixels_output()).
 *
 * Colour (and an invalid mode): r, g, b, w on every LED. Gradient: per channel linear from r, g, b on column 0 to
 * r2, g2, b2 on column width-1 (rounded), w uniform; it scrolls as a triangle A to B to A over 2 * (width-1)
 * columns (continuous, no jump), and at offset 0 or speed 0 it is exactly the static linear picture.
 * Rainbow: red, yellow, green, cyan, blue, magenta, cyclic across the full width, column 0 red, w 0, static.
 * Christmas: bands of red, gold, green, gold (no w), each holding its colour with a short blend, one cycle per 16
 * columns, every channel sum at most 255. Moving modes scroll by (t_ms * speed * 8 / 1000) / 256 columns, i.e.
 * speed / 32 columns per second, towards the higher columns.
 * Fade (s->fade 1, gradient, rainbow and christmas): every LED shows column 0's colour of that picture, so the whole
 * matrix is one colour that moves through the picture at the same rate (rainbow then moves too). At speed 128 one
 * cycle takes about 15.5 s (gradient, 62 columns), 8 s (rainbow, 32) and 4 s (christmas, 16).
 * LEDs beyond width * height (and every LED of an invalid layout) are off.
 *
 * @param s       light state (must not be NULL)
 * @param layout  matrix layout (must not be NULL)
 * @param n_leds  number of LEDs on the data line
 * @param t_ms    animation time; only moving modes use it
 * @param out     out: n_leds pixels (must not be NULL if n_leds > 0)
 */
void light_fx_frame(const light_state_t *s, const matrix_layout_t *layout, uint32_t n_leds, uint32_t t_ms,
                    light_pixel_t out[]);

/**
 * Animation time for a new speed that keeps the picture where it is: light_fx_frame() at the returned time with
 * new_speed shows (to less than 3/256 column) the frame at t_ms with old_speed. Call it when the speed changes, so the
 * picture does not jump. Modes that do not move (with this fade), and new_speed 0, return t_ms unchanged (speed 0
 * always shows the frame of time 0).
 */
uint32_t light_fx_retime(uint8_t mode, uint8_t fade, const matrix_layout_t *layout, uint32_t t_ms,
                         uint8_t old_speed, uint8_t new_speed);

#ifdef __cplusplus
}
#endif
