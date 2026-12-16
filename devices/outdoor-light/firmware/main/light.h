/*
 * Central light state of the lamp. Every control path (web now, BLE app later) goes through
 * this interface. Brightness and colour are saved in NVS 3 s after the last change (and before a restart via
 * esp_restart) and restored at boot; on/off is not saved, the lamp always starts on.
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

/** Set a new light state; the LEDs are updated only if the output changes (spares the data line). Saved later. */
esp_err_t light_set(const light_state_t *state);

/** Partial change of the light state: only fields with has_* set are applied. */
typedef struct {
    bool has_on, has_brightness, has_r, has_g, has_b, has_w;
    light_state_t value;
} light_change_t;

/**
 * Apply a partial change atomically (read-modify-write under the light mutex).
 * @param change  fields to change
 * @param result  out: state after the change (may be NULL)
 */
esp_err_t light_update(const light_change_t *change, light_state_t *result);

/**
 * Estimated current of the current output (not measured) and whether the current limit (ABL) reduced it.
 * @param est_ma  out: estimate in mA (may be NULL)
 * @param limited out: true if the output was scaled down (may be NULL)
 */
void light_get_power(uint32_t *est_ma, bool *limited);

/**
 * Show two colours, one per matrix half (layout from menuconfig), for ms milliseconds, then the normal
 * state again. Changes made meanwhile are kept and shown afterwards. The current limit covers both halves.
 * The two halves are never saved.
 */
esp_err_t light_show_halves(const light_state_t *left, const light_state_t *right, uint32_t ms);

/**
 * Stop saving the light until the next boot (also no save before the restart). Call before the saved light is
 * erased (account reset), so a pending save cannot write it again. A save in progress finishes first.
 */
void light_forget_saved(void);

#ifdef __cplusplus
}
#endif
