#include "setup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/platform_util.h"
#include "psa/crypto.h"
#include "gatt.h"
#include "wifi.h"

#define PUB_LEN 65              /* uncompressed P-256 point */
#define Z_LEN 32
#define KEY_LEN 32
#define IV_LEN 12
#define TAG_LEN 16
#define PT_MAX 400              /* {"ssid":..,"pass":..}: 32 + 64 bytes, JSON escapes included */
#define CT_MAX (PT_MAX + TAG_LEN)
#define SCAN_MAX 20
#define SCAN_JSON_BUDGET 3500   /* the reply stays well below the 4096-byte message limit */
#define INFO "athena-gw-wifi-v1"

static const char *TAG = "setup";

/* The ephemeral key of one Bluetooth connection; only the slot's up task touches it. */
typedef struct {
    bool have;
    uint32_t gen;
    psa_key_id_t id;
    uint8_t pub[PUB_LEN];
} slot_key_t;

static slot_key_t s_keys[GW_GATT_SLOTS];
static bool s_power_on;

static void wipe(void *p, size_t n)
{
    mbedtls_platform_zeroize(p, n);
}

static int64_t uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Only a power-on opens the 10-minute setup window. On the ESP32-S3 devkit the reset button and the USB auto-reset
 * (flashing, opening the monitor) report a power-on too, so they reopen it: physical access is not protected. */
void gw_setup_start(void)
{
    s_power_on = esp_reset_reason() == ESP_RST_POWERON;
    ESP_LOGI(TAG, "start after %s: setup window %s", s_power_on ? "a power-on" : "another reset",
             s_power_on ? "open for 10 min" : "open only while no Wi-Fi is saved");
}

/* ---------------------------------------------------------------- key of a connection */

static void key_destroy(slot_key_t *k)
{
    if (k->have) {
        (void)psa_destroy_key(k->id);
        k->have = false;
        k->id = 0;
        memset(k->pub, 0, sizeof(k->pub));
    }
}

/* The key of (slot, gen), made on first use; NULL if it cannot be made. */
static slot_key_t *key_get(int slot, uint32_t gen, bool make)
{
    slot_key_t *k = &s_keys[slot];
    if (k->have && k->gen == gen) {
        return k;
    }
    key_destroy(k); /* of an older connection of this slot */
    if (!make) {
        return NULL;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    psa_key_id_t id = 0;
    psa_status_t st = psa_generate_key(&attr, &id);
    psa_reset_key_attributes(&attr);
    size_t len = 0;
    if (st == PSA_SUCCESS) {
        st = psa_export_public_key(id, k->pub, sizeof(k->pub), &len);
        if (st != PSA_SUCCESS || len != PUB_LEN) {
            (void)psa_destroy_key(id);
            st = st == PSA_SUCCESS ? PSA_ERROR_GENERIC_ERROR : st;
        }
    }
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "slot %d: key: %d", slot, (int)st);
        return NULL;
    }
    k->have = true;
    k->gen = gen;
    k->id = id;
    return k;
}

void gw_setup_tick(int slot)
{
    slot_key_t *k = &s_keys[slot];
    if (k->have && !gw_gatt_current(slot, k->gen)) {
        key_destroy(k);
    }
}

/* ---------------------------------------------------------------- hello */

void gw_setup_hello(int slot, uint32_t gen, cJSON *d)
{
    gw_wifi_status_t st;
    gw_wifi_get_status(&st);
    cJSON_AddStringToObject(d, "wifi", gw_wifi_state_text(st.state));
    if (st.ssid[0] != '\0') {
        cJSON_AddStringToObject(d, "ssid", st.ssid);
    }
    if (st.state == GW_WIFI_CONNECTED) {
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&st.ip));
        cJSON_AddStringToObject(d, "ip", ip);
    }
    if (st.error != NULL) {
        cJSON_AddStringToObject(d, "wifi_error", st.error);
    }
    const slot_key_t *k = key_get(slot, gen, true);
    if (k != NULL) {
        char pk[96];
        gw_b64url_encode(k->pub, PUB_LEN, pk);
        cJSON_AddStringToObject(d, "pk", pk);
    }
    const int64_t up = uptime_ms();
    cJSON_AddBoolToObject(d, "setup_open", gw_setup_open(gw_wifi_saved(), s_power_on, up));
    cJSON_AddNumberToObject(d, "setup_min_left", gw_setup_minutes_left(s_power_on, up));
}

/* ---------------------------------------------------------------- scan */

cJSON *gw_setup_scan(gw_setup_err_t *err)
{
    gw_ap_t *aps = calloc(SCAN_MAX * 2, sizeof(*aps)); /* room for duplicates before gw_scan_prepare() */
    if (aps == NULL) {
        *err = (gw_setup_err_t){ "busy", "The gateway is out of memory. Please try again." };
        return NULL;
    }
    size_t n = 0;
    const esp_err_t e = gw_wifi_scan(aps, SCAN_MAX * 2, &n);
    cJSON *d = e == ESP_OK ? cJSON_CreateObject() : NULL;
    cJSON *list = d != NULL ? cJSON_AddArrayToObject(d, "networks") : NULL;
    size_t budget = SCAN_JSON_BUDGET;
    for (size_t i = 0; list != NULL && i < n && i < SCAN_MAX; i++) {
        const size_t cost = 2 * strlen(aps[i].ssid) + 48; /* worst case with escapes */
        if (cost > budget) {
            break;
        }
        budget -= cost;
        cJSON *o = cJSON_CreateObject();
        if (o == NULL) {
            break;
        }
        cJSON_AddStringToObject(o, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(o, "secure", aps[i].secure);
        cJSON_AddItemToArray(list, o);
    }
    free(aps);
    if (list == NULL) {
        cJSON_Delete(d);
        *err = (gw_setup_err_t){ "busy", "The gateway cannot scan right now. Please try again." };
        return NULL;
    }
    return d;
}

/* ---------------------------------------------------------------- set and forget */

static bool gate_ok(int slot, uint32_t gen, gw_setup_err_t *err)
{
    int8_t rssi = 0;
    const bool have = gw_gatt_rssi(slot, gen, &rssi);
    const gw_gate_t g = gw_gate(gw_wifi_saved(), s_power_on, uptime_ms(), have, rssi);
    if (have) {
        ESP_LOGI(TAG, "slot %d: RSSI %d dBm (min %d)", slot, rssi, GW_MIN_RSSI);
    } else {
        ESP_LOGI(TAG, "slot %d: RSSI unknown", slot);
    }
    if (g == GW_GATE_LOCKED) {
        *err = (gw_setup_err_t){ "locked",
                                 "Unplug the gateway, plug it in again, then change Wi-Fi within 10 minutes." };
        return false;
    }
    if (g == GW_GATE_TOO_FAR) {
        *err = (gw_setup_err_t){ "too_far", "Hold the phone closer to the gateway." };
        return false;
    }
    return true;
}

/* Decode a base64url string member of o into out (exactly len bytes, or 1..max_len when len is 0). */
static size_t b64_member(const cJSON *o, const char *name, uint8_t *out, size_t len, size_t max_len)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    if (!cJSON_IsString(v)) {
        return 0;
    }
    const size_t n = gw_b64url_decode(v->valuestring, strlen(v->valuestring), out, len != 0 ? len : max_len);
    if (n == SIZE_MAX || (len != 0 && n != len)) {
        return 0;
    }
    return n;
}

/* Open the box with the key of (slot, gen): the plaintext JSON in pt (pt_len bytes), or false. */
static bool box_open(const slot_key_t *k, const cJSON *box, const char *ssid, uint8_t *pt, size_t *pt_len)
{
    uint8_t pk_app[PUB_LEN];
    uint8_t iv[IV_LEN];
    uint8_t ct[CT_MAX];
    if (!cJSON_IsObject(box) || b64_member(box, "pk_app", pk_app, PUB_LEN, 0) == 0 || pk_app[0] != 0x04 ||
        b64_member(box, "iv", iv, IV_LEN, 0) == 0) {
        return false;
    }
    const size_t ct_len = b64_member(box, "ct", ct, 0, sizeof(ct));
    if (ct_len <= TAG_LEN) {
        return false;
    }
    uint8_t z[Z_LEN];
    uint8_t key[KEY_LEN];
    uint8_t salt[2 * PUB_LEN];
    size_t len = 0;
    psa_status_t st = psa_raw_key_agreement(PSA_ALG_ECDH, k->id, pk_app, PUB_LEN, z, sizeof(z), &len);
    if (st == PSA_SUCCESS && len != Z_LEN) {
        st = PSA_ERROR_GENERIC_ERROR;
    }
    if (st == PSA_SUCCESS) {
        memcpy(salt, k->pub, PUB_LEN);
        memcpy(salt + PUB_LEN, pk_app, PUB_LEN);
        psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
        st = psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256));
        if (st == PSA_SUCCESS) {
            st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, sizeof(salt));
        }
        if (st == PSA_SUCCESS) {
            st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET, z, sizeof(z));
        }
        if (st == PSA_SUCCESS) {
            st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO, (const uint8_t *)INFO,
                                                strlen(INFO));
        }
        if (st == PSA_SUCCESS) {
            st = psa_key_derivation_output_bytes(&op, key, sizeof(key));
        }
        psa_key_derivation_abort(&op);
    }
    wipe(z, sizeof(z));
    psa_key_id_t aes = 0;
    if (st == PSA_SUCCESS) {
        psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
        psa_set_key_bits(&attr, 256);
        psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
        psa_set_key_algorithm(&attr, PSA_ALG_GCM);
        st = psa_import_key(&attr, key, sizeof(key), &aes);
        psa_reset_key_attributes(&attr);
    }
    wipe(key, sizeof(key));
    if (st == PSA_SUCCESS) {
        st = psa_aead_decrypt(aes, PSA_ALG_GCM, iv, IV_LEN, (const uint8_t *)ssid, strlen(ssid), ct, ct_len, pt,
                              PT_MAX, pt_len);
        (void)psa_destroy_key(aes);
    }
    if (st != PSA_SUCCESS) {
        wipe(pt, PT_MAX);
        ESP_LOGW(TAG, "box does not open: %d", (int)st);
        return false;
    }
    return true;
}

cJSON *gw_setup_set(int slot, uint32_t gen, const cJSON *args, gw_setup_apply_t *apply, gw_setup_err_t *err)
{
    memset(apply, 0, sizeof(*apply));
    if (!gate_ok(slot, gen, err)) {
        return NULL;
    }
    const cJSON *jssid = cJSON_IsObject(args) ? cJSON_GetObjectItemCaseSensitive(args, "ssid") : NULL;
    const char *ssid = cJSON_IsString(jssid) ? jssid->valuestring : NULL;
    if (ssid == NULL || !gw_text_valid(ssid, GW_SSID_MAX)) {
        *err = (gw_setup_err_t){ "bad_request", "The network name needs 1 to 32 bytes of text." };
        return NULL;
    }
    const slot_key_t *k = key_get(slot, gen, false);
    if (k == NULL) {
        *err = (gw_setup_err_t){ "bad_request",
                                 "The gateway lost the key for this connection. Go back and open the gateway again." };
        return NULL;
    }
    uint8_t pt[PT_MAX];
    size_t pt_len = 0;
    if (!box_open(k, cJSON_GetObjectItemCaseSensitive(args, "box"), ssid, pt, &pt_len)) {
        *err = (gw_setup_err_t){ "bad_request", "The gateway could not read the password. Please try again." };
        return NULL;
    }
    cJSON *inner = cJSON_ParseWithLength((const char *)pt, pt_len);
    wipe(pt, sizeof(pt));
    const cJSON *is = cJSON_IsObject(inner) ? cJSON_GetObjectItemCaseSensitive(inner, "ssid") : NULL;
    cJSON *ip = cJSON_IsObject(inner) ? cJSON_GetObjectItemCaseSensitive(inner, "pass") : NULL;
    const bool same = cJSON_IsString(is) && strcmp(is->valuestring, ssid) == 0;
    const bool ok = same && cJSON_IsString(ip) && gw_password_ok(ip->valuestring);
    if (ok) {
        apply->pending = true;
        strlcpy(apply->ssid, ssid, sizeof(apply->ssid));
        strlcpy(apply->pass, ip->valuestring, sizeof(apply->pass));
    }
    if (cJSON_IsString(ip)) {
        wipe(ip->valuestring, strlen(ip->valuestring));
    }
    cJSON_Delete(inner);
    if (!ok) {
        *err = same ? (gw_setup_err_t){ "bad_request",
                                        "The password needs 8 to 63 characters (or 64 hex digits), or none." }
                    : (gw_setup_err_t){ "bad_request", "The password is for another network. Please try again." };
        return NULL;
    }
    cJSON *d = cJSON_CreateObject();
    if (d == NULL) {
        wipe(apply, sizeof(*apply));
        *err = (gw_setup_err_t){ "busy", "The gateway is out of memory. Please try again." };
        return NULL;
    }
    cJSON_AddStringToObject(d, "message", "Saved. The gateway connects to the Wi-Fi now.");
    return d;
}

cJSON *gw_setup_forget(int slot, uint32_t gen, gw_setup_apply_t *apply, gw_setup_err_t *err)
{
    memset(apply, 0, sizeof(*apply));
    if (!gate_ok(slot, gen, err)) {
        return NULL;
    }
    cJSON *d = cJSON_CreateObject();
    if (d == NULL) {
        *err = (gw_setup_err_t){ "busy", "The gateway is out of memory. Please try again." };
        return NULL;
    }
    cJSON_AddStringToObject(d, "message", "The gateway forgot the Wi-Fi.");
    apply->pending = true;
    apply->forget = true;
    return d;
}

void gw_setup_apply(gw_setup_apply_t *apply)
{
    if (apply->pending) {
        const esp_err_t e = apply->forget ? gw_wifi_forget() : gw_wifi_set(apply->ssid, apply->pass);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi %s: %s", apply->forget ? "forget" : "set", esp_err_to_name(e));
        }
    }
    wipe(apply, sizeof(*apply));
}
