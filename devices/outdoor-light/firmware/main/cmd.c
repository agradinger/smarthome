#include "cmd.h"

#include <string.h>

/* EMBED_TXTFILES adds a terminating NUL that is not part of the file */
extern const char cmd_schema_start[] asm("_binary_schema_json_start");
extern const char cmd_schema_end[] asm("_binary_schema_json_end");
extern const char cmd_settings_start[] asm("_binary_settings_schema_json_start");
extern const char cmd_settings_end[] asm("_binary_settings_schema_json_end");

/* Optional integer 0..255: sets *present and *out if given. Returns false if present but invalid. */
static bool read_channel(const cJSON *root, const char *key, bool *present, uint8_t *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const double v = item->valuedouble;
    if (!(v >= 0.0 && v <= 255.0) || v != (double)(int)v) {
        return false;
    }
    *out = (uint8_t)v;
    *present = true;
    return true;
}

bool cmd_values_to_change(const cJSON *values, light_change_t *change)
{
    memset(change, 0, sizeof(*change));
    if (!cJSON_IsObject(values)) {
        return false;
    }
    bool valid = true;
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(values, "on");
    if (on != NULL) {
        if (cJSON_IsBool(on)) {
            change->has_on = true;
            change->value.on = cJSON_IsTrue(on);
        } else {
            valid = false;
        }
    }
    valid = valid && read_channel(values, "brightness", &change->has_brightness, &change->value.brightness);
    valid = valid && read_channel(values, "r", &change->has_r, &change->value.r);
    valid = valid && read_channel(values, "g", &change->has_g, &change->value.g);
    valid = valid && read_channel(values, "b", &change->has_b, &change->value.b);
    valid = valid && read_channel(values, "w", &change->has_w, &change->value.w);
    if (!valid) {
        memset(change, 0, sizeof(*change));
    }
    return valid;
}

void cmd_state_add(cJSON *obj, const light_state_t *s)
{
    if (obj == NULL || s == NULL) {
        return;
    }
    uint32_t ma = 0;
    bool limited = false;
    light_get_power(&ma, &limited);
    cJSON_AddBoolToObject(obj, "on", s->on);
    cJSON_AddNumberToObject(obj, "brightness", s->brightness);
    cJSON_AddNumberToObject(obj, "r", s->r);
    cJSON_AddNumberToObject(obj, "g", s->g);
    cJSON_AddNumberToObject(obj, "b", s->b);
    cJSON_AddNumberToObject(obj, "w", s->w);
    cJSON_AddNumberToObject(obj, "current_ma", ma);
    cJSON_AddBoolToObject(obj, "limited", limited);
}

cJSON *cmd_state_json(const light_state_t *s)
{
    cJSON *o = cJSON_CreateObject();
    cmd_state_add(o, s);
    return o;
}

const char *cmd_schema_text(size_t *len)
{
    if (len != NULL) {
        *len = (size_t)(cmd_schema_end - cmd_schema_start - 1);
    }
    return cmd_schema_start;
}

cJSON *cmd_schema_json(void)
{
    size_t len = 0;
    const char *text = cmd_schema_text(&len);
    return cJSON_ParseWithLength(text, len);
}

cJSON *cmd_settings_schema_json(void)
{
    return cJSON_ParseWithLength(cmd_settings_start, (size_t)(cmd_settings_end - cmd_settings_start - 1));
}
