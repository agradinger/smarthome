#include "lamp_pair.h"

#include <stddef.h>

/* Index of the pair (a, b) with a <= b in lexicographic order. */
static uint32_t pair_index(uint8_t a, uint8_t b)
{
    /* pairs before row a: 6 + 5 + ... = a * (2 * 6 - a + 1) / 2 */
    return (uint32_t)a * (2u * PAIR_COLORS - a + 1u) / 2u + (uint32_t)(b - a);
}

bool pair_code_from_random(uint32_t r, uint32_t *code)
{
    if (code == NULL || r >= PAIR_RANDOM_LIMIT) {
        return false;
    }
    *code = r % PAIR_CODE_COUNT;
    return true;
}

bool pair_code_to_rounds(uint32_t code, pair_round_t rounds[PAIR_ROUNDS])
{
    if (rounds == NULL || code >= PAIR_CODE_COUNT) {
        return false;
    }
    for (int round = PAIR_ROUNDS - 1; round >= 0; round--) {
        uint32_t sym = code % PAIR_SYMBOLS;
        code /= PAIR_SYMBOLS;
        uint8_t a = 0;
        while (sym >= (uint32_t)(PAIR_COLORS - a)) {
            sym -= (uint32_t)(PAIR_COLORS - a);
            a++;
        }
        rounds[round].a = a;
        rounds[round].b = (uint8_t)(a + sym);
    }
    return true;
}

bool pair_code_from_rounds(const pair_round_t rounds[PAIR_ROUNDS], uint32_t *code)
{
    if (rounds == NULL || code == NULL) {
        return false;
    }
    uint32_t c = 0;
    for (int round = 0; round < PAIR_ROUNDS; round++) {
        uint8_t a = rounds[round].a;
        uint8_t b = rounds[round].b;
        if (a >= PAIR_COLORS || b >= PAIR_COLORS) {
            return false;
        }
        if (a > b) {
            const uint8_t t = a;
            a = b;
            b = t;
        }
        c = c * PAIR_SYMBOLS + pair_index(a, b);
    }
    if (c >= PAIR_CODE_COUNT) {
        return false; /* cannot happen with valid colours, kept as a range check */
    }
    *code = c;
    return true;
}
