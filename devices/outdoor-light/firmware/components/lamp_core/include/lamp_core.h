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

/**
 * Light state as set by the user (web now, app later). Brightness and colour are saved (light_to_saved()) and
 * restored at boot (light_from_saved()); on is not saved, the lamp always starts on.
 */
typedef struct {
    bool on;
    uint8_t brightness; /**< 0..255, scales all channels */
    uint8_t r, g, b, w; /**< 0..255 per channel */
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

/** Default light when nothing usable is saved: on, brightness 153 (60 %), white 255, RGB off. */
light_state_t light_default(void);

/** Length of the saved light: brightness, r, g, b, w. */
#define LIGHT_SAVED_LEN 5

/** Lowest brightness at boot: 5 % of 255, rounded up. */
#define LIGHT_BOOT_MIN_BRIGHTNESS 13

/** Bytes to save, in the order brightness, r, g, b, w. on is not saved. */
void light_to_saved(const light_state_t *s, uint8_t out[LIGHT_SAVED_LEN]);

/**
 * Light state at boot from the saved bytes (see light_to_saved()).
 *
 * Rules, in this order: saved NULL or len != LIGHT_SAVED_LEN gives light_default(); on is always true;
 * brightness is raised to at least LIGHT_BOOT_MIN_BRIGHTNESS; if every channel would still be 0 after the
 * brightness scaling (max(r,g,b,w) * brightness < 255), light_default() is returned.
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
