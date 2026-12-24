/*
 * Light commands shared by HTTPS (web_api.c, web_sse.c) and Bluetooth (ble.c): values in and out as JSON and
 * the control schema (main/schema.json, embedded) and the settings description for the app (main/settings_schema.json,
 * embedded). Thread-safe (light.c locks).
 *
 * Values object: {"on":bool, "brightness":0..255, "r":.., "g":.., "b":.., "w":.., "mode":0..3, "r2":.., "g2":..,
 * "b2":.., "speed":.., "fade":0..1}; every key optional, other keys are ignored. mode: 0 colour, 1 gradient (r, g,
 * b to r2, g2, b2), 2 rainbow, 3 christmas; gradient and christmas move with speed (0 = still). fade: 0 spread (the
 * picture across the columns), 1 fade (the whole matrix in one colour moving through the picture; rainbow then
 * moves too). State object: the twelve values plus "current_ma" (estimate) and "limited" (current limit active).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "light.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Error text for invalid values (HTTP 400, BLE bad_request). */
#define CMD_VALUES_ERROR "Invalid value (on: true/false, mode: 0-3, fade: 0-1, all others: integer 0-255)"

/**
 * Read the values of a JSON object into a change (zeroed first).
 * @return false if values is not an object or a present value is invalid (change is then empty)
 */
bool cmd_values_to_change(const cJSON *values, light_change_t *change);

/** Add the state fields (values, current_ma, limited) of s to obj. Allocation failures leave fields out. */
void cmd_state_add(cJSON *obj, const light_state_t *s);

/** New object with the state fields of s, NULL without memory. */
cJSON *cmd_state_json(const light_state_t *s);

/** The embedded schema.json text (without the terminating NUL) and its length. */
const char *cmd_schema_text(size_t *len);

/** The schema as a new cJSON object, NULL without memory. */
cJSON *cmd_schema_json(void);

/** The settings description (settings_schema.json) as a new cJSON object, NULL without memory. */
cJSON *cmd_settings_schema_json(void);

#ifdef __cplusplus
}
#endif
