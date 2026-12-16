/*
 * Board status LED (XIAO ESP32-S3 user LED, GPIO 21, active low):
 *   on                         all fine (Wi-Fi connected, HTTPS running)
 *   slow blink 1 s / 1 s       hotspot open, waiting for setup
 *   fast blink                 connecting to the Wi-Fi or Wi-Fi lost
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
