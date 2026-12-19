/*
 * Wi-Fi policy of the Outdoor Light. Pure C, clock injected.
 *
 * Boot mode: with a saved Wi-Fi the light starts as a station. Without one it runs on Bluetooth only, also after a
 * factory reset. The setup hotspot is only the emergency path when no Wi-Fi is saved and Bluetooth did not start,
 * or did not come up within NET_BLE_CHECK_MS (then the light restarts once into the hotspot; the light is built in
 * without USB).
 *
 * Reconnect: a saved Wi-Fi that cannot be reached is retried after 2 s, doubling up to 60 s, during the first
 * 10 minutes since boot or since the Wi-Fi was lost; after that every 5 minutes.
 *
 * Status LED: it blinks fast only while a connection test runs and during the first 2 minutes since boot or loss.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_BACKOFF_MIN_MS 2000u
#define WIFI_BACKOFF_MAX_MS 60000u
#define WIFI_BACKOFF_FAST_FOR_MS (10LL * 60 * 1000) /**< doubling phase after boot or loss */
#define WIFI_BACKOFF_SLOW_MS 300000u                /**< fixed delay after that */
#define WIFI_SEARCH_BLINK_MS (2LL * 60 * 1000)      /**< fast LED blink after boot or loss */
#define NET_BLE_CHECK_MS (60LL * 1000)              /**< Bluetooth-only mode: Bluetooth must be up by then */

typedef enum {
    NET_BOOT_STATION,  /**< Wi-Fi saved: station only */
    NET_BOOT_BLE_ONLY, /**< no Wi-Fi saved, Bluetooth running: station idle, no hotspot */
    NET_BOOT_HOTSPOT,  /**< no Wi-Fi saved and Bluetooth failed or never came up: setup hotspot (emergency path) */
} net_boot_mode_t;

/**
 * Start mode of the Wi-Fi.
 * @param wifi_saved     credentials are saved (own namespace or the driver's own copy)
 * @param ble_ok         ble_start() succeeded
 * @param force_hotspot  the previous boot found Bluetooth dead in Bluetooth-only mode (one-shot flag)
 */
net_boot_mode_t net_boot_mode(bool wifi_saved, bool ble_ok, bool force_hotspot);

/**
 * Delay before the next reconnect attempt.
 * @param prev_ms        the previous delay, 0 if none since the last IP address (or since the loss)
 * @param since_loss_ms  time since boot or since the Wi-Fi was lost (negative counts as 0)
 * @return WIFI_BACKOFF_SLOW_MS once since_loss_ms >= WIFI_BACKOFF_FAST_FOR_MS; else WIFI_BACKOFF_MIN_MS for
 *         prev_ms 0, otherwise prev_ms doubled, at most WIFI_BACKOFF_MAX_MS
 */
uint32_t wifi_backoff_next(uint32_t prev_ms, int64_t since_loss_ms);

/**
 * Should the status LED show "searching" (fast blink) for a light that has no Wi-Fi connection right now?
 * @param test_running   a user's connection test runs
 * @param wifi_saved     a Wi-Fi is saved (the light keeps trying)
 * @param since_loss_ms  time since boot or since the Wi-Fi was lost
 */
bool wifi_led_searching(bool test_running, bool wifi_saved, int64_t since_loss_ms);

#ifdef __cplusplus
}
#endif
