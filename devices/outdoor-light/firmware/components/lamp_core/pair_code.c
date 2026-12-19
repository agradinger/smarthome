#include "lamp_pair.h"

#include <stddef.h>

/*
 * Walk the sorted tuples in lexicographic order. Stops at the tuple with index stop_idx (if stop_idx >= 0)
 * or at the tuple equal to want (if want != NULL). Returns the index reached, or -1 if not found.
 */
static int pattern_walk(int stop_idx, const uint8_t want[PAIR_PATTERN_LEN], uint8_t out[PAIR_PATTERN_LEN])
{
    int idx = 0;
    for (uint8_t a = 0; a < PAIR_COLORS; a++) {
        for (uint8_t b = a; b < PAIR_COLORS; b++) {
            for (uint8_t c = b; c < PAIR_COLORS; c++) {
                for (uint8_t d = c; d < PAIR_COLORS; d++) {
                    const bool hit = idx == stop_idx ||
                                     (want != NULL && want[0] == a && want[1] == b && want[2] == c && want[3] == d);
                    if (hit) {
                        if (out != NULL) {
                            out[0] = a;
                            out[1] = b;
                            out[2] = c;
                            out[3] = d;
                        }
                        return idx;
                    }
                    idx++;
                }
            }
        }
    }
    return -1;
}

bool pair_pattern_from_index(uint8_t idx, uint8_t out[PAIR_PATTERN_LEN])
{
    if (out == NULL || idx >= PAIR_PATTERNS) {
        return false;
    }
    return pattern_walk(idx, NULL, out) == (int)idx;
}

int pair_pattern_index(const uint8_t in[PAIR_PATTERN_LEN])
{
    if (in == NULL) {
        return -1;
    }
    uint8_t s[PAIR_PATTERN_LEN];
    for (int i = 0; i < PAIR_PATTERN_LEN; i++) {
        if (in[i] >= PAIR_COLORS) {
            return -1;
        }
        s[i] = in[i];
    }
    /* insertion sort of 4 values */
    for (int i = 1; i < PAIR_PATTERN_LEN; i++) {
        const uint8_t v = s[i];
        int j = i - 1;
        while (j >= 0 && s[j] > v) {
            s[j + 1] = s[j];
            j--;
        }
        s[j + 1] = v;
    }
    return pattern_walk(-1, s, NULL);
}

void pair_sas_from_digest(const uint8_t d[8], uint8_t *a, uint8_t *b)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v = (v << 8) | d[i];
    }
    const uint32_t m = (uint32_t)(v % PAIR_SAS_COUNT);
    if (a != NULL) {
        *a = (uint8_t)(m / PAIR_PATTERNS);
    }
    if (b != NULL) {
        *b = (uint8_t)(m % PAIR_PATTERNS);
    }
}

int pair_xy_color(uint16_t width, uint16_t height, uint16_t x, uint16_t y, uint8_t a, uint8_t b)
{
    uint8_t pa[PAIR_PATTERN_LEN];
    uint8_t pb[PAIR_PATTERN_LEN];
    if (width == 0 || height == 0 || x >= width || y >= height || !pair_pattern_from_index(a, pa) ||
        !pair_pattern_from_index(b, pb)) {
        return -1;
    }
    const uint32_t stripe = (uint32_t)x * 8u / width; /* 0..7, x < width */
    const uint32_t slot = stripe < 4u ? stripe : 7u - stripe;
    const uint32_t band = height / 4u;
    const bool outer = y < band || y >= height - band;
    return outer ? pa[slot] : pb[slot];
}

int pair_led_color(const matrix_layout_t *layout, uint32_t index, uint8_t a, uint8_t b)
{
    uint16_t x = 0;
    uint16_t y = 0;
    if (!matrix_xy_of(layout, index, &x, &y)) {
        return -1;
    }
    return pair_xy_color(layout->width, layout->height, x, y, a, b);
}
