/*
 * HTTPS handlers: page, login, light and admin API.
 *
 * Access levels: public (page, icons, /api/me, login, setup), user (light, info), admin (everything).
 * Without a valid session the API answers 401, a user on an admin endpoint 403.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "auth.h"
#include "hub.h"
#include "lamp_name.h"
#include "light.h"
#include "net.h"
#include "settings.h"
#include "web_internal.h"

#define JSON_BODY_MAX 256
#define PW_BODY_MAX 1024 /* 128 bytes of password, JSON-escaped */
#define OTA_BLOCK 4096
#define RECV_MAX_TIMEOUTS 5
#define RESTART_DELAY_MS 1000
#define MATRIX_TEST_MS 10000
#define COOKIE_NAME "bl_sess"
#define COOKIE_ATTRS "; Path=/; HttpOnly; Secure; SameSite=Strict"
#define COOKIE_MAX_AGE "2592000" /* 30 days, same as the session */
/* image header + first segment header + app description must be in the first block */
#define OTA_DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))
#define OTA_HEAD_LEN (OTA_DESC_OFFSET + sizeof(esp_app_desc_t))

static const char *TAG = "web_api";

/* Only local resources; inline script and style are part of the single page. */
static const char CSP[] = "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
                          "img-src 'self' data:; connect-src 'self'; manifest-src 'self'; frame-ancestors 'none'; "
                          "base-uri 'none'; form-action 'self'";

static bool s_ota_done; /* new image activated, restart pending */

typedef enum {
    NEED_NOTHING,
    NEED_USER, /* user or admin */
    NEED_ADMIN,
} need_t;

/* ---------------------------------------------------------------- session helpers */

static const char *setup_name(auth_setup_t st)
{
    switch (st) {
    case AUTH_SETUP_CREATE_ADMIN:
        return "create_admin";
    case AUTH_SETUP_EXPIRED:
        return "expired";
    case AUTH_SETUP_DAMAGED:
        return "damaged";
    case AUTH_SETUP_DONE:
        break;
    }
    return NULL;
}

static const char *role_name(auth_role_t role)
{
    return role == AUTH_ROLE_ADMIN ? "admin" : "user";
}

/* Session token from the Cookie header (empty if none). */
static void read_token(httpd_req_t *req, char token[AUTH_TOKEN_STR_SIZE])
{
    token[0] = '\0';
    const size_t len = httpd_req_get_hdr_value_len(req, "Cookie");
    if (len == 0) {
        return;
    }
    char *hdr = malloc(len + 1);
    if (hdr == NULL) {
        return;
    }
    if (httpd_req_get_hdr_value_str(req, "Cookie", hdr, len + 1) == ESP_OK) {
        auth_cookie_get(hdr, COOKIE_NAME, token, AUTH_TOKEN_STR_SIZE);
    }
    web_wipe(hdr, len + 1);
    free(hdr);
}

/* 401 with the setup state, so the page knows whether to show login, admin setup or a hint. */
static esp_err_t send_unauthorized(httpd_req_t *req, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "error", message);
        const char *setup = setup_name(auth_setup_state());
        if (setup != NULL) {
            cJSON_AddStringToObject(root, "setup", setup);
        } else {
            cJSON_AddNullToObject(root, "setup");
        }
    }
    return web_send_json(req, WEB_HTTP_401, root);
}

/*
 * Host check, header check for POST, session and role. Sends the error response and returns false if the
 * request must not go on. role receives the role of the session (if need != NEED_NOTHING).
 */
static bool guard(httpd_req_t *req, bool is_post, need_t need, auth_role_t *role)
{
    if (is_post ? !web_post_allowed(req) : !web_check_host(req)) {
        return false;
    }
    if (need == NEED_NOTHING) {
        return true;
    }
    char token[AUTH_TOKEN_STR_SIZE];
    auth_role_t r = AUTH_ROLE_USER;
    read_token(req, token);
    const bool ok = token[0] != '\0' && auth_check(token, &r);
    web_wipe(token, sizeof(token));
    if (!ok) {
        send_unauthorized(req, "Bitte anmelden");
        return false;
    }
    if (need == NEED_ADMIN && r != AUTH_ROLE_ADMIN) {
        web_send_error(req, WEB_HTTP_403, "Nur mit dem Admin-Passwort möglich");
        return false;
    }
    if (role != NULL) {
        *role = r;
    }
    return true;
}

/* Set-Cookie for a new session; buf must live until the response is sent. */
static void set_session_cookie(httpd_req_t *req, const char *token, char *buf, size_t size)
{
    snprintf(buf, size, COOKIE_NAME "=%s" COOKIE_ATTRS "; Max-Age=" COOKIE_MAX_AGE, token);
    httpd_resp_set_hdr(req, "Set-Cookie", buf);
}

static void clear_session_cookie(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Set-Cookie", COOKIE_NAME "=" COOKIE_ATTRS "; Max-Age=0");
}

/*
 * Read a JSON body that may hold a password. The body buffer is wiped; the caller wipes the password
 * strings in the returned object (wipe_strings) before cJSON_Delete. NULL after an error response.
 */
static cJSON *read_secret_json(httpd_req_t *req)
{
    char *buf = malloc(PW_BODY_MAX);
    if (buf == NULL) {
        web_send_error(req, HTTPD_500, "Zu wenig Arbeitsspeicher. Bitte erneut versuchen");
        return NULL;
    }
    const int len = web_read_body(req, buf, PW_BODY_MAX);
    cJSON *root = len > 0 ? cJSON_ParseWithLength(buf, (size_t)len) : NULL;
    web_wipe(buf, PW_BODY_MAX);
    free(buf);
    if (len < 0) {
        cJSON_Delete(root);
        return NULL;
    }
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        web_send_error(req, HTTPD_400, "Ungültige Anfrage (JSON-Objekt erwartet)");
        return NULL;
    }
    return root;
}

/* Wipe every string value of the object, then free it. */
static void delete_secret_json(cJSON *root)
{
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, root)
    {
        if (cJSON_IsString(item) && item->valuestring != NULL) {
            web_wipe(item->valuestring, strlen(item->valuestring));
        }
    }
    cJSON_Delete(root);
}

static const char *json_string(const cJSON *root, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/* ---------------------------------------------------------------- page and icons (public) */

static esp_err_t send_static(httpd_req_t *req, const char *type, const char *data, size_t len, bool cache)
{
    if (!web_check_host(req)) {
        return ESP_OK;
    }
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", cache ? "max-age=86400" : "no-store");
    web_security_headers(req);
    return httpd_resp_send(req, data, (ssize_t)len);
}

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Content-Security-Policy", CSP);
    return send_static(req, "text/html; charset=utf-8", web_index_html_start,
                       (size_t)(web_index_html_end - web_index_html_start - 1), false);
}

static esp_err_t manifest_get(httpd_req_t *req)
{
    return send_static(req, "application/manifest+json", web_manifest_start,
                       (size_t)(web_manifest_end - web_manifest_start - 1), true);
}

static esp_err_t icon192_get(httpd_req_t *req)
{
    return send_static(req, "image/png", web_icon192_start, (size_t)(web_icon192_end - web_icon192_start), true);
}

static esp_err_t icon512_get(httpd_req_t *req)
{
    return send_static(req, "image/png", web_icon512_start, (size_t)(web_icon512_end - web_icon512_start), true);
}

/* ---------------------------------------------------------------- login */

static esp_err_t me_get(httpd_req_t *req)
{
    auth_role_t role;
    if (!guard(req, false, NEED_USER, &role)) {
        return ESP_OK;
    }
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "role", role_name(role));
        cJSON_AddStringToObject(root, "name", hub_name());
        if (role == AUTH_ROLE_ADMIN) {
            cJSON_AddBoolToObject(root, "user_password", auth_has_user());
        }
    }
    return web_send_json(req, HTTPD_200, root);
}

static esp_err_t send_logged_in(httpd_req_t *req, auth_role_t role, const char *token)
{
    char cookie[128];
    set_session_cookie(req, token, cookie, sizeof(cookie));
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "role", role_name(role));
        cJSON_AddStringToObject(root, "name", hub_name());
        if (role == AUTH_ROLE_ADMIN) {
            cJSON_AddBoolToObject(root, "user_password", auth_has_user());
        }
    }
    const esp_err_t err = web_send_json(req, HTTPD_200, root);
    web_wipe(cookie, sizeof(cookie));
    return err;
}

static esp_err_t setup_admin_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_NOTHING, NULL)) {
        return ESP_OK;
    }
    cJSON *root = read_secret_json(req);
    if (root == NULL) {
        return ESP_OK;
    }
    char token[AUTH_TOKEN_STR_SIZE];
    const auth_result_t res = auth_setup_admin(json_string(root, "password"), token);
    delete_secret_json(root);

    esp_err_t err;
    switch (res) {
    case AUTH_OK:
        err = send_logged_in(req, AUTH_ROLE_ADMIN, token);
        break;
    case AUTH_ERR_INVALID:
        err = web_send_error(req, HTTPD_400, "Passwort: mindestens 1, höchstens 128 Zeichen (Byte)");
        break;
    case AUTH_ERR_EXISTS:
        err = web_send_error(req, WEB_HTTP_409, "Das Admin-Passwort ist schon gesetzt. Bitte anmelden");
        break;
    case AUTH_ERR_EXPIRED: {
        const auth_setup_t st = auth_setup_state();
        cJSON *e = cJSON_CreateObject();
        if (e != NULL) {
            cJSON_AddStringToObject(e, "error", st == AUTH_SETUP_DAMAGED
                                                    ? "Daten beschädigt – Werksreset nötig (3× Strom)"
                                                    : "Zeitfenster abgelaufen – Lampe kurz aus- und einstecken");
            cJSON_AddStringToObject(e, "setup", setup_name(st));
        }
        err = web_send_json(req, WEB_HTTP_403, e);
        break;
    }
    default:
        err = web_send_error(req, HTTPD_500, "Speichern fehlgeschlagen. Bitte erneut versuchen");
        break;
    }
    web_wipe(token, sizeof(token));
    return err;
}

static esp_err_t login_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_NOTHING, NULL)) {
        return ESP_OK;
    }
    cJSON *root = read_secret_json(req);
    if (root == NULL) {
        return ESP_OK;
    }
    char token[AUTH_TOKEN_STR_SIZE];
    auth_role_t role = AUTH_ROLE_USER;
    uint32_t retry_s = 0;
    const auth_result_t res = auth_login(json_string(root, "password"), &role, token, &retry_s);
    delete_secret_json(root);

    esp_err_t err;
    char retry[12];
    char msg[96];
    switch (res) {
    case AUTH_OK:
        err = send_logged_in(req, role, token);
        break;
    case AUTH_ERR_INVALID:
        err = web_send_error(req, HTTPD_400, "Passwort: mindestens 1, höchstens 128 Zeichen (Byte)");
        break;
    case AUTH_ERR_WRONG:
        err = web_send_error(req, WEB_HTTP_401, "Falsches Passwort");
        break;
    case AUTH_ERR_NO_ADMIN:
        err = send_unauthorized(req, "Noch kein Admin-Passwort festgelegt");
        break;
    case AUTH_ERR_LOCKED: {
        snprintf(retry, sizeof(retry), "%" PRIu32, retry_s);
        snprintf(msg, sizeof(msg), "Zu viele Fehlversuche. Bitte in %" PRIu32 " s erneut versuchen", retry_s);
        httpd_resp_set_hdr(req, "Retry-After", retry);
        cJSON *e = cJSON_CreateObject();
        if (e != NULL) {
            cJSON_AddStringToObject(e, "error", msg);
            cJSON_AddNumberToObject(e, "retry_after", retry_s);
        }
        err = web_send_json(req, WEB_HTTP_429, e);
        break;
    }
    default:
        err = web_send_error(req, HTTPD_500, "Anmelden fehlgeschlagen. Bitte erneut versuchen");
        break;
    }
    web_wipe(token, sizeof(token));
    return err;
}

static esp_err_t logout_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_NOTHING, NULL)) {
        return ESP_OK;
    }
    char token[AUTH_TOKEN_STR_SIZE];
    read_token(req, token);
    if (token[0] != '\0') {
        auth_logout(token);
    }
    web_wipe(token, sizeof(token));
    clear_session_cookie(req);
    return web_send_ok(req, HTTPD_200, "Abgemeldet");
}

/* {role:"admin"|"user", password} sets a password, {role:"user", clear:true} removes the user password. */
static esp_err_t passwords_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_ADMIN, NULL)) {
        return ESP_OK;
    }
    cJSON *root = read_secret_json(req);
    if (root == NULL) {
        return ESP_OK;
    }
    const char *role_s = json_string(root, "role");
    const cJSON *clear = cJSON_GetObjectItemCaseSensitive(root, "clear");
    const char *pw = json_string(root, "password");
    const bool is_admin = role_s != NULL && strcmp(role_s, "admin") == 0;
    const bool is_user = role_s != NULL && strcmp(role_s, "user") == 0;

    if (is_user && cJSON_IsTrue(clear) && pw == NULL) {
        delete_secret_json(root);
        if (auth_clear_user() != AUTH_OK) {
            return web_send_error(req, HTTPD_500, "Speichern fehlgeschlagen. Bitte erneut versuchen");
        }
        return web_send_ok(req, HTTPD_200, "Benutzer-Passwort entfernt");
    }
    if ((!is_admin && !is_user) || (clear != NULL && !cJSON_IsFalse(clear))) {
        delete_secret_json(root);
        return web_send_error(req, HTTPD_400,
                              "Ungültige Anfrage (role: \"admin\" oder \"user\", dazu password oder clear)");
    }
    char token[AUTH_TOKEN_STR_SIZE];
    const auth_result_t res = auth_set_password(is_admin ? AUTH_ROLE_ADMIN : AUTH_ROLE_USER, pw, token);
    delete_secret_json(root);

    esp_err_t err;
    char cookie[128];
    switch (res) {
    case AUTH_OK:
        if (is_admin) {
            set_session_cookie(req, token, cookie, sizeof(cookie)); /* old admin sessions are gone */
        }
        err = web_send_ok(req, HTTPD_200,
                          is_admin ? "Admin-Passwort geändert. Andere Geräte müssen sich neu anmelden"
                                   : "Benutzer-Passwort gesetzt. Angemeldete Benutzer müssen sich neu anmelden");
        if (is_admin) {
            web_wipe(cookie, sizeof(cookie));
        }
        break;
    case AUTH_ERR_INVALID:
        err = web_send_error(req, HTTPD_400, "Passwort: mindestens 1, höchstens 128 Zeichen (Byte)");
        break;
    case AUTH_ERR_SAME:
        err = web_send_error(req, HTTPD_400, "Admin- und Benutzer-Passwort müssen verschieden sein");
        break;
    default:
        err = web_send_error(req, HTTPD_500, "Speichern fehlgeschlagen. Bitte erneut versuchen");
        break;
    }
    web_wipe(token, sizeof(token));
    return err;
}

/* ---------------------------------------------------------------- lamps (user) */

static cJSON *lamp_json(const light_state_t *s)
{
    uint32_t ma = 0;
    bool limited = false;
    light_get_power(&ma, &limited);
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "id", hub_id());
    cJSON_AddStringToObject(o, "name", hub_name());
    cJSON_AddStringToObject(o, "role", "hub");
    cJSON_AddBoolToObject(o, "self", true);
    cJSON_AddBoolToObject(o, "online", true);
    cJSON_AddBoolToObject(o, "on", s->on);
    cJSON_AddNumberToObject(o, "brightness", s->brightness);
    cJSON_AddNumberToObject(o, "r", s->r);
    cJSON_AddNumberToObject(o, "g", s->g);
    cJSON_AddNumberToObject(o, "b", s->b);
    cJSON_AddNumberToObject(o, "w", s->w);
    cJSON_AddNumberToObject(o, "current_ma", ma);
    cJSON_AddNumberToObject(o, "limit_ma", CONFIG_BALKON_CURRENT_LIMIT_MA);
    cJSON_AddBoolToObject(o, "limited", limited);
    return o;
}

static esp_err_t send_lamps(httpd_req_t *req)
{
    const light_state_t s = light_get();
    cJSON *root = cJSON_CreateObject();
    cJSON *hub = root != NULL ? cJSON_AddObjectToObject(root, "hub") : NULL;
    cJSON *lamps = root != NULL ? cJSON_AddArrayToObject(root, "lamps") : NULL;
    if (hub != NULL && lamps != NULL) {
        cJSON_AddStringToObject(hub, "id", hub_id());
        cJSON_AddStringToObject(hub, "name", hub_name());
        cJSON *self = lamp_json(&s);
        if (self != NULL) {
            cJSON_AddItemToArray(lamps, self);
        }
    }
    return web_send_json(req, HTTPD_200, root);
}

static esp_err_t lamps_get(httpd_req_t *req)
{
    if (!guard(req, false, NEED_USER, NULL)) {
        return ESP_OK;
    }
    return send_lamps(req);
}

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

static esp_err_t lamp_state_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_USER, NULL)) {
        return ESP_OK;
    }
    char buf[JSON_BODY_MAX];
    const int len = web_read_body(req, buf, sizeof(buf));
    if (len < 0) {
        return ESP_OK;
    }
    cJSON *root = cJSON_ParseWithLength(buf, (size_t)len);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return web_send_error(req, HTTPD_400, "Ungültige Anfrage (JSON-Objekt erwartet)");
    }
    const char *id = json_string(root, "id");
    if (id == NULL) {
        cJSON_Delete(root);
        return web_send_error(req, HTTPD_400, "Ungültige Anfrage: id fehlt");
    }
    if (!hub_is_self(id)) {
        cJSON_Delete(root);
        return web_send_error(req, "404 Not Found", "Lampe nicht gefunden");
    }

    light_change_t change = { 0 };
    bool valid = true;
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(root, "on");
    if (on != NULL) {
        if (cJSON_IsBool(on)) {
            change.has_on = true;
            change.value.on = cJSON_IsTrue(on);
        } else {
            valid = false;
        }
    }
    valid = valid && read_channel(root, "brightness", &change.has_brightness, &change.value.brightness);
    valid = valid && read_channel(root, "r", &change.has_r, &change.value.r);
    valid = valid && read_channel(root, "g", &change.has_g, &change.value.g);
    valid = valid && read_channel(root, "b", &change.has_b, &change.value.b);
    valid = valid && read_channel(root, "w", &change.has_w, &change.value.w);
    cJSON_Delete(root);
    if (!valid) {
        return web_send_error(req, HTTPD_400, "Ungültiger Wert (on: true/false, alle anderen: ganze Zahl 0-255)");
    }
    light_state_t now;
    if (light_update(&change, &now) != ESP_OK) {
        return web_send_error(req, HTTPD_500, "Licht konnte nicht gesetzt werden. Bitte erneut versuchen");
    }
    return web_send_json(req, HTTPD_200, lamp_json(&now));
}

static esp_err_t lamps_all_off_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_USER, NULL)) {
        return ESP_OK;
    }
    light_change_t change = { 0 };
    change.has_on = true;
    change.value.on = false;
    if (light_update(&change, NULL) != ESP_OK) {
        return web_send_error(req, HTTPD_500, "Licht konnte nicht gesetzt werden. Bitte erneut versuchen");
    }
    return send_lamps(req);
}

static esp_err_t info_get(httpd_req_t *req)
{
    if (!guard(req, false, NEED_USER, NULL)) {
        return ESP_OK;
    }
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    net_status_t st;
    net_get_status(&st);
    int8_t rssi = 0;
    const bool have_rssi = net_get_rssi(&rssi);
    char host[48];
    snprintf(host, sizeof(host), "%s.local", hub_slug());

    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "name", hub_name());
        cJSON_AddStringToObject(root, "id", hub_id());
        cJSON_AddStringToObject(root, "project", app->project_name);
        cJSON_AddStringToObject(root, "version", app->version);
        cJSON_AddStringToObject(root, "idf", app->idf_ver);
        cJSON_AddStringToObject(root, "ip", st.ip);
        cJSON_AddStringToObject(root, "host", host);
        if (have_rssi) {
            cJSON_AddNumberToObject(root, "rssi", rssi);
        } else {
            cJSON_AddNullToObject(root, "rssi");
        }
        cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));
        cJSON_AddBoolToObject(root, "time_valid", auth_time_valid());
        cJSON_AddStringToObject(root, "partition", running != NULL ? running->label : "?");
    }
    return web_send_json(req, HTTPD_200, root);
}

/* ---------------------------------------------------------------- admin */

static esp_err_t name_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_ADMIN, NULL)) {
        return ESP_OK;
    }
    char buf[JSON_BODY_MAX];
    const int len = web_read_body(req, buf, sizeof(buf));
    if (len < 0) {
        return ESP_OK;
    }
    cJSON *root = cJSON_ParseWithLength(buf, (size_t)len);
    const char *name = cJSON_IsObject(root) ? json_string(root, "name") : NULL;
    if (!name_valid(name)) {
        cJSON_Delete(root);
        return web_send_error(req, HTTPD_400, "Name: 1 bis 32 Zeichen (Byte), keine Steuerzeichen");
    }
    const esp_err_t err = settings_set_str(SETTINGS_NS_DEV, SETTINGS_KEY_NAME, name);
    char slug[NAME_SLUG_SIZE];
    hub_slug_for(name, slug, sizeof(slug));
    cJSON_Delete(root);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving name: %s", esp_err_to_name(err));
        return web_send_error(req, HTTPD_500, "Speichern fehlgeschlagen. Bitte erneut versuchen");
    }
    char host[48];
    snprintf(host, sizeof(host), "%s.local", slug);
    ESP_LOGI(TAG, "name changed, new host %s, restarting", host);
    cJSON *res = cJSON_CreateObject();
    if (res != NULL) {
        cJSON_AddBoolToObject(res, "ok", true);
        cJSON_AddStringToObject(res, "message", "Name gespeichert. Die Lampe startet neu");
        cJSON_AddStringToObject(res, "host", host);
    }
    const esp_err_t send_err = web_send_json(req, HTTPD_200, res);
    web_restart_later(RESTART_DELAY_MS);
    return send_err;
}

/* Check the image start before anything is written to flash. */
static const char *check_image_head(const char *buf)
{
    esp_image_header_t img;
    esp_app_desc_t desc;
    memcpy(&img, buf, sizeof(img));
    memcpy(&desc, buf + OTA_DESC_OFFSET, sizeof(desc));
    if (img.magic != ESP_IMAGE_HEADER_MAGIC || desc.magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return "Keine Firmware-Datei. Bitte BalkonLampe.bin wählen";
    }
    const esp_app_desc_t *own = esp_app_get_description();
    if (strncmp(desc.project_name, own->project_name, sizeof(desc.project_name)) != 0) {
        return "Falsche Firmware. Bitte BalkonLampe.bin wählen";
    }
    ESP_LOGI(TAG, "OTA: %.32s %.32s", desc.project_name, desc.version);
    return NULL;
}

/* Reject an upload without reading the rest of the body. The response carries "Connection: close" and
 * the handler returns ESP_FAIL, so httpd closes the socket right away instead of purging up to 3.75 MB. */
static esp_err_t ota_reject(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_hdr(req, "Connection", "close");
    if (message != NULL) {
        web_send_error(req, status, message);
    }
    return ESP_FAIL;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    if (!web_host_allowed(req)) {
        return ota_reject(req, WEB_HTTP_403, "Adresse nicht erlaubt");
    }
    if (!web_post_header_ok(req)) {
        return ota_reject(req, WEB_HTTP_403, "Anfrage nicht erlaubt: Header " WEB_POST_HEADER " fehlt");
    }
    char token[AUTH_TOKEN_STR_SIZE];
    auth_role_t role = AUTH_ROLE_USER;
    read_token(req, token);
    const bool logged_in = token[0] != '\0' && auth_check(token, &role);
    web_wipe(token, sizeof(token));
    if (!logged_in) {
        return ota_reject(req, WEB_HTTP_401, "Bitte anmelden");
    }
    if (role != AUTH_ROLE_ADMIN) {
        return ota_reject(req, WEB_HTTP_403, "Nur mit dem Admin-Passwort möglich");
    }
    if (s_ota_done) {
        return ota_reject(req, WEB_HTTP_409, "Update schon installiert, die Lampe startet neu");
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        return ota_reject(req, HTTPD_500, "Update nicht möglich: kein Platz für die neue Firmware vorgesehen");
    }
    if (req->content_len < OTA_HEAD_LEN || req->content_len > part->size) {
        return ota_reject(req, HTTPD_400, "Datei hat die falsche Größe. Bitte BalkonLampe.bin wählen");
    }

    char *buf = malloc(OTA_BLOCK);
    if (buf == NULL) {
        return ota_reject(req, HTTPD_500, "Zu wenig Arbeitsspeicher. Bitte erneut versuchen");
    }
    esp_ota_handle_t handle = 0;
    bool begun = false;
    size_t have = 0;
    size_t remaining = req->content_len;
    int timeouts = 0;
    const char *fail_status = NULL;
    const char *fail_msg = NULL;
    esp_err_t err = ESP_OK;

    ESP_LOGI(TAG, "OTA: %u bytes to %s", (unsigned)req->content_len, part->label);
    while (remaining > 0) {
        const size_t want = remaining < OTA_BLOCK - have ? remaining : OTA_BLOCK - have;
        const int r = httpd_req_recv(req, buf + have, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= RECV_MAX_TIMEOUTS) {
            continue;
        }
        if (r <= 0) {
            fail_status = HTTPD_408;
            fail_msg = "Übertragung abgebrochen. Bitte erneut versuchen";
            break;
        }
        timeouts = 0;
        have += (size_t)r;
        remaining -= (size_t)r;

        if (!begun) {
            if (have < OTA_HEAD_LEN) {
                continue; /* content_len >= OTA_HEAD_LEN, so more data follows */
            }
            fail_msg = check_image_head(buf);
            if (fail_msg != NULL) {
                fail_status = HTTPD_400;
                break;
            }
            err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle);
            if (err != ESP_OK) {
                fail_status = HTTPD_500;
                fail_msg = "Update konnte nicht gestartet werden";
                break;
            }
            begun = true;
        }
        if (have == OTA_BLOCK || remaining == 0) {
            err = esp_ota_write(handle, buf, have);
            if (err != ESP_OK) {
                fail_status = HTTPD_500;
                fail_msg = "Firmware konnte nicht gespeichert werden";
                break;
            }
            have = 0;
        }
    }
    free(buf);

    if (fail_msg == NULL) {
        err = esp_ota_end(handle); /* verifies the image checksum / hash */
        begun = false;
        if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
            fail_status = HTTPD_400;
            fail_msg = "Datei beschädigt (Prüfsumme falsch). Bitte neu kopieren oder bauen";
        } else if (err != ESP_OK) {
            fail_status = HTTPD_500;
            fail_msg = "Update konnte nicht abgeschlossen werden";
        }
    }
    if (fail_msg == NULL) {
        err = esp_ota_set_boot_partition(part);
        if (err != ESP_OK) {
            fail_status = HTTPD_500;
            fail_msg = "Neue Firmware konnte nicht aktiviert werden";
        }
    }
    if (fail_msg != NULL) {
        if (begun) {
            esp_ota_abort(handle);
        }
        ESP_LOGE(TAG, "OTA failed: %s (%s)", fail_msg, esp_err_to_name(err));
        if (remaining > 0) {
            return ota_reject(req, fail_status, fail_msg); /* body not read completely */
        }
        return web_send_error(req, fail_status, fail_msg);
    }

    s_ota_done = true;
    ESP_LOGI(TAG, "OTA done, restarting");
    const esp_err_t send_err = web_send_ok(req, HTTPD_200, "Update installiert, die Lampe startet neu");
    web_restart_later(RESTART_DELAY_MS);
    return send_err;
}

static esp_err_t wifi_reset_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_ADMIN, NULL)) {
        return ESP_OK;
    }
    const esp_err_t err =
        web_send_ok(req, HTTPD_200, "WLAN gelöscht. Die Lampe startet neu und öffnet den Hotspot „BalkonLampe-XXXX“");
    net_wifi_reset();
    return err;
}

static esp_err_t reset_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_ADMIN, NULL)) {
        return ESP_OK;
    }
    light_forget_saved(); /* no pending save may write the light again after the erase */
    if (settings_reset_accounts() != ESP_OK) {
        return web_send_error(req, HTTPD_500, "Zurücksetzen fehlgeschlagen. Bitte erneut versuchen");
    }
    clear_session_cookie(req);
    const esp_err_t err = web_send_ok(req, HTTPD_200,
                                      "Passwörter, Name, Zertifikat und gespeichertes Licht gelöscht. Die Lampe "
                                      "startet neu, das WLAN bleibt");
    web_restart_later(RESTART_DELAY_MS);
    return err;
}

static esp_err_t matrix_test_post(httpd_req_t *req)
{
    if (!guard(req, true, NEED_ADMIN, NULL)) {
        return ESP_OK;
    }
    light_state_t red = { .on = true, .brightness = 255, .r = 255 };
    light_state_t blue = { .on = true, .brightness = 255, .b = 255 };
    if (light_show_halves(&red, &blue, MATRIX_TEST_MS) != ESP_OK) {
        return web_send_error(req, HTTPD_500, "Matrix-Test nicht möglich");
    }
    return web_send_ok(req, HTTPD_200, "10 Sekunden: links rot, rechts blau");
}

/* ---------------------------------------------------------------- registration */

static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;
    return web_send_error(req, "404 Not Found", "Nicht gefunden");
}

esp_err_t web_api_register(httpd_handle_t server)
{
    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = root_get },
        { .uri = "/manifest.webmanifest", .method = HTTP_GET, .handler = manifest_get },
        { .uri = "/icon-192.png", .method = HTTP_GET, .handler = icon192_get },
        { .uri = "/icon-512.png", .method = HTTP_GET, .handler = icon512_get },
        { .uri = "/api/me", .method = HTTP_GET, .handler = me_get },
        { .uri = "/api/setup/admin", .method = HTTP_POST, .handler = setup_admin_post },
        { .uri = "/api/login", .method = HTTP_POST, .handler = login_post },
        { .uri = "/api/logout", .method = HTTP_POST, .handler = logout_post },
        { .uri = "/api/passwords", .method = HTTP_POST, .handler = passwords_post },
        { .uri = "/api/lamps", .method = HTTP_GET, .handler = lamps_get },
        { .uri = "/api/lamps/state", .method = HTTP_POST, .handler = lamp_state_post },
        { .uri = "/api/lamps/all_off", .method = HTTP_POST, .handler = lamps_all_off_post },
        { .uri = "/api/info", .method = HTTP_GET, .handler = info_get },
        { .uri = "/api/name", .method = HTTP_POST, .handler = name_post },
        { .uri = "/api/ota", .method = HTTP_POST, .handler = ota_post },
        { .uri = "/api/wifi/reset", .method = HTTP_POST, .handler = wifi_reset_post },
        { .uri = "/api/reset", .method = HTTP_POST, .handler = reset_post },
        { .uri = "/api/matrix/test", .method = HTTP_POST, .handler = matrix_test_post },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        const esp_err_t err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register %s: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }
    return httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, not_found);
}
