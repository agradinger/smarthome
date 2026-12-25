#include "pair.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "auth.h"
#include "hub.h"
#include "lamp_crypto.h"
#include "lamp_pair.h"
#include "lamp_pair_gate.h"
#include "lamp_pair_kdf.h"
#include "lamp_phone.h"
#include "light.h"
#include "phones.h"

#define PATTERN_MS ((uint32_t)PAIR_GATE_RUN_TIMEOUT_MS)
#define PHONE_ID_TRIES 8

static const char *TAG = "pair";

typedef enum {
    STAGE_NONE,
    STAGE_STARTED, /* pk_d and c sent, n_d kept back */
    STAGE_NONCE,   /* n_d revealed, patterns shown, keys derived */
} stage_t;

/* The active run. olp_worker only (Bluetooth connections). */
typedef struct {
    stage_t stage;
    uint16_t conn;
    uint32_t gen;
    crypto_ecdh_key_t key;
    uint8_t pk_p[OLP1_PK_LEN];
    uint8_t pk_d[OLP1_PK_LEN];
    uint8_t n_d[OLP1_NONCE_LEN];
    uint8_t c[OLP1_HASH_LEN];
    uint8_t z[OLP1_KEY_LEN];
    uint8_t t[OLP1_HASH_LEN];
    uint8_t k_phone[OLP1_KEY_LEN];
    uint8_t k_cp[OLP1_KEY_LEN];
    uint8_t k_cl[OLP1_KEY_LEN];
} run_t;

static SemaphoreHandle_t s_lock; /* guards s_gate */
static pair_gate_t s_gate;
static run_t s_run;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

const char *pair_err_code(pair_err_t e)
{
    switch (e) {
    case PAIR_OK:
        return NULL;
    case PAIR_E_CLOSED:
        return "pairing_closed";
    case PAIR_E_BUSY:
        return "busy";
    case PAIR_E_TOO_FAR:
        return "too_far";
    case PAIR_E_FULL:
        return "phones_full";
    case PAIR_E_BAD_REQUEST:
        return "bad_request";
    case PAIR_E_TIMEOUT:
        return "timeout";
    case PAIR_E_MISMATCH:
        return "mismatch";
    case PAIR_E_INTERNAL:
        break;
    }
    return "internal";
}

const char *pair_err_message(pair_err_t e)
{
    switch (e) {
    case PAIR_OK:
        return "";
    case PAIR_E_CLOSED:
        /* keep in step with MESSAGES.pairing_closed in app/app.js */
        return "Pairing is closed. Unplug the light and plug it back in once (not several times quickly, that resets it), "
               "or press \"Open pairing\" in the app on an admin phone or on the light's web page";
    case PAIR_E_BUSY:
        return "Another phone is pairing right now. Please try again in a moment";
    case PAIR_E_TOO_FAR:
        return "Hold the phone close to the light and try again";
    case PAIR_E_FULL:
        return "This light cannot take any more phones. An admin can clear them with \"Forget all phones\" on the "
               "light's web page";
    case PAIR_E_BAD_REQUEST:
        return "The pairing step did not work. Please start again";
    case PAIR_E_TIMEOUT:
        return "Pairing took too long. Please start again";
    case PAIR_E_MISMATCH:
        return "The pairing check failed. Nothing was saved. Please try again";
    case PAIR_E_INTERNAL:
        break;
    }
    return "Internal error, please try again";
}

/* ---------------------------------------------------------------- gate (thread-safe) */

esp_err_t pair_init(void)
{
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already initialised");
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "lock");
    /* only after unplugging (power-on), never after a software restart or a crash */
    const bool poweron = esp_reset_reason() == ESP_RST_POWERON;
    pair_gate_init(&s_gate, poweron, now_ms(), (int64_t)CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN * 60 * 1000,
                   (uint8_t)CONFIG_OUTDOOR_LIGHT_PAIR_RUNS);
    ESP_LOGI(TAG, "pairing window %s (%d min, %d runs, min RSSI %d dBm)", poweron ? "open" : "closed",
             CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN, CONFIG_OUTDOOR_LIGHT_PAIR_RUNS, CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI);
    return ESP_OK;
}

void pair_status(bool *open, uint8_t *runs_left)
{
    bool o = false;
    uint8_t r = 0;
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const int64_t now = now_ms();
        o = pair_gate_is_open(&s_gate, now);
        r = pair_gate_runs_left(&s_gate, now);
        xSemaphoreGive(s_lock);
    }
    if (open != NULL) {
        *open = o;
    }
    if (runs_left != NULL) {
        *runs_left = r;
    }
}

void pair_open_window(void)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pair_gate_open_admin(&s_gate, now_ms());
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "pairing window opened by an admin (%d min)", CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN);
}

/* ---------------------------------------------------------------- run (olp_worker) */

/* Wipe the run, end the gate run and the patterns. */
static void run_end(const char *why)
{
    if (s_run.stage == STAGE_NONE) {
        return;
    }
    const uint16_t conn = s_run.conn;
    const bool shown = s_run.stage == STAGE_NONCE;
    crypto_ecdh_destroy(&s_run.key);
    crypto_wipe(&s_run, sizeof(s_run)); /* stage becomes STAGE_NONE */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pair_gate_end(&s_gate, conn);
    xSemaphoreGive(s_lock);
    if (shown) {
        light_end_pair_pattern();
    }
    ESP_LOGI(TAG, "connection %u: pairing run ended (%s)", conn, why);
}

/* The run of (conn, gen) in the given stage? Ends a timed-out run. */
static pair_err_t run_check(uint16_t conn, uint32_t gen, stage_t stage)
{
    if (s_run.stage == STAGE_NONE || s_run.conn != conn || s_run.gen != gen) {
        return PAIR_E_BAD_REQUEST;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool valid = pair_gate_run_valid(&s_gate, conn, now_ms());
    xSemaphoreGive(s_lock);
    if (!valid) {
        run_end("timeout");
        return PAIR_E_TIMEOUT;
    }
    if (s_run.stage != stage) {
        run_end("wrong step");
        return PAIR_E_BAD_REQUEST;
    }
    return PAIR_OK;
}

pair_err_t pair_run_start(uint16_t conn, uint32_t gen, bool near, const uint8_t pk_p[OLP1_PK_LEN],
                          uint8_t pk_d[OLP1_PK_LEN], uint8_t c[OLP1_HASH_LEN])
{
    if (s_lock == NULL) {
        return PAIR_E_INTERNAL;
    }
    (void)pair_run_tick(NULL, NULL); /* a timed-out run of another phone ends before the gate may start a new one */
    if (s_run.stage != STAGE_NONE && s_run.conn == conn && s_run.gen == gen) {
        run_end("restarted"); /* a new pair.start of the same phone replaces its run; it counts again */
    }
    if (!olp1_pk_format_ok(pk_p, OLP1_PK_LEN)) {
        return PAIR_E_BAD_REQUEST;
    }
    uint8_t total = 0;
    phones_count(&total, NULL);

    pair_err_t res = PAIR_E_CLOSED;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int64_t now = now_ms();
    if (!pair_gate_is_open(&s_gate, now)) {
        res = PAIR_E_CLOSED;
    } else if (total >= PHONE_MAX) {
        res = PAIR_E_FULL; /* no run used */
    } else {
        switch (pair_gate_begin(&s_gate, conn, near, now)) {
        case PAIR_GATE_OK:
            res = PAIR_OK;
            break;
        case PAIR_GATE_BUSY:
            res = PAIR_E_BUSY;
            break;
        case PAIR_GATE_TOO_FAR:
            res = PAIR_E_TOO_FAR; /* no run used */
            break;
        case PAIR_GATE_CLOSED:
        case PAIR_GATE_NO_RUNS:
            res = PAIR_E_CLOSED;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    if (res != PAIR_OK) {
        return res;
    }

    /* run counted: from here every failure ends it */
    s_run.stage = STAGE_STARTED;
    s_run.conn = conn;
    s_run.gen = gen;
    memcpy(s_run.pk_p, pk_p, OLP1_PK_LEN);
    esp_err_t err = crypto_ecdh_generate(&s_run.key, s_run.pk_d);
    if (err == ESP_OK) {
        err = crypto_ecdh_shared(&s_run.key, s_run.pk_p, s_run.z);
    }
    crypto_ecdh_destroy(&s_run.key); /* only Z is needed from here */
    if (err == ESP_ERR_INVALID_ARG) {
        run_end("invalid phone key");
        return PAIR_E_BAD_REQUEST;
    }
    if (err == ESP_OK) {
        err = crypto_random(s_run.n_d, sizeof(s_run.n_d));
    }
    if (err == ESP_OK) {
        err = olp1_commit(s_run.pk_d, s_run.pk_p, s_run.n_d, s_run.c);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pair.start: %s", esp_err_to_name(err));
        run_end("internal error");
        return PAIR_E_INTERNAL;
    }
    memcpy(pk_d, s_run.pk_d, OLP1_PK_LEN);
    memcpy(c, s_run.c, OLP1_HASH_LEN);
    ESP_LOGI(TAG, "connection %u: pairing run started", conn);
    return PAIR_OK;
}

pair_err_t pair_run_nonce(uint16_t conn, uint32_t gen, const uint8_t n_p[OLP1_NONCE_LEN],
                          uint8_t n_d[OLP1_NONCE_LEN])
{
    const pair_err_t chk = run_check(conn, gen, STAGE_STARTED);
    if (chk != PAIR_OK) {
        return chk;
    }
    uint8_t d[OLP1_HASH_LEN];
    esp_err_t err = olp1_sas_digest(s_run.pk_p, s_run.pk_d, n_p, s_run.n_d, d);
    if (err == ESP_OK) {
        err = olp1_transcript(hub_id(), s_run.pk_p, s_run.pk_d, s_run.c, n_p, s_run.n_d, s_run.t);
    }
    if (err == ESP_OK) {
        err = olp1_pair_keys(s_run.z, s_run.t, s_run.k_phone, s_run.k_cp, s_run.k_cl);
    }
    crypto_wipe(s_run.z, sizeof(s_run.z));
    uint8_t a = 0;
    uint8_t b = 0;
    pair_sas_from_digest(d, &a, &b);
    crypto_wipe(d, sizeof(d));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pair.nonce: %s", esp_err_to_name(err));
        run_end("internal error");
        return PAIR_E_INTERNAL;
    }
    err = light_show_pair_pattern(a, b, PATTERN_MS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pairing pattern: %s", esp_err_to_name(err));
        run_end("pattern failed");
        return PAIR_E_INTERNAL;
    }
    s_run.stage = STAGE_NONCE;
    memcpy(n_d, s_run.n_d, OLP1_NONCE_LEN);
    ESP_LOGI(TAG, "connection %u: patterns shown, waiting for the phone", conn);
    return PAIR_OK;
}

/* A random phone id that is not in use yet. */
static esp_err_t new_phone_id(uint8_t id[OLP1_PHONE_ID_LEN])
{
    for (int i = 0; i < PHONE_ID_TRIES; i++) {
        const esp_err_t err = crypto_random(id, OLP1_PHONE_ID_LEN);
        if (err != ESP_OK) {
            return err;
        }
        if (!phones_exists(id)) {
            return ESP_OK;
        }
    }
    return ESP_FAIL;
}

pair_err_t pair_run_confirm(uint16_t conn, uint32_t gen, bool near, const uint8_t mac_p[OLP1_HASH_LEN],
                            uint8_t phone_id[OLP1_PHONE_ID_LEN], uint8_t *role, uint8_t mac_l[OLP1_HASH_LEN])
{
    const pair_err_t chk = run_check(conn, gen, STAGE_NONCE);
    if (chk != PAIR_OK) {
        return chk;
    }
    if (!near) {
        run_end("too far");
        return PAIR_E_TOO_FAR;
    }
    uint8_t want[OLP1_HASH_LEN];
    esp_err_t err = olp1_mac_phone(s_run.k_cp, s_run.t, want);
    if (err != ESP_OK) {
        crypto_wipe(want, sizeof(want));
        run_end("internal error");
        return PAIR_E_INTERNAL;
    }
    const bool match = auth_ct_equal(want, mac_p, OLP1_HASH_LEN);
    crypto_wipe(want, sizeof(want));
    if (!match) {
        run_end("mac_p wrong");
        return PAIR_E_MISMATCH;
    }

    phone_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    err = new_phone_id(rec.id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "phone id: %s", esp_err_to_name(err));
        run_end("internal error");
        return PAIR_E_INTERNAL;
    }
    rec.role = pair_role_for(auth_has_admin(), phones_has_admin());
    /* mac_l first: it needs only id and role, so a failure here never leaves a half-paired phone stored */
    err = olp1_mac_light(s_run.k_cl, s_run.t, rec.id, rec.role, mac_l);
    if (err != ESP_OK) {
        crypto_wipe(&rec, sizeof(rec));
        crypto_wipe(mac_l, OLP1_HASH_LEN);
        ESP_LOGE(TAG, "pair.confirm: mac_l %s", esp_err_to_name(err));
        run_end("internal error");
        return PAIR_E_INTERNAL;
    }
    memcpy(rec.key, s_run.k_phone, PHONE_KEY_LEN);
    const phone_result_t added = phones_add(&rec);
    const uint8_t r = rec.role;
    memcpy(phone_id, rec.id, OLP1_PHONE_ID_LEN);
    crypto_wipe(&rec, sizeof(rec));
    if (added != PHONE_OK) {
        crypto_wipe(mac_l, OLP1_HASH_LEN);
        ESP_LOGE(TAG, "pair.confirm: saving the phone: %d", (int)added);
        run_end(added == PHONE_ERR_FULL ? "phone table full" : "internal error");
        return added == PHONE_ERR_FULL ? PAIR_E_FULL : PAIR_E_INTERNAL;
    }
    *role = r;
    run_end("paired");
    return PAIR_OK;
}

void pair_run_cancel(uint16_t conn, uint32_t gen, const char *why)
{
    if (s_run.stage != STAGE_NONE && s_run.conn == conn && s_run.gen == gen) {
        run_end(why);
    }
}

bool pair_run_tick(uint16_t *owner_conn, uint32_t *owner_gen)
{
    if (s_run.stage == STAGE_NONE || s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool valid = pair_gate_run_valid(&s_gate, s_run.conn, now_ms());
    xSemaphoreGive(s_lock);
    if (!valid) {
        run_end("timeout");
        return false;
    }
    if (owner_conn != NULL) {
        *owner_conn = s_run.conn;
    }
    if (owner_gen != NULL) {
        *owner_gen = s_run.gen;
    }
    return true;
}
