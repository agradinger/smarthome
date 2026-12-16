/*
 * Wi-Fi handling.
 *
 * Without saved Wi-Fi: setup mode with the open hotspot "Outdoor-Light-XXXX" and a captive portal.
 * Credentials are tested first (RAM only) and saved to flash only after an IP address was obtained.
 * After a successful test the lamp restarts into normal mode.
 * With saved Wi-Fi: station only, never a hotspot, endless reconnect with backoff, mDNS and SNTP.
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
} net_state_t;

typedef struct {
    net_state_t state;
    char ip[16];      /**< station IP or empty */
    char message[80]; /**< user message for NET_SETUP_FAILED, else empty */
} net_status_t;

/** One scan result. Hidden networks are left out. */
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secure; /**< false = open network */
} net_ap_t;

/**
 * Start Wi-Fi. Needs esp_netif_init() and the default event loop.
 * @param reset_wifi erase the saved Wi-Fi settings first and start in setup mode
 * @param identity   name, host name, id and version for DHCP and mDNS
 */
esp_err_t net_start(bool reset_wifi, const net_identity_t *identity);

/** True in setup mode (hotspot, setup endpoints only). Fixed after net_start() until the next restart. */
bool net_in_setup(void);

/** Current state, station IP and failure message. */
void net_get_status(net_status_t *status);

/** RSSI of the connected network, false if not connected. */
bool net_get_rssi(int8_t *rssi);

/**
 * Scan for networks (setup mode only, blocks for a few seconds).
 * @return ESP_ERR_INVALID_STATE if not in setup or a connection test is running
 */
esp_err_t net_scan(net_ap_t *out, size_t max, size_t *count);

/**
 * Start a connection test with the given credentials (setup mode only).
 * The credentials are copied; the caller wipes its own copy. Nothing is saved unless the test succeeds.
 * @return ESP_ERR_INVALID_ARG for invalid credentials, ESP_ERR_INVALID_STATE if not possible now
 */
esp_err_t net_connect(const char *ssid, const char *password);

/** Wait until the station got an IP address once. The OTA rollback decision in app_main() depends on it. */
bool net_wait_ip(TickType_t timeout);

/** Erase the saved Wi-Fi settings and restart (asynchronous, returns immediately). */
void net_wifi_reset(void);

#ifdef __cplusplus
}
#endif
