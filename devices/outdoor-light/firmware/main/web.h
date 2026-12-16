/*
 * Web servers.
 *
 * Setup mode (no Wi-Fi saved): HTTP on port 80 with the setup page and the Wi-Fi endpoints only.
 * Normal mode: HTTPS on port 443 (self-signed certificate, login with session cookie) with page and API;
 * port 80 only answers with 308 to https://<host>/<path>.
 *
 * Every POST needs the header "X-Outdoor-Light: 1". Against DNS rebinding the Host header must be an IP address,
 * the bare <slug> (router DNS) or <slug>.local; longer router names such as <slug>.fritz.box are rejected with 403.
 */
#pragma once

#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the servers for the current mode (net_start() first). HTTPS follows once an IP address is there. */
esp_err_t web_start(void);

/** True once the server of the current mode runs (normal mode: HTTPS). */
bool web_is_running(void);

/** Wait until web_is_running() (used by app_main() to confirm a new firmware after OTA). */
bool web_wait_running(TickType_t timeout);

#ifdef __cplusplus
}
#endif
