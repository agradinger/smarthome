#include "lamp_core.h"

#include <stddef.h>

light_state_t light_default(void)
{
    const light_state_t s = {
        .on = true,
        .brightness = 153, /* 60 % */
        .r = 0,
        .g = 0,
        .b = 0,
        .w = 255,
    };
    return s;
}

void light_to_saved(const light_state_t *s, uint8_t out[LIGHT_SAVED_LEN])
{
    out[0] = s->brightness;
    out[1] = s->r;
    out[2] = s->g;
    out[3] = s->b;
    out[4] = s->w;
}

light_state_t light_from_saved(const uint8_t *saved, size_t len)
{
    if (saved == NULL || len != LIGHT_SAVED_LEN) {
        return light_default();
    }
    light_state_t s = {
        .on = true,
        .brightness = saved[0],
        .r = saved[1],
        .g = saved[2],
        .b = saved[3],
        .w = saved[4],
    };
    if (s.brightness < LIGHT_BOOT_MIN_BRIGHTNESS) {
        s.brightness = LIGHT_BOOT_MIN_BRIGHTNESS;
    }
    uint8_t peak = s.r;
    peak = s.g > peak ? s.g : peak;
    peak = s.b > peak ? s.b : peak;
    peak = s.w > peak ? s.w : peak;
    /* every channel would be scaled to 0 (rounded down): the lamp would stay dark */
    if ((uint32_t)peak * s.brightness < 255) {
        return light_default();
    }
    return s;
}

static uint32_t channel_sum(const light_pixel_t *px)
{
    return (uint32_t)px->r + px->g + px->b + px->w;
}

/* Scale v by num/den, rounded down. den must not be 0. */
static uint8_t scale_channel(uint8_t v, uint64_t num, uint64_t den)
{
    uint64_t out = (uint64_t)v * num / den;
    return (uint8_t)(out > 255 ? 255 : out);
}

/* Channels of one group after on/off and brightness. */
static light_pixel_t scaled_pixel(const light_state_t *state)
{
    light_pixel_t px = { 0 };
    if (state != NULL && state->on) {
        px.r = scale_channel(state->r, state->brightness, 255);
        px.g = scale_channel(state->g, state->brightness, 255);
        px.b = scale_channel(state->b, state->brightness, 255);
        px.w = scale_channel(state->w, state->brightness, 255);
    }
    return px;
}

static void scale_pixel(light_pixel_t *px, uint64_t num, uint64_t den)
{
    px->r = scale_channel(px->r, num, den);
    px->g = scale_channel(px->g, num, den);
    px->b = scale_channel(px->b, num, den);
    px->w = scale_channel(px->w, num, den);
}

void light_halves_output(const light_state_t *left, const light_state_t *right, const light_power_cfg_t *cfg,
                         uint32_t n_left, uint32_t n_right, light_pixel_t *out_left, light_pixel_t *out_right,
                         uint32_t *est_ma, bool *limited)
{
    light_pixel_t pl = scaled_pixel(left);
    light_pixel_t pr = scaled_pixel(right);
    bool lim = false;

    const uint64_t idle_ma = ((uint64_t)n_left + n_right) * cfg->idle_ma;
    /* LED current times 255, kept unrounded for the scaling below */
    uint64_t led_ma_x255 = ((uint64_t)n_left * channel_sum(&pl) + (uint64_t)n_right * channel_sum(&pr)) *
                           cfg->ma_per_channel;

    if (cfg->current_limit_ma > 0 && led_ma_x255 > 0 &&
        led_ma_x255 / 255 + idle_ma > cfg->current_limit_ma) {
        lim = true;
        const uint64_t budget_ma = cfg->current_limit_ma > idle_ma ? cfg->current_limit_ma - idle_ma : 0;
        /* channel * budget / led_current, with led_current = led_ma_x255 / 255; same factor for both groups */
        const uint64_t num = budget_ma * 255;
        scale_pixel(&pl, num, led_ma_x255);
        scale_pixel(&pr, num, led_ma_x255);
        led_ma_x255 = ((uint64_t)n_left * channel_sum(&pl) + (uint64_t)n_right * channel_sum(&pr)) *
                      cfg->ma_per_channel;
    }

    if (est_ma != NULL) {
        const uint64_t total = led_ma_x255 / 255 + idle_ma;
        *est_ma = total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
    }
    if (limited != NULL) {
        *limited = lim;
    }
    *out_left = pl;
    *out_right = pr;
}

light_pixel_t light_output(const light_state_t *state, const light_power_cfg_t *cfg, uint32_t n_leds,
                           uint32_t *est_ma, bool *limited)
{
    light_pixel_t px;
    light_pixel_t unused;
    light_halves_output(state, NULL, cfg, n_leds, 0, &px, &unused, est_ma, limited);
    return px;
}
