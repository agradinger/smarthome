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

TEST_CASE("fx: mode 4 is invalid, only christmas moves", "[light_fx]")
{
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_COLOR));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_GRADIENT));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_RAINBOW));
    TEST_ASSERT_TRUE(light_mode_valid(LIGHT_MODE_CHRISTMAS));
    TEST_ASSERT_FALSE(light_mode_valid(4));
    TEST_ASSERT_FALSE(light_mode_valid(255));
    TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_COLOR));
    TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_GRADIENT));
    TEST_ASSERT_FALSE(light_mode_moves(LIGHT_MODE_RAINBOW));
    TEST_ASSERT_TRUE(light_mode_moves(LIGHT_MODE_CHRISTMAS));
    TEST_ASSERT_FALSE(light_mode_moves(4));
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
            const uint32_t t2 = light_fx_retime(LIGHT_MODE_CHRISTMAS, &m, t, speeds[a], speeds[b]);
            s.speed = speeds[b];
            light_fx_frame(&s, &m, FX_LEDS, t2, after);
            for (uint32_t i = 0; i < FX_LEDS; i++) { /* off by less than 3/256 column: a small colour step */
                TEST_ASSERT_TRUE(abs((int)before[i].r - after[i].r) <= 12);
                TEST_ASSERT_TRUE(abs((int)before[i].g - after[i].g) <= 12);
                TEST_ASSERT_TRUE(abs((int)before[i].w - after[i].w) <= 12);
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32(777, light_fx_retime(LIGHT_MODE_CHRISTMAS, &m, 777, 100, 0));
    TEST_ASSERT_EQUAL_UINT32(777, light_fx_retime(LIGHT_MODE_RAINBOW, &m, 777, 100, 50));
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
        const uint32_t t2 = light_fx_retime(LIGHT_MODE_CHRISTMAS, &m, times[k], 255, 1);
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
    const uint32_t t0 = light_fx_retime(LIGHT_MODE_CHRISTMAS, &m, 99999, 0, 200);
    TEST_ASSERT_EQUAL_UINT32(0, t0);
    s.speed = 200;
    light_fx_frame(&s, &m, FX_LEDS, t0, after);
    TEST_ASSERT_EQUAL_MEMORY(before, after, sizeof(before));
    TEST_ASSERT_EQUAL_UINT32(5, light_fx_retime(LIGHT_MODE_CHRISTMAS, NULL, 5, 1, 2));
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
