/*
 * Colour pairing code, pure C (stage 1: encoding only).
 *
 * Colours 0..5: red, green, blue, yellow, white, violet. One round shows a pair of colours (a <= b);
 * the 21 possible pairs are numbered lexicographically (0,0)=0, (0,1)=1 ... (5,5)=20. Four rounds give
 * code = s0*21^3 + s1*21^2 + s2*21 + s3, 0 <= code < PAIR_CODE_COUNT.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAIR_COLORS 6
#define PAIR_SYMBOLS 21
#define PAIR_ROUNDS 4
#define PAIR_CODE_COUNT 194481u /* 21^4 */
/** Random values from here on are rejected (floor(2^32 / 194481) * 194481), so codes are uniform. */
#define PAIR_RANDOM_LIMIT 4294918404u

/** One round: two colours 0..5. */
typedef struct {
    uint8_t a, b;
} pair_round_t;

/**
 * Turn a 32-bit random value into a code without modulo bias.
 * @return false if r must be discarded (draw a new random value)
 */
bool pair_code_from_random(uint32_t r, uint32_t *code);

/** Colour pairs of a code, canonical a <= b per round. @return false if code is out of range */
bool pair_code_to_rounds(uint32_t code, pair_round_t rounds[PAIR_ROUNDS]);

/** Code from colour pairs; either order per pair is accepted. @return false for colours > 5 */
bool pair_code_from_rounds(const pair_round_t rounds[PAIR_ROUNDS], uint32_t *code);

#ifdef __cplusplus
}
#endif
