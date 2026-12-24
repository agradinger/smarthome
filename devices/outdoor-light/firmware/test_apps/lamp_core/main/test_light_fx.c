/* Unit tests for the light modes: frames of gradient, rainbow and christmas, and the frame current limit. */
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "lamp_core.h"
#include "lamp_fx.h"
#include "lamp_matrix.h"

#define FX_W 32
#define FX_H 8
#define FX_LEDS (FX_W * FX_H)

static const light_power_cfg_t FX_CFG = {
    .current_limit_ma = 10000,
    .ma_per_channel = 20,
    .idle_ma = 1,
};

static matrix_layout_t fx_layout(void)
{
    matrix_layout_t m;
    m.width = FX_W;
    m.height = FX_H;
    m.vertical = true;
    m.serpentine = true;
    return m;
}

static light_state_t fx_state(uint8_t mode)
{
    light_state_t s = light_default();
    s.mode = mode;
    s.brightness = 255;
    return s;
}

/* Colour of column x (all rows must agree), from a full frame. */
static light_pixel_t column_px(const matrix_layout_t *m, const light_pixel_t *frame, uint16_t col)
{
    light_pixel_t first = { 0 };
    bool seen = false;
    for (uint32_t i = 0; i < FX_LEDS; i++) {
        uint16_t x = 0;
        uint16_t y = 0;
        TEST_ASSERT_TRUE(matrix_xy_of(m, i, &x, &y));
        if (x != col) {
            continue;
        }
        if (!seen) {
            first = frame[i];
            seen = true;
        } else {
            TEST_ASSERT_EQUAL_MEMORY(&first, &frame[i], sizeof(first));
        }
    }
    TEST_ASSERT_TRUE(seen);
    return first;
}

static bool px_equal(const light_pixel_t *a, const light_pixel_t *b)
{
    return a->r == b->r && a->g == b->g && a->b == b->b && a->w == b->w;
}

static bool px_near(light_pixel_t p, uint8_t r, uint8_t g, uint8_t b, int tol)
{
    return abs((int)p.r - r) <= tol && abs((int)p.g - g) <= tol && abs((int)p.b - b) <= tol;
}

TEST_CASE("fx: mode 4 is invalid, gradient and christmas move above speed 0, rainbow only in fade", "[light_fx]")
{
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_COLOR));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_GRADIENT));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_RAINBOW));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_CHRISTMAS));
    TEST_ASSERT_FALSE(light_mode_valid(4));
    TEST_ASSERT_FALSE(light_mode_valid(255));
    for (uint8_t fade = 0; fade <= 1; fade++) {
        TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_COLOR, 128, fade));
        TEST_ASSERT_TRUE(light_mode_moves(LIGHT_MODE_GRADIENT, 1, fade));
        TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_GRADIENT, 0, fade));
        TEST_ASSERT_TRUE(light_mode_moves(LIGHT_MODE_CHRISTMAS, 128, fade));
        TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_CHRISTMAS, 0, fade));
        TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_RAINBOW, 0, fade));
        TEST_ASSERT_FALSE(light_mode_moves(4, 128, fade));
    }
    TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_RAINBOW, 255, 0)); /* spread: static */
    TEST_ASSERT_TRUE(light_mode_moves(LIGHT_MODE_RAINBOW, 1, 1));    /* fade: moves */
}

TEST_CASE("fx: colour is uniform, LEDs beyond the matrix are off", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_COLOR);
    s.r = 1;
    s.g = 2;
    s.b = 3;
    s.w = 4;
    static light_pixel_t frame[FX_LEDS + 4];
    memset(frame, 0xAA, sizeof(frame));
    light_fx_frame(&s, &m, FX_LEDS + 4, 1234, frame);
    const light_pixel_t want = { 1, 2, 3, 4 };
    for (uint32_t i = 0; i < FX_LEDS; i++) {
        TEST_ASSERT_TRUE(px_equal(&want, &frame[i]));
    }
    const light_pixel_t off = { 0 };
    for (uint32_t i = FX_LEDS; i < FX_LEDS + 4; i++) {
        TEST_ASSERT_TRUE(px_equal(&off, &frame[i]));
    }
}

TEST_CASE("fx: gradient runs from A on column 0 to B on the last column, monotonic", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_GRADIENT);
    s.r = 255;
    s.g = 10;
    s.b = 0;
    s.w = 77;
    s.r2 = 0;
    s.g2 = 200;
    s.b2 = 255;
    static light_pixel_t frame[FX_LEDS];
    light_fx_frame(&s, &m, FX_LEDS, 0, frame);
    const light_pixel_t c0 = column_px(&m, frame, 0);
    const light_pixel_t cl = column_px(&m, frame, FX_W - 1);
    const light_pixel_t a = { 255, 10, 0, 77 };
    const light_pixel_t b = { 0, 200, 255, 77 };
    TEST_ASSERT_TRUE(px_equal(&a, &c0));
    TEST_ASSERT_TRUE(px_equal(&b, &cl));
    light_pixel_t prev = c0;
    for (uint16_t x = 1; x < FX_W; x++) {
        const light_pixel_t c = column_px(&m, frame, x);
        TEST_ASSERT_TRUE(c.r <= prev.r);
        TEST_ASSERT_TRUE(c.g >= prev.g);
        TEST_ASSERT_TRUE(c.b >= prev.b);
        TEST_ASSERT_EQUAL_UINT8(77, c.w);
        prev = c;
    }
    /* the middle is about half way */
    const light_pixel_t mid = column_px(&m, frame, 16);
    TEST_ASSERT_TRUE(px_near(mid, 123, 108, 132, 2));
}

static light_state_t grad_state(uint8_t speed)
{
    light_state_t s = fx_state(LIGHT_MODE_GRADIENT);
    s.r = 255;
    s.g = 10;
    s.b = 0;
    s.w = 77;
    s.r2 = 0;
    s.g2 = 200;
    s.b2 = 255;
    s.speed = speed;
    return s;
}

TEST_CASE("fx: gradient at speed 0 is the static picture at any time", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t still[FX_LEDS];
    static light_pixel_t f[FX_LEDS];
    const light_state_t s0 = grad_state(0);
    light_fx_frame(&s0, &m, FX_LEDS, 0, still);
    static const uint32_t times[] = { 1, 40, 31000, 123456, 0x7FFFFFFFu, 0xFFFFFFFFu };
    for (size_t k = 0; k < sizeof(times) / sizeof(times[0]); k++) {
        light_fx_frame(&s0, &m, FX_LEDS, times[k], f);
        TEST_ASSERT_EQUAL_MEMORY(still, f, sizeof(f));
    }
    /* the static picture itself: A on column 0, B on column 31, linear (rounded) in between */
    for (uint16_t x = 0; x < FX_W; x++) {
        const light_pixel_t c = column_px(&m, still, x);
        TEST_ASSERT_EQUAL_UINT8((255u * (31u - x) + 15u) / 31u, c.r);
        TEST_ASSERT_EQUAL_UINT8((10u * (31u - x) + 200u * x + 15u) / 31u, c.g);
        TEST_ASSERT_EQUAL_UINT8((255u * x + 15u) / 31u, c.b);
        TEST_ASSERT_EQUAL_UINT8(77, c.w);
    }
}

TEST_CASE("fx: moving gradient starts as the static picture, scrolls A-B-A, never jumps", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t still[FX_LEDS];
    static light_pixel_t f[FX_LEDS];
    static light_pixel_t prev[FX_LEDS];
    const light_state_t s0 = grad_state(0);
    light_fx_frame(&s0, &m, FX_LEDS, 0, still);
    const light_state_t s = grad_state(32); /* 1 column per second */
    light_fx_frame(&s, &m, FX_LEDS, 0, f);
    TEST_ASSERT_EQUAL_MEMORY(still, f, sizeof(f)); /* offset 0 */
    light_fx_frame(&s, &m, FX_LEDS, 1000, f);
    TEST_ASSERT_FALSE(memcmp(still, f, sizeof(f)) == 0);
    /* one column on: column x + 1 shows what column x showed */
    for (uint16_t x = 0; x + 1 < FX_W; x++) {
        const light_pixel_t a = column_px(&m, still, x);
        const light_pixel_t b = column_px(&m, f, (uint16_t)(x + 1));
        TEST_ASSERT_TRUE(px_equal(&a, &b));
    }
    /* column 0 comes from the mirrored half: it shows what column 1 showed (triangle, no jump to B) */
    const light_pixel_t c1 = column_px(&m, still, 1);
    const light_pixel_t f0 = column_px(&m, f, 0);
    TEST_ASSERT_TRUE(px_equal(&c1, &f0));
    /* half a period (31 columns, 31 s) on: B on column 0, A on column 31 */
    light_fx_frame(&s, &m, FX_LEDS, 31000, f);
    const light_pixel_t a = { 255, 10, 0, 77 };
    const light_pixel_t b = { 0, 200, 255, 77 };
    const light_pixel_t h0 = column_px(&m, f, 0);
    const light_pixel_t h31 = column_px(&m, f, FX_W - 1);
    TEST_ASSERT_TRUE(px_equal(&b, &h0));
    TEST_ASSERT_TRUE(px_equal(&a, &h31));
    /* a full period (62 columns, 62 s) on: the static picture again */
    light_fx_frame(&s, &m, FX_LEDS, 62000, f);
    TEST_ASSERT_EQUAL_MEMORY(still, f, sizeof(f));
    /* continuous: 1/32 column steps over more than a full period change every channel by at most 2 */
    const light_state_t slow = grad_state(1); /* 1/32 column per second: one step per 1000 ms */
    light_fx_frame(&slow, &m, FX_LEDS, 0, prev);
    for (uint32_t t = 1000; t <= 2100000u; t += 1000) {
        light_fx_frame(&slow, &m, FX_LEDS, t, f);
        for (uint32_t i = 0; i < FX_LEDS; i++) {
            TEST_ASSERT_TRUE(abs((int)f[i].r - prev[i].r) <= 2);
            TEST_ASSERT_TRUE(abs((int)f[i].g - prev[i].g) <= 2);
            TEST_ASSERT_TRUE(abs((int)f[i].b - prev[i].b) <= 2);
            TEST_ASSERT_EQUAL_UINT8(77, f[i].w);
        }
        memcpy(prev, f, sizeof(prev));
    }
}

TEST_CASE("fx: retime keeps the moving gradient where it is", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t before[FX_LEDS];
    static light_pixel_t after[FX_LEDS];
    static const uint8_t speeds[] = { 1, 32, 128, 255 };
    for (size_t a = 0; a < sizeof(speeds); a++) {
        for (size_t b = 0; b < sizeof(speeds); b++) {
            const uint32_t t = 0xFFFFF000u - 7777u * (uint32_t)a;
            light_state_t s = grad_state(speeds[a]);
            light_fx_frame(&s, &m, FX_LEDS, t, before);
            const uint32_t t2 = light_fx_retime(LIGHT_MODE_GRADIENT, 0, &m, t, speeds[a], speeds[b]);
            TEST_ASSERT_TRUE(t2 <= 62u * 256u * 1000u / 8u); /* one period at speed 1 at most */
            s.speed = speeds[b];
            light_fx_frame(&s, &m, FX_LEDS, t2, after);
            for (uint32_t i = 0; i < FX_LEDS; i++) {
                TEST_ASSERT_TRUE(abs((int)before[i].r - after[i].r) <= 3);
                TEST_ASSERT_TRUE(abs((int)before[i].g - after[i].g) <= 3);
                TEST_ASSERT_TRUE(abs((int)before[i].b - after[i].b) <= 3);
            }
        }
    }
    /* from speed 0 (the static picture) to moving: it starts at the static picture */
    TEST_ASSERT_EQUAL_UINT32(0, light_fx_retime(LIGHT_MODE_GRADIENT, 0, &m, 99999, 0, 64));
}

TEST_CASE("fx: christmas has no white, red, gold and green bands hold their colour", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_CHRISTMAS);
    static light_pixel_t f[FX_LEDS];
    for (uint32_t sp = 0; sp <= 255; sp += 51) {
        s.speed = (uint8_t)sp;
        for (uint32_t t = 0; t < 70000; t += 113) {
            light_fx_frame(&s, &m, FX_LEDS, t, f);
            for (uint32_t i = 0; i < FX_LEDS; i++) {
                TEST_ASSERT_EQUAL_UINT8(0, f[i].w);
                TEST_ASSERT_EQUAL_UINT8(0, f[i].b);
                TEST_ASSERT_TRUE((uint32_t)f[i].r + f[i].g + f[i].b + f[i].w <= 255);
            }
        }
    }
    /* at time 0: columns 0..2 red, 4..6 gold, 8..10 green, 12..14 gold, blends on columns 3, 7, 11, 15 */
    s.speed = 0;
    light_fx_frame(&s, &m, FX_LEDS, 0, f);
    const light_pixel_t red = { 255, 0, 0, 0 };
    const light_pixel_t gold = { 200, 55, 0, 0 };
    const light_pixel_t green = { 0, 255, 0, 0 };
    const light_pixel_t *want[4] = { &red, &gold, &green, &gold };
    for (uint16_t band = 0; band < 4; band++) {
        for (uint16_t k = 0; k < 3; k++) {
            const light_pixel_t c = column_px(&m, f, (uint16_t)(band * 4 + k));
            TEST_ASSERT_TRUE(px_equal(want[band], &c));
        }
    }
}

/* Every LED of the matrix has the same colour; returns it. */
static light_pixel_t uniform_px(const light_pixel_t *frame)
{
    for (uint32_t i = 1; i < FX_LEDS; i++) {
        TEST_ASSERT_EQUAL_MEMORY(&frame[0], &frame[i], sizeof(frame[0]));
    }
    return frame[0];
}

TEST_CASE("fx: fade shows column 0's colour of the spread picture on the whole matrix", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t spread[FX_LEDS];
    static light_pixel_t fade[FX_LEDS];
    static const uint8_t modes[] = { LIGHT_MODE_GRADIENT, LIGHT_MODE_CHRISTMAS };
    static const uint32_t times[] = { 0, 40, 777, 4000, 15500, 31000, 123456, 0xFFFFFFFFu };
    for (size_t k = 0; k < sizeof(modes); k++) {
        light_state_t s = grad_state(128);
        s.mode = modes[k];
        for (size_t j = 0; j < sizeof(times) / sizeof(times[0]); j++) {
            s.fade = 0;
            light_fx_frame(&s, &m, FX_LEDS, times[j], spread);
            s.fade = 1;
            light_fx_frame(&s, &m, FX_LEDS, times[j], fade);
            const light_pixel_t want = column_px(&m, spread, 0);
            const light_pixel_t got = uniform_px(fade);
            TEST_ASSERT_TRUE(px_equal(&want, &got));
        }
    }
    /* gradient fade: A at time 0, B half a period later (31 columns at 1 column per second) */
    light_state_t g = grad_state(32);
    g.fade = 1;
    const light_pixel_t a = { 255, 10, 0, 77 };
    const light_pixel_t b = { 0, 200, 255, 77 };
    light_fx_frame(&g, &m, FX_LEDS, 0, fade);
    const light_pixel_t g0 = uniform_px(fade);
    TEST_ASSERT_TRUE(px_equal(&a, &g0));
    light_fx_frame(&g, &m, FX_LEDS, 31000, fade);
    const light_pixel_t g31 = uniform_px(fade);
    TEST_ASSERT_TRUE(px_equal(&b, &g31));
    /* speed 0: fade stands still on A */
    g.speed = 0;
    light_fx_frame(&g, &m, FX_LEDS, 31000, fade);
    const light_pixel_t gs = uniform_px(fade);
    TEST_ASSERT_TRUE(px_equal(&a, &gs));
    /* colour mode ignores fade */
    light_state_t c = fx_state(LIGHT_MODE_COLOR);
    c.fade = 1;
    c.r = 9;
    light_fx_frame(&c, &m, FX_LEDS, 5000, fade);
    const light_pixel_t cw = { 9, 0, 0, 255 };
    const light_pixel_t cg = uniform_px(fade);
    TEST_ASSERT_TRUE(px_equal(&cw, &cg));
}

TEST_CASE("fx: rainbow spread is static, rainbow fade runs through the hues", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t still[FX_LEDS];
    static light_pixel_t f[FX_LEDS];
    light_state_t s = fx_state(LIGHT_MODE_RAINBOW);
    s.speed = 255;
    light_fx_frame(&s, &m, FX_LEDS, 0, still);
    light_fx_frame(&s, &m, FX_LEDS, 54321, f);
    TEST_ASSERT_EQUAL_MEMORY(still, f, sizeof(f));
    /* fade at 1 column per second: after k seconds the whole matrix shows what spread shows on column 32 - k */
    s.fade = 1;
    s.speed = 32;
    for (uint32_t k = 0; k < FX_W; k++) {
        light_fx_frame(&s, &m, FX_LEDS, k * 1000u, f);
        const light_pixel_t want = column_px(&m, still, (uint16_t)((FX_W - k) % FX_W));
        const light_pixel_t got = uniform_px(f);
        TEST_ASSERT_TRUE(px_equal(&want, &got));
    }
    /* speed 0: red, still */
    s.speed = 0;
    light_fx_frame(&s, &m, FX_LEDS, 54321, f);
    const light_pixel_t red = { 255, 0, 0, 0 };
    const light_pixel_t r0 = uniform_px(f);
    TEST_ASSERT_TRUE(px_equal(&red, &r0));
}

TEST_CASE("fx: fade never jumps, a full cycle of every mode in small steps", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t f[FX_LEDS];
    static const uint8_t modes[] = { LIGHT_MODE_GRADIENT, LIGHT_MODE_RAINBOW, LIGHT_MODE_CHRISTMAS };
    static const uint32_t cycle_cols[] = { 62, 32, 16 };
    for (size_t k = 0; k < sizeof(modes); k++) {
        light_state_t s = grad_state(1); /* 1/32 column per second: 8/256 column per 1000 ms step */
        s.mode = modes[k];
        s.fade = 1;
        light_fx_frame(&s, &m, FX_LEDS, 0, f);
        const light_pixel_t first = uniform_px(f);
        light_pixel_t prev = first;
        const uint32_t end = cycle_cols[k] * 32000u; /* one full cycle */
        for (uint32_t t = 1000; t <= end; t += 1000) {
            light_fx_frame(&s, &m, FX_LEDS, t, f);
            const light_pixel_t c = f[0];
            TEST_ASSERT_TRUE(abs((int)c.r - prev.r) <= 6);
            TEST_ASSERT_TRUE(abs((int)c.g - prev.g) <= 6);
            TEST_ASSERT_TRUE(abs((int)c.b - prev.b) <= 6);
            TEST_ASSERT_TRUE(abs((int)c.w - prev.w) <= 6);
            prev = c;
        }
        TEST_ASSERT_TRUE(px_equal(&first, &prev)); /* back at the start after one cycle: no jump at the wrap */
    }
}

TEST_CASE("fx: a fade frame through the current limit equals light_output for its colour", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t f[FX_LEDS];
    static const uint8_t modes[] = { LIGHT_MODE_GRADIENT, LIGHT_MODE_RAINBOW, LIGHT_MODE_CHRISTMAS };
    static const uint8_t bris[] = { 13, 128, 255 };
    for (size_t k = 0; k < sizeof(modes); k++) {
        for (size_t j = 0; j < sizeof(bris); j++) {
            for (uint32_t t = 0; t < 20000; t += 1300) {
                light_state_t s = grad_state(200);
                s.mode = modes[k];
                s.fade = 1;
                s.w = 255; /* gradient: full white on top, so the limit matters */
                s.brightness = bris[j];
                light_fx_frame(&s, &m, FX_LEDS, t, f);
                const light_pixel_t raw = uniform_px(f);
                light_state_t u = light_default();
                u.brightness = s.brightness;
                u.r = raw.r;
                u.g = raw.g;
                u.b = raw.b;
                u.w = raw.w;
                uint32_t ma_ref = 0;
                bool lim_ref = false;
                const light_pixel_t ref = light_output(&u, &FX_CFG, FX_LEDS, &ma_ref, &lim_ref);
                uint32_t ma = 0;
                bool lim = false;
                light_pixels_output(f, FX_LEDS, true, s.brightness, &FX_CFG, &ma, &lim);
                TEST_ASSERT_EQUAL_UINT32(ma_ref, ma);
                TEST_ASSERT_EQUAL(lim_ref, lim);
                TEST_ASSERT_TRUE(ma <= 10000);
                const light_pixel_t got = uniform_px(f);
                TEST_ASSERT_TRUE(px_equal(&ref, &got));
            }
        }
    }
}

TEST_CASE("fx: retime in fade keeps the colour, rainbow fade too", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t before[FX_LEDS];
    static light_pixel_t after[FX_LEDS];
    static const uint8_t modes[] = { LIGHT_MODE_GRADIENT, LIGHT_MODE_RAINBOW, LIGHT_MODE_CHRISTMAS };
    for (size_t k = 0; k < sizeof(modes); k++) {
        light_state_t s = grad_state(255);
        s.mode = modes[k];
        s.fade = 1;
        const uint32_t t = 0x7FFFF000u;
        light_fx_frame(&s, &m, FX_LEDS, t, before);
        const uint32_t t2 = light_fx_retime(modes[k], 1, &m, t, 255, 3);
        s.speed = 3;
        light_fx_frame(&s, &m, FX_LEDS, t2, after);
        TEST_ASSERT_TRUE(abs((int)before[0].r - after[0].r) <= 12);
        TEST_ASSERT_TRUE(abs((int)before[0].g - after[0].g) <= 12);
        TEST_ASSERT_TRUE(abs((int)before[0].b - after[0].b) <= 12);
    }
    TEST_ASSERT_EQUAL_UINT32(777, light_fx_retime(LIGHT_MODE_RAINBOW, 0, &m, 777, 100, 50)); /* spread: still */
}

TEST_CASE("fx: gradient on the horizontal layout uses the same columns", "[light_fx]")
{
    matrix_layout_t m = fx_layout();
    m.vertical = false;
    light_state_t s = fx_state(LIGHT_MODE_GRADIENT);
    s.r = 0;
    s.g = 0;
    s.b = 0;
    s.r2 = 255;
    static light_pixel_t frame[FX_LEDS];
    light_fx_frame(&s, &m, FX_LEDS, 0, frame);
    TEST_ASSERT_EQUAL_UINT8(0, column_px(&m, frame, 0).r);
    TEST_ASSERT_EQUAL_UINT8(255, column_px(&m, frame, FX_W - 1).r);
}

TEST_CASE("fx: rainbow starts red on column 0, is static and has all 6 hues", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_RAINBOW);
    s.speed = 255;
    static light_pixel_t f0[FX_LEDS];
    static light_pixel_t f1[FX_LEDS];
    light_fx_frame(&s, &m, FX_LEDS, 0, f0);
    light_fx_frame(&s, &m, FX_LEDS, 987654, f1);
    TEST_ASSERT_EQUAL_MEMORY(f0, f1, sizeof(f0));
    const light_pixel_t red = { 255, 0, 0, 0 };
    const light_pixel_t c0 = column_px(&m, f0, 0);
    TEST_ASSERT_TRUE(px_equal(&red, &c0));
    static const uint8_t hues[6][3] = {
        { 255, 0, 0 }, { 255, 255, 0 }, { 0, 255, 0 }, { 0, 255, 255 }, { 0, 0, 255 }, { 255, 0, 255 },
    };
    for (size_t h = 0; h < 6; h++) {
        bool found = false;
        for (uint16_t x = 0; x < FX_W && !found; x++) {
            found = px_near(column_px(&m, f0, x), hues[h][0], hues[h][1], hues[h][2], 20);
        }
        TEST_ASSERT_TRUE_MESSAGE(found, "hue missing");
    }
    for (uint32_t i = 0; i < FX_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, f0[i].w);
    }
}

TEST_CASE("fx: christmas scrolls with time, stands still at speed 0, channel sum at most 255", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_CHRISTMAS);
    s.speed = 128;
    static light_pixel_t f0[FX_LEDS];
    static light_pixel_t f1[FX_LEDS];
    light_fx_frame(&s, &m, FX_LEDS, 0, f0);
    light_fx_frame(&s, &m, FX_LEDS, 500, f1); /* 2 columns at speed 128 */
    TEST_ASSERT_FALSE(memcmp(f0, f1, sizeof(f0)) == 0);
    /* it scrolls towards the higher columns: column x + 2 at 500 ms shows column x at 0 ms */
    for (uint16_t x = 0; x + 2 < FX_W; x++) {
        const light_pixel_t a = column_px(&m, f0, x);
        const light_pixel_t b = column_px(&m, f1, (uint16_t)(x + 2));
        TEST_ASSERT_TRUE(px_equal(&a, &b));
    }
    /* column 0 at time 0: red; the cycle repeats every 16 columns */
    const light_pixel_t red = { 255, 0, 0, 0 };
    const light_pixel_t c0 = column_px(&m, f0, 0);
    TEST_ASSERT_TRUE(px_equal(&red, &c0));
    for (uint16_t x = 0; x + 16 < FX_W; x++) {
        const light_pixel_t a = column_px(&m, f0, x);
        const light_pixel_t b = column_px(&m, f0, (uint16_t)(x + 16));
        TEST_ASSERT_TRUE(px_equal(&a, &b));
    }
    /* channel sum at every speed and time */
    for (uint32_t sp = 0; sp <= 255; sp += 17) {
        s.speed = (uint8_t)sp;
        for (uint32_t t = 0; t < 20000; t += 37) {
            light_fx_frame(&s, &m, FX_LEDS, t, f1);
            for (uint32_t i = 0; i < FX_LEDS; i++) {
                TEST_ASSERT_TRUE((uint32_t)f1[i].r + f1[i].g + f1[i].b + f1[i].w <= 255);
            }
        }
    }
    /* speed 0: no motion */
    s.speed = 0;
    light_fx_frame(&s, &m, FX_LEDS, 0, f0);
    light_fx_frame(&s, &m, FX_LEDS, 123456, f1);
    TEST_ASSERT_EQUAL_MEMORY(f0, f1, sizeof(f0));
    /* a higher speed moves further in the same time */
    s.speed = 32; /* 1 column per second */
    light_fx_frame(&s, &m, FX_LEDS, 1000, f0);
    s.speed = 0;
    light_fx_frame(&s, &m, FX_LEDS, 0, f1);
    for (uint16_t x = 0; x + 1 < FX_W; x++) {
        const light_pixel_t a = column_px(&m, f1, x);
        const light_pixel_t b = column_px(&m, f0, (uint16_t)(x + 1));
        TEST_ASSERT_TRUE(px_equal(&a, &b));
    }
}

TEST_CASE("fx: retime keeps the christmas picture when the speed changes", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_CHRISTMAS);
    static light_pixel_t before[FX_LEDS];
    static light_pixel_t after[FX_LEDS];
    static const uint8_t speeds[] = { 1, 7, 32, 128, 200, 255 };
    for (size_t a = 0; a < sizeof(speeds); a++) {
        for (size_t b = 0; b < sizeof(speeds); b++) {
            const uint32_t t = 3600000u + 12345u * (uint32_t)a;
            s.speed = speeds[a];
            light_fx_frame(&s, &m, FX_LEDS, t, before);
            const uint32_t t2 = light_fx_retime(LIGHT_MODE_CHRISTMAS, 0, &m, t, speeds[a], speeds[b]);
            s.speed = speeds[b];
            light_fx_frame(&s, &m, FX_LEDS, t2, after);
            for (uint32_t i = 0; i < FX_LEDS; i++) { /* off by less than 3/256 column: a small colour step */
                TEST_ASSERT_TRUE(abs((int)before[i].r - after[i].r) <= 12);
                TEST_ASSERT_TRUE(abs((int)before[i].g - after[i].g) <= 12);
                TEST_ASSERT_TRUE(abs((int)before[i].w - after[i].w) <= 12);
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32(777, light_fx_retime(LIGHT_MODE_CHRISTMAS, 0, &m, 777, 100, 0));
    TEST_ASSERT_EQUAL_UINT32(777, light_fx_retime(LIGHT_MODE_RAINBOW, 0, &m, 777, 100, 50));
}

TEST_CASE("fx: frame output equals light_output for uniform frames", "[light_fx]")
{
    static const uint8_t mixes[][4] = {
        { 0, 0, 0, 255 }, { 255, 255, 255, 255 }, { 255, 90, 0, 60 }, { 0, 0, 0, 0 }, { 1, 2, 3, 4 },
    };
    static const uint8_t bris[] = { 0, 1, 13, 128, 153, 255 };
    static light_pixel_t frame[FX_LEDS];
    for (size_t k = 0; k < sizeof(mixes) / sizeof(mixes[0]); k++) {
        for (size_t j = 0; j < sizeof(bris); j++) {
            for (int on = 0; on <= 1; on++) {
                light_state_t s = light_default();
                s.on = on != 0;
                s.brightness = bris[j];
                s.r = mixes[k][0];
                s.g = mixes[k][1];
                s.b = mixes[k][2];
                s.w = mixes[k][3];
                uint32_t ma_ref = 0;
                bool lim_ref = false;
                const light_pixel_t ref = light_output(&s, &FX_CFG, FX_LEDS, &ma_ref, &lim_ref);
                for (uint32_t i = 0; i < FX_LEDS; i++) {
                    frame[i].r = s.r;
                    frame[i].g = s.g;
                    frame[i].b = s.b;
                    frame[i].w = s.w;
                }
                uint32_t ma = 0;
                bool lim = false;
                light_pixels_output(frame, FX_LEDS, s.on, s.brightness, &FX_CFG, &ma, &lim);
                TEST_ASSERT_EQUAL_UINT32(ma_ref, ma);
                TEST_ASSERT_EQUAL(lim_ref, lim);
                for (uint32_t i = 0; i < FX_LEDS; i++) {
                    TEST_ASSERT_TRUE(px_equal(&ref, &frame[i]));
                }
            }
        }
    }
}

TEST_CASE("fx: every mode stays within 10000 mA, a full RGBW gradient too", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t frame[FX_LEDS];
    for (uint8_t mode = 0; mode < LIGHT_MODE_COUNT; mode++) {
        for (uint32_t bri = 0; bri <= 255; bri += 15) {
            for (uint32_t t = 0; t < 4000; t += 400) {
                light_state_t s = fx_state(mode);
                s.brightness = (uint8_t)bri;
                s.r = 255;
                s.g = 255;
                s.b = 255;
                s.w = 255;
                s.r2 = 255;
                s.g2 = 255;
                s.b2 = 255;
                s.speed = 255;
                light_fx_frame(&s, &m, FX_LEDS, t, frame);
                uint32_t ma = 0;
                bool lim = false;
                light_pixels_output(frame, FX_LEDS, true, s.brightness, &FX_CFG, &ma, &lim);
                TEST_ASSERT_TRUE(ma <= 10000);
                uint64_t sum = 0;
                for (uint32_t i = 0; i < FX_LEDS; i++) {
                    sum += (uint64_t)frame[i].r + frame[i].g + frame[i].b + frame[i].w;
                }
                TEST_ASSERT_TRUE(sum * 20 / 255 + FX_LEDS <= 10000); /* recomputed from the pixels */
            }
        }
    }
    /* full RGBW gradient at full brightness: limited, never dark */
    light_state_t g = fx_state(LIGHT_MODE_GRADIENT);
    g.r = 255;
    g.g = 255;
    g.b = 255;
    g.w = 255;
    g.r2 = 255;
    g.g2 = 0;
    g.b2 = 255;
    light_fx_frame(&g, &m, FX_LEDS, 0, frame);
    uint32_t ma = 0;
    bool lim = false;
    light_pixels_output(frame, FX_LEDS, true, 255, &FX_CFG, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_TRUE(ma <= 10000);
    TEST_ASSERT_TRUE(ma > 9000);
    TEST_ASSERT_TRUE(frame[0].r > 0 && frame[0].w > 0);
}

TEST_CASE("fx: off gives a dark frame with idle current", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    static light_pixel_t frame[FX_LEDS];
    const light_state_t s = fx_state(LIGHT_MODE_RAINBOW);
    light_fx_frame(&s, &m, FX_LEDS, 0, frame);
    uint32_t ma = 0;
    bool lim = true;
    light_pixels_output(frame, FX_LEDS, false, 255, &FX_CFG, &ma, &lim);
    TEST_ASSERT_EQUAL_UINT32(FX_LEDS, ma);
    TEST_ASSERT_FALSE(lim);
    for (uint32_t i = 0; i < FX_LEDS; i++) {
        TEST_ASSERT_TRUE(frame[i].r == 0 && frame[i].g == 0 && frame[i].b == 0 && frame[i].w == 0);
    }
}

TEST_CASE("fx: retime near the 32-bit time wrap and from speed 0 keeps the picture, no overflow", "[light_fx]")
{
    const matrix_layout_t m = fx_layout();
    light_state_t s = fx_state(LIGHT_MODE_CHRISTMAS);
    static light_pixel_t before[FX_LEDS];
    static light_pixel_t after[FX_LEDS];
    static const uint32_t times[] = { 0xFFFFFFFFu, 0xFFFFFFFFu - 40u, 0x80000000u, 0 };
    for (size_t k = 0; k < sizeof(times) / sizeof(times[0]); k++) {
        s.speed = 255;
        light_fx_frame(&s, &m, FX_LEDS, times[k], before);
        const uint32_t t2 = light_fx_retime(LIGHT_MODE_CHRISTMAS, 0, &m, times[k], 255, 1);
        TEST_ASSERT_TRUE(t2 <= 16u * 256u * 1000u / 8u); /* one cycle at speed 1 at most */
        s.speed = 1;
        light_fx_frame(&s, &m, FX_LEDS, t2, after);
        for (uint32_t i = 0; i < FX_LEDS; i++) {
            TEST_ASSERT_TRUE(abs((int)before[i].r - after[i].r) <= 12);
            TEST_ASSERT_TRUE(abs((int)before[i].g - after[i].g) <= 12);
            TEST_ASSERT_TRUE(abs((int)before[i].w - after[i].w) <= 12);
        }
    }
    /* speed 0 shows the frame of time 0; going to any speed keeps it */
    s.speed = 0;
    light_fx_frame(&s, &m, FX_LEDS, 99999, before);
    const uint32_t t0 = light_fx_retime(LIGHT_MODE_CHRISTMAS, 0, &m, 99999, 0, 200);
    TEST_ASSERT_EQUAL_UINT32(0, t0);
    s.speed = 200;
    light_fx_frame(&s, &m, FX_LEDS, t0, after);
    TEST_ASSERT_EQUAL_MEMORY(before, after, sizeof(before));
    TEST_ASSERT_EQUAL_UINT32(5, light_fx_retime(LIGHT_MODE_CHRISTMAS, 0, NULL, 5, 1, 2));
}

TEST_CASE("fx: invalid layout gives a dark frame, one column gradient shows A", "[light_fx]")
{
    matrix_layout_t m = fx_layout();
    m.width = 0;
    static light_pixel_t frame[FX_LEDS];
    memset(frame, 0xAA, sizeof(frame));
    for (uint8_t mode = 0; mode < LIGHT_MODE_COUNT; mode++) {
        const light_state_t s = fx_state(mode);
        light_fx_frame(&s, &m, FX_LEDS, 1000, frame);
        for (uint32_t i = 0; i < FX_LEDS; i++) {
            TEST_ASSERT_TRUE(frame[i].r == 0 && frame[i].g == 0 && frame[i].b == 0 && frame[i].w == 0);
        }
    }
    m.width = 1;
    light_state_t g = fx_state(LIGHT_MODE_GRADIENT);
    g.r = 9;
    g.g = 8;
    g.b = 7;
    light_fx_frame(&g, &m, FX_H, 0, frame);
    for (uint32_t i = 0; i < FX_H; i++) {
        TEST_ASSERT_TRUE(frame[i].r == 9 && frame[i].g == 8 && frame[i].b == 7);
    }
    light_fx_frame(&g, &m, 0, 0, NULL); /* no LEDs: nothing written */
}
