/*
 * Wi-Fi station of the gateway (see ../../README.md "Wi-Fi"). The network is saved in NVS (namespace "gateway",
 * our own keys; the driver stores nothing). With a saved network the gateway reconnects forever: first after 2 s,
 * doubling up to 60 s. The password is never logged or printed.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif_ip_addr.h"
#include "gw_core.h"

#define GW_WIFI_SSID_MAX 32
#define GW_WIFI_PASS_MAX 64

typedef enum {
    GW_WIFI_NONE,       /**< no network saved */
    GW_WIFI_CONNECTING, /**< saved, not connected (yet) */
    GW_WIFI_CONNECTED,  /**< connected with an IP address */
} gw_wifi_state_t;

typedef struct {
    gw_wifi_state_t state;
    char ssid[GW_WIFI_SSID_MAX + 1];
    esp_ip4_addr_t ip;  /**< valid while connected */
    int8_t rssi;        /**< valid if have_rssi */
    bool have_rssi;
    const char *error;  /**< while connecting after a failed try: "auth", "no_ap" or "failed"; else NULL */
} gw_wifi_status_t;

/** Start the station; connects if a network is saved. hostname: DHCP host name. Call once. */
esp_err_t gw_wifi_start(const char *hostname);

gw_wifi_state_t gw_wifi_state(void);

/** "connected", "connecting" or "none" (gateway.hello, wifi_status). */
const char *gw_wifi_state_text(gw_wifi_state_t state);

void gw_wifi_get_status(gw_wifi_status_t *out);

/**
 * Save the network and connect to it (also while connected to another one).
 * @param password  NULL or "" for an open network, else 8..63 characters (or 64 hex digits)
 * @return ESP_ERR_INVALID_ARG for an SSID outside 1..32 bytes or a password of the wrong length
 */
esp_err_t gw_wifi_set(const char *ssid, const char *password);

/** Disconnect and erase the saved network. */
esp_err_t gw_wifi_forget(void);

/** True while a network is saved. */
bool gw_wifi_saved(void);

/**
 * Scan all channels (blocks a few seconds) and fill out with at most max networks, cleaned by gw_scan_prepare().
 * @return ESP_ERR_INVALID_STATE while another scan runs; the driver's error if the scan failed
 */
esp_err_t gw_wifi_scan(gw_ap_t *out, size_t max, size_t *count);
