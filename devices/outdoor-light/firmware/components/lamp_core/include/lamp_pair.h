/*
 * Colour pairing patterns, pure C.
 *
 * Colours: red 0, green 1, blue 2, white 3. A pattern is a multiset of 4 colours (the order does not matter),
 * stored as the sorted tuple a <= b <= c <= d. The 35 patterns are numbered lexicographically:
 * 0 = RRRR, 1 = RRRG, ... 34 = WWWW.
 *
 * Pairing shows two patterns at once (A outside, B in the centre band), so one picture carries
 * 35 * 35 = 1225 values. Both come from a digest both sides compute (pair_sas_from_digest()).
 *
 * Picture on a W x H matrix: LED (x, y) gets stripe s = x * 8 / W and slot = s < 4 ? s : 7 - s, so the stripes
 * read a b c d d c b a (4 columns each on 32 columns). Rows y < H/4 and y >= H - H/4 show pattern A, the rows
 * between show pattern B. The picture is mirror symmetric in x and in y, so the mounting direction of the
 * matrix does not matter.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lamp_matrix.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PAIR_COLOR_R 0
#define PAIR_COLOR_G 1
#define PAIR_COLOR_B 2
#define PAIR_COLOR_W 3
#define PAIR_COLORS 4
#define PAIR_PATTERN_LEN 4      /**< colours per pattern */
#define PAIR_PATTERNS 35        /**< multisets of 4 out of 4 colours */
#define PAIR_SAS_COUNT 1225u    /**< PAIR_PATTERNS^2 (A, B) pairs */

/**
 * Colours of pattern idx, sorted ascending.
 * @return false if idx >= PAIR_PATTERNS or out is NULL
 */
bool pair_pattern_from_index(uint8_t idx, uint8_t out[PAIR_PATTERN_LEN]);

/**
 * Index of the pattern with these colours, in any order.
 * @return 0..PAIR_PATTERNS-1, or -1 for a colour > 3 or in NULL
 */
int pair_pattern_index(const uint8_t in[PAIR_PATTERN_LEN]);

/**
 * The two patterns of a digest: v = big-endian u64 of d[0..7], v mod 1225, A = v / 35, B = v % 35.
 * a and b may be NULL.
 */
void pair_sas_from_digest(const uint8_t d[8], uint8_t *a, uint8_t *b);

/**
 * Colour at column x, row y of a width x height picture (logical layout, the same as colorAt() in
 * app/lib/patterns.js).
 * @return PAIR_COLOR_*, or -1 for x/y outside, width or height 0, or a, b >= PAIR_PATTERNS
 */
int pair_xy_color(uint16_t width, uint16_t height, uint16_t x, uint16_t y, uint8_t a, uint8_t b);

/**
 * Colour of the LED with this index (position on the data line) while patterns a and b are shown.
 * @return PAIR_COLOR_*, or -1 for an index outside the matrix, an invalid layout or a, b >= PAIR_PATTERNS
 */
int pair_led_color(const matrix_layout_t *layout, uint32_t index, uint8_t a, uint8_t b);

#ifdef __cplusplus
}
#endif
