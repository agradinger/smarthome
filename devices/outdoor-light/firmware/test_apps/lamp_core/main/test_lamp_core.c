/* Unit tests for lamp_core. Build with idf.py, flash, results on the console. */
#include <string.h>

#include "unity.h"
#include "lamp_core.h"

#define N_LEDS 256

static const light_power_cfg_t CFG = {
    .current_limit_ma = 10000,
    .ma_per_channel = 20,
    .idle_ma = 1,
};

TEST_CASE("default is on, brightness 153, white 255, rgb 0", "[light]")
{
    light_state_t s = light_default();
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(153, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(0, s.r);
    TEST_ASSERT_EQUAL_UINT8(0, s.g);
    TEST_ASSERT_EQUAL_UINT8(0, s.b);
    TEST_ASSERT_EQUAL_UINT8(255, s.w);
}

static void assert_is_default(light_state_t s)
{
    const light_state_t d = light_default();
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(d.brightness, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(d.r, s.r);
    TEST_ASSERT_EQUAL_UINT8(d.g, s.g);
    TEST_ASSERT_EQUAL_UINT8(d.b, s.b);
    TEST_ASSERT_EQUAL_UINT8(d.w, s.w);
}

TEST_CASE("saved light: NULL or wrong length gives the default", "[light_saved]")
{
    const uint8_t six[6] = { 200, 10, 20, 30, 40, 50 };
    assert_is_default(light_from_saved(NULL, LIGHT_SAVED_LEN));
    const uint8_t twelve[12] = { 200, 10, 20, 30, 40, 1, 1, 2, 3, 4, 1, 5 };
    assert_is_default(light_from_saved(six, 4));
    assert_is_default(light_from_saved(six, 6));
    assert_is_default(light_from_saved(twelve, 9));
    assert_is_default(light_from_saved(twelve, 12));
}

TEST_CASE("saved light: values are restored and on is true", "[light_saved]")
{
    const uint8_t saved[LIGHT_SAVED_LEN_V1] = { 200, 10, 20, 30, 40 };
    light_state_t s = light_from_saved(saved, sizeof(saved));
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(200, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(10, s.r);
    TEST_ASSERT_EQUAL_UINT8(20, s.g);
    TEST_ASSERT_EQUAL_UINT8(30, s.b);
    TEST_ASSERT_EQUAL_UINT8(40, s.w);
}

TEST_CASE("saved light: brightness raised to at least 13", "[light_saved]")
{
    static const uint8_t in[] = { 0, 12, 13, 14 };
    static const uint8_t want[] = { 13, 13, 13, 14 };
    for (size_t i = 0; i < sizeof(in); i++) {
        const uint8_t saved[LIGHT_SAVED_LEN_V1] = { in[i], 0, 0, 0, 255 };
        light_state_t s = light_from_saved(saved, sizeof(saved));
        TEST_ASSERT_TRUE(s.on);
        TEST_ASSERT_EQUAL_UINT8(want[i], s.brightness);
        TEST_ASSERT_EQUAL_UINT8(255, s.w);
    }
}

TEST_CASE("saved light: dark result gives the default", "[light_saved]")
{
    const uint8_t black[LIGHT_SAVED_LEN_V1] = { 255, 0, 0, 0, 0 };
    assert_is_default(light_from_saved(black, sizeof(black)));

    const uint8_t too_dim[LIGHT_SAVED_LEN_V1] = { 13, 0, 0, 0, 19 }; /* 19 * 13 = 247 < 255 */
    assert_is_default(light_from_saved(too_dim, sizeof(too_dim)));

    const uint8_t dim[LIGHT_SAVED_LEN_V1] = { 13, 0, 0, 0, 20 }; /* 20 * 13 = 260 */
    light_state_t s = light_from_saved(dim, sizeof(dim));
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(13, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(0, s.r);
    TEST_ASSERT_EQUAL_UINT8(0, s.g);
    TEST_ASSERT_EQUAL_UINT8(0, s.b);
    TEST_ASSERT_EQUAL_UINT8(20, s.w);
}

TEST_CASE("saved light: roundtrip ignores on", "[light_saved]")
{
    const light_state_t off = { .on = false, .brightness = 100, .r = 1, .g = 2, .b = 3, .w = 4, .mode = 1,
                                .r2 = 5, .g2 = 6, .b2 = 7, .speed = 8, .fade = 1 };
    uint8_t saved[LIGHT_SAVED_LEN] = { 0 };
    light_to_saved(&off, saved);
    static const uint8_t want[LIGHT_SAVED_LEN] = { 100, 1, 2, 3, 4, 1, 5, 6, 7, 8, 1 };
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, saved, LIGHT_SAVED_LEN);
    light_state_t s = light_from_saved(saved, sizeof(saved));
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(100, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(1, s.r);
    TEST_ASSERT_EQUAL_UINT8(2, s.g);
    TEST_ASSERT_EQUAL_UINT8(3, s.b);
    TEST_ASSERT_EQUAL_UINT8(4, s.w);
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_GRADIENT, s.mode);
    TEST_ASSERT_EQUAL_UINT8(5, s.r2);
    TEST_ASSERT_EQUAL_UINT8(6, s.g2);
    TEST_ASSERT_EQUAL_UINT8(7, s.b2);
    TEST_ASSERT_EQUAL_UINT8(8, s.speed);
    TEST_ASSERT_EQUAL_UINT8(1, s.fade);
}

TEST_CASE("saved light: a 10-byte light (before fade) loads with fade 0, a fade above 1 becomes 0", "[light_saved]")
{
    const uint8_t v2[LIGHT_SAVED_LEN_V2] = { 200, 10, 20, 30, 40, LIGHT_MODE_CHRISTMAS, 5, 6, 7, 8 };
    const light_state_t s = light_from_saved(v2, sizeof(v2));
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_CHRISTMAS, s.mode);
    TEST_ASSERT_EQUAL_UINT8(200, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(40, s.w);
    TEST_ASSERT_EQUAL_UINT8(7, s.b2);
    TEST_ASSERT_EQUAL_UINT8(8, s.speed);
    TEST_ASSERT_EQUAL_UINT8(0, s.fade);
    const uint8_t bad[LIGHT_SAVED_LEN] = { 200, 10, 20, 30, 40, LIGHT_MODE_RAINBOW, 5, 6, 7, 8, 2 };
    const light_state_t b = light_from_saved(bad, sizeof(bad));
    TEST_ASSERT_EQUAL_UINT8(0, b.fade);
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_RAINBOW, b.mode);
    TEST_ASSERT_EQUAL_UINT8(8, b.speed);
    const uint8_t v1[LIGHT_SAVED_LEN_V1] = { 200, 10, 20, 30, 40 };
    TEST_ASSERT_EQUAL_UINT8(0, light_from_saved(v1, sizeof(v1)).fade);
    TEST_ASSERT_EQUAL_UINT8(0, light_default().fade);
}

TEST_CASE("saved light: default has mode colour, end colour 0/60/255, speed 128", "[light_saved]")
{
    const light_state_t d = light_default();
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_COLOR, d.mode);
    TEST_ASSERT_EQUAL_UINT8(0, d.r2);
    TEST_ASSERT_EQUAL_UINT8(60, d.g2);
    TEST_ASSERT_EQUAL_UINT8(255, d.b2);
    TEST_ASSERT_EQUAL_UINT8(128, d.speed);
}

TEST_CASE("saved light: an old 5-byte light loads unchanged in mode colour with defaults", "[light_saved]")
{
    const uint8_t old[LIGHT_SAVED_LEN_V1] = { 90, 255, 90, 0, 60 };
    const light_state_t s = light_from_saved(old, sizeof(old));
    const light_state_t d = light_default();
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT8(90, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(255, s.r);
    TEST_ASSERT_EQUAL_UINT8(90, s.g);
    TEST_ASSERT_EQUAL_UINT8(0, s.b);
    TEST_ASSERT_EQUAL_UINT8(60, s.w);
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_COLOR, s.mode);
    TEST_ASSERT_EQUAL_UINT8(d.r2, s.r2);
    TEST_ASSERT_EQUAL_UINT8(d.g2, s.g2);
    TEST_ASSERT_EQUAL_UINT8(d.b2, s.b2);
    TEST_ASSERT_EQUAL_UINT8(d.speed, s.speed);
}

TEST_CASE("saved light: an unknown mode becomes colour and keeps the rest", "[light_saved]")
{
    const uint8_t saved[LIGHT_SAVED_LEN] = { 200, 10, 20, 30, 40, LIGHT_MODE_COUNT, 5, 6, 7, 8 };
    const light_state_t s = light_from_saved(saved, sizeof(saved));
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_COLOR, s.mode);
    TEST_ASSERT_EQUAL_UINT8(200, s.brightness);
    TEST_ASSERT_EQUAL_UINT8(10, s.r);
    TEST_ASSERT_EQUAL_UINT8(40, s.w);
    TEST_ASSERT_EQUAL_UINT8(5, s.r2);
    TEST_ASSERT_EQUAL_UINT8(6, s.g2);
    TEST_ASSERT_EQUAL_UINT8(7, s.b2);
    TEST_ASSERT_EQUAL_UINT8(8, s.speed);
    const uint8_t dark[LIGHT_SAVED_LEN] = { 200, 0, 0, 0, 0, 255, 5, 6, 7, 8 }; /* colour rule: dark */
    assert_is_default(light_from_saved(dark, sizeof(dark)));
}

TEST_CASE("saved light: dark rule per mode", "[light_saved]")
{
    /* colour: r2, g2, b2 do not count */
    const uint8_t color[LIGHT_SAVED_LEN] = { 255, 0, 0, 0, 0, LIGHT_MODE_COLOR, 255, 255, 255, 128 };
    assert_is_default(light_from_saved(color, sizeof(color)));
    /* gradient: end colour B alone keeps it */
    const uint8_t grad[LIGHT_SAVED_LEN] = { 13, 0, 0, 0, 0, LIGHT_MODE_GRADIENT, 0, 0, 20, 128 };
    const light_state_t g = light_from_saved(grad, sizeof(grad));
    TEST_ASSERT_EQUAL_UINT8(LIGHT_MODE_GRADIENT, g.mode);
    TEST_ASSERT_EQUAL_UINT8(20, g.b2);
    /* gradient: everything dark */
    const uint8_t grad_dark[LIGHT_SAVED_LEN] = { 13, 0, 0, 0, 19, LIGHT_MODE_GRADIENT, 19, 0, 0, 128 };
    assert_is_default(light_from_saved(grad_dark, sizeof(grad_dark)));
    /* palette modes: brightness rule only, black channels do not matter */
    for (uint8_t m = LIGHT_MODE_RAINBOW; m < LIGHT_MODE_COUNT; m++) {
        const uint8_t pal[LIGHT_SAVED_LEN] = { 0, 0, 0, 0, 0, m, 0, 0, 0, 0 };
        const light_state_t p = light_from_saved(pal, sizeof(pal));
        TEST_ASSERT_EQUAL_UINT8(m, p.mode);
        TEST_ASSERT_EQUAL_UINT8(LIGHT_BOOT_MIN_BRIGHTNESS, p.brightness);
        TEST_ASSERT_EQUAL_UINT8(0, p.speed);
    }
}

TEST_CASE("saved light: never dark at boot", "[light_saved]")
{
    static const uint8_t levels[] = { 0, 1, 19, 20, 255 };
    for (size_t ch = 1; ch < LIGHT_SAVED_LEN_V1; ch++) { /* r, g, b, w each alone */
        for (size_t i = 0; i < sizeof(levels); i++) {
            for (uint32_t bri = 0; bri <= 255; bri++) {
                uint8_t saved[LIGHT_SAVED_LEN_V1] = { (uint8_t)bri, 0, 0, 0, 0 };
                saved[ch] = levels[i];
                const light_state_t s = light_from_saved(saved, sizeof(saved));
                const light_pixel_t px = light_output(&s, &CFG, N_LEDS, NULL, NULL);
                TEST_ASSERT_TRUE(px.r > 0 || px.g > 0 || px.b > 0 || px.w > 0);
            }
        }
    }
    /* all channels full at full brightness: the current limit scales down, but never to dark */
    const uint8_t full[LIGHT_SAVED_LEN_V1] = { 255, 255, 255, 255, 255 };
    const light_state_t sf = light_from_saved(full, sizeof(full));
    const light_pixel_t pf = light_output(&sf, &CFG, N_LEDS, NULL, NULL);
    TEST_ASSERT_TRUE(pf.r > 0 && pf.g > 0 && pf.b > 0 && pf.w > 0);
}

TEST_CASE("default on 256 LEDs is not limited, 3072 + 256 mA", "[light]")
{
    light_state_t s = light_default();
    uint32_t ma = 0;
    bool lim = true;
    light_pixel_t px = light_output(&s, &CFG, N_LEDS, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(3072 + 256, ma);
    TEST_ASSERT_EQUAL_UINT8(153, px.w);
    TEST_ASSERT_EQUAL_UINT8(0, px.r);
}

TEST_CASE("RGBW full is limited to 10000 mA", "[light]")
{
    light_state_t s = { .on = true, .brightness = 255, .r = 255, .g = 255, .b = 255, .w = 255 };
    uint32_t ma = 0;
    bool lim = false;
    light_pixel_t px = light_output(&s, &CFG, N_LEDS, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(10000, ma);
    TEST_ASSERT_GREATER_THAN_UINT32(9000, ma);
    /* all channels scaled equally: 255 * 9744 / 20480 = 121.3 */
    TEST_ASSERT_EQUAL_UINT8(121, px.r);
    TEST_ASSERT_EQUAL_UINT8(121, px.g);
    TEST_ASSERT_EQUAL_UINT8(121, px.b);
    TEST_ASSERT_EQUAL_UINT8(121, px.w);
}

TEST_CASE("white full is 5376 mA, not limited", "[light]")
{
    light_state_t s = { .on = true, .brightness = 255, .w = 255 };
    uint32_t ma = 0;
    bool lim = true;
    light_pixel_t px = light_output(&s, &CFG, N_LEDS, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(5376, ma);
    TEST_ASSERT_EQUAL_UINT8(255, px.w);
}

TEST_CASE("off gives zero output and idle current 256 mA", "[light]")
{
    light_state_t s = { .on = false, .brightness = 255, .r = 255, .g = 255, .b = 255, .w = 255 };
    uint32_t ma = 0;
    bool lim = true;
    light_pixel_t px = light_output(&s, &CFG, N_LEDS, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(256, ma);
    TEST_ASSERT_EQUAL_UINT8(0, px.r);
    TEST_ASSERT_EQUAL_UINT8(0, px.g);
    TEST_ASSERT_EQUAL_UINT8(0, px.b);
    TEST_ASSERT_EQUAL_UINT8(0, px.w);
}

TEST_CASE("brightness 128 halves, rounded down", "[light]")
{
    light_state_t s = { .on = true, .brightness = 128, .r = 0, .g = 1, .b = 255, .w = 200 };
    light_pixel_t px = light_output(&s, &CFG, 1, NULL, NULL);
    TEST_ASSERT_EQUAL_UINT8(0, px.r);
    TEST_ASSERT_EQUAL_UINT8(0, px.g);   /* 1 * 128 / 255 = 0.5 */
    TEST_ASSERT_EQUAL_UINT8(128, px.b); /* 255 * 128 / 255 */
    TEST_ASSERT_EQUAL_UINT8(100, px.w); /* 200 * 128 / 255 = 100.4 */
}

TEST_CASE("power cycle: power on counts, software reset does not, third triggers", "[power_cycle]")
{
    bool trig = true;
    uint8_t c = power_cycle_next(0, true, 3, &trig);
    TEST_ASSERT_EQUAL_UINT8(1, c);
    TEST_ASSERT_FALSE(trig);

    /* software reset / brownout: counter unchanged */
    TEST_ASSERT_EQUAL_UINT8(1, power_cycle_next(1, false, 3, &trig));
    TEST_ASSERT_FALSE(trig);
    TEST_ASSERT_EQUAL_UINT8(2, power_cycle_next(2, false, 3, &trig));
    TEST_ASSERT_FALSE(trig);

    c = power_cycle_next(c, true, 3, &trig);
    TEST_ASSERT_EQUAL_UINT8(2, c);
    TEST_ASSERT_FALSE(trig);

    c = power_cycle_next(c, true, 3, &trig);
    TEST_ASSERT_TRUE(trig);
    TEST_ASSERT_EQUAL_UINT8(0, c);
}

TEST_CASE("wifi credentials: SSID and password length", "[wifi_cred]")
{
    char ssid33[34];
    char ssid32[33];
    char pw7[8];
    char pw8[9];
    char pw63[64];
    char pw64[65];
    memset(ssid33, 'a', 33);
    ssid33[33] = '\0';
    memset(ssid32, 'a', 32);
    ssid32[32] = '\0';
    memset(pw7, 'p', 7);
    pw7[7] = '\0';
    memset(pw8, 'p', 8);
    pw8[8] = '\0';
    memset(pw63, 'p', 63);
    pw63[63] = '\0';
    memset(pw64, 'p', 64);
    pw64[64] = '\0';

    TEST_ASSERT_FALSE(wifi_cred_valid("", ""));
    TEST_ASSERT_FALSE(wifi_cred_valid(NULL, ""));
    TEST_ASSERT_FALSE(wifi_cred_valid(ssid33, ""));
    TEST_ASSERT_TRUE(wifi_cred_valid(ssid32, ""));
    TEST_ASSERT_FALSE(wifi_cred_valid("HomeNet", pw7));
    TEST_ASSERT_TRUE(wifi_cred_valid("HomeNet", ""));
    TEST_ASSERT_TRUE(wifi_cred_valid("HomeNet", NULL));
    TEST_ASSERT_TRUE(wifi_cred_valid("HomeNet", pw8));
    TEST_ASSERT_TRUE(wifi_cred_valid("HomeNet", pw63));
    TEST_ASSERT_FALSE(wifi_cred_valid("HomeNet", pw64));
}

/* ---- edge cases added in review (Zelenka) ---- */

TEST_CASE("limit never exceeded: sweep brightness and channel mixes", "[light]")
{
    static const uint8_t mixes[][4] = {
        { 255, 255, 255, 255 }, { 255, 0, 0, 0 }, { 0, 0, 0, 255 }, { 255, 255, 255, 0 }, { 1, 2, 3, 254 },
    };
    for (size_t m = 0; m < sizeof(mixes) / sizeof(mixes[0]); m++) {
        for (uint32_t bri = 0; bri <= 255; bri++) {
            light_state_t s = { .on = true, .brightness = (uint8_t)bri, .r = mixes[m][0], .g = mixes[m][1],
                                .b = mixes[m][2], .w = mixes[m][3] };
            uint32_t ma = 0;
            bool lim = false;
            (void)light_output(&s, &CFG, N_LEDS, &ma, &lim);
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(CFG.current_limit_ma, ma);
        }
    }
}

TEST_CASE("limit 0 means no limit", "[light]")
{
    const light_power_cfg_t nolimit = { .current_limit_ma = 0, .ma_per_channel = 20, .idle_ma = 1 };
    light_state_t s = { .on = true, .brightness = 255, .r = 255, .g = 255, .b = 255, .w = 255 };
    uint32_t ma = 0;
    bool lim = true;
    light_pixel_t px = light_output(&s, &nolimit, N_LEDS, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(20480 + 256, ma);
    TEST_ASSERT_EQUAL_UINT8(255, px.r);
    TEST_ASSERT_EQUAL_UINT8(255, px.w);
}

TEST_CASE("idle current above limit: output dark, no underflow", "[light]")
{
    const light_power_cfg_t tiny = { .current_limit_ma = 500, .ma_per_channel = 20, .idle_ma = 1 };
    light_state_t s = light_default();
    uint32_t ma = 0;
    bool lim = false;
    light_pixel_t px = light_output(&s, &tiny, 1024, &ma, &lim);
    TEST_ASSERT_TRUE(lim);
    TEST_ASSERT_EQUAL_UINT8(0, px.r);
    TEST_ASSERT_EQUAL_UINT8(0, px.g);
    TEST_ASSERT_EQUAL_UINT8(0, px.b);
    TEST_ASSERT_EQUAL_UINT8(0, px.w);
    TEST_ASSERT_EQUAL_UINT32(1024, ma); /* idle only */
}

TEST_CASE("NULL state is off", "[light]")
{
    uint32_t ma = 0;
    bool lim = true;
    light_pixel_t px = light_output(NULL, &CFG, N_LEDS, &ma, &lim);
    TEST_ASSERT_FALSE(lim);
    TEST_ASSERT_EQUAL_UINT32(256, ma);
    TEST_ASSERT_EQUAL_UINT8(0, px.w);
}

TEST_CASE("power cycle: threshold 0 never triggers, counter saturates, NULL trigger ok", "[power_cycle]")
{
    bool trig = true;
    TEST_ASSERT_EQUAL_UINT8(255, power_cycle_next(254, true, 0, &trig));
    TEST_ASSERT_FALSE(trig);
    TEST_ASSERT_EQUAL_UINT8(255, power_cycle_next(255, true, 0, &trig));
    TEST_ASSERT_FALSE(trig);
    TEST_ASSERT_EQUAL_UINT8(0, power_cycle_next(7, true, 3, &trig)); /* stale high value triggers */
    TEST_ASSERT_TRUE(trig);
    TEST_ASSERT_EQUAL_UINT8(1, power_cycle_next(0, true, 3, NULL));
}

TEST_CASE("wifi credentials: length counts UTF-8 bytes", "[wifi_cred]")
{
    /* 16 x U+00E4 = 32 bytes valid, 17 x = 34 bytes invalid */
    char ok[33] = { 0 };
    char bad[35] = { 0 };
    for (int i = 0; i < 16; i++) {
        ok[2 * i] = (char)0xC3;
        ok[2 * i + 1] = (char)0xA4;
    }
    for (int i = 0; i < 17; i++) {
        bad[2 * i] = (char)0xC3;
        bad[2 * i + 1] = (char)0xA4;
    }
    TEST_ASSERT_TRUE(wifi_cred_valid(ok, ""));
    TEST_ASSERT_FALSE(wifi_cred_valid(bad, ""));
}

void app_main(void)
{
    UNITY_BEGIN();
    unity_run_all_tests();
    UNITY_END();
}
