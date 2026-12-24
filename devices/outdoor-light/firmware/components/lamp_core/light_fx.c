#include "lamp_fx.h"

#include <stddef.h>

#define FX_STOPS_MAX 12
#define FX_SUB 256u /* offsets in 1/256 column */

/* A cyclic palette: n colour stops spread evenly over cycle_cols columns (0 = the full width). */
typedef struct {
    light_pixel_t stops[FX_STOPS_MAX];
    uint8_t n;
    uint8_t cycle_cols;
    bool moves;
} fx_palette_t;

/* Indexed by mode - LIGHT_MODE_RAINBOW. */
static const fx_palette_t s_palettes[] = {
    /* LIGHT_MODE_RAINBOW */
    {
        .stops = { { 255, 0, 0, 0 }, { 255, 255, 0, 0 }, { 0, 255, 0, 0 }, { 0, 255, 255, 0 }, { 0, 0, 255, 0 },
                   { 255, 0, 255, 0 } },
        .n = 6,
        .cycle_cols = 0,
        .moves = false,
    },
    /*
     * LIGHT_MODE_CHRISTMAS: red, gold, green, gold bands of 4 columns, no white channel (W outshines R and G
     * behind the diffuser). Each colour is repeated three times, so a band holds its colour for 2.7 columns and
     * blends into the next in 1.3. Every stop has the channel sum 255, so every blend has at most 255.
     */
    {
        .stops = { { 255, 0, 0, 0 }, { 255, 0, 0, 0 }, { 255, 0, 0, 0 },
                   { 200, 55, 0, 0 }, { 200, 55, 0, 0 }, { 200, 55, 0, 0 },
                   { 0, 255, 0, 0 }, { 0, 255, 0, 0 }, { 0, 255, 0, 0 },
                   { 200, 55, 0, 0 }, { 200, 55, 0, 0 }, { 200, 55, 0, 0 } },
        .n = 12,
        .cycle_cols = 16,
        .moves = true,
    },
};

#define FX_PALETTES (sizeof(s_palettes) / sizeof(s_palettes[0]))

_Static_assert(LIGHT_MODE_RAINBOW + FX_PALETTES == LIGHT_MODE_COUNT, "one palette per palette mode");

static const fx_palette_t *palette_of(uint8_t mode)
{
    if (mode < LIGHT_MODE_RAINBOW || mode >= LIGHT_MODE_COUNT) {
        return NULL;
    }
    return &s_palettes[mode - LIGHT_MODE_RAINBOW];
}

bool light_mode_valid(uint8_t mode)
{
    return mode < LIGHT_MODE_COUNT;
}

/* Gradient and the moving palettes scroll; colour and rainbow never do. */
static bool mode_scrolls(uint8_t mode)
{
    const fx_palette_t *p = palette_of(mode);
    return mode == LIGHT_MODE_GRADIENT || (p != NULL && p->moves);
}

bool light_mode_moves(uint8_t mode, uint8_t speed)
{
    return speed > 0 && mode_scrolls(mode);
}

/* Length of one palette cycle in 1/256 column, never 0 for a valid layout. */
static uint32_t cycle_len(const fx_palette_t *p, const matrix_layout_t *layout)
{
    const uint32_t cols = p->cycle_cols != 0 ? p->cycle_cols : layout->width;
    return (cols != 0 ? cols : 1u) * FX_SUB;
}

/* One ramp of the gradient triangle (column 0 to width-1) in 1/256 column; 0 for a width below 2. */
static uint32_t ramp_len(const matrix_layout_t *layout)
{
    return layout->width > 1 ? (uint32_t)(layout->width - 1u) * FX_SUB : 0;
}

/* Length of the scrolling picture in 1/256 column: the gradient triangle A to B to A (two ramps), the palette cycle;
 * 0 if the mode never moves. */
static uint32_t scroll_len(uint8_t mode, const matrix_layout_t *layout)
{
    if (!mode_scrolls(mode)) {
        return 0;
    }
    if (mode == LIGHT_MODE_GRADIENT) {
        return 2u * ramp_len(layout);
    }
    return cycle_len(palette_of(mode), layout);
}

/* Scroll offset in 1/256 column at t_ms, already reduced modulo len (0: no motion). */
static uint32_t scroll_offset(uint32_t len, uint32_t t_ms, uint8_t speed)
{
    if (len == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)t_ms * speed * 8u / 1000u) % len);
}

/* a + (b - a) * frac / 256 per channel, frac 0..255. */
static light_pixel_t blend(const light_pixel_t *a, const light_pixel_t *b, uint32_t frac)
{
    const uint32_t inv = FX_SUB - frac;
    const light_pixel_t px = {
        .r = (uint8_t)((a->r * inv + b->r * frac) / FX_SUB),
        .g = (uint8_t)((a->g * inv + b->g * frac) / FX_SUB),
        .b = (uint8_t)((a->b * inv + b->b * frac) / FX_SUB),
        .w = (uint8_t)((a->w * inv + b->w * frac) / FX_SUB),
    };
    return px;
}

static light_pixel_t palette_color(const fx_palette_t *p, uint32_t len, uint32_t offset, uint16_t x)
{
    /* the picture moves towards higher columns: column x shows palette position x - offset */
    const uint32_t pos = (uint32_t)(((uint64_t)x * FX_SUB + len - offset) % len);
    const uint64_t sp = (uint64_t)pos * p->n; /* position in stops, times len */
    const uint32_t i = (uint32_t)(sp / len);
    const uint32_t frac = (uint32_t)((sp % len) * FX_SUB / len);
    return blend(&p->stops[i], &p->stops[(i + 1u) % p->n], frac);
}

/* a + (b - a) * d / ramp, rounded to nearest; d 0..ramp (in 1/256 column). ramp 0 gives a. With d = x * 256 and
 * ramp = (width-1) * 256 this is exactly the static linear gradient (a * (last-x) + b * x + last/2) / last. */
static uint8_t ramp_channel(uint8_t a, uint8_t b, uint32_t d, uint32_t ramp)
{
    if (ramp == 0) {
        return a;
    }
    return (uint8_t)(((uint64_t)a * (ramp - d) + (uint64_t)b * d + ramp / 2u) / ramp);
}

void light_fx_frame(const light_state_t *s, const matrix_layout_t *layout, uint32_t n_leds, uint32_t t_ms,
                    light_pixel_t out[])
{
    const fx_palette_t *pal = palette_of(s->mode);
    const uint32_t len = pal != NULL ? cycle_len(pal, layout) : 0;
    const uint32_t slen = scroll_len(s->mode, layout);
    const uint32_t offset = scroll_offset(slen, t_ms, s->speed);
    const uint32_t ramp = ramp_len(layout);
    const light_pixel_t uniform = { s->r, s->g, s->b, s->w };
    const light_pixel_t off = { 0 };

    for (uint32_t i = 0; i < n_leds; i++) {
        uint16_t x = 0;
        uint16_t y = 0;
        if (!matrix_xy_of(layout, i, &x, &y)) {
            out[i] = off;
        } else if (pal != NULL) {
            out[i] = palette_color(pal, len, offset, x);
        } else if (s->mode == LIGHT_MODE_GRADIENT) {
            /* triangle A to B to A over two ramps; column x shows position x - offset (moves to higher columns) */
            uint32_t d = 0;
            if (slen != 0) {
                const uint32_t pos = (uint32_t)(((uint64_t)x * FX_SUB + slen - offset) % slen);
                d = pos <= ramp ? pos : slen - pos;
            }
            out[i].r = ramp_channel(s->r, s->r2, d, ramp);
            out[i].g = ramp_channel(s->g, s->g2, d, ramp);
            out[i].b = ramp_channel(s->b, s->b2, d, ramp);
            out[i].w = s->w;
        } else {
            out[i] = uniform;
        }
    }
}

uint32_t light_fx_retime(uint8_t mode, const matrix_layout_t *layout, uint32_t t_ms, uint8_t old_speed,
                         uint8_t new_speed)
{
    if (new_speed == 0 || layout == NULL) {
        return t_ms;
    }
    const uint32_t len = scroll_len(mode, layout);
    if (len == 0) {
        return t_ms;
    }
    const uint64_t offset = scroll_offset(len, t_ms, old_speed);
    /* smallest time whose offset at new_speed is at least offset: off by less than 3/256 column */
    const uint64_t per = (uint64_t)new_speed * 8u;
    return (uint32_t)((offset * 1000u + per - 1u) / per);
}
