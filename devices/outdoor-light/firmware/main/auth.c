#include "auth.h"

#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lamp_crypto.h"
#include "lamp_hub.h"
#include "settings.h"

#define ADMIN_WINDOW_US ((int64_t)CONFIG_OUTDOOR_LIGHT_ADMIN_WINDOW_MIN * 60 * 1000000)

static const char *TAG = "auth";

static SemaphoreHandle_t s_mutex;
static hub_data_t s_hub;
static auth_sess_table_t s_sess;
static auth_lock_t s_lockout; /* global: all failed logins count together */
static bool s_lock_saved;     /* a failure count is stored in NVS (survives a restart) */
static bool s_time_fixed;     /* session expiries were checked against a valid clock */
static bool s_hub_damaged;    /* stored hub data unreadable: no setup until a reset */
static uint8_t s_dummy_salt[AUTH_SALT_LEN];

/* memset that the compiler must not drop */
static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

static void lock(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_mutex);
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

bool auth_time_valid(void)
{
    return (int64_t)time(NULL) >= AUTH_TIME_VALID_MIN;
}

/* ---------------------------------------------------------------- storage (caller holds the mutex) */

static esp_err_t save_hub_locked(void)
{
    uint8_t buf[HUB_BLOB_MAX];
    const size_t len = hub_data_encode(&s_hub, buf, sizeof(buf));
    esp_err_t err = len > 0 ? settings_set_blob(SETTINGS_NS_HUB, SETTINGS_KEY_HUB, buf, len) : ESP_ERR_INVALID_STATE;
    wipe(buf, sizeof(buf));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving passwords failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void save_sessions_locked(void)
{
    uint8_t buf[AUTH_SESS_BLOB_MAX];
    const size_t len = auth_sess_encode(&s_sess, buf, sizeof(buf));
    const esp_err_t err =
        len > 0 ? settings_set_blob(SETTINGS_NS_HUB, SETTINGS_KEY_SESS, buf, len) : ESP_ERR_INVALID_STATE;
    wipe(buf, sizeof(buf));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving sessions failed: %s", esp_err_to_name(err)); /* they still work until restart */
    }
}

/* Store the failure count so a restart does not lift the lock. Called when a lock begins and on success. */
static void save_lock_locked(void)
{
    const esp_err_t err = settings_set_u16(SETTINGS_NS_SYS, SETTINGS_KEY_LOCK, s_lockout.fails);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saving the login lock failed: %s", esp_err_to_name(err));
        return;
    }
    s_lock_saved = s_lockout.fails > 0;
}

/* Once the clock is valid: give logins without expiry their 30 days, drop expired sessions. */
static void fix_time_locked(void)
{
    if (s_time_fixed || !auth_time_valid()) {
        return;
    }
    s_time_fixed = true;
    if (auth_sess_fix_time(&s_sess, (int64_t)time(NULL))) {
        ESP_LOGI(TAG, "clock valid: session expiry checked, %u left", (unsigned)s_sess.count);
        save_sessions_locked();
    }
}

/* New session for role; token receives the cookie value. */
static auth_result_t new_session_locked(auth_role_t role, char token[AUTH_TOKEN_STR_SIZE])
{
    uint8_t raw[AUTH_TOKEN_LEN];
    uint8_t hash[AUTH_HASH_LEN];
    auth_result_t res = AUTH_ERR_INTERNAL;
    if (crypto_random(raw, sizeof(raw)) == ESP_OK && crypto_sha256(raw, sizeof(raw), hash) == ESP_OK &&
        auth_b64url_encode(raw, sizeof(raw), token, AUTH_TOKEN_STR_SIZE) == AUTH_TOKEN_B64_LEN) {
        const bool valid = auth_time_valid();
        const int64_t now = (int64_t)time(NULL);
        if (valid) {
            auth_sess_fix_time(&s_sess, now); /* drops expired ones first */
        }
        if (auth_sess_add(&s_sess, hash, (uint8_t)role, now, valid)) {
            save_sessions_locked();
            res = AUTH_OK;
        }
    }
    if (res != AUTH_OK) {
        wipe(token, AUTH_TOKEN_STR_SIZE);
    }
    wipe(raw, sizeof(raw));
    wipe(hash, sizeof(hash));
    return res;
}

/* SHA-256 of a base64url token, false if it is not a well-formed token. */
static bool token_hash(const char *token, uint8_t hash[AUTH_HASH_LEN])
{
    if (token == NULL || strlen(token) != AUTH_TOKEN_B64_LEN) {
        return false;
    }
    uint8_t raw[AUTH_TOKEN_LEN];
    size_t n = 0;
    const bool ok = auth_b64url_decode(token, AUTH_TOKEN_B64_LEN, raw, sizeof(raw), &n) && n == AUTH_TOKEN_LEN &&
                    crypto_sha256(raw, sizeof(raw), hash) == ESP_OK;
    wipe(raw, sizeof(raw));
    return ok;
}

/* New hash record with a fresh salt; out must not alias the password. */
static bool make_salt(auth_hash_t *h)
{
    h->alg = AUTH_ALG_PBKDF2_SHA256;
    h->iter = CONFIG_OUTDOOR_LIGHT_PBKDF2_ITERATIONS;
    return crypto_random(h->salt, sizeof(h->salt)) == ESP_OK;
}

/* ---------------------------------------------------------------- init and state */

esp_err_t auth_init(void)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    memset(&s_hub, 0, sizeof(s_hub));
    auth_sess_init(&s_sess);
    auth_lock_reset(&s_lockout);
    uint16_t fails = 0;
    s_lock_saved = settings_get_u16(SETTINGS_NS_SYS, SETTINGS_KEY_LOCK, &fails) == ESP_OK && fails > 0;
    if (s_lock_saved) {
        const uint32_t lock_s = auth_lock_restore(&s_lockout, fails, now_ms());
        ESP_LOGW(TAG, "login lock restored: %u failures, locked for %u s", (unsigned)fails, (unsigned)lock_s);
    }
    if (crypto_random(s_dummy_salt, sizeof(s_dummy_salt)) != ESP_OK) {
        return ESP_FAIL;
    }

    uint8_t buf[HUB_BLOB_MAX > AUTH_SESS_BLOB_MAX ? HUB_BLOB_MAX : AUTH_SESS_BLOB_MAX];
    size_t len = sizeof(buf);
    esp_err_t err = settings_get_blob(SETTINGS_NS_HUB, SETTINGS_KEY_HUB, buf, &len);
    if (err == ESP_OK && !hub_data_decode(buf, len, &s_hub)) {
        /* unknown schema (newer firmware?) or damaged: never overwrite it silently */
        ESP_LOGE(TAG, "hub data unreadable (%u bytes): factory reset needed (5 power cycles)",
                 (unsigned)len);
        memset(&s_hub, 0, sizeof(s_hub));
        s_hub_damaged = true;
        err = ESP_ERR_INVALID_VERSION;
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    } else if (err != ESP_OK) {
        /* e.g. ESP_ERR_NVS_INVALID_LENGTH for a larger blob of a newer schema after a rollback */
        ESP_LOGE(TAG, "hub data not readable (%s): factory reset needed (5 power cycles)",
                 esp_err_to_name(err));
        memset(&s_hub, 0, sizeof(s_hub));
        s_hub_damaged = true;
    }
    len = sizeof(buf);
    if (settings_get_blob(SETTINGS_NS_HUB, SETTINGS_KEY_SESS, buf, &len) == ESP_OK &&
        !auth_sess_decode(buf, len, &s_sess)) {
        ESP_LOGW(TAG, "sessions unreadable, dropped");
        auth_sess_init(&s_sess);
    }
    wipe(buf, sizeof(buf));
    if (!s_hub.has_admin) {
        auth_sess_init(&s_sess); /* no password, no session */
    } else if (!s_hub.has_user) {
        auth_sess_remove_role(&s_sess, AUTH_ROLE_USER);
    }
    ESP_LOGI(TAG, "admin password %s, user password %s, %u sessions", s_hub.has_admin ? "set" : "not set",
             s_hub.has_user ? "set" : "not set", (unsigned)s_sess.count);
    return err;
}

auth_setup_t auth_setup_state(void)
{
    lock();
    const bool has_admin = s_hub.has_admin;
    const bool damaged = s_hub_damaged;
    unlock();
    if (has_admin) {
        return AUTH_SETUP_DONE;
    }
    if (damaged) {
        return AUTH_SETUP_DAMAGED;
    }
    return esp_timer_get_time() < ADMIN_WINDOW_US ? AUTH_SETUP_CREATE_ADMIN : AUTH_SETUP_EXPIRED;
}

bool auth_has_user(void)
{
    lock();
    const bool has_user = s_hub.has_user;
    unlock();
    return has_user;
}

bool auth_has_admin(void)
{
    lock();
    const bool has = s_hub.has_admin || s_hub_damaged; /* damaged: unknown, so treat as set */
    unlock();
    return has;
}

/* ---------------------------------------------------------------- login */

/* Caller holds the lock. Book a password check in the global lockout: success resets it, a failure counts and may
 * start a lock (saved, so a restart does not lift it). The lock is checked again here, under the same mutex as the
 * count: a parallel attempt (web login and app elevate) may have started a lock while this one hashed; then this
 * attempt is void, so a correct password cannot lift a running lock. */
static auth_result_t book_attempt_locked(bool ok, const char *what, uint32_t *retry_s)
{
    const uint32_t remaining = auth_lock_remaining_s(&s_lockout, now_ms());
    if (remaining > 0) {
        if (retry_s != NULL) {
            *retry_s = remaining;
        }
        return AUTH_ERR_LOCKED;
    }
    if (ok) {
        auth_lock_reset(&s_lockout);
        if (s_lock_saved) {
            save_lock_locked();
        }
        return AUTH_OK;
    }
    const uint32_t lock_s = auth_lock_fail(&s_lockout, now_ms());
    ESP_LOGW(TAG, "%s failed (%u in a row)", what, (unsigned)s_lockout.fails);
    if (lock_s > 0) {
        ESP_LOGW(TAG, "login locked for %u s", (unsigned)lock_s);
        save_lock_locked();
        if (retry_s != NULL) {
            *retry_s = lock_s;
        }
        return AUTH_ERR_LOCKED;
    }
    return AUTH_ERR_WRONG;
}

auth_result_t auth_setup_admin(const char *password, char token[AUTH_TOKEN_STR_SIZE])
{
    if (!auth_password_valid(password) || token == NULL) {
        return AUTH_ERR_INVALID;
    }
    const auth_setup_t st = auth_setup_state();
    if (st == AUTH_SETUP_DONE) {
        return AUTH_ERR_EXISTS;
    }
    if (st == AUTH_SETUP_EXPIRED || st == AUTH_SETUP_DAMAGED) {
        return AUTH_ERR_EXPIRED;
    }
    auth_hash_t h;
    if (!make_salt(&h) || crypto_pbkdf2_sha256(password, strlen(password), h.salt, sizeof(h.salt), h.iter, h.hash,
                                               sizeof(h.hash)) != ESP_OK) {
        wipe(&h, sizeof(h));
        return AUTH_ERR_INTERNAL;
    }
    lock();
    auth_result_t res = AUTH_ERR_EXISTS;
    if (!s_hub.has_admin && !s_hub_damaged) { /* checked again: another request may have been faster */
        s_hub.admin = h;
        s_hub.has_admin = true;
        if (save_hub_locked() != ESP_OK) {
            memset(&s_hub, 0, sizeof(s_hub));
            res = AUTH_ERR_INTERNAL;
        } else {
            auth_sess_init(&s_sess);
            res = new_session_locked(AUTH_ROLE_ADMIN, token);
            ESP_LOGI(TAG, "admin password set");
        }
    }
    unlock();
    wipe(&h, sizeof(h));
    return res;
}

auth_result_t auth_login(const char *password, auth_role_t *role, char token[AUTH_TOKEN_STR_SIZE],
                         uint32_t *retry_s)
{
    if (retry_s != NULL) {
        *retry_s = 0;
    }
    if (!auth_password_valid(password) || role == NULL || token == NULL) {
        return AUTH_ERR_INVALID;
    }
    lock();
    if (!s_hub.has_admin) {
        unlock();
        return AUTH_ERR_NO_ADMIN;
    }
    const uint32_t remaining = auth_lock_remaining_s(&s_lockout, now_ms());
    if (remaining > 0) {
        unlock();
        if (retry_s != NULL) {
            *retry_s = remaining;
        }
        return AUTH_ERR_LOCKED;
    }
    auth_hash_t admin = s_hub.admin;
    const bool has_user = s_hub.has_user;
    auth_hash_t user = s_hub.user;
    unlock();
    if (!has_user) {
        /* same work as with a user password, so the answer time tells nothing */
        memcpy(user.salt, s_dummy_salt, sizeof(user.salt));
        user.iter = admin.iter;
    }

    uint8_t out_admin[AUTH_HASH_LEN];
    uint8_t out_user[AUTH_HASH_LEN];
    const size_t pw_len = strlen(password);
    const crypto_pbkdf2_job_t ja = { password, pw_len, admin.salt, sizeof(admin.salt), admin.iter, out_admin,
                                     sizeof(out_admin) };
    const crypto_pbkdf2_job_t ju = { password, pw_len, user.salt, sizeof(user.salt), user.iter, out_user,
                                     sizeof(out_user) };
    const esp_err_t err = crypto_pbkdf2_sha256_pair(&ja, &ju);
    const bool is_admin = err == ESP_OK && auth_ct_equal(out_admin, admin.hash, AUTH_HASH_LEN);
    const bool is_user = err == ESP_OK && auth_ct_equal(out_user, user.hash, AUTH_HASH_LEN) && has_user;
    wipe(out_admin, sizeof(out_admin));
    wipe(out_user, sizeof(out_user));
    wipe(&user, sizeof(user));
    wipe(&admin, sizeof(admin));
    if (err != ESP_OK) {
        return AUTH_ERR_INTERNAL;
    }

    lock();
    auth_result_t res = book_attempt_locked(is_admin || is_user, "login", retry_s);
    if (res == AUTH_OK) {
        *role = is_admin ? AUTH_ROLE_ADMIN : AUTH_ROLE_USER;
        fix_time_locked();
        res = new_session_locked(*role, token);
        ESP_LOGI(TAG, "login ok: %s", is_admin ? "admin" : "user");
    }
    unlock();
    return res;
}

auth_result_t auth_verify_admin_password(const char *password, uint32_t *retry_s)
{
    if (retry_s != NULL) {
        *retry_s = 0;
    }
    if (!auth_password_valid(password)) {
        return AUTH_ERR_INVALID;
    }
    lock();
    if (!s_hub.has_admin) {
        unlock();
        return AUTH_ERR_NO_ADMIN;
    }
    const uint32_t remaining = auth_lock_remaining_s(&s_lockout, now_ms());
    if (remaining > 0) {
        unlock();
        if (retry_s != NULL) {
            *retry_s = remaining;
        }
        return AUTH_ERR_LOCKED;
    }
    auth_hash_t admin = s_hub.admin;
    unlock();

    uint8_t out[AUTH_HASH_LEN];
    const esp_err_t err = crypto_pbkdf2_sha256(password, strlen(password), admin.salt, sizeof(admin.salt), admin.iter,
                                               out, sizeof(out));
    const bool ok = err == ESP_OK && auth_ct_equal(out, admin.hash, AUTH_HASH_LEN);
    wipe(out, sizeof(out));
    wipe(&admin, sizeof(admin));
    if (err != ESP_OK) {
        return AUTH_ERR_INTERNAL;
    }
    lock();
    const auth_result_t res = book_attempt_locked(ok, "admin password check (app)", retry_s);
    unlock();
    if (res == AUTH_OK) {
        ESP_LOGI(TAG, "admin password check (app) ok");
    }
    return res;
}

bool auth_check(const char *token, auth_role_t *role)
{
    uint8_t hash[AUTH_HASH_LEN];
    if (!token_hash(token, hash)) {
        return false;
    }
    lock();
    fix_time_locked();
    const int idx = auth_sess_find(&s_sess, hash, (int64_t)time(NULL), auth_time_valid());
    bool ok = false;
    if (idx >= 0) {
        const auth_role_t r = (auth_role_t)s_sess.items[idx].role;
        ok = s_hub.has_admin && (r == AUTH_ROLE_ADMIN || s_hub.has_user);
        if (ok && role != NULL) {
            *role = r;
        }
    }
    unlock();
    wipe(hash, sizeof(hash));
    return ok;
}

void auth_logout(const char *token)
{
    uint8_t hash[AUTH_HASH_LEN];
    if (!token_hash(token, hash)) {
        return;
    }
    lock();
    if (auth_sess_remove_hash(&s_sess, hash)) {
        save_sessions_locked();
        ESP_LOGI(TAG, "logout");
    }
    unlock();
    wipe(hash, sizeof(hash));
}

/* ---------------------------------------------------------------- password changes (admin) */

auth_result_t auth_set_password(auth_role_t role, const char *password, char new_token[AUTH_TOKEN_STR_SIZE])
{
    if (!auth_password_valid(password) || role > AUTH_ROLE_USER || (role == AUTH_ROLE_ADMIN && new_token == NULL)) {
        return AUTH_ERR_INVALID;
    }
    lock();
    if (!s_hub.has_admin) {
        unlock();
        return AUTH_ERR_NO_ADMIN;
    }
    /* the other password must differ, otherwise a login could not tell the roles apart */
    const bool has_other = role == AUTH_ROLE_USER ? true : s_hub.has_user;
    auth_hash_t other = role == AUTH_ROLE_USER ? s_hub.admin : s_hub.user;
    unlock();

    auth_hash_t h;
    uint8_t check[AUTH_HASH_LEN];
    const size_t pw_len = strlen(password);
    esp_err_t err = make_salt(&h) ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) {
        const crypto_pbkdf2_job_t jn = { password, pw_len, h.salt, sizeof(h.salt), h.iter, h.hash, sizeof(h.hash) };
        const crypto_pbkdf2_job_t jo = { password, pw_len, other.salt, sizeof(other.salt), other.iter, check,
                                         sizeof(check) };
        err = has_other ? crypto_pbkdf2_sha256_pair(&jn, &jo) : crypto_pbkdf2_sha256(password, pw_len, h.salt,
                                                                                      sizeof(h.salt), h.iter, h.hash,
                                                                                      sizeof(h.hash));
    }
    const bool same = err == ESP_OK && has_other && auth_ct_equal(check, other.hash, AUTH_HASH_LEN);
    wipe(check, sizeof(check));
    wipe(&other, sizeof(other));
    if (err != ESP_OK || same) {
        wipe(&h, sizeof(h));
        return err != ESP_OK ? AUTH_ERR_INTERNAL : AUTH_ERR_SAME;
    }

    lock();
    hub_data_t old = s_hub;
    if (role == AUTH_ROLE_ADMIN) {
        s_hub.admin = h;
    } else {
        s_hub.user = h;
        s_hub.has_user = true;
    }
    auth_result_t res = AUTH_OK;
    if (save_hub_locked() != ESP_OK) {
        s_hub = old;
        res = AUTH_ERR_INTERNAL;
    } else {
        auth_sess_remove_role(&s_sess, (uint8_t)role);
        if (role == AUTH_ROLE_ADMIN) {
            res = new_session_locked(AUTH_ROLE_ADMIN, new_token); /* saves the sessions */
        } else {
            save_sessions_locked();
        }
        ESP_LOGI(TAG, "%s password changed, its sessions ended", role == AUTH_ROLE_ADMIN ? "admin" : "user");
    }
    unlock();
    wipe(&old, sizeof(old));
    wipe(&h, sizeof(h));
    return res;
}

auth_result_t auth_set_admin_from_phone(const char *password, bool *changed)
{
    if (changed != NULL) {
        *changed = false;
    }
    if (!auth_password_valid(password)) {
        return AUTH_ERR_INVALID;
    }
    lock();
    if (s_hub_damaged) {
        unlock();
        return AUTH_ERR_DAMAGED; /* never overwrite unreadable data silently */
    }
    /* must differ from the user password, otherwise a login could not tell the roles apart */
    const bool has_user = s_hub.has_user;
    auth_hash_t user = s_hub.user;
    unlock();

    auth_hash_t h;
    uint8_t check[AUTH_HASH_LEN];
    const size_t pw_len = strlen(password);
    esp_err_t err = make_salt(&h) ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) {
        const crypto_pbkdf2_job_t jn = { password, pw_len, h.salt, sizeof(h.salt), h.iter, h.hash, sizeof(h.hash) };
        const crypto_pbkdf2_job_t ju = { password, pw_len, user.salt, sizeof(user.salt), user.iter, check,
                                         sizeof(check) };
        err = has_user ? crypto_pbkdf2_sha256_pair(&jn, &ju)
                       : crypto_pbkdf2_sha256(password, pw_len, h.salt, sizeof(h.salt), h.iter, h.hash, sizeof(h.hash));
    }
    const bool same = err == ESP_OK && has_user && auth_ct_equal(check, user.hash, AUTH_HASH_LEN);
    wipe(check, sizeof(check));
    wipe(&user, sizeof(user));
    if (err != ESP_OK || same) {
        wipe(&h, sizeof(h));
        return err != ESP_OK ? AUTH_ERR_INTERNAL : AUTH_ERR_SAME;
    }

    lock();
    hub_data_t old = s_hub;
    const bool had_admin = s_hub.has_admin;
    s_hub.admin = h;
    s_hub.has_admin = true;
    auth_result_t res = AUTH_OK;
    if (save_hub_locked() != ESP_OK) {
        s_hub = old;
        res = AUTH_ERR_INTERNAL;
    } else {
        auth_sess_remove_role(&s_sess, AUTH_ROLE_ADMIN);
        save_sessions_locked();
        if (changed != NULL) {
            *changed = had_admin;
        }
        ESP_LOGI(TAG, "admin password %s by an admin phone, admin sessions ended", had_admin ? "changed" : "set");
    }
    unlock();
    wipe(&old, sizeof(old));
    wipe(&h, sizeof(h));
    return res;
}

auth_result_t auth_clear_user(void)
{
    lock();
    if (!s_hub.has_admin) {
        unlock();
        return AUTH_ERR_NO_ADMIN;
    }
    hub_data_t old = s_hub;
    s_hub.has_user = false;
    memset(&s_hub.user, 0, sizeof(s_hub.user));
    auth_result_t res = AUTH_OK;
    if (save_hub_locked() != ESP_OK) {
        s_hub = old;
        res = AUTH_ERR_INTERNAL;
    } else {
        auth_sess_remove_role(&s_sess, AUTH_ROLE_USER);
        save_sessions_locked();
        ESP_LOGI(TAG, "user password removed, user sessions ended");
    }
    unlock();
    wipe(&old, sizeof(old));
    return res;
}
