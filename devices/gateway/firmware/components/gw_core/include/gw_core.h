/*
 * Pure parts of the gateway (see ../../README.md): the setup window and RSSI gate for gateway.wifi.set/forget,
 * text checks, base64url and the scan list. No ESP-IDF calls: host tested.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_SETUP_WINDOW_MS (10LL * 60 * 1000) /**< after a power-on reset */
#define GW_MIN_RSSI (-75)                      /**< dBm: the phone must be near the gateway */
#define GW_SSID_MAX 32
#define GW_PASS_MAX 64

/* ---------------------------------------------------------------- gate */

typedef enum {
    GW_GATE_OK,
    GW_GATE_LOCKED,  /**< Wi-Fi saved and not within 10 min after a power-on */
    GW_GATE_TOO_FAR, /**< RSSI unknown or below GW_MIN_RSSI */
} gw_gate_t;

/** Set and forget allowed now (without the RSSI check): no Wi-Fi saved, or a power-on less than 10 min ago. */
bool gw_setup_open(bool wifi_saved, bool power_on, int64_t uptime_ms);

/** Whole minutes left of the power-on window, rounded up; 0 when it is closed or the start was no power-on. */
int gw_setup_minutes_left(bool power_on, int64_t uptime_ms);

/** The gate for gateway.wifi.set and .forget. */
gw_gate_t gw_gate(bool wifi_saved, bool power_on, int64_t uptime_ms, bool have_rssi, int rssi);

/* ---------------------------------------------------------------- text */

/** 1..max_len bytes of valid UTF-8 without control characters (U+0000..U+001F, U+007F..U+009F). */
bool gw_text_valid(const char *text, size_t max_len);

/** Wi-Fi password: "" (open), 8..63 characters, or 64 hex digits. */
bool gw_password_ok(const char *password);

/**
 * Decode base64url without padding (RFC 4648 §5).
 * @return the number of bytes written, or SIZE_MAX for an invalid character, a bad length, non-zero trailing bits
 *         or a result longer than out_max
 */
size_t gw_b64url_decode(const char *in, size_t in_len, uint8_t *out, size_t out_max);

/** Encode base64url without padding; out needs gw_b64url_len(len) + 1 bytes (terminated). */
void gw_b64url_encode(const uint8_t *in, size_t len, char *out);
size_t gw_b64url_len(size_t len);

/* ---------------------------------------------------------------- scan list */

typedef struct {
    char ssid[GW_SSID_MAX + 1];
    int8_t rssi;
    bool secure;
} gw_ap_t;

/**
 * Clean a scan result in place: drops hidden (empty) and invalid UTF-8 names, keeps each SSID once (its strongest
 * entry), sorts strongest first.
 * @return the number of entries left
 */
size_t gw_scan_prepare(gw_ap_t *aps, size_t n);

#ifdef __cplusplus
}
#endif
