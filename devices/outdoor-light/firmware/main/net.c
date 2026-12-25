#include "net.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "settings.h"
#include "dns_server.h"
#include "lamp_core.h"
#include "lamp_name.h"
#include "lamp_net_policy.h"
#include "lan.h"

#define CONNECT_TIMEOUT_MS 20000
#define SETUP_DONE_DELAY_US (15ULL * 1000 * 1000) /* success page stays readable, then restart */
#define AP_MAX_CLIENTS 2
#define AP_CHANNEL 1
#define LISTENERS_MAX 2
#define FORCE_HOTSPOT_MAGIC 0x4F4C4850u /* RTC_NOINIT flag: random after power-on, so a magic value */
#define RESET_DELAY_MS 500 /* let the HTTP response go out first */
#define SCAN_MAX 20
#define NET_TASK_STACK 4096
#define HTTPS_PORT 443
#define SNTP_SERVER "pool.ntp.org"

#define BIT_GOT_IP BIT0  /* station has an IP now */
#define BIT_EVER_IP BIT1 /* station had an IP at least once */
#define BIT_ASSOC BIT2   /* station associated (maybe without IP) */

typedef enum {
    CMD_CONNECT,
    CMD_SETUP_DONE,
    CMD_SETUP_TIMEOUT,
    CMD_WIFI_RESET,
    CMD_FORGET,
    CMD_BLE_CHECK,
} net_cmd_t;

/* Live change in NET_NORMAL / NET_NO_WIFI (app over Bluetooth), queued or running in the net task */
typedef enum {
    LIVE_IDLE,
    LIVE_TESTING,
    LIVE_FORGETTING,
} live_op_t;

static const char *TAG = "net";

static SemaphoreHandle_t s_lock;
static EventGroupHandle_t s_events;
static QueueHandle_t s_queue;
static esp_netif_t *s_sta_netif;
static dns_server_handle_t s_dns;
static esp_timer_handle_t s_reconnect_timer;
static esp_timer_handle_t s_setup_timer;
static esp_timer_handle_t s_setup_done_timer;
static char s_portal_uri[32]; /* DHCP option 114 keeps a pointer to it */
static bool s_mdns_started;
static bool s_sntp_started;
static char s_sntp_gw[16];   /* SNTP keeps a pointer to the server name */
static net_identity_t s_id;  /* strings copied in net_start() */
static char s_id_name[40];
static char s_id_slug[40];
static char s_id_hub[16];
static char s_id_version[32];
static bool s_driver_cred; /* the driver has its own flash copy of credentials (older firmware); net task only */
static bool (*s_ble_alive)(void);  /* Bluetooth-only mode: is Bluetooth up? */
static esp_timer_handle_t s_ble_check_timer;
/* Set just before the internal restart when Bluetooth never came up in Bluetooth-only mode; consumed at the next
 * boot (net_start()), which then opens the setup hotspot once. Survives esp_restart(), not a power cut. */
static RTC_NOINIT_ATTR uint32_t s_force_hotspot;
static portMUX_TYPE s_listener_mux = portMUX_INITIALIZER_UNLOCKED;
static net_listener_t s_listeners[LISTENERS_MAX];
static size_t s_n_listeners;

/* Protected by s_lock */
static net_state_t s_state = NET_SETUP_IDLE;
static bool s_ready;          /* net_start() done: live changes possible */
static bool s_provisioned;    /* saved Wi-Fi: reconnect with backoff */
static bool s_attempt_active; /* connection test running: retry immediately */
static bool s_scanning;
static live_op_t s_live_op;
static char s_test_ssid[33];   /* SSID of the queued or running live test */
static uint32_t s_backoff_ms;  /* last reconnect delay, 0 = none since the last IP address */
static int64_t s_lost_ms;      /* boot or the last loss of the IP address (backoff, LED) */
static uint16_t s_last_reason;
static char s_message[80];
static wifi_config_t s_try_cfg; /* pending credentials, wiped after use */

/* memset that the compiler must not drop, for buffers holding the password */
static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Tell the listeners (outside s_lock). */
static void notify(void)
{
    net_listener_t cbs[LISTENERS_MAX];
    taskENTER_CRITICAL(&s_listener_mux);
    const size_t n = s_n_listeners;
    memcpy(cbs, s_listeners, sizeof(cbs));
    taskEXIT_CRITICAL(&s_listener_mux);
    for (size_t i = 0; i < n; i++) {
        cbs[i]();
    }
}

static void post_cmd(net_cmd_t cmd)
{
    if (s_queue == NULL || xQueueSend(s_queue, &cmd, 0) != pdTRUE) {
        ESP_LOGE(TAG, "command %d lost", (int)cmd);
    }
}

/* ---------------------------------------------------------------- helpers */

/* mDNS: <slug>.local and the service _outdoor-light._tcp on the HTTPS port (normal mode only); TXT olp is the TCP
 * port of the gateway links (lan.h). */
static void start_mdns(void)
{
    if (s_mdns_started) {
        return;
    }
    mdns_txt_item_t txt[] = {
        { "id", s_id.id },
        { "name", s_id.name },
        { "role", "hub" },
        { "version", s_id.version },
        { "olp", LAN_PORT_TEXT },
    };
    esp_err_t err = mdns_init();
    if (err == ESP_OK) {
        err = mdns_hostname_set(s_id.slug);
    }
    if (err == ESP_OK) {
        err = mdns_instance_name_set(s_id.name);
    }
    if (err == ESP_OK) {
        err = mdns_service_add(s_id.name, "_outdoor-light", "_tcp", HTTPS_PORT, txt, sizeof(txt) / sizeof(txt[0]));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mDNS: %s", esp_err_to_name(err));
        return;
    }
    s_mdns_started = true;
    ESP_LOGI(TAG, "mDNS: %s.local, _outdoor-light._tcp:%d", s_id.slug, HTTPS_PORT);
}

static void sntp_synced(struct timeval *tv)
{
    (void)tv;
    ESP_LOGI(TAG, "time synchronised");
}

/* SNTP after the first IP in normal mode: pool.ntp.org and the gateway (most routers answer NTP).
 * Called from the event task and from the net task (live change): only the first caller starts it. */
static void start_sntp(const esp_ip4_addr_t *gw)
{
    lock();
    const bool started = s_sntp_started;
    s_sntp_started = true;
    unlock();
    if (started) {
        return;
    }
    snprintf(s_sntp_gw, sizeof(s_sntp_gw), IPSTR, IP2STR(gw));
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2, ESP_SNTP_SERVER_LIST(SNTP_SERVER, s_sntp_gw));
    cfg.wait_for_sync = false;
    cfg.sync_cb = sntp_synced;
    const esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SNTP: %s", esp_err_to_name(err));
        lock();
        s_sntp_started = false; /* the next IP address tries again */
        unlock();
        return;
    }
    ESP_LOGI(TAG, "SNTP started (%s, %s)", SNTP_SERVER, s_sntp_gw);
}

static void schedule_reconnect(void)
{
    lock();
    s_backoff_ms = wifi_backoff_next(s_backoff_ms, now_ms() - s_lost_ms);
    const uint32_t delay_ms = s_backoff_ms;
    unlock();
    if (esp_timer_is_active(s_reconnect_timer)) {
        return;
    }
    if (esp_timer_start_once(s_reconnect_timer, (uint64_t)delay_ms * 1000ULL) == ESP_OK) {
        ESP_LOGI(TAG, "reconnect in %" PRIu32 " s", delay_ms / 1000);
    } else {
        ESP_LOGE(TAG, "reconnect timer failed");
    }
}

static void reconnect_cb(void *arg)
{
    (void)arg;
    const esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        /* no disconnect event will follow, so try again later */
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
        schedule_reconnect();
    }
}

static void setup_timeout_cb(void *arg)
{
    (void)arg;
    post_cmd(CMD_SETUP_TIMEOUT);
}

static void ble_check_cb(void *arg)
{
    (void)arg;
    post_cmd(CMD_BLE_CHECK);
}

static void setup_done_cb(void *arg)
{
    (void)arg;
    post_cmd(CMD_SETUP_DONE);
}

static const char *failure_text(uint16_t reason, bool associated)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "This Wi-Fi's security is not supported (WPA2 or newer is needed).";
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "Wi-Fi not found. Check the name and the signal.";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "Connection refused. Check the password.";
    default:
        break;
    }
    if (associated) {
        return "Connected, but the router gave no address.";
    }
    return "Could not connect. Check the signal and the password.";
}

static void set_failed(const char *text)
{
    lock();
    s_state = NET_SETUP_FAILED;
    snprintf(s_message, sizeof(s_message), "%s", text);
    unlock();
    ESP_LOGW(TAG, "Wi-Fi test failed");
}

/* ---------------------------------------------------------------- events */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START: {
            lock();
            const bool prov = s_provisioned;
            unlock();
            if (prov) {
                esp_wifi_connect();
            }
            break;
        }
        case WIFI_EVENT_STA_CONNECTED:
            xEventGroupSetBits(s_events, BIT_ASSOC);
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
            /* returns the bits before clearing */
            const bool had_ip = (xEventGroupClearBits(s_events, BIT_GOT_IP | BIT_ASSOC) & BIT_GOT_IP) != 0;
            lock();
            s_last_reason = ev->reason;
            const bool attempt = s_attempt_active;
            const bool prov = s_provisioned;
            if (had_ip) {
                s_lost_ms = now_ms(); /* backoff and LED count from the loss */
            }
            unlock();
            ESP_LOGI(TAG, "disconnected, reason %u", ev->reason);
            if (attempt) {
                esp_wifi_connect(); /* keep trying until the test times out */
            } else if (prov) {
                schedule_reconnect();
            }
            if (had_ip) {
                notify();
            }
            break;
        }
        case WIFI_EVENT_AP_STACONNECTED:
            ESP_LOGI(TAG, "hotspot: client joined");
            break;
        case WIFI_EVENT_AP_STADISCONNECTED:
            ESP_LOGI(TAG, "hotspot: client left");
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP " IPSTR, IP2STR(&ev->ip_info.ip));
        lock();
        s_backoff_ms = 0;
        unlock();
        xEventGroupSetBits(s_events, BIT_GOT_IP | BIT_EVER_IP);
        lock();
        const bool normal = s_state == NET_NORMAL;
        unlock();
        if (normal) {
            start_sntp(&ev->ip_info.gw);
        }
        notify();
    }
}

/* ---------------------------------------------------------------- net task */

/* Disconnect and set a new station config (RAM storage). A retry started by the event handler may
 * still be connecting, then set_config refuses with ESP_ERR_WIFI_STATE: disconnect again and repeat. */
static esp_err_t set_sta_config(wifi_config_t *cfg)
{
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5; i++) {
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(100));
        err = esp_wifi_set_config(WIFI_IF_STA, cfg);
        if (err == ESP_OK) {
            return ESP_OK;
        }
    }
    return err;
}

/* Disconnect and drop the tested credentials from RAM. */
static void forget_sta_config(void)
{
    wifi_config_t empty = { 0 };
    if (set_sta_config(&empty) != ESP_OK) {
        ESP_LOGE(TAG, "could not clear the tested Wi-Fi config");
    }
}

/* Security and scan settings for an STA config whose SSID and password are filled in.
   Same for the setup test and for the saved config, so normal operation connects exactly as tested. */
static void sta_cfg_defaults(wifi_config_t *cfg)
{
    cfg->sta.threshold.authmode = cfg->sta.password[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    cfg->sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg->sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg->sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
}

/* Tested credentials in our own namespace: the driver did not persist them reliably in setup. */
typedef struct {
    uint8_t ssid[32];
    uint8_t password[64];
} wlan_cred_t;

static esp_err_t wlan_save(const wifi_config_t *cfg)
{
    wlan_cred_t c = { 0 };
    memcpy(c.ssid, cfg->sta.ssid, sizeof(c.ssid));
    memcpy(c.password, cfg->sta.password, sizeof(c.password));
    const esp_err_t err = settings_set_blob(SETTINGS_NS_WLAN, SETTINGS_KEY_WLAN, &c, sizeof(c));
    wipe(&c, sizeof(c));
    return err;
}

/* Loads the saved credentials into cfg (zeroed first). @return true if an SSID is saved */
static bool wlan_load(wifi_config_t *cfg)
{
    wlan_cred_t c = { 0 };
    size_t len = sizeof(c);
    const esp_err_t err = settings_get_blob(SETTINGS_NS_WLAN, SETTINGS_KEY_WLAN, &c, &len);
    memset(cfg, 0, sizeof(*cfg));
    const bool ok = err == ESP_OK && len == sizeof(c) && c.ssid[0] != '\0';
    if (ok) {
        memcpy(cfg->sta.ssid, c.ssid, sizeof(c.ssid));
        memcpy(cfg->sta.password, c.password, sizeof(c.password));
        sta_cfg_defaults(cfg);
    } else if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "saved Wi-Fi unreadable: %s", esp_err_to_name(err));
    }
    wipe(&c, sizeof(c));
    return ok;
}

/*
 * Live change in NET_NORMAL or NET_NO_WIFI (app over Bluetooth): test, save, switch without a restart. A failed
 * test goes back to the previous network, or to Bluetooth only. Wipes cfg.
 */
static void do_connect_live(wifi_config_t *cfg)
{
    /* the current network (saved, or the driver's own copy), to go back to if the test fails */
    wifi_config_t prev = { 0 };
    if (esp_wifi_get_config(WIFI_IF_STA, &prev) != ESP_OK) {
        wipe(&prev, sizeof(prev));
    }
    ESP_LOGI(TAG, "testing Wi-Fi \"%.32s\" (live, no restart)", (const char *)cfg->sta.ssid);

    /* quiet: the disconnect in set_sta_config() must not start a reconnect to the previous network */
    lock();
    s_provisioned = false;
    s_attempt_active = false;
    unlock();
    esp_timer_stop(s_reconnect_timer);

    const char *failure = NULL;
    esp_err_t err = set_sta_config(cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set STA config: %s", esp_err_to_name(err));
        failure = "Wi-Fi name or password invalid.";
    } else {
        xEventGroupClearBits(s_events, BIT_GOT_IP | BIT_ASSOC);
        lock();
        s_attempt_active = true;
        s_last_reason = 0;
        unlock();
        notify(); /* "testing" with the new name */
        err = esp_wifi_connect();
        EventBits_t bits = 0;
        if (err == ESP_OK) {
            bits = xEventGroupWaitBits(s_events, BIT_GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
        } else {
            ESP_LOGE(TAG, "connect: %s", esp_err_to_name(err));
        }
        lock();
        s_attempt_active = false;
        const uint16_t reason = s_last_reason;
        unlock();
        if (!(bits & BIT_GOT_IP)) {
            failure = failure_text(reason, (xEventGroupGetBits(s_events) & BIT_ASSOC) != 0);
        }
    }

    if (failure == NULL) {
        /* Provisioned before saving: a disconnect from now on is answered with a reconnect */
        lock();
        s_provisioned = true;
        unlock();
        err = wlan_save(cfg);
        if (err == ESP_OK) {
            wipe(cfg, sizeof(*cfg));
            wipe(&prev, sizeof(prev));
            esp_netif_ip_info_t ip = { 0 };
            const bool have_ip = esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK && ip.ip.addr != 0;
            lock();
            s_state = NET_NORMAL;
            s_live_op = LIVE_IDLE;
            s_message[0] = '\0';
            unlock();
            start_mdns();
            if (have_ip) {
                start_sntp(&ip.gw);
            }
            ESP_LOGI(TAG, "Wi-Fi saved, connected without a restart");
            notify();
            return;
        }
        ESP_LOGE(TAG, "saving Wi-Fi failed: %s", esp_err_to_name(err));
        failure = "Could not save the Wi-Fi settings. Please try again.";
    }

    /* back to the previous network, or to Bluetooth only */
    lock();
    s_provisioned = false;
    unlock();
    esp_timer_stop(s_reconnect_timer);
    wipe(cfg, sizeof(*cfg));
    wifi_config_t empty = { 0 };
    const bool back = prev.sta.ssid[0] != '\0';
    bool restarted = false;
    if (set_sta_config(back ? &prev : &empty) != ESP_OK) {
        /* a connect attempt keeps refusing the config: a stopped station always takes it */
        ESP_LOGW(TAG, "restoring the previous Wi-Fi config with a station restart");
        esp_wifi_stop();
        err = esp_wifi_set_config(WIFI_IF_STA, back ? &prev : &empty);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "could not restore the previous Wi-Fi config: %s", esp_err_to_name(err));
        }
        lock();
        s_provisioned = back; /* STA_START connects to it */
        unlock();
        err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi start: %s", esp_err_to_name(err));
        }
        restarted = true;
    }
    wipe(&prev, sizeof(prev));
    lock();
    s_provisioned = back; /* saved credentials stay: the normal reconnect path with backoff */
    s_state = back ? NET_NORMAL : NET_NO_WIFI;
    s_live_op = LIVE_IDLE;
    s_backoff_ms = 0;
    s_lost_ms = now_ms();
    snprintf(s_message, sizeof(s_message), "%s", failure);
    unlock();
    ESP_LOGW(TAG, "Wi-Fi test failed, %s", back ? "back to the previous network" : "Bluetooth only");
    if (back && !restarted && esp_wifi_connect() != ESP_OK) {
        schedule_reconnect();
    }
    notify();
}

static void do_connect(void)
{
    wifi_config_t cfg;
    lock();
    cfg = s_try_cfg;
    wipe(&s_try_cfg, sizeof(s_try_cfg));
    const bool live = s_live_op == LIVE_TESTING;
    unlock();
    if (live) {
        do_connect_live(&cfg);
        return;
    }

    ESP_LOGI(TAG, "testing Wi-Fi \"%.32s\"", (const char *)cfg.sta.ssid);
    xEventGroupClearBits(s_events, BIT_GOT_IP | BIT_ASSOC);

    /* Setup runs with WIFI_STORAGE_RAM: nothing is written to flash here */
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err == ESP_ERR_WIFI_STATE) {
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(200));
        err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set STA config: %s", esp_err_to_name(err));
        wipe(&cfg, sizeof(cfg));
        set_failed("Wi-Fi name or password invalid.");
        return;
    }

    lock();
    s_attempt_active = true;
    s_last_reason = 0;
    unlock();

    err = esp_wifi_connect();
    EventBits_t bits = 0;
    if (err == ESP_OK) {
        bits = xEventGroupWaitBits(s_events, BIT_GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    } else {
        ESP_LOGE(TAG, "connect: %s", esp_err_to_name(err));
    }

    lock();
    s_attempt_active = false;
    const uint16_t reason = s_last_reason;
    unlock();

    if (bits & BIT_GOT_IP) {
        /* Provisioned before saving: a disconnect from now on is answered with a reconnect */
        lock();
        s_provisioned = true;
        unlock();
        /* Test passed: only now save the credentials (own namespace, see wlan_save) */
        err = wlan_save(&cfg);
        wipe(&cfg, sizeof(cfg));
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "saving Wi-Fi failed: %s", esp_err_to_name(err));
            lock();
            s_provisioned = false;
            unlock();
            esp_timer_stop(s_reconnect_timer);
            forget_sta_config();
            set_failed("Could not save the Wi-Fi settings. Please try again.");
            return;
        }
        lock();
        s_state = NET_SETUP_CONNECTED;
        s_message[0] = '\0';
        unlock();
        ESP_LOGI(TAG, "Wi-Fi saved, restart into normal operation in 15 s");
        if (esp_timer_start_once(s_setup_done_timer, SETUP_DONE_DELAY_US) != ESP_OK) {
            post_cmd(CMD_SETUP_DONE);
        }
        return;
    }

    const bool associated = (xEventGroupGetBits(s_events) & BIT_ASSOC) != 0;
    forget_sta_config();
    wipe(&cfg, sizeof(cfg));
    set_failed(failure_text(reason, associated));
}

/* Setup finished: restart instead of switching live, so normal mode (HTTPS, mDNS, SNTP) starts cleanly. */
static void do_setup_done(void)
{
    if (s_dns != NULL) {
        stop_dns_server(s_dns);
        s_dns = NULL;
    }
    esp_timer_stop(s_setup_timer);
    ESP_LOGI(TAG, "setup done, restarting");
    esp_restart();
}

static void do_setup_timeout(void)
{
    lock();
    const net_state_t st = s_state;
    unlock();
    if (st == NET_SETUP_CONNECTING) {
        post_cmd(CMD_SETUP_TIMEOUT); /* queued test runs first */
        return;
    }
    if (st != NET_SETUP_IDLE && st != NET_SETUP_FAILED) {
        return;
    }
    if (s_dns != NULL) {
        stop_dns_server(s_dns);
        s_dns = NULL;
    }
    esp_wifi_stop();
    lock();
    s_state = NET_SETUP_EXPIRED;
    unlock();
    ESP_LOGW(TAG, "setup timed out, hotspot off until restart");
}

static void do_wifi_reset(void)
{
    vTaskDelay(pdMS_TO_TICKS(RESET_DELAY_MS));
    lock();
    s_provisioned = false; /* no reconnect while stopping */
    unlock();
    esp_timer_stop(s_reconnect_timer);
    esp_wifi_stop();
    if (settings_wlan_clear() != ESP_OK && settings_wlan_clear() != ESP_OK) {
        ESP_LOGE(TAG, "saved Wi-Fi could not be erased");
    }
    /* Also clear the driver's own copy (e.g. from older firmware). Current blob erases NVS regardless
       of storage mode; FLASH makes that explicit. */
    esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    const esp_err_t err = esp_wifi_restore();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi reset: %s", esp_err_to_name(err));
    }
    ESP_LOGW(TAG, "Wi-Fi settings erased, restarting");
    esp_restart();
}

/* Live forget (app over Bluetooth): no restart, NET_NO_WIFI afterwards. */
static void do_forget(void)
{
    lock();
    s_provisioned = false; /* no reconnect while disconnecting */
    s_attempt_active = false;
    unlock();
    esp_timer_stop(s_reconnect_timer);
    forget_sta_config();
    esp_err_t err = settings_wlan_clear();
    if (err != ESP_OK) {
        err = settings_wlan_clear();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "saved Wi-Fi could not be erased: %s", esp_err_to_name(err));
    }
    if (s_driver_cred) {
        /* the driver's own copy would come back at boot (fallback in net_start()): overwrite it once */
        wifi_config_t empty = { 0 };
        esp_err_t derr = esp_wifi_set_storage(WIFI_STORAGE_FLASH);
        if (derr == ESP_OK) {
            derr = esp_wifi_set_config(WIFI_IF_STA, &empty);
        }
        const esp_err_t ram = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (ram != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi storage back to RAM: %s", esp_err_to_name(ram));
        }
        if (derr == ESP_OK) {
            s_driver_cred = false;
        } else {
            ESP_LOGE(TAG, "driver Wi-Fi copy could not be erased: %s", esp_err_to_name(derr));
            err = err != ESP_OK ? err : derr;
        }
    }
    lock();
    s_state = NET_NO_WIFI;
    s_live_op = LIVE_IDLE;
    s_backoff_ms = 0;
    snprintf(s_message, sizeof(s_message), "%s",
             err == ESP_OK ? "" : "The saved Wi-Fi could not be erased. Please try again.");
    unlock();
    ESP_LOGW(TAG, "Wi-Fi forgotten: Bluetooth only");
    notify();
}

/* Bluetooth-only mode, NET_BLE_CHECK_MS after the start: without Bluetooth and Wi-Fi the light could not be
 * reached at all (built in, no USB). Restart once into the setup hotspot; the flag is consumed at that boot. */
static void do_ble_check(void)
{
    lock();
    const bool no_wifi = s_state == NET_NO_WIFI && s_live_op == LIVE_IDLE && !s_provisioned;
    unlock();
    if (!no_wifi || s_ble_alive == NULL || s_ble_alive()) {
        return;
    }
    ESP_LOGE(TAG, "Bluetooth did not come up within %d s and no Wi-Fi is saved: restarting into the setup hotspot",
             (int)(NET_BLE_CHECK_MS / 1000));
    s_force_hotspot = FORCE_HOTSPOT_MAGIC;
    vTaskDelay(pdMS_TO_TICKS(RESET_DELAY_MS));
    esp_restart();
}

static void net_task(void *arg)
{
    (void)arg;
    net_cmd_t cmd;
    for (;;) {
        if (xQueueReceive(s_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (cmd) {
        case CMD_CONNECT:
            do_connect();
            break;
        case CMD_SETUP_DONE:
            do_setup_done();
            break;
        case CMD_SETUP_TIMEOUT:
            do_setup_timeout();
            break;
        case CMD_WIFI_RESET:
            do_wifi_reset();
            break;
        case CMD_FORGET:
            do_forget();
            break;
        case CMD_BLE_CHECK:
            do_ble_check();
            break;
        }
    }
}

/* ---------------------------------------------------------------- start */

static esp_err_t start_setup(void)
{
    esp_netif_t *ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(ap_netif != NULL, ESP_FAIL, TAG, "AP netif");

    uint8_t mac[6] = { 0 };
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP), TAG, "MAC");
    wifi_config_t ap = { 0 };
    const int len = snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "Outdoor-Light-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = (uint8_t)len;
    ap.ap.channel = AP_CHANNEL;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ap.ap.max_connection = AP_MAX_CLIENTS;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "mode APSTA");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "AP config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");

    /* Captive portal: DHCP option 114 points to the setup page */
    esp_netif_ip_info_t ip = { 0 };
    ESP_RETURN_ON_ERROR(esp_netif_get_ip_info(ap_netif, &ip), TAG, "AP IP");
    snprintf(s_portal_uri, sizeof(s_portal_uri), "http://" IPSTR, IP2STR(&ip.ip));
    esp_netif_dhcps_stop(ap_netif);
    esp_err_t err = esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, s_portal_uri,
                                           strlen(s_portal_uri));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DHCP option 114: %s", esp_err_to_name(err));
    }
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_start(ap_netif), TAG, "DHCP server");

    /* Captive portal: every DNS name resolves to the hotspot */
    dns_server_config_t dns_cfg = DNS_SERVER_CONFIG_SINGLE("*", "WIFI_AP_DEF");
    s_dns = start_dns_server(&dns_cfg);
    if (s_dns == NULL) {
        ESP_LOGW(TAG, "DNS server failed, captive portal only via %s", s_portal_uri);
    }

    err = esp_timer_start_once(s_setup_timer, (uint64_t)CONFIG_OUTDOOR_LIGHT_SETUP_TIMEOUT_MIN * 60ULL * 1000000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "setup timer: %s", esp_err_to_name(err));
    }

    lock();
    s_state = NET_SETUP_IDLE;
    unlock();
    ESP_LOGW(TAG, "no Wi-Fi saved: open hotspot \"%s\" for %d min, setup at %s", (const char *)ap.ap.ssid,
             CONFIG_OUTDOOR_LIGHT_SETUP_TIMEOUT_MIN, s_portal_uri);
    return ESP_OK;
}

static esp_err_t start_normal(void)
{
    lock();
    s_provisioned = true;
    s_state = NET_NORMAL;
    unlock();
    start_mdns();
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start"); /* STA_START event connects */
    ESP_LOGI(TAG, "Wi-Fi saved, station mode");
    return ESP_OK;
}

/* No Wi-Fi saved, Bluetooth running: the station is started but idle, no hotspot and no captive DNS. */
static esp_err_t start_ble_only(void)
{
    lock();
    s_provisioned = false;
    s_state = NET_NO_WIFI;
    unlock();
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start"); /* STA_START does not connect without credentials */
    ESP_LOGW(TAG, "no Wi-Fi saved: Bluetooth only, no hotspot. Set the Wi-Fi in the app");
    /* if Bluetooth never comes up, the light would be unreachable: checked once */
    const esp_err_t err = esp_timer_start_once(s_ble_check_timer, (uint64_t)NET_BLE_CHECK_MS * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Bluetooth check timer: %s", esp_err_to_name(err));
    }
    return ESP_OK;
}

esp_err_t net_start(bool reset_wifi, bool ble_ok, bool (*ble_alive)(void), const net_identity_t *identity)
{
    /* one-shot: consumed at once, so the hotspot fallback never repeats on its own */
    const bool force_hotspot = s_force_hotspot == FORCE_HOTSPOT_MAGIC;
    s_force_hotspot = 0;
    s_ble_alive = ble_alive;
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    ESP_RETURN_ON_FALSE(identity != NULL && identity->name != NULL && identity->slug != NULL &&
                            identity->id != NULL && identity->version != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "identity");
    snprintf(s_id_name, sizeof(s_id_name), "%s", identity->name);
    snprintf(s_id_slug, sizeof(s_id_slug), "%s", identity->slug);
    snprintf(s_id_hub, sizeof(s_id_hub), "%s", identity->id);
    snprintf(s_id_version, sizeof(s_id_version), "%s", identity->version);
    s_id.name = s_id_name;
    s_id.slug = s_id_slug;
    s_id.id = s_id_hub;
    s_id.version = s_id_version;

    s_lock = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    s_queue = xQueueCreate(4, sizeof(net_cmd_t));
    ESP_RETURN_ON_FALSE(s_lock && s_events && s_queue, ESP_ERR_NO_MEM, TAG, "no memory");

    const esp_timer_create_args_t reconnect_args = { .callback = reconnect_cb, .name = "wifi_reconnect" };
    const esp_timer_create_args_t setup_args = { .callback = setup_timeout_cb, .name = "setup_timeout" };
    const esp_timer_create_args_t done_args = { .callback = setup_done_cb, .name = "setup_done" };
    const esp_timer_create_args_t ble_args = { .callback = ble_check_cb, .name = "ble_check" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&reconnect_args, &s_reconnect_timer), TAG, "timer");
    ESP_RETURN_ON_ERROR(esp_timer_create(&setup_args, &s_setup_timer), TAG, "timer");
    ESP_RETURN_ON_ERROR(esp_timer_create(&done_args, &s_setup_done_timer), TAG, "timer");
    ESP_RETURN_ON_ERROR(esp_timer_create(&ble_args, &s_ble_check_timer), TAG, "timer");

    s_sta_netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(s_sta_netif != NULL, ESP_FAIL, TAG, "STA netif");
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(s_sta_netif, s_id.slug), TAG, "hostname");

    const wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "Wi-Fi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL),
                        TAG, "Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL),
                        TAG, "IP events");

    if (reset_wifi) {
        const esp_err_t err = esp_wifi_restore();
        ESP_LOGW(TAG, "Wi-Fi settings erased: %s", esp_err_to_name(err));
    }

    /* From here on nothing is written to flash, except the tested credentials in do_connect() */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode STA");

    wifi_config_t saved = { 0 };
    bool provisioned = false;
    if (!reset_wifi) {
        /* the driver's own flash copy: a live forget must erase it too */
        s_driver_cred = esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK && saved.sta.ssid[0] != '\0';
        wipe(&saved, sizeof(saved));
        if (wlan_load(&saved)) {
            /* Own copy: hand it to the driver (RAM storage, nothing written) */
            provisioned = esp_wifi_set_config(WIFI_IF_STA, &saved) == ESP_OK;
            if (!provisioned) {
                ESP_LOGE(TAG, "saved Wi-Fi rejected by the driver");
            }
        } else if (esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK) {
            /* Fallback: credentials the driver kept itself (older firmware) */
            provisioned = saved.sta.ssid[0] != '\0';
        }
    }
    wipe(&saved, sizeof(saved));
    if (reset_wifi) {
        esp_wifi_set_config(WIFI_IF_STA, &saved); /* empty config, in case restore kept it in RAM */
    }

    lock();
    s_lost_ms = now_ms(); /* backoff and LED count from the boot */
    unlock();
    ESP_RETURN_ON_FALSE(xTaskCreate(net_task, "net", NET_TASK_STACK, NULL, 5, NULL) == pdPASS, ESP_ERR_NO_MEM, TAG,
                        "task");

    esp_err_t err;
    if (force_hotspot && !provisioned) {
        ESP_LOGE(TAG, "Bluetooth did not come up in the previous start: setup hotspot this time");
    }
    switch (net_boot_mode(provisioned, ble_ok, force_hotspot)) {
    case NET_BOOT_STATION:
        err = start_normal();
        break;
    case NET_BOOT_BLE_ONLY:
        err = start_ble_only();
        break;
    case NET_BOOT_HOTSPOT:
    default:
        ESP_LOGW(TAG, "no Bluetooth and no Wi-Fi saved: emergency setup hotspot");
        err = start_setup();
        break;
    }
    lock();
    s_ready = err == ESP_OK;
    unlock();
    return err;
}

esp_err_t net_add_listener(net_listener_t cb)
{
    ESP_RETURN_ON_FALSE(cb != NULL, ESP_ERR_INVALID_ARG, TAG, "cb NULL");
    esp_err_t err = ESP_OK;
    taskENTER_CRITICAL(&s_listener_mux);
    if (s_n_listeners >= LISTENERS_MAX) {
        err = ESP_ERR_NO_MEM;
    } else {
        s_listeners[s_n_listeners++] = cb;
    }
    taskEXIT_CRITICAL(&s_listener_mux);
    return err;
}

/* ---------------------------------------------------------------- API */

bool net_in_setup(void)
{
    if (s_lock == NULL) {
        return true; /* not started: expose nothing but the setup endpoints */
    }
    lock();
    const bool setup = s_state != NET_NORMAL && s_state != NET_NO_WIFI;
    unlock();
    return setup;
}

void net_get_status(net_status_t *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof(*status));
    if (s_lock == NULL) {
        status->state = NET_SETUP_EXPIRED;
        return;
    }
    lock();
    status->state = s_state;
    snprintf(status->message, sizeof(status->message), "%s", s_message);
    status->saved = s_provisioned;
    status->testing = s_live_op == LIVE_TESTING;
    status->searching = wifi_led_searching(status->testing, s_provisioned, now_ms() - s_lost_ms);
    unlock();

    esp_netif_ip_info_t ip = { 0 };
    if ((xEventGroupGetBits(s_events) & BIT_GOT_IP) && esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK &&
        ip.ip.addr != 0) {
        esp_ip4addr_ntoa(&ip.ip, status->ip, sizeof(status->ip));
    }
}

bool net_get_rssi(int8_t *rssi)
{
    wifi_ap_record_t ap;
    if (rssi == NULL || s_events == NULL || !(xEventGroupGetBits(s_events) & BIT_GOT_IP) ||
        esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    *rssi = ap.rssi;
    return true;
}

void net_get_ssid(char ssid[33])
{
    ssid[0] = '\0';
    if (s_lock == NULL) {
        return;
    }
    lock();
    const bool testing = s_live_op == LIVE_TESTING;
    if (testing) {
        snprintf(ssid, 33, "%s", s_test_ssid); /* also before the net task set the config */
    }
    unlock();
    if (testing) {
        return;
    }
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
        snprintf(ssid, 33, "%.32s", (const char *)cfg.sta.ssid);
    }
    wipe(&cfg, sizeof(cfg)); /* holds the password */
}

esp_err_t net_scan(net_ap_t *out, size_t max, size_t *count)
{
    ESP_RETURN_ON_FALSE(out != NULL && count != NULL && max > 0, ESP_ERR_INVALID_ARG, TAG, "args");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    *count = 0;

    lock();
    const bool state_ok = s_state == NET_SETUP_IDLE || s_state == NET_SETUP_FAILED || s_state == NET_NORMAL ||
                          s_state == NET_NO_WIFI;
    const bool ok = s_ready && state_ok && !s_scanning && s_live_op == LIVE_IDLE;
    if (ok) {
        s_scanning = true;
    }
    unlock();
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }

    uint16_t n = (uint16_t)(max > SCAN_MAX ? SCAN_MAX : max);
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    esp_err_t err = recs != NULL ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = esp_wifi_scan_start(NULL, true);
    }
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_records(&n, recs);
    }
    if (err == ESP_OK) {
        for (uint16_t i = 0; i < n && *count < max; i++) {
            if (recs[i].ssid[0] == '\0') {
                continue; /* hidden network, entered by hand */
            }
            net_ap_t *ap = &out[*count];
            snprintf(ap->ssid, sizeof(ap->ssid), "%.32s", (const char *)recs[i].ssid);
            if (!text_valid(ap->ssid, sizeof(ap->ssid) - 1)) {
                continue; /* raw bytes from the air (e.g. Latin-1): JSON and the app need UTF-8 */
            }
            ap->rssi = recs[i].rssi;
            ap->secure = recs[i].authmode != WIFI_AUTH_OPEN;
            (*count)++;
        }
    } else {
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
    }
    free(recs);

    lock();
    s_scanning = false;
    unlock();
    return err;
}

esp_err_t net_connect(const char *ssid, const char *password)
{
    if (!wifi_cred_valid(ssid, password)) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    const char *pw = password != NULL ? password : "";

    lock();
    const bool live = s_state == NET_NORMAL || s_state == NET_NO_WIFI;
    const bool setup = s_state == NET_SETUP_IDLE || s_state == NET_SETUP_FAILED;
    if (!s_ready || (!live && !setup) || s_scanning || s_live_op != LIVE_IDLE) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    wipe(&s_try_cfg, sizeof(s_try_cfg));
    memcpy(s_try_cfg.sta.ssid, ssid, strlen(ssid));   /* 1..32, checked above */
    memcpy(s_try_cfg.sta.password, pw, strlen(pw));   /* 0..63, checked above */
    sta_cfg_defaults(&s_try_cfg);
    if (live) {
        s_live_op = LIVE_TESTING; /* state and net_in_setup() stay as they are */
        snprintf(s_test_ssid, sizeof(s_test_ssid), "%.32s", ssid);
    } else {
        s_state = NET_SETUP_CONNECTING;
    }
    s_message[0] = '\0';
    unlock();

    const net_cmd_t cmd = CMD_CONNECT;
    if (xQueueSend(s_queue, &cmd, 0) != pdTRUE) {
        lock();
        wipe(&s_try_cfg, sizeof(s_try_cfg));
        if (live) {
            s_live_op = LIVE_IDLE;
        } else {
            s_state = NET_SETUP_FAILED;
        }
        snprintf(s_message, sizeof(s_message), "The light is busy right now. Please try again.");
        unlock();
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t net_forget(void)
{
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");
    lock();
    const bool live = s_state == NET_NORMAL || s_state == NET_NO_WIFI;
    if (!s_ready || !live || s_scanning || s_live_op != LIVE_IDLE) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    s_live_op = LIVE_FORGETTING;
    s_message[0] = '\0';
    unlock();

    const net_cmd_t cmd = CMD_FORGET;
    if (xQueueSend(s_queue, &cmd, 0) != pdTRUE) {
        lock();
        s_live_op = LIVE_IDLE;
        unlock();
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool net_wait_ip(TickType_t timeout)
{
    if (s_events == NULL) {
        return false;
    }
    return (xEventGroupWaitBits(s_events, BIT_EVER_IP, pdFALSE, pdTRUE, timeout) & BIT_EVER_IP) != 0;
}

void net_wifi_reset(void)
{
    post_cmd(CMD_WIFI_RESET);
}
