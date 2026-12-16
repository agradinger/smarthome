/* Unit tests for the colour pairing code, the matrix halves and the two-half current limit. */
#include <string.h>

#include "unity.h"
#include "lamp_core.h"
#include "lamp_matrix.h"
#include "lamp_pair.h"

TEST_CASE("pair code: all 194481 codes survive the round trip, pairs canonical", "[pair]")
{
    pair_round_t r[PAIR_ROUNDS];
    for (uint32_t code = 0; code < PAIR_CODE_COUNT; code++) {
        TEST_ASSERT_TRUE(pair_code_to_rounds(code, r));
        for (int i = 0; i < PAIR_ROUNDS; i++) {
            TEST_ASSERT_TRUE(r[i].a <= r[i].b);
            TEST_ASSERT_TRUE(r[i].b < PAIR_COLORS);
        }
        uint32_t back = PAIR_CODE_COUNT;
        TEST_ASSERT_TRUE(pair_code_from_rounds(r, &back));
        if (back != code) {
            TEST_ASSERT_EQUAL_UINT32(code, back); /* assert only on failure: keeps the loop fast */
        }
    }
}

TEST_CASE("pair code: known values, swapped pair gives the same code", "[pair]")
{
    pair_round_t r[PAIR_ROUNDS];
    TEST_ASSERT_TRUE(pair_code_to_rounds(0, r));
    for (int i = 0; i < PAIR_ROUNDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, r[i].a);
        TEST_ASSERT_EQUAL_UINT8(0, r[i].b);
    }
    TEST_ASSERT_TRUE(pair_code_to_rounds(PAIR_CODE_COUNT - 1, r));
    for (int i = 0; i < PAIR_ROUNDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(5, r[i].a);
        TEST_ASSERT_EQUAL_UINT8(5, r[i].b);
    }
    /* (1,1) is symbol 6, (0,5) is symbol 5, (4,5) is symbol 19, (2,3) is symbol 12 */
    pair_round_t in[PAIR_ROUNDS];
    in[0].a = 1; in[0].b = 1;
    in[1].a = 0; in[1].b = 5;
    in[2].a = 4; in[2].b = 5;
    in[3].a = 2; in[3].b = 3;
    uint32_t code = 0;
    TEST_ASSERT_TRUE(pair_code_from_rounds(in, &code));
    TEST_ASSERT_EQUAL_UINT32(6u * 9261u + 5u * 441u + 19u * 21u + 12u, code);

    pair_round_t swapped[PAIR_ROUNDS];
    memcpy(swapped, in, sizeof(in));
    swapped[1].a = 5; swapped[1].b = 0;
    swapped[3].a = 3; swapped[3].b = 2;
    uint32_t code2 = 0;
    TEST_ASSERT_TRUE(pair_code_from_rounds(swapped, &code2));
    TEST_ASSERT_EQUAL_UINT32(code, code2);
}

TEST_CASE("pair code: colour 6 and code 194481 are rejected", "[pair]")
{
    pair_round_t r[PAIR_ROUNDS];
    TEST_ASSERT_FALSE(pair_code_to_rounds(PAIR_CODE_COUNT, r));
    TEST_ASSERT_FALSE(pair_code_to_rounds(UINT32_MAX, r));
    memset(r, 0, sizeof(r));
    r[2].b = 6;
    uint32_t code = 0;
    TEST_ASSERT_FALSE(pair_code_from_rounds(r, &code));
    r[2].b = 0;
    r[0].a = 6;
    TEST_ASSERT_FALSE(pair_code_from_rounds(r, &code));
}

TEST_CASE("pair code: random values at the reject limit", "[pair]")
{
    uint32_t code = 12345;
    TEST_ASSERT_TRUE(pair_code_from_random(0, &code));
    TEST_ASSERT_EQUAL_UINT32(0, code);
    TEST_ASSERT_TRUE(pair_code_from_random(PAIR_RANDOM_LIMIT - 1, &code));
    TEST_ASSERT_EQUAL_UINT32(PAIR_CODE_COUNT - 1, code);
    TEST_ASSERT_FALSE(pair_code_from_random(PAIR_RANDOM_LIMIT, &code));
    TEST_ASSERT_FALSE(pair_code_from_random(UINT32_MAX, &code));
    /* the limit is the largest multiple of the code count that fits into 32 bits */
    TEST_ASSERT_EQUAL_UINT32(0, PAIR_RANDOM_LIMIT % PAIR_CODE_COUNT);
    TEST_ASSERT_TRUE(0x100000000ULL - PAIR_RANDOM_LIMIT < PAIR_CODE_COUNT);
}

TEST_CASE("matrix: vertical columns of 8, index 127 left, 128 right", "[matrix]")
{
    matrix_layout_t m;
    m.width = 32;
    m.height = 8;
    m.vertical = true;
    m.serpentine = true;
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 0));
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 127));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 128));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 255));
    m.serpentine = false;
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 127));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 128));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 256)); /* beyond the matrix */
}

TEST_CASE("matrix: horizontal serpentine rows of 32", "[matrix]")
{
    matrix_layout_t m;
    m.width = 32;
    m.height = 8;
    m.vertical = false;
    m.serpentine = true;
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 15));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 16));
    /* row 1 runs backwards: index 32 is column 31, 47 is column 16, 48 is column 15 */
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 32));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 47));
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 48));
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 63));
    /* left and right have the same number of LEDs */
    int left = 0;
    for (uint32_t i = 0; i < 256; i++) {
        left += matrix_half_of(&m, i) == MATRIX_LEFT ? 1 : 0;
    }
    TEST_ASSERT_EQUAL_INT(128, left);
    m.serpentine = false;
    TEST_ASSERT_EQUAL_INT(MATRIX_LEFT, matrix_half_of(&m, 32));
    TEST_ASSERT_EQUAL_INT(MATRIX_RIGHT, matrix_half_of(&m, 48));
}

TEST_CASE("halves: both full RGBW stay within 10000 mA, equally scaled", "[light]")
{
    light_power_cfg_t cfg;
    cfg.current_limit_ma = 10000;
    cfg.ma_per_channel = 20;
    cfg.idle_ma = 1;
    light_state_t full;
    full.on = true;
    full.brightness = 255;
    full.r = full.g = full.b = full.w = 255;
    light_pixel_t l;
    light_pixel_t r;
    uint32_t ma = 0;
    bool lim = false;
    light_halves_output(&full, &full, &cfg, 128, 128, &l, &r, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000, ma);
    TEST_ASSERT_EQUAL_MEMORY(&l, &r, sizeof(l));
    /* same as the whole matrix with one colour */
    const light_pixel_t whole = light_output(&full, &cfg, 256, NULL, NULL);
    TEST_ASSERT_EQUAL_MEMORY(&whole, &l, sizeof(l));
}

TEST_CASE("halves: red left, blue right (matrix test) is not limited, one factor for both", "[light]")
{
    light_power_cfg_t cfg;
    cfg.current_limit_ma = 10000;
    cfg.ma_per_channel = 20;
    cfg.idle_ma = 1;
    light_state_t red;
    light_state_t blue;
    memset(&red, 0, sizeof(red));
    memset(&blue, 0, sizeof(blue));
    red.on = blue.on = true;
    red.brightness = blue.brightness = 255;
    red.r = 255;
    blue.b = 255;
    light_pixel_t l;
    light_pixel_t r;
    uint32_t ma = 0;
    bool lim = true;
    light_halves_output(&red, &blue, &cfg, 128, 128, &l, &r, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(128 * 20 * 2 + 256, ma);
    TEST_ASSERT_EQUAL_UINT8(255, l.r);
    TEST_ASSERT_EQUAL_UINT8(0, l.b);
    TEST_ASSERT_EQUAL_UINT8(255, r.b);

    /* unequal load over the limit: both halves get the same factor */
    light_state_t white = red;
    white.r = white.g = white.b = white.w = 255;
    light_halves_output(&white, &red, &cfg, 128, 128, &l, &r, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000, ma);
    TEST_ASSERT_EQUAL_UINT8(l.r, r.r);
    /* off on one side: the other side alone */
    light_halves_output(&red, NULL, &cfg, 128, 128, &l, &r, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(128 * 20 + 256, ma);
    TEST_ASSERT_EQUAL_UINT8(0, r.r);
}
