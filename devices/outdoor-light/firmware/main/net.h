/*
 * Wi-Fi handling.
 *
 * The boot mode follows net_boot_mode() (lamp_net_policy.h):
 *   - saved Wi-Fi: station only, never a hotspot, endless reconnect with backoff, mDNS and SNTP (NET_NORMAL);
 *   - no saved Wi-Fi, Bluetooth running: station started but idle, no hotspot (NET_NO_WIFI, "Bluetooth only");
 *   - no saved Wi-Fi and Bluetooth failed: the open setup hotspot "Outdoor-Light-XXXX" with a captive portal
 *     (NET_SETUP_*), the emergency path of a light built in without USB. If Bluetooth started but is not up
 *     (ble_alive) NET_BLE_CHECK_MS later in Bluetooth-only mode, the light restarts once into the hotspot.
 * Credentials are always tested first (RAM only) and saved to flash only after an IP address was obtained.
 * In the hotspot the lamp restarts into normal mode after a successful test. In NET_NORMAL and NET_NO_WIFI a test
 * (app over Bluetooth) switches live, without a restart; a failed test goes back to the previous network.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Identity for DHCP and mDNS. The strings are copied. */
typedef struct {
    const char *name;    /**< lamp name: mDNS instance and TXT "name" */
    const char *slug;    /**< DHCP host name (<slug>) and mDNS host name (<slug>.local) */
    const char *id;      /**< TXT "id" */
    const char *version; /**< TXT "version" */
} net_identity_t;

typedef enum {
    NET_SETUP_IDLE,       /**< hotspot on, waiting for credentials */
    NET_SETUP_CONNECTING, /**< testing credentials */
    NET_SETUP_CONNECTED,  /**< test ok and saved, restart into normal mode follows */
    NET_SETUP_FAILED,     /**< test failed, nothing saved */
    NET_SETUP_EXPIRED,    /**< setup timed out, hotspot off until restart */
    NET_NORMAL,           /**< saved Wi-Fi, station only */
    NET_NO_WIFI,          /**< no Wi-Fi saved: Bluetooth only, station idle, no hotspot */
} net_state_t;

typedef struct {
    net_state_t state;
    char ip[16];      /**< station IP or empty */
    char message[80]; /**< user message for NET_SETUP_FAILED or a failed live change, else empty */
    bool saved;       /**< NET_NORMAL/NET_NO_WIFI: a Wi-Fi is configured and the light keeps trying it */
    bool testing;     /**< a live connection test runs (queued or running) */
    bool searching;   /**< status LED hint without a connection: blink fast (wifi_led_searching()) */
} net_status_t;

/** One scan result. Hidden networks are left out. */
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure; /**< false = open network */
} net_ap_t;

/** Called after a Wi-Fi change: got IP, connection lost, live test started or done, forgotten. */
typedef void (*net_listener_t)(void);

/**
 * Start Wi-Fi. Needs esp_netif_init() and the default event loop.
 * @param reset_wifi erase the saved Wi-Fi settings first (factory reset)
 * @param ble_ok     ble_start() succeeded: without saved Wi-Fi run on Bluetooth only, else open the setup hotspot
 * @param ble_alive  Bluetooth-only mode: checked once after NET_BLE_CHECK_MS; false restarts into the hotspot
 *                   (one-shot, internal). NULL: no check.
 * @param identity   name, host name, id and version for DHCP and mDNS
 */
esp_err_t net_start(bool reset_wifi, bool ble_ok, bool (*ble_alive)(void), const net_identity_t *identity);

/**
 * Register a listener (at most 2). May be called before net_start(). Listeners run in the event or net task and
 * must not block.
 */
esp_err_t net_add_listener(net_listener_t cb);

/**
 * True in setup mode (hotspot, setup endpoints only); false in NET_NORMAL and NET_NO_WIFI.
 * Fixed after net_start() until the next restart.
 */
bool net_in_setup(void);

/** Current state, station IP and failure message. */
void net_get_status(net_status_t *status);

/** RSSI of the connected network, false if not connected. */
bool net_get_rssi(int8_t *rssi);

/** SSID the station is configured for (saved, or under test), empty string if none. */
void net_get_ssid(char ssid[33]);

/**
 * Scan for networks (blocks for a few seconds). Hidden networks and names that are not valid UTF-8 without control
 * characters (text_valid()) are left out. Hotspot waiting for credentials, NET_NORMAL or NET_NO_WIFI.
 * @return ESP_ERR_INVALID_STATE if not possible now (connection test, other scan), other errors if the radio refuses
 */
esp_err_t net_scan(net_ap_t *out, size_t max, size_t *count);

/**
 * Start a connection test with the given credentials. Hotspot: test, save, restart (status NET_SETUP_*).
 * NET_NORMAL/NET_NO_WIFI: test in the net task, save and switch live on success (NET_NORMAL), otherwise back to
 * the previous network (or NET_NO_WIFI) with the failure in the status message; listeners are told.
 * The credentials are copied; the caller wipes its own copy. Nothing is saved unless the test succeeds.
 * @return ESP_ERR_INVALID_ARG for invalid credentials, ESP_ERR_INVALID_STATE if not possible now
 */
esp_err_t net_connect(const char *ssid, const char *password);

/**
 * Forget the Wi-Fi live (NET_NORMAL or NET_NO_WIFI): disconnect, erase the saved credentials (also the driver's own
 * copy), NET_NO_WIFI. Asynchronous; listeners are told when done.
 * @return ESP_ERR_INVALID_STATE in the hotspot or while a test runs
 */
esp_err_t net_forget(void);

/** Wait until the station got an IP address once. The OTA rollback decision in app_main() depends on it. */
bool net_wait_ip(TickType_t timeout);

/** Erase the saved Wi-Fi settings and restart (asynchronous, returns immediately). net_boot_mode() decides then. */
void net_wifi_reset(void);

#ifdef __cplusplus
}
#endif
