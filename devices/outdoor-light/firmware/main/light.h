/*
 * Central light state of the lamp. Every control path (web page, BLE app) goes through this interface.
 * Brightness, colour, mode, speed and fade are saved in NVS 3 s after the last change (and before a restart via
 * esp_restart) and restored at boot; on/off is not saved, the lamp always starts on. A moving picture (gradient or
 * christmas at a speed above 0, rainbow too in fade) is drawn by the task light_fx at 25 frames per second on
 * core 1; frames are never saved and never call the listeners.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lamp_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Create the LED driver and show the saved light (light_from_saved(), default if nothing usable is saved).
 * Call once, as early as possible, after settings_init() and a factory reset.
 */
esp_err_t light_init(void);

/** Current light state (default before light_init). Thread-safe (mutex). */
light_state_t light_get(void);

/**
 * Set a new light state; in mode colour the LEDs are updated only if the output changes (spares the data line).
 * Saved later. ESP_ERR_INVALID_ARG for an invalid state->mode (see light_mode_valid()).
 */
esp_err_t light_set(const light_state_t *state);

/** Partial change of the light state: only fields with has_* set are applied. */
typedef struct {
    bool has_on, has_brightness, has_r, has_g, has_b, has_w;
    bool has_mode, has_r2, has_g2, has_b2, has_speed; /**< value.mode must be valid (light_mode_valid()) */
    bool has_fade;                                    /**< value.fade must be 0 or 1 */
    light_state_t value;
} light_change_t;

/**
 * Apply a partial change atomically (read-modify-write under the light mutex).
 * @param change  fields to change
 * @param result  out: state after the change (may be NULL)
 */
esp_err_t light_update(const light_change_t *change, light_state_t *result);

/**
 * Estimated current of the current output (not measured; in a moving mode of the last frame) and whether the
 * current limit (ABL) reduced it.
 * @param est_ma  out: estimate in mA (may be NULL)
 * @param limited out: true if the output was scaled down (may be NULL)
 */
void light_get_power(uint32_t *est_ma, bool *limited);

/**
 * Show two colours, one per matrix half (layout from menuconfig), for ms milliseconds, then the normal
 * state again. Changes made meanwhile are kept and shown afterwards. The current limit covers both halves.
 * The two halves are never saved. A running matrix test is replaced.
 * @return ESP_ERR_INVALID_STATE while a pairing pattern is shown (it is never replaced by a matrix test)
 */
esp_err_t light_show_halves(const light_state_t *left, const light_state_t *right, uint32_t ms);

/**
 * Show the pairing patterns a (outer bands) and b (centre band), see lamp_pair.h, for ms milliseconds, then the
 * normal state again. Pure red, green, blue or the white channel alone at brightness 128, under the current
 * limit. Replaces a matrix test or an earlier pairing pattern. Never saved.
 * @return ESP_ERR_INVALID_ARG for a or b >= PAIR_PATTERNS or ms 0
 */
esp_err_t light_show_pair_pattern(uint8_t a, uint8_t b, uint32_t ms);

/** End the pairing pattern now (no-op if none is shown; a matrix test is not touched). */
void light_end_pair_pattern(void);

/**
 * Called after every light_set()/light_update() with the new state, in the caller's task and outside the light
 * mutex. It must only notify (e.g. queue a message) and return quickly; it must not block.
 */
typedef void (*light_listener_t)(const light_state_t *state);

/**
 * Register a listener (at most 2). Call after light_init().
 * @return ESP_ERR_NO_MEM if 2 are registered already
 */
esp_err_t light_add_listener(light_listener_t cb);

/**
 * Stop saving the light until the next boot (also no save before the restart). Call before the saved light is
 * erased (account reset), so a pending save cannot write it again. A save in progress finishes first.
 */
void light_forget_saved(void);

#ifdef __cplusplus
}
#endif
