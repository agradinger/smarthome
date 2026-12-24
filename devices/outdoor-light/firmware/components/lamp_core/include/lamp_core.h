/*
 * lamp_core: pure C logic of the Outdoor Light, without any ESP-IDF dependency,
 * so it can be unit tested in isolation.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Light modes (light_state_t.mode). New presets: one value here, one palette in light_fx.c, one app chip. */
typedef enum {
    LIGHT_MODE_COLOR = 0,     /**< one colour r, g, b, w on every LED */
    LIGHT_MODE_GRADIENT = 1,  /**< r, g, b on column 0 to r2, g2, b2 on the last, w uniform; scrolls */
    LIGHT_MODE_RAINBOW = 2,   /**< rainbow across the width; static in spread, moves in fade */
    LIGHT_MODE_CHRISTMAS = 3, /**< red, gold, green, gold bands, scrolling with speed */
    LIGHT_MODE_COUNT = 4,
} light_mode_t;

/**
 * Light state as set by the user (web or app). Everything except on is saved (light_to_saved()) and
 * restored at boot (light_from_saved()); on is not saved, the lamp always starts on.
 */
typedef struct {
    bool on;
    uint8_t brightness; /**< 0..255, scales all channels */
    uint8_t r, g, b, w; /**< 0..255 per channel; r, g, b is colour A of the gradient */
    uint8_t mode;       /**< light_mode_t, always < LIGHT_MODE_COUNT */
    uint8_t r2, g2, b2; /**< end colour B of the gradient */
    uint8_t speed;      /**< 0..255, moving modes: speed / 32 columns per second */
    uint8_t fade;       /**< 0 spread (the picture across the columns), 1 fade (the whole matrix in one colour that
                             moves through the picture over time); gradient, rainbow and christmas only */
} light_state_t;

/** Channel values actually sent to every LED. */
typedef struct {
    uint8_t r, g, b, w;
} light_pixel_t;

/** Parameters of the current estimation and limit (from menuconfig "Outdoor Light"). */
typedef struct {
    uint32_t current_limit_ma; /**< Upper bound of the estimated current, 0 = no limit */
    uint32_t ma_per_channel;   /**< Current of one channel at level 255 */
    uint32_t idle_ma;          /**< Quiescent current of one LED */
} light_power_cfg_t;

/**
 * Default light when nothing usable is saved: on, brightness 153 (60 %), white 255, RGB off, mode colour,
 * gradient end colour (0, 60, 255), speed 128, spread (fade 0).
 */
light_state_t light_default(void);

/** Length of the saved light: brightness, r, g, b, w, mode, r2, g2, b2, speed, fade. */
#define LIGHT_SAVED_LEN 11

/** Length of the saved light of firmware with the light modes but without fade (fade 0). */
#define LIGHT_SAVED_LEN_V2 10

/** Length of the saved light of firmware before the light modes: brightness, r, g, b, w. */
#define LIGHT_SAVED_LEN_V1 5

/** Lowest brightness at boot: 5 % of 255, rounded up. */
#define LIGHT_BOOT_MIN_BRIGHTNESS 13

/** Bytes to save, in the order brightness, r, g, b, w, mode, r2, g2, b2, speed, fade. on is not saved. */
void light_to_saved(const light_state_t *s, uint8_t out[LIGHT_SAVED_LEN]);

/**
 * Light state at boot from the saved bytes (see light_to_saved()).
 *
 * Rules, in this order: saved NULL or len not LIGHT_SAVED_LEN, LIGHT_SAVED_LEN_V2 or LIGHT_SAVED_LEN_V1 gives
 * light_default(); LIGHT_SAVED_LEN_V1 bytes give mode colour with the default r2, g2, b2, speed and fade;
 * LIGHT_SAVED_LEN_V2 bytes give fade 0; an unknown mode becomes colour and a fade above 1 becomes 0 (the other
 * bytes are kept); on is always true; brightness is raised to at least LIGHT_BOOT_MIN_BRIGHTNESS; if
 * every channel would still be 0 after the brightness scaling (peak * brightness < 255), light_default() is
 * returned. The peak is max(r, g, b, w) in mode colour, max(r, g, b, w, r2, g2, b2) in mode gradient; the
 * palette modes (rainbow, christmas) always have a full channel, so only the brightness rule applies.
 */
light_state_t light_from_saved(const uint8_t *saved, size_t len);

/**
 * Compute the channel values for all LEDs from the state.
 *
 * Each channel is scaled by brightness/255 (rounded down). The estimated current is
 * n_leds * (r+g+b+w) * ma_per_channel / 255 + n_leds * idle_ma. If it exceeds the limit,
 * all channels are scaled by (limit - idle) / LED current, rounded down.
 *
 * @param state    light state, NULL is treated as "off"
 * @param cfg      power parameters (must not be NULL)
 * @param n_leds   number of LEDs
 * @param est_ma   out: estimated current of the returned output (may be NULL)
 * @param limited  out: true if the limit reduced the output (may be NULL)
 */
light_pixel_t light_output(const light_state_t *state, const light_power_cfg_t *cfg, uint32_t n_leds,
                           uint32_t *est_ma, bool *limited);

/**
 * Like light_output(), but for n LED groups, each with its own state (matrix halves, pairing pattern colours).
 *
 * The estimated current is the sum of all groups. If it exceeds the limit, all groups are scaled with the same
 * factor (limit - idle) / LED current, rounded down, so their ratio stays the same.
 *
 * @param states  n light states, a NULL entry is treated as "off"
 * @param counts  n numbers of LEDs per group
 * @param n       number of groups (0 gives no output, est_ma 0)
 * @param cfg     power parameters (must not be NULL)
 * @param out     out: n channel values (must not be NULL if n > 0)
 * @param est_ma  out: estimated current of all groups (may be NULL)
 * @param limited out: true if the limit reduced the output (may be NULL)
 */
void light_groups_output(const light_state_t *const states[], const uint32_t counts[], size_t n,
                         const light_power_cfg_t *cfg, light_pixel_t out[], uint32_t *est_ma, bool *limited);

/**
 * Like light_groups_output(), but for one frame with its own colour per LED (light modes, see lamp_fx.h).
 *
 * px holds the raw colours before brightness and is changed in place: off gives 0, otherwise each channel is
 * scaled by brightness/255 (rounded down); the estimated current is the sum over all LEDs,
 * sum(r+g+b+w) * ma_per_channel / 255 + n * idle_ma; above the limit every LED is scaled with the same factor
 * (limit - idle) / LED current, rounded down. For a frame of n equal pixels the result equals light_output().
 *
 * @param px      n pixels, changed in place (must not be NULL if n > 0)
 * @param n       number of LEDs
 * @param on      false gives a dark frame (idle current only)
 * @param cfg     power parameters (must not be NULL)
 * @param est_ma  out: estimated current of the frame (may be NULL)
 * @param limited out: true if the limit reduced the frame (may be NULL)
 */
void light_pixels_output(light_pixel_t px[], uint32_t n, bool on, uint8_t brightness, const light_power_cfg_t *cfg,
                         uint32_t *est_ma, bool *limited);

/**
 * light_groups_output() for two LED groups (matrix halves) with their own state.
 *
 * The estimated current is the sum of both groups. If it exceeds the limit, both groups are scaled
 * with the same factor (limit - idle) / LED current, rounded down, so their ratio stays the same.
 *
 * @param left, right      light states, NULL is treated as "off"
 * @param cfg              power parameters (must not be NULL)
 * @param n_left, n_right  number of LEDs per group
 * @param out_left, out_right out: channel values per group (must not be NULL)
 * @param est_ma           out: estimated current of both groups (may be NULL)
 * @param limited          out: true if the limit reduced the output (may be NULL)
 */
void light_halves_output(const light_state_t *left, const light_state_t *right, const light_power_cfg_t *cfg,
                         uint32_t n_left, uint32_t n_right, light_pixel_t *out_left, light_pixel_t *out_right,
                         uint32_t *est_ma, bool *limited);

/**
 * Next value of the power-cycle counter after a reset.
 *
 * Only a power-on reset counts; any other reset leaves the counter unchanged. When the counter reaches
 * the threshold, *trigger is set and the counter starts again at 0.
 *
 * @param prev        counter value stored before this boot
 * @param is_poweron  true if this boot was caused by power on
 * @param threshold   number of power cycles that trigger, 0 = never
 * @param trigger     out: true if the threshold was reached (may be NULL)
 * @return counter value to store
 */
uint8_t power_cycle_next(uint8_t prev, bool is_poweron, uint8_t threshold, bool *trigger);

/**
 * Check Wi-Fi credentials: SSID 1..32 bytes, password empty (open network) or 8..63 bytes.
 * A NULL password counts as empty, a NULL SSID is invalid.
 */
bool wifi_cred_valid(const char *ssid, const char *pw);

#ifdef __cplusplus
}
#endif
