/*
 * Board status LED (XIAO ESP32-S3 user LED, GPIO 21, active low):
 *   on                         all fine (Wi-Fi connected, HTTPS running)
 *   on, short gap every 3 s    Bluetooth only (no Wi-Fi saved, or the saved Wi-Fi out of reach for more than 2 min)
 *   slow blink 1 s / 1 s       hotspot open, waiting for setup (only if Bluetooth failed)
 *   fast blink                 connection test, or Wi-Fi lost / not found in the first 2 min after boot or loss
 *   double flash every 2 s     Wi-Fi ok, web server not running
 *   short flash every 5 s      hotspot timed out: re-plug the lamp
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Configure the pin and start the status task. */
esp_err_t status_led_start(void);

#ifdef __cplusplus
}
#endif
