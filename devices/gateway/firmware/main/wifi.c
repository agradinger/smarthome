#include "wifi.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"

#define NVS_NS "gateway"
#define KEY_SSID "ssid"
#define KEY_PASS "pass"
#define RETRY_FIRST_MS 2000u
#define RETRY_MAX_MS 60000u
#define CONNECT_NOW_MS 100u /* first try after the start or wifi_set (the old network's disconnect comes first) */
#define SCAN_RECORDS 32u    /* strongest first (the driver sorts); the rest is dropped */
#define SCAN_TRIES 4        /* the scan fails while a connect attempt runs: try again */
#define SCAN_RETRY_MS 700u

static const char *TAG = "wifi";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED; /* everything below: console, event and timer task */
static bool s_saved;
static char s_ssid[GW_WIFI_SSID_MAX + 1];
static gw_wifi_state_t s_state = GW_WIFI_NONE;
static esp_ip4_addr_t s_ip;
static uint32_t s_retry_ms = RETRY_FIRST_MS;
static esp_timer_handle_t s_retry_timer;
static esp_netif_t *s_netif;
static bool s_leaving; /* wifi_set left a connected network: its WIFI_REASON_ASSOC_LEAVE event is ours */
static const char *s_error; /* the last connect attempt failed: "auth", "no_ap" or "failed"; NULL else */
static SemaphoreHandle_t s_scan_lock; /* one scan at a time */

static void wipe(void *p, size_t n)
{
    volatile uint8_t *b = p;
    while (n--) {
        *b++ = 0;
    }
}

/* ---------------------------------------------------------------- connect and retry */

static void start_timer(uint32_t ms)
{
    (void)esp_timer_stop(s_retry_timer); /* ESP_ERR_INVALID_STATE when not running */
    const esp_err_t err = esp_timer_start_once(s_retry_timer, (uint64_t)ms * 1000u);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "retry timer: %s", esp_err_to_name(err));
    }
}

/* Next try after the current backoff (2 s, doubling up to 60 s). */
static void schedule_retry(void)
{
    taskENTER_CRITICAL(&s_mux);
    const bool saved = s_saved;
    const uint32_t ms = s_retry_ms;
    s_retry_ms = ms >= RETRY_MAX_MS / 2 ? RETRY_MAX_MS : ms * 2u;
    taskEXIT_CRITICAL(&s_mux);
    if (!saved) {
        return;
    }
    ESP_LOGI(TAG, "next try in %u s", (unsigned)(ms / 1000u));
    start_timer(ms);
}

/* esp_timer task */
static void retry_cb(void *arg)
{
    (void)arg;
    taskENTER_CRITICAL(&s_mux);
    const bool go = s_saved && s_state != GW_WIFI_CONNECTED;
    taskEXIT_CRITICAL(&s_mux);
    if (!go) {
        return;
    }
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err)); /* no event follows: try again later */
        schedule_retry();
    }
}

/* Why a connect attempt failed, for gateway.hello. */
static const char *failure(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "auth"; /* mostly a wrong password */
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "no_ap";
    default:
        return "failed";
    }
}

/* ---------------------------------------------------------------- events (default event loop task) */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        taskENTER_CRITICAL(&s_mux);
        const bool saved = s_saved;
        taskEXIT_CRITICAL(&s_mux);
        if (saved) {
            start_timer(CONNECT_NOW_MS);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = data;
        taskENTER_CRITICAL(&s_mux);
        const bool ours = s_leaving && ev != NULL && ev->reason == WIFI_REASON_ASSOC_LEAVE;
        s_leaving = false;
        taskEXIT_CRITICAL(&s_mux);
        if (ours) {
            return; /* the old network after wifi_set: the new one is being tried already */
        }
        taskENTER_CRITICAL(&s_mux);
        const bool was = s_state == GW_WIFI_CONNECTED;
        s_state = s_saved ? GW_WIFI_CONNECTING : GW_WIFI_NONE;
        s_ip.addr = 0;
        if (!was && s_saved && ev != NULL) {
            s_error = failure(ev->reason); /* a lost connection is no failed try */
        }
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "%s, reason %d", was ? "disconnected" : "not connected", ev != NULL ? ev->reason : -1);
        /* a pending try (after wifi_set, or the backoff) stays as it is */
        if (!esp_timer_is_active(s_retry_timer)) {
            schedule_retry();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        taskENTER_CRITICAL(&s_mux);
        s_state = GW_WIFI_CONNECTED;
        s_leaving = false;
        s_error = NULL;
        s_ip = ev->ip_info.ip;
        s_retry_ms = RETRY_FIRST_MS;
        taskEXIT_CRITICAL(&s_mux);
        (void)esp_timer_stop(s_retry_timer);
        ESP_LOGI(TAG, "connected, IP " IPSTR, IP2STR(&ev->ip_info.ip));
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        taskENTER_CRITICAL(&s_mux);
        if (s_state == GW_WIFI_CONNECTED) {
            s_state = GW_WIFI_CONNECTING;
        }
        s_ip.addr = 0;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "IP address lost");
    }
}

/* ---------------------------------------------------------------- config */

static esp_err_t apply_config(const char *ssid, const char *password)
{
    wifi_config_t cfg = { 0 };
    memcpy(cfg.sta.ssid, ssid, strlen(ssid)); /* checked: at most 32 bytes, no terminator needed */
    memcpy(cfg.sta.password, password, strlen(password)); /* at most 64 bytes */
    cfg.sta.threshold.authmode = password[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    wipe(&cfg, sizeof(cfg));
    return err;
}

/* The saved network, or ESP_ERR_NVS_NOT_FOUND. */
static esp_err_t load(char ssid[GW_WIFI_SSID_MAX + 1], char pass[GW_WIFI_PASS_MAX + 1])
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NVS_NOT_FOUND : err;
    }
    size_t len = GW_WIFI_SSID_MAX + 1;
    err = nvs_get_str(h, KEY_SSID, ssid, &len);
    if (err == ESP_OK) {
        len = GW_WIFI_PASS_MAX + 1;
        const esp_err_t perr = nvs_get_str(h, KEY_PASS, pass, &len);
        if (perr == ESP_ERR_NVS_NOT_FOUND) {
            pass[0] = '\0'; /* open network */
        } else if (perr != ESP_OK) {
            err = perr;
        }
    }
    nvs_close(h);
    return err;
}

/* ---------------------------------------------------------------- API */

gw_wifi_state_t gw_wifi_state(void)
{
    taskENTER_CRITICAL(&s_mux);
    const gw_wifi_state_t st = s_state;
    taskEXIT_CRITICAL(&s_mux);
    return st;
}

const char *gw_wifi_state_text(gw_wifi_state_t state)
{
    switch (state) {
    case GW_WIFI_CONNECTED:
        return "connected";
    case GW_WIFI_CONNECTING:
        return "connecting";
    default:
        return "none";
    }
}

void gw_wifi_get_status(gw_wifi_status_t *out)
{
    memset(out, 0, sizeof(*out));
    taskENTER_CRITICAL(&s_mux);
    out->state = s_state;
    memcpy(out->ssid, s_ssid, sizeof(out->ssid));
    out->ip = s_ip;
    out->error = s_state == GW_WIFI_CONNECTING ? s_error : NULL;
    taskEXIT_CRITICAL(&s_mux);
    wifi_ap_record_t ap;
    if (out->state == GW_WIFI_CONNECTED && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        out->rssi = ap.rssi;
        out->have_rssi = true;
    }
}

esp_err_t gw_wifi_set(const char *ssid, const char *password)
{
    if (password == NULL) {
        password = "";
    }
    const size_t slen = ssid != NULL ? strlen(ssid) : 0;
    if (slen == 0 || slen > GW_WIFI_SSID_MAX || !gw_password_ok(password)) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_FALSE(s_retry_timer != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");

    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs open");
    esp_err_t err = nvs_set_str(h, KEY_SSID, ssid);
    if (err == ESP_OK) {
        if (password[0] != '\0') {
            err = nvs_set_str(h, KEY_PASS, password);
        } else {
            err = nvs_erase_key(h, KEY_PASS);
            err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_RETURN_ON_ERROR(err, TAG, "nvs save");

    taskENTER_CRITICAL(&s_mux);
    s_leaving = s_state == GW_WIFI_CONNECTED; /* only then a disconnect event surely follows */
    s_saved = true;
    memcpy(s_ssid, ssid, slen + 1);
    s_state = GW_WIFI_CONNECTING;
    s_ip.addr = 0;
    s_error = NULL;
    s_retry_ms = RETRY_FIRST_MS;
    taskEXIT_CRITICAL(&s_mux);

    (void)esp_timer_stop(s_retry_timer);
    (void)esp_wifi_disconnect(); /* ESP_ERR_WIFI_NOT_CONNECT etc. when there is nothing to leave */
    err = apply_config(ssid, password);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "config: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "network saved: \"%s\"%s", ssid, password[0] != '\0' ? "" : " (open)");
    taskENTER_CRITICAL(&s_mux);
    s_retry_ms = RETRY_FIRST_MS; /* a disconnect event of a connect attempt still running may have taken a step */
    taskEXIT_CRITICAL(&s_mux);
    start_timer(CONNECT_NOW_MS);
    return ESP_OK;
}

esp_err_t gw_wifi_forget(void)
{
    ESP_RETURN_ON_FALSE(s_retry_timer != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    taskENTER_CRITICAL(&s_mux);
    s_saved = false;
    s_ssid[0] = '\0';
    s_state = GW_WIFI_NONE;
    s_ip.addr = 0;
    s_error = NULL;
    s_retry_ms = RETRY_FIRST_MS;
    taskEXIT_CRITICAL(&s_mux);
    (void)esp_timer_stop(s_retry_timer);
    (void)esp_wifi_disconnect();
    (void)apply_config("", "");

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        esp_err_t e1 = nvs_erase_key(h, KEY_SSID);
        esp_err_t e2 = nvs_erase_key(h, KEY_PASS);
        const bool bad1 = e1 != ESP_OK && e1 != ESP_ERR_NVS_NOT_FOUND;
        const bool bad2 = e2 != ESP_OK && e2 != ESP_ERR_NVS_NOT_FOUND;
        err = bad1 ? e1 : (bad2 ? e2 : ESP_OK);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK; /* nothing was ever saved */
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs erase");
    ESP_LOGI(TAG, "network forgotten");
    return ESP_OK;
}

bool gw_wifi_saved(void)
{
    taskENTER_CRITICAL(&s_mux);
    const bool saved = s_saved;
    taskEXIT_CRITICAL(&s_mux);
    return saved;
}

esp_err_t gw_wifi_scan(gw_ap_t *out, size_t max, size_t *count)
{
    if (out == NULL || count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *count = 0;
    ESP_RETURN_ON_FALSE(s_scan_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    if (xSemaphoreTake(s_scan_lock, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE; /* another phone scans right now */
    }
    wifi_ap_record_t *recs = calloc(SCAN_RECORDS, sizeof(*recs));
    esp_err_t err = recs != NULL ? ESP_OK : ESP_ERR_NO_MEM;
    for (int i = 0; err == ESP_OK && i < SCAN_TRIES; i++) {
        err = esp_wifi_scan_start(NULL, true); /* all channels, blocks about 2 s */
        if (err != ESP_ERR_WIFI_STATE || i + 1 == SCAN_TRIES) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(SCAN_RETRY_MS)); /* a connect attempt runs: try again */
        err = ESP_OK;
    }
    uint16_t n = SCAN_RECORDS;
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_records(&n, recs);
    }
    (void)esp_wifi_clear_ap_list(); /* the records beyond SCAN_RECORDS */
    if (err == ESP_OK) {
        size_t k = 0;
        for (uint16_t i = 0; i < n && k < max; i++) {
            memset(&out[k], 0, sizeof(out[k]));
            memcpy(out[k].ssid, recs[i].ssid, GW_SSID_MAX); /* the record's ssid is 33 bytes, terminated */
            out[k].rssi = recs[i].rssi;
            out[k].secure = recs[i].authmode != WIFI_AUTH_OPEN;
            k++;
        }
        *count = gw_scan_prepare(out, k);
    } else {
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
    }
    free(recs);
    xSemaphoreGive(s_scan_lock);
    return err;
}

esp_err_t gw_wifi_start(const char *hostname)
{
    ESP_RETURN_ON_FALSE(s_retry_timer == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    const esp_timer_create_args_t targs = { .callback = retry_cb, .name = "wifi_retry" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_retry_timer), TAG, "timer");
    s_scan_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_scan_lock != NULL, ESP_ERR_NO_MEM, TAG, "scan lock");

    s_netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(s_netif != NULL, ESP_FAIL, TAG, "netif");
    if (hostname != NULL && esp_netif_set_hostname(s_netif, hostname) != ESP_OK) {
        ESP_LOGW(TAG, "host name not set");
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage"); /* our own NVS keys only */
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");

    char ssid[GW_WIFI_SSID_MAX + 1] = { 0 };
    char pass[GW_WIFI_PASS_MAX + 1] = { 0 };
    const esp_err_t err = load(ssid, pass);
    if (err == ESP_OK && ssid[0] != '\0' && apply_config(ssid, pass) == ESP_OK) {
        taskENTER_CRITICAL(&s_mux);
        s_saved = true;
        memcpy(s_ssid, ssid, sizeof(s_ssid));
        s_state = GW_WIFI_CONNECTING;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "saved network: \"%s\"", ssid);
    } else if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "saved network unreadable: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "no network saved: set one in the app (Add a gateway) or with wifi_set <ssid> [password]");
    }
    wipe(pass, sizeof(pass));
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start"); /* WIFI_EVENT_STA_START connects */
    return ESP_OK;
}
