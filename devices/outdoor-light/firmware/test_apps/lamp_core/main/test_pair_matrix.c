/* Unit tests for the colour pairing patterns, the matrix layout and the group current limit. */
#include <string.h>

#include "unity.h"
#include "lamp_core.h"
#include "lamp_matrix.h"
#include "lamp_pair.h"

static const uint8_t PATTERN_RGBW[PAIR_PATTERN_LEN] = { PAIR_COLOR_R, PAIR_COLOR_G, PAIR_COLOR_B, PAIR_COLOR_W };

static matrix_layout_t layout_32x8(bool vertical)
{
    matrix_layout_t m;
    m.width = 32;
    m.height = 8;
    m.vertical = vertical;
    m.serpentine = true;
    return m;
}

/* Colour letters R, G, B, W of all LEDs in data line order. */
static void layout_string(const matrix_layout_t *m, uint8_t a, uint8_t b, char *out, size_t size)
{
    static const char letters[PAIR_COLORS + 1] = "RGBW";
    const uint32_t n = (uint32_t)m->width * m->height;
    TEST_ASSERT_TRUE(size > n);
    for (uint32_t i = 0; i < n; i++) {
        const int c = pair_led_color(m, i, a, b);
        TEST_ASSERT_TRUE(c >= 0 && c < PAIR_COLORS);
        out[i] = letters[c];
    }
    out[n] = '\0';
}

TEST_CASE("pair pattern: all 35 round trips, sorted, distinct", "[pair]")
{
    uint8_t p[PAIR_PATTERN_LEN];
    uint8_t prev[PAIR_PATTERN_LEN] = { 0 };
    for (uint8_t idx = 0; idx < PAIR_PATTERNS; idx++) {
        TEST_ASSERT_TRUE(pair_pattern_from_index(idx, p));
        for (int i = 0; i < PAIR_PATTERN_LEN; i++) {
            TEST_ASSERT_TRUE(p[i] < PAIR_COLORS);
            if (i > 0) {
                TEST_ASSERT_TRUE(p[i - 1] <= p[i]);
            }
        }
        if (idx > 0) {
            /* strictly increasing in lexicographic order */
            TEST_ASSERT_TRUE(memcmp(prev, p, sizeof(p)) < 0);
        }
        memcpy(prev, p, sizeof(p));
        TEST_ASSERT_EQUAL_INT(idx, pair_pattern_index(p));
        /* any order gives the same index: reversed and rotated */
        const uint8_t rev[PAIR_PATTERN_LEN] = { p[3], p[2], p[1], p[0] };
        const uint8_t rot[PAIR_PATTERN_LEN] = { p[2], p[0], p[3], p[1] };
        TEST_ASSERT_EQUAL_INT(idx, pair_pattern_index(rev));
        TEST_ASSERT_EQUAL_INT(idx, pair_pattern_index(rot));
    }
}

TEST_CASE("pair pattern: index 0 is RRRR, 34 is WWWW, known values, invalid input", "[pair]")
{
    uint8_t p[PAIR_PATTERN_LEN];
    TEST_ASSERT_TRUE(pair_pattern_from_index(0, p));
    for (int i = 0; i < PAIR_PATTERN_LEN; i++) {
        TEST_ASSERT_EQUAL_UINT8(PAIR_COLOR_R, p[i]);
    }
    TEST_ASSERT_TRUE(pair_pattern_from_index(34, p));
    for (int i = 0; i < PAIR_PATTERN_LEN; i++) {
        TEST_ASSERT_EQUAL_UINT8(PAIR_COLOR_W, p[i]);
    }
    TEST_ASSERT_EQUAL_INT(14, pair_pattern_index(PATTERN_RGBW));
    const uint8_t gbwg[PAIR_PATTERN_LEN] = { PAIR_COLOR_G, PAIR_COLOR_B, PAIR_COLOR_W, PAIR_COLOR_G };
    TEST_ASSERT_EQUAL_INT(24, pair_pattern_index(gbwg)); /* GGBW */
    const uint8_t rrrg[PAIR_PATTERN_LEN] = { PAIR_COLOR_G, PAIR_COLOR_R, PAIR_COLOR_R, PAIR_COLOR_R };
    TEST_ASSERT_EQUAL_INT(1, pair_pattern_index(rrrg));

    TEST_ASSERT_FALSE(pair_pattern_from_index(35, p));
    TEST_ASSERT_FALSE(pair_pattern_from_index(255, p));
    TEST_ASSERT_FALSE(pair_pattern_from_index(0, NULL));
    const uint8_t bad[PAIR_PATTERN_LEN] = { 0, 1, 4, 2 };
    TEST_ASSERT_EQUAL_INT(-1, pair_pattern_index(bad));
    TEST_ASSERT_EQUAL_INT(-1, pair_pattern_index(NULL));
}

TEST_CASE("pair sas: digest to (A, B), big-endian u64 mod 1225", "[pair]")
{
    struct {
        uint8_t d[8];
        uint8_t a, b;
    } cases[] = {
        { { 0, 0, 0, 0, 0, 0, 0, 0 }, 0, 0 },
        { { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }, 15, 15 }, /* 2^64-1 mod 1225 = 540 */
        { { 1, 2, 3, 4, 5, 6, 7, 8 }, 12, 11 },
        { { 0, 0, 0, 0, 0, 0, 0x04, 0xc8 }, 34, 34 }, /* 1224 */
        { { 0, 0, 0, 0, 0, 0, 0x04, 0xc9 }, 0, 0 },   /* 1225 */
        { { 0x80, 0, 0, 0, 0, 0, 0, 0 }, 25, 8 },     /* 2^63: big-endian, not little-endian */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t a = 99;
        uint8_t b = 99;
        pair_sas_from_digest(cases[i].d, &a, &b);
        TEST_ASSERT_EQUAL_UINT8(cases[i].a, a);
        TEST_ASSERT_EQUAL_UINT8(cases[i].b, b);
    }
    uint8_t a = 99;
    pair_sas_from_digest(cases[2].d, &a, NULL); /* NULL outputs are allowed */
    TEST_ASSERT_EQUAL_UINT8(12, a);
}

TEST_CASE("matrix: x/y of vertical and horizontal serpentine, invalid input", "[matrix]")
{
    matrix_layout_t m = layout_32x8(true);
    uint16_t x = 0;
    uint16_t y = 0;
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 0, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(0, x);
    TEST_ASSERT_EQUAL_UINT16(0, y);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 7, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(0, x);
    TEST_ASSERT_EQUAL_UINT16(7, y);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 8, &x, &y)); /* column 1 runs back up */
    TEST_ASSERT_EQUAL_UINT16(1, x);
    TEST_ASSERT_EQUAL_UINT16(7, y);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 255, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(31, x);
    TEST_ASSERT_EQUAL_UINT16(0, y);
    m.serpentine = false;
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 8, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(1, x);
    TEST_ASSERT_EQUAL_UINT16(0, y);

    m = layout_32x8(false);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 31, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(31, x);
    TEST_ASSERT_EQUAL_UINT16(0, y);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 32, &x, &y)); /* row 1 runs backwards */
    TEST_ASSERT_EQUAL_UINT16(31, x);
    TEST_ASSERT_EQUAL_UINT16(1, y);
    TEST_ASSERT_TRUE(matrix_xy_of(&m, 63, &x, &y));
    TEST_ASSERT_EQUAL_UINT16(0, x);
    TEST_ASSERT_EQUAL_UINT16(1, y);

    TEST_ASSERT_FALSE(matrix_xy_of(&m, 256, &x, &y));
    TEST_ASSERT_FALSE(matrix_xy_of(NULL, 0, &x, &y));
    TEST_ASSERT_FALSE(matrix_xy_of(&m, 0, NULL, &y));
    m.height = 0;
    TEST_ASSERT_FALSE(matrix_xy_of(&m, 0, &x, &y));
}

TEST_CASE("pair layout: fixed strings on 32x8 vertical and horizontal serpentine", "[pair]")
{
    char s[257];
    matrix_layout_t v = layout_32x8(true);
    matrix_layout_t h = layout_32x8(false);

    /* A = 14 (RGBW) outside, B = 33 (BWWW) in the centre */
    layout_string(&v, 14, 33, s, sizeof(s));
    TEST_ASSERT_EQUAL_STRING("RRBBBBRRRRBBBBRRRRBBBBRRRRBBBBRRGGWWWWGGGGWWWWGGGGWWWWGGGGWWWWGG"
                             "BBWWWWBBBBWWWWBBBBWWWWBBBBWWWWBBWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"
                             "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWBBWWWWBBBBWWWWBBBBWWWWBBBBWWWWBB"
                             "GGWWWWGGGGWWWWGGGGWWWWGGGGWWWWGGRRBBBBRRRRBBBBRRRRBBBBRRRRBBBBRR",
                             s);
    layout_string(&h, 14, 33, s, sizeof(s));
    TEST_ASSERT_EQUAL_STRING("RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRRRRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR"
                             "BBBBWWWWWWWWWWWWWWWWWWWWWWWWBBBBBBBBWWWWWWWWWWWWWWWWWWWWWWWWBBBB"
                             "BBBBWWWWWWWWWWWWWWWWWWWWWWWWBBBBBBBBWWWWWWWWWWWWWWWWWWWWWWWWBBBB"
                             "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRRRRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR",
                             s);

    /* A = 5 (RRGB) outside, B = 20 (GGGG) in the centre */
    layout_string(&v, 5, 20, s, sizeof(s));
    TEST_ASSERT_EQUAL_STRING("RRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRR"
                             "GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGBBGGGGBBBBGGGGBBBBGGGGBBBBGGGGBB"
                             "BBGGGGBBBBGGGGBBBBGGGGBBBBGGGGBBGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGG"
                             "RRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRRRRGGGGRR",
                             s);
    layout_string(&h, 5, 20, s, sizeof(s));
    TEST_ASSERT_EQUAL_STRING("RRRRRRRRGGGGBBBBBBBBGGGGRRRRRRRRRRRRRRRRGGGGBBBBBBBBGGGGRRRRRRRR"
                             "GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGG"
                             "GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGG"
                             "RRRRRRRRGGGGBBBBBBBBGGGGRRRRRRRRRRRRRRRRGGGGBBBBBBBBGGGGRRRRRRRR",
                             s);
}

TEST_CASE("pair layout: mirror symmetric in x and y, stripes a b c d d c b a", "[pair]")
{
    const bool verticals[2] = { true, false };
    for (int k = 0; k < 2; k++) {
        const matrix_layout_t m = layout_32x8(verticals[k]);
        /* colour by (x, y) from the data line order */
        int grid[32][8];
        for (uint32_t i = 0; i < 256; i++) {
            uint16_t x = 0;
            uint16_t y = 0;
            TEST_ASSERT_TRUE(matrix_xy_of(&m, i, &x, &y));
            grid[x][y] = pair_led_color(&m, i, 14, 33);
        }
        for (int x = 0; x < 32; x++) {
            for (int y = 0; y < 8; y++) {
                TEST_ASSERT_EQUAL_INT(grid[x][y], grid[31 - x][y]);
                TEST_ASSERT_EQUAL_INT(grid[x][y], grid[x][7 - y]);
                /* outer rows 0, 1, 6, 7 show A = RGBW, centre rows show B = BWWW */
                const bool outer = y < 2 || y >= 6;
                const int slot = x / 4 < 4 ? x / 4 : 7 - x / 4;
                const uint8_t bwww[PAIR_PATTERN_LEN] = { PAIR_COLOR_B, PAIR_COLOR_W, PAIR_COLOR_W, PAIR_COLOR_W };
                TEST_ASSERT_EQUAL_INT(outer ? PATTERN_RGBW[slot] : bwww[slot], grid[x][y]);
            }
        }
    }
    const matrix_layout_t m = layout_32x8(true);
    TEST_ASSERT_EQUAL_INT(-1, pair_led_color(&m, 256, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, pair_led_color(&m, 0, 35, 0));
    TEST_ASSERT_EQUAL_INT(-1, pair_led_color(&m, 0, 0, 35));
    TEST_ASSERT_EQUAL_INT(-1, pair_led_color(NULL, 0, 0, 0));
}

TEST_CASE("groups: four colour groups share one factor, empty and zero groups", "[light]")
{
    light_power_cfg_t cfg;
    cfg.current_limit_ma = 1000;
    cfg.ma_per_channel = 20;
    cfg.idle_ma = 1;
    light_state_t col[4];
    memset(col, 0, sizeof(col));
    for (int i = 0; i < 4; i++) {
        col[i].on = true;
        col[i].brightness = 128;
    }
    col[0].r = 255;
    col[1].g = 255;
    col[2].b = 255;
    col[3].w = 255;
    const light_state_t *const states[4] = { &col[0], &col[1], &col[2], &col[3] };
    const uint32_t counts[4] = { 64, 64, 64, 64 };
    light_pixel_t out[4];
    uint32_t ma = 0;
    bool lim = false;
    light_groups_output(states, counts, 4, &cfg, out, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(1000, ma);
    TEST_ASSERT_EQUAL_UINT8(out[0].r, out[1].g);
    TEST_ASSERT_EQUAL_UINT8(out[0].r, out[2].b);
    TEST_ASSERT_EQUAL_UINT8(out[0].r, out[3].w);
    TEST_ASSERT_EQUAL_UINT8(0, out[0].g);
    TEST_ASSERT_EQUAL_UINT8(0, out[3].r);

    /* under the 10 A default: brightness 128 gives channel 128, 256 * 128 * 20 / 255 + 256 mA */
    cfg.current_limit_ma = 10000;
    light_groups_output(states, counts, 4, &cfg, out, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT8(128, out[0].r);
    TEST_ASSERT_EQUAL_UINT8(128, out[3].w);
    TEST_ASSERT_EQUAL_UINT32(256u * 128u * 20u / 255u + 256u, ma);

    /* empty groups and no groups */
    const uint32_t none[4] = { 0, 0, 0, 0 };
    light_groups_output(states, none, 4, &cfg, out, &ma, &lim);
    TEST_ASSERT_EQUAL_UINT32(0, ma);
    TEST_ASSERT_FALSE(lim);
    light_groups_output(NULL, NULL, 0, &cfg, NULL, &ma, &lim);
    TEST_ASSERT_EQUAL_UINT32(0, ma);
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
