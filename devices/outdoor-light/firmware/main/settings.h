/*
 * Persistent settings in NVS.
 *
 * Namespaces:
 *   sys  pwr_cnt                    power-cycle counter
 *        lock_f                     failed logins in a row, written when a lock begins and on success
 *   dev  name, tls_key, tls_crt     device specific, never exported
 *   hub  data                       hub blob (lamp_hub.h), written as a whole
 *        sess                       login sessions (lamp_auth.h), not part of the hub blob
 *   wlan sta                        tested Wi-Fi credentials (SSID + password), handed to the driver at boot
 *   light state                     brightness, r, g, b, w (5 bytes), written 3 s after the last change;
 *                                   erased by both resets
 *   phones list                     paired phones of the app (lamp_phone.h blob: id, key, role; at most 8),
 *                                   written on pairing, elevation and "forget all"; erased by both resets
 * BLE itself stores nothing (no bonding); the pairing window lives in RAM only.
 * The Wi-Fi driver keeps its own data in NVS as well; it is not relied on (it did not persist in setup).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nvs.h" /* ESP_ERR_NVS_* */

#ifdef __cplusplus
extern "C" {
#endif

#define SETTINGS_NS_SYS "sys"
#define SETTINGS_NS_DEV "dev"
#define SETTINGS_NS_HUB "hub"
#define SETTINGS_KEY_NAME "name"
#define SETTINGS_KEY_TLS_KEY "tls_key"
#define SETTINGS_KEY_TLS_CRT "tls_crt"
#define SETTINGS_KEY_HUB "data"
#define SETTINGS_KEY_SESS "sess"
#define SETTINGS_KEY_LOCK "lock_f"
#define SETTINGS_NS_WLAN "wlan"
#define SETTINGS_KEY_WLAN "sta"
#define SETTINGS_NS_LIGHT "light"
#define SETTINGS_KEY_LIGHT "state"
#define SETTINGS_NS_PHONES "phones"
#define SETTINGS_KEY_PHONES "list"

/** nvs_flash_init(), erasing NVS if its format is outdated. */
esp_err_t settings_init(void);

/**
 * Power-cycle counter. Call right after settings_init(), before anything else that takes time.
 * @return true if the configured number of quick power cycles was reached (factory reset)
 */
bool settings_power_cycle_check(void);

/** Factory reset: erase the whole NVS (Wi-Fi, passwords, sessions, name, certificate, saved light, phones) and init it
 * again. */
esp_err_t settings_factory_reset(void);

/** Erase the namespaces hub, dev, light and phones (passwords, sessions, name, certificate, saved light, paired
 * phones). Wi-Fi stays. */
esp_err_t settings_reset_accounts(void);

/** Erase the saved Wi-Fi credentials (namespace wlan). */
esp_err_t settings_wlan_clear(void);

/**
 * Read a blob.
 * @param len in: size of buf, out: length
 * @return ESP_ERR_NVS_NOT_FOUND if missing
 */
esp_err_t settings_get_blob(const char *ns, const char *key, void *buf, size_t *len);

/** Write a blob and commit. */
esp_err_t settings_set_blob(const char *ns, const char *key, const void *buf, size_t len);

/** Read a string. @return ESP_ERR_NVS_NOT_FOUND if missing */
esp_err_t settings_get_str(const char *ns, const char *key, char *out, size_t size);

/** Write a string and commit. */
esp_err_t settings_set_str(const char *ns, const char *key, const char *value);

/** Read a u16. @return ESP_ERR_NVS_NOT_FOUND if missing */
esp_err_t settings_get_u16(const char *ns, const char *key, uint16_t *out);

/** Write a u16 and commit. */
esp_err_t settings_set_u16(const char *ns, const char *key, uint16_t value);

#ifdef __cplusplus
}
#endif
