#include "ops.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "nvs.h"
#include "auth.h"
#include "ble.h"
#include "cmd.h"
#include "hub.h"
#include "lamp_core.h"
#include "lamp_crypto.h"
#include "lamp_log_tail.h"
#include "lamp_name.h"
#include "lamp_olp1.h"
#include "lan.h"
#include "light.h"
#include "net.h"
#include "pair.h"
#include "phones.h"
#include "settings.h"
#include "weblog.h"

#define RESTART_DELAY_MS 1000    /* lets the reply go out first */
#define MATRIX_TEST_MS 10000
#define SCAN_RESULTS 20          /* wifi.scan: at most about 2.2 KB of JSON */
#define SCAN_JSON_BUDGET 3500    /* wifi.scan reply: stop adding networks beyond this (messages: 4096 bytes) */
#define LOG_TAIL_RAW 3072        /* diag.log: about the last 3 KB of the RAM log */
#define REPLY_ENVELOPE 128       /* {"id":<number>,"ok":true,"data":{"text":""}} with room to spare */
#define DIAG_TEXT_MAX 1024
#define MAX_LISTENERS 4

static const char *TAG = "ops";

#define LOW_MEMORY_TEXT "The light is low on memory. Please try again"
#define SAVE_FAILED_TEXT "Saving failed. Please try again"
#define UNCONFIRMED_TEXT "The light is still checking its new software. Please try again in a few minutes"
#define NOT_NOW_TEXT "Not possible right now. Please wait a moment and try again"
#define WIFI_CRED_TEXT "The Wi-Fi name needs 1 to 32 characters, the password 8 to 63 (or none for an open network)"
#define PASSWORD_TEXT "The password needs 1 to 128 characters"
#define NO_ADMIN_TEXT "Set the admin password first"
#define SAME_TEXT "Admin and user password must be different"

/* ---------------------------------------------------------------- listeners, restart */

static ops_listener_t s_listeners[MAX_LISTENERS];
static portMUX_TYPE s_listen_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_restart_timer;
static atomic_bool s_restart_pending;

static const char *const s_event_names[] = { "wifi", "phones", "user_pw" }; /* bit 0, 1, 2 */

esp_err_t ops_add_listener(ops_listener_t cb)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    taskENTER_CRITICAL(&s_listen_mux);
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (s_listeners[i] == NULL) {
            s_listeners[i] = cb;
            err = ESP_OK;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_listen_mux);
    return err;
}

void ops_notify(uint32_t ids)
{
    ids &= OPS_EV_ALL;
    if (ids == 0) {
        return;
    }
    ops_listener_t copy[MAX_LISTENERS];
    taskENTER_CRITICAL(&s_listen_mux);
    memcpy(copy, s_listeners, sizeof(copy));
    taskEXIT_CRITICAL(&s_listen_mux);
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (copy[i] != NULL) {
            copy[i](ids);
        }
    }
}

cJSON *ops_event_ids_json(uint32_t ids)
{
    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; arr != NULL && i < sizeof(s_event_names) / sizeof(s_event_names[0]); i++) {
        if ((ids & (1u << i)) != 0) {
            cJSON *s = cJSON_CreateString(s_event_names[i]);
            if (s == NULL) {
                cJSON_Delete(arr);
                return NULL;
            }
            cJSON_AddItemToArray(arr, s);
        }
    }
    return arr;
}

/* net listener (event or net task) */
static void on_net_change(void)
{
    ops_notify(OPS_EV_WIFI);
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart(); /* runs the shutdown handlers: the light saves a pending change */
}

esp_err_t ops_init(void)
{
    if (s_restart_timer == NULL) {
        const esp_timer_create_args_t args = { .callback = restart_cb, .name = "ops_restart" };
        const esp_err_t err = esp_timer_create(&args, &s_restart_timer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "restart timer: %s", esp_err_to_name(err)); /* ops_restart_later() restarts at once */
        }
    }
    const esp_err_t err = net_add_listener(on_net_change);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no Wi-Fi listener: the app gets no Wi-Fi settings events");
    }
    return err;
}

void ops_restart_later(void)
{
    if (atomic_exchange(&s_restart_pending, true)) {
        return; /* already on its way */
    }
    ESP_LOGI(TAG, "restart in %d ms", RESTART_DELAY_MS);
    if (s_restart_timer == NULL || esp_timer_start_once(s_restart_timer, (uint64_t)RESTART_DELAY_MS * 1000ULL) != ESP_OK) {
        esp_restart();
    }
}

bool ops_restart_pending(void)
{
    return atomic_load(&s_restart_pending);
}

bool ops_update_unconfirmed(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

/* Depth is bounded by the transport's request depth check (cmd_json_depth_ok()). */
static void wipe_strings(cJSON *item)
{
    for (cJSON *it = item; it != NULL; it = it->next) {
        if (cJSON_IsString(it) && it->valuestring != NULL) {
            crypto_wipe(it->valuestring, strlen(it->valuestring));
        }
        if (it->child != NULL) {
            wipe_strings(it->child);
        }
    }
}

void ops_delete_wiped(cJSON *root)
{
    if (root != NULL) {
        wipe_strings(root);
        cJSON_Delete(root);
    }
}

const char *ops_reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:
        return "power-on";
    case ESP_RST_EXT:
        return "external pin";
    case ESP_RST_SW:
        return "software restart";
    case ESP_RST_PANIC:
        return "crash (panic)";
    case ESP_RST_INT_WDT:
        return "interrupt watchdog";
    case ESP_RST_TASK_WDT:
        return "task watchdog";
    case ESP_RST_WDT:
        return "other watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "SDIO";
    case ESP_RST_USB:
        return "USB";
    case ESP_RST_JTAG:
        return "JTAG";
    default:
        return "unknown";
    }
}

/* ---------------------------------------------------------------- helpers */

static const char *via(const ops_ctx_t *ctx)
{
    switch (ctx->transport) {
    case OPS_VIA_HTTPS:
        return "HTTPS";
    case OPS_VIA_LAN:
        return "gateway";
    case OPS_VIA_BLE:
    default:
        return "Bluetooth";
    }
}

static bool fail(ops_error_t *err, const char *code, const char *message)
{
    err->code = code;
    err->message = message;
    return false;
}

static bool no_memory(ops_error_t *err)
{
    return fail(err, "internal", LOW_MEMORY_TEXT);
}

/* {message} (plus restart/forget if set). */
static bool reply_message(cJSON **data, ops_error_t *err, const char *message, bool restart, bool forget)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL || cJSON_AddStringToObject(o, "message", message) == NULL) {
        cJSON_Delete(o);
        return no_memory(err);
    }
    if (restart) {
        cJSON_AddTrueToObject(o, "restart");
    }
    if (forget) {
        cJSON_AddTrueToObject(o, "forget");
    }
    *data = o;
    return true;
}

/* {text} */
static bool reply_text(cJSON **data, ops_error_t *err, const char *text)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL || cJSON_AddStringToObject(o, "text", text) == NULL) {
        cJSON_Delete(o);
        return no_memory(err);
    }
    *data = o;
    return true;
}

static const char *arg_string(const cJSON *args, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(args, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* Append a formatted line to buf (always NUL-terminated, cut if full). */
static void add_line(char *buf, size_t size, size_t *used, const char *fmt, ...)
{
    if (*used >= size - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + *used, size - *used, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *used += (size_t)n < size - *used ? (size_t)n : size - *used - 1;
    }
}

/* ---------------------------------------------------------------- light */

static bool op_schema_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    *data = cmd_schema_json();
    return *data != NULL || no_memory(err);
}

static bool op_state_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    const light_state_t s = light_get();
    *data = cmd_state_json(&s);
    return *data != NULL || no_memory(err);
}

static bool op_state_set(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)ctx;
    light_change_t change;
    if (!cmd_values_to_change(cJSON_GetObjectItemCaseSensitive(args, "values"), &change)) {
        return fail(err, "bad_request", CMD_VALUES_ERROR);
    }
    light_state_t now;
    if (light_update(&change, &now) != ESP_OK) {
        return fail(err, "internal", "Could not set the light. Please try again");
    }
    *data = cmd_state_json(&now);
    return *data != NULL || no_memory(err);
}

static bool op_settings_schema(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    *data = cmd_settings_schema_json();
    return *data != NULL || no_memory(err);
}

static bool op_matrix_test(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    light_state_t red = { .on = true, .brightness = 255, .r = 255 };
    light_state_t blue = { .on = true, .brightness = 255, .b = 255 };
    const esp_err_t e = light_show_halves(&red, &blue, MATRIX_TEST_MS);
    if (e == ESP_ERR_INVALID_STATE) {
        return fail(err, "busy", "A phone is pairing right now. Please try again afterwards");
    }
    if (e != ESP_OK) {
        return fail(err, "internal", "The test did not start. Please try again");
    }
    return reply_message(data, err, "Showing red on the left and blue on the right for 10 seconds.", false, false);
}

/* ---------------------------------------------------------------- Wi-Fi */

/* {} -> {state, ssid, ip, rssi, text}; text is a ready sentence for the app. */
static bool op_wifi_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    net_status_t st;
    net_get_status(&st);
    char ssid[33];
    net_get_ssid(ssid);
    int8_t rssi = 0;
    const bool have_rssi = net_get_rssi(&rssi);
    const char *state;
    char sentence[128];
    if (net_in_setup()) {
        state = "hotspot";
        snprintf(sentence, sizeof(sentence), "The setup hotspot is open.");
    } else if (st.testing) {
        state = "testing";
        snprintf(sentence, sizeof(sentence), "Testing the connection to %s…", ssid);
    } else if (st.ip[0] != '\0') {
        state = "connected";
        snprintf(sentence, sizeof(sentence), "Connected to %s (%s).", ssid, st.ip);
    } else if (st.saved) {
        state = "connecting";
        snprintf(sentence, sizeof(sentence), "Not connected. The light keeps trying to reach %s.", ssid);
    } else {
        state = "none";
        snprintf(sentence, sizeof(sentence), "No Wi-Fi set up. The light runs on Bluetooth only.");
    }
    char text[sizeof(st.message) + sizeof(sentence) + 1];
    if (st.message[0] != '\0') {
        snprintf(text, sizeof(text), "%s %s", st.message, sentence);
    } else {
        snprintf(text, sizeof(text), "%s", sentence);
    }
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) {
        return no_memory(err);
    }
    cJSON_AddStringToObject(o, "state", state);
    cJSON_AddStringToObject(o, "ssid", ssid);
    cJSON_AddStringToObject(o, "ip", st.ip);
    if (have_rssi) {
        cJSON_AddNumberToObject(o, "rssi", rssi);
    } else {
        cJSON_AddNullToObject(o, "rssi");
    }
    cJSON_AddStringToObject(o, "text", text);
    *data = o;
    return true;
}

/* {} -> {networks:[{ssid, rssi, secure}]}. Blocks the caller for a few seconds, like the web scan. */
static bool op_wifi_scan(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    net_ap_t *aps = heap_caps_calloc(SCAN_RESULTS, sizeof(*aps), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (aps == NULL) {
        return no_memory(err);
    }
    size_t n = 0;
    const esp_err_t e = net_scan(aps, SCAN_RESULTS, &n);
    if (e != ESP_OK) {
        heap_caps_free(aps);
        return e == ESP_ERR_NO_MEM ? no_memory(err) : fail(err, "busy", NOT_NOW_TEXT); /* test running, or refused */
    }
    /* strongest first (at most SCAN_RESULTS: a simple insertion sort) */
    for (size_t i = 1; i < n; i++) {
        const net_ap_t ap = aps[i];
        size_t j = i;
        while (j > 0 && aps[j - 1].rssi < ap.rssi) {
            aps[j] = aps[j - 1];
            j--;
        }
        aps[j] = ap;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON *list = o != NULL ? cJSON_AddArrayToObject(o, "networks") : NULL;
    size_t budget = 32; /* {"networks":[]} and the reply envelope */
    for (size_t i = 0; list != NULL && i < n; i++) {
        /* names are valid UTF-8 without control characters (net_scan()): cJSON escapes at most " and \ */
        const size_t need = 2 * strlen(aps[i].ssid) + 48;
        if (budget + need > SCAN_JSON_BUDGET) {
            break; /* the weakest ones are left out */
        }
        budget += need;
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            break;
        }
        cJSON_AddStringToObject(item, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(item, "secure", aps[i].secure);
        cJSON_AddItemToArray(list, item);
    }
    heap_caps_free(aps);
    if (list == NULL) {
        cJSON_Delete(o);
        return no_memory(err);
    }
    *data = o;
    return true;
}

/* {ssid, password} -> {message} at once; the result follows as a settings event. The request strings (password)
 * are wiped by the transport (ops_delete_wiped()); net_connect() wipes its own copy. */
static bool op_wifi_set(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    if (ops_update_unconfirmed()) {
        return fail(err, "busy", UNCONFIRMED_TEXT);
    }
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(args, "ssid");
    const cJSON *pw = cJSON_GetObjectItemCaseSensitive(args, "password");
    const char *password = cJSON_IsString(pw) ? pw->valuestring : NULL;
    if (!cJSON_IsString(ssid) || (pw != NULL && !cJSON_IsNull(pw) && password == NULL) ||
        !wifi_cred_valid(ssid->valuestring, password)) {
        return fail(err, "bad_request", WIFI_CRED_TEXT);
    }
    const bool hotspot = net_in_setup(); /* emergency path: a successful test restarts the light */
    const esp_err_t e = net_connect(ssid->valuestring, password != NULL ? password : "");
    if (e == ESP_ERR_INVALID_ARG) {
        return fail(err, "bad_request", WIFI_CRED_TEXT);
    }
    if (e != ESP_OK) {
        return fail(err, "busy", NOT_NOW_TEXT);
    }
    char msg[112];
    snprintf(msg, sizeof(msg), "Testing the connection to %.32s. This can take up to 30 seconds.", ssid->valuestring);
    ESP_LOGI(TAG, "Wi-Fi change requested (%s)", via(ctx));
    return reply_message(data, err, msg, hotspot, false);
}

/* {} -> {message}: forget the Wi-Fi live, the light runs on Bluetooth only. */
static bool op_wifi_forget(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    if (ops_update_unconfirmed()) {
        return fail(err, "busy", UNCONFIRMED_TEXT);
    }
    if (net_forget() != ESP_OK) {
        return fail(err, "busy", NOT_NOW_TEXT);
    }
    ESP_LOGI(TAG, "Wi-Fi forget requested (%s)", via(ctx));
    return reply_message(data, err, "Wi-Fi forgotten. The light now runs on Bluetooth only.", false, false);
}

/* ---------------------------------------------------------------- name */

/* {} -> {text}: name, host names and addresses. */
static bool op_device_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    net_status_t st;
    net_get_status(&st);
    char text[384];
    size_t used = 0;
    add_line(text, sizeof(text), &used, "Name: %s\n", hub_name());
    add_line(text, sizeof(text), &used, "Web page: https://%s or https://%s.local", hub_slug(), hub_slug());
    if (st.ip[0] != '\0') {
        add_line(text, sizeof(text), &used, " or https://%s", st.ip);
    }
    add_line(text, sizeof(text), &used, "\nIP address: %s", st.ip[0] != '\0' ? st.ip : "none (not on Wi-Fi)");
    return reply_text(data, err, text);
}

/* {name} -> {message, restart, host, host_local}; the light restarts after the reply (cert, mDNS and the Bluetooth
 * name are read at boot). */
static bool op_name_set(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    if (ops_update_unconfirmed()) {
        return fail(err, "busy", UNCONFIRMED_TEXT);
    }
    const char *name = arg_string(args, "name");
    if (!name_valid(name)) {
        return fail(err, "bad_request", "The name needs 1 to 32 characters (accents and emoji count more)");
    }
    char slug[NAME_SLUG_SIZE];
    hub_slug_for(name, slug, sizeof(slug));
    char host_local[NAME_SLUG_SIZE + 8];
    snprintf(host_local, sizeof(host_local), "%s.local", slug);
    cJSON *o = cJSON_CreateObject();
    if (o == NULL || cJSON_AddStringToObject(o, "message", "Name saved. The light restarts and is back in a moment.") ==
                         NULL ||
        cJSON_AddTrueToObject(o, "restart") == NULL || cJSON_AddStringToObject(o, "host", slug) == NULL ||
        cJSON_AddStringToObject(o, "host_local", host_local) == NULL) {
        cJSON_Delete(o);
        return no_memory(err); /* nothing saved yet */
    }
    const esp_err_t e = settings_set_str(SETTINGS_NS_DEV, SETTINGS_KEY_NAME, name);
    if (e != ESP_OK) {
        cJSON_Delete(o);
        ESP_LOGE(TAG, "saving name: %s", esp_err_to_name(e));
        return fail(err, "internal", SAVE_FAILED_TEXT);
    }
    ESP_LOGI(TAG, "name changed (%s), restarting", via(ctx));
    ctx->restart_after_reply = true;
    *data = o;
    return true;
}

/* ---------------------------------------------------------------- passwords */

/* {password} -> {message}: set or change the web admin password (admin, no setup window). */
static bool op_auth_set_admin(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)ctx;
    bool changed = false;
    switch (auth_set_admin_from_phone(arg_string(args, "password"), &changed)) {
    case AUTH_OK:
        return reply_message(data, err,
                             changed ? "Admin password changed. Admins logged in on the web page must log in again."
                                     : "Admin password set. Use it to log in on the light's web page.",
                             false, false);
    case AUTH_ERR_INVALID:
        return fail(err, "bad_request", PASSWORD_TEXT);
    case AUTH_ERR_SAME:
        return fail(err, "bad_request", SAME_TEXT);
    case AUTH_ERR_DAMAGED:
        return fail(err, "damaged",
                    "The light's saved data is damaged. It needs a factory reset: plug it in and unplug it within 5 seconds, "
                    "four times, then leave it plugged in");
    default:
        return fail(err, "internal", SAVE_FAILED_TEXT);
    }
}

/* {} -> {text}: whether a user password is set. */
static bool op_auth_user_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    const char *text;
    if (auth_has_user()) {
        text = "A user password is set. It lets people use the light on its web page, but not change settings.";
    } else if (auth_has_admin()) {
        text = "No user password is set.";
    } else {
        text = "No user password is set. Set the admin password first to add one.";
    }
    return reply_text(data, err, text);
}

/* {password} -> {message}: set or change the user password (web login for the light only). */
static bool op_auth_set_user(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    switch (auth_set_password(AUTH_ROLE_USER, arg_string(args, "password"), NULL)) {
    case AUTH_OK:
        ESP_LOGI(TAG, "user password set (%s)", via(ctx));
        ops_notify(OPS_EV_USER_PW);
        return reply_message(data, err, "User password set. Users logged in on the web page must log in again.",
                             false, false);
    case AUTH_ERR_INVALID:
        return fail(err, "bad_request", PASSWORD_TEXT);
    case AUTH_ERR_SAME:
        return fail(err, "bad_request", SAME_TEXT);
    case AUTH_ERR_NO_ADMIN:
        return fail(err, "no_admin", NO_ADMIN_TEXT);
    default:
        return fail(err, "internal", SAVE_FAILED_TEXT);
    }
}

/* {} -> {message}: remove the user password. */
static bool op_auth_clear_user(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    switch (auth_clear_user()) {
    case AUTH_OK:
        ESP_LOGI(TAG, "user password removed (%s)", via(ctx));
        ops_notify(OPS_EV_USER_PW);
        return reply_message(data, err, "User password removed. Users logged in on the web page are logged out.",
                             false, false);
    case AUTH_ERR_NO_ADMIN:
        return fail(err, "no_admin", NO_ADMIN_TEXT);
    default:
        return fail(err, "internal", SAVE_FAILED_TEXT);
    }
}

/* ---------------------------------------------------------------- phones */

/* {} -> {text}: number of phones and admin phones, pairing state. */
static bool op_phones_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    uint8_t total = 0;
    uint8_t admins = 0;
    bool open = false;
    uint8_t runs_left = 0;
    phones_count(&total, &admins);
    pair_status(&open, &runs_left);
    char text[160];
    size_t used = 0;
    add_line(text, sizeof(text), &used, "Paired phones: %u of %d, admin phones: %u.\n", (unsigned)total, PHONE_MAX,
             (unsigned)admins);
    if (open) {
        add_line(text, sizeof(text), &used, "Pairing is open (%u %s left).", (unsigned)runs_left,
                 runs_left == 1 ? "try" : "tries");
    } else {
        add_line(text, sizeof(text), &used, "Pairing is closed.");
    }
    return reply_text(data, err, text);
}

/* {} -> {message, forget}: every phone is forgotten, the caller's too. */
static bool op_phones_forget_all(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    if (phones_forget_all() != ESP_OK) {
        return fail(err, "internal", SAVE_FAILED_TEXT);
    }
    ESP_LOGI(TAG, "all phones forgotten (%s)", via(ctx));
    ops_notify(OPS_EV_PHONES);
    return reply_message(data, err, "All phones forgotten, this one too. Pair again to use the app.", false, true);
}

/* ---------------------------------------------------------------- diagnostics */

/* {} -> {text}: the values of the web page's Diagnostics card and info, one per line. */
static bool op_diag_get(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    char *text = heap_caps_malloc(DIAG_TEXT_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (text == NULL) {
        return no_memory(err);
    }
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    net_status_t st;
    net_get_status(&st);
    int8_t wifi_rssi = 0;
    const bool have_wifi_rssi = net_get_rssi(&wifi_rssi);
    nvs_stats_t nvs = { 0 };
    const bool have_nvs = nvs_get_stats(NULL, &nvs) == ESP_OK;
    int pair_rssi = 0;
    const bool have_pair_rssi = ble_last_pair_rssi(&pair_rssi);

    size_t used = 0;
    text[0] = '\0';
    add_line(text, DIAG_TEXT_MAX, &used, "Name: %s (id %s)\n", hub_name(), hub_id());
    add_line(text, DIAG_TEXT_MAX, &used, "Firmware: %s %s, ESP-IDF %s\n", app->project_name, app->version,
             app->idf_ver);
    add_line(text, DIAG_TEXT_MAX, &used, "Partition: %s%s\n", running != NULL ? running->label : "?",
             ops_update_unconfirmed() ? " (not confirmed yet)" : "");
    add_line(text, DIAG_TEXT_MAX, &used, "Uptime: %" PRId64 " s\n", esp_timer_get_time() / 1000000);
    add_line(text, DIAG_TEXT_MAX, &used, "Last restart: %s\n", ops_reset_reason_name(esp_reset_reason()));
    add_line(text, DIAG_TEXT_MAX, &used, "Clock: %s\n", auth_time_valid() ? "set" : "not set");
    if (st.ip[0] != '\0') {
        add_line(text, DIAG_TEXT_MAX, &used, "Wi-Fi: %s", st.ip);
        if (have_wifi_rssi) {
            add_line(text, DIAG_TEXT_MAX, &used, ", signal %d dBm", wifi_rssi);
        }
        add_line(text, DIAG_TEXT_MAX, &used, "\n");
    } else {
        add_line(text, DIAG_TEXT_MAX, &used, "Wi-Fi: not connected\n");
    }
    add_line(text, DIAG_TEXT_MAX, &used, "Host names: %s, %s.local\n", hub_slug(), hub_slug());
    add_line(text, DIAG_TEXT_MAX, &used, "Internal RAM: %u bytes free, largest block %u\n",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    add_line(text, DIAG_TEXT_MAX, &used, "PSRAM: %u bytes free\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (have_nvs) {
        add_line(text, DIAG_TEXT_MAX, &used, "Saved settings (NVS): %u of %u entries used, %u free\n",
                 (unsigned)nvs.used_entries, (unsigned)nvs.total_entries, (unsigned)nvs.free_entries);
    } else {
        add_line(text, DIAG_TEXT_MAX, &used, "Saved settings (NVS): unknown\n");
    }
    add_line(text, DIAG_TEXT_MAX, &used, "Bluetooth connections: %d\n", ble_connection_count());
    add_line(text, DIAG_TEXT_MAX, &used, "Gateway links: %d\n", lan_link_count());
    if (have_pair_rssi) {
        add_line(text, DIAG_TEXT_MAX, &used, "Last pairing signal: %d dBm", pair_rssi);
    } else {
        add_line(text, DIAG_TEXT_MAX, &used, "Last pairing signal: none since the light started");
    }
    const bool ok = reply_text(data, err, text);
    heap_caps_free(text);
    return ok;
}

/* {} -> {text}: the end of the RAM log, cut so the sealed reply fits one message. The full log is web-only. */
static bool op_diag_log(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    (void)ctx;
    char *log = heap_caps_malloc(WEBLOG_SIZE + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *tail = heap_caps_malloc(LOG_TAIL_RAW + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (log == NULL || tail == NULL) {
        heap_caps_free(log);
        heap_caps_free(tail);
        return no_memory(err);
    }
    const size_t len = weblog_copy(log, WEBLOG_SIZE + 1, NULL);
    const size_t budget = OPS_MSG_MAX - OLP1_HDR_LEN - OLP1_TAG_LEN - REPLY_ENVELOPE;
    const size_t n = log_tail(log, len, LOG_TAIL_RAW, budget, tail, LOG_TAIL_RAW + 1);
    heap_caps_free(log);
    const bool ok = reply_text(data, err, n > 0 ? tail : "The log is empty.");
    heap_caps_free(tail);
    return ok;
}

/* ---------------------------------------------------------------- reset */

/* {} -> {message, restart, forget}: passwords, logins, phones, name, certificate and the saved light are erased,
 * Wi-Fi stays; the light restarts after the reply. */
static bool op_reset_accounts(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    (void)args;
    if (ops_update_unconfirmed()) {
        return fail(err, "busy", UNCONFIRMED_TEXT);
    }
    cJSON *o = NULL;
    if (!reply_message(&o, err,
                       "Accounts and settings erased. Wi-Fi stays. The light restarts. Then unplug it, plug it in "
                       "again and pair this phone again.",
                       true, true)) {
        return false; /* nothing erased yet */
    }
    light_forget_saved(); /* no pending save may write the light again after the erase */
    if (settings_reset_accounts() != ESP_OK) {
        cJSON_Delete(o);
        return fail(err, "internal", "Reset failed. Please try again");
    }
    ESP_LOGW(TAG, "accounts reset (%s), restarting", via(ctx));
    ctx->restart_after_reply = true;
    *data = o;
    return true;
}

/* ---------------------------------------------------------------- dispatch */

typedef bool (*op_fn_t)(const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err);

static const struct {
    const char *name;
    op_fn_t fn;
} s_handlers[] = {
    { "schema.get", op_schema_get },
    { "state.get", op_state_get },
    { "state.set", op_state_set },
    { "settings.schema", op_settings_schema },
    { "wifi.get", op_wifi_get },
    { "wifi.scan", op_wifi_scan },
    { "wifi.set", op_wifi_set },
    { "wifi.forget", op_wifi_forget },
    { "auth.set_admin", op_auth_set_admin },
    { "device.get", op_device_get },
    { "name.set", op_name_set },
    { "auth.user_get", op_auth_user_get },
    { "auth.set_user", op_auth_set_user },
    { "auth.clear_user", op_auth_clear_user },
    { "phones.get", op_phones_get },
    { "phones.forget_all", op_phones_forget_all },
    { "matrix.test", op_matrix_test },
    { "diag.get", op_diag_get },
    { "diag.log", op_diag_log },
    { "reset.accounts", op_reset_accounts },
};

bool ops_run(const char *name, const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err)
{
    *data = NULL;
    err->code = NULL;
    err->message = NULL;
    ctx->restart_after_reply = false;
    const cmd_op_t *op = cmd_op_find(name);
    op_fn_t fn = NULL;
    for (size_t i = 0; op != NULL && i < sizeof(s_handlers) / sizeof(s_handlers[0]); i++) {
        if (strcmp(s_handlers[i].name, name) == 0) {
            fn = s_handlers[i].fn;
            break;
        }
    }
    if (fn == NULL) {
        return fail(err, "unknown_op", "Unknown operation");
    }
    /* the transport checked the role already; checked again so no transport can skip it */
    if (ctx->role == CMD_ROLE_NONE) {
        return fail(err, "auth_required", "A paired session is required");
    }
    if (ctx->role < op->role) {
        return fail(err, "forbidden", "Only an admin phone may do that");
    }
    if (ops_restart_pending()) {
        return fail(err, "busy", "The light is restarting. Please wait a moment");
    }
    if (args != NULL && !cJSON_IsObject(args)) {
        return fail(err, "bad_request", "args must be an object");
    }
    return fn(args, ctx, data, err);
}
