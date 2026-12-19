#include "settings.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "lamp_core.h"

#define NS_SYS SETTINGS_NS_SYS
#define KEY_PWR "pwr_cnt"
#define PWR_TASK_STACK 3072

static const char *TAG = "settings";

esp_err_t settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS format outdated or full: erased");
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    return err;
}

/* ---------------------------------------------------------------- power-cycle counter */

/* One-shot task: clear the counter after the stable uptime. The flash write runs here and not in
 * the esp_timer task, so it cannot delay other timers. */
static void pwr_stable_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS((uint32_t)CONFIG_OUTDOOR_LIGHT_RESET_STABLE_S * 1000U));
    nvs_handle_t h;
    if (nvs_open(NS_SYS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_u8(h, KEY_PWR, 0) == ESP_OK && nvs_commit(h) == ESP_OK) {
            ESP_LOGI(TAG, "power stable, cycle counter cleared");
        } else {
            ESP_LOGE(TAG, "power cycle counter: clear failed");
        }
        nvs_close(h);
    } else {
        ESP_LOGE(TAG, "power cycle counter: NVS open failed");
    }
    vTaskDelete(NULL);
}

bool settings_power_cycle_check(void)
{
    const esp_reset_reason_t reason = esp_reset_reason();
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SYS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "power cycle counter: NVS open: %s", esp_err_to_name(err));
        return false;
    }
    uint8_t prev = 0;
    err = nvs_get_u8(h, KEY_PWR, &prev);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "power cycle counter: read: %s", esp_err_to_name(err));
        prev = 0;
    }
    bool trigger = false;
    const uint8_t next = power_cycle_next(prev, reason == ESP_RST_POWERON, CONFIG_OUTDOOR_LIGHT_RESET_POWER_CYCLES,
                                          &trigger);
    if (next != prev) {
        err = nvs_set_u8(h, KEY_PWR, next);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "power cycle counter: write: %s", esp_err_to_name(err));
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "reset reason %d, power cycle counter %u -> %u", (int)reason, prev, next);

    if (next > 0 && xTaskCreate(pwr_stable_task, "pwr_stable", PWR_TASK_STACK, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "power cycle task failed");
    }
    if (trigger) {
        ESP_LOGW(TAG, "%d quick power cycles: factory reset", CONFIG_OUTDOOR_LIGHT_RESET_POWER_CYCLES);
    }
    return trigger;
}

/* ---------------------------------------------------------------- resets */

esp_err_t settings_factory_reset(void)
{
    nvs_flash_deinit();
    esp_err_t err = nvs_flash_erase();
    if (err == ESP_OK) {
        err = nvs_flash_init();
    }
    ESP_LOGW(TAG, "factory reset (NVS erased): %s", esp_err_to_name(err));
    return err;
}

static esp_err_t erase_namespace(const char *ns)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_all(h);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_reset_accounts(void)
{
    const esp_err_t e1 = erase_namespace(SETTINGS_NS_HUB);
    const esp_err_t e2 = erase_namespace(SETTINGS_NS_DEV);
    const esp_err_t e3 = erase_namespace(SETTINGS_NS_LIGHT);
    const esp_err_t e4 = erase_namespace(SETTINGS_NS_PHONES);
    ESP_LOGW(TAG, "passwords, sessions, name, certificate, saved light and phones erased: %s / %s / %s / %s",
             esp_err_to_name(e1), esp_err_to_name(e2), esp_err_to_name(e3), esp_err_to_name(e4));
    return e1 != ESP_OK ? e1 : (e2 != ESP_OK ? e2 : (e3 != ESP_OK ? e3 : e4));
}

esp_err_t settings_wlan_clear(void)
{
    const esp_err_t err = erase_namespace(SETTINGS_NS_WLAN);
    ESP_LOGW(TAG, "Wi-Fi credentials erased: %s", esp_err_to_name(err));
    return err;
}

/* ---------------------------------------------------------------- values */

esp_err_t settings_get_blob(const char *ns, const char *key, void *buf, size_t *len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NVS_NOT_FOUND : err;
    }
    err = nvs_get_blob(h, key, buf, len);
    nvs_close(h);
    return err;
}

esp_err_t settings_set_blob(const char *ns, const char *key, const void *buf, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, key, buf, len);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_get_str(const char *ns, const char *key, char *out, size_t size)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NVS_NOT_FOUND : err;
    }
    size_t len = size;
    err = nvs_get_str(h, key, out, &len);
    nvs_close(h);
    return err;
}

esp_err_t settings_set_str(const char *ns, const char *key, const char *value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t settings_get_u16(const char *ns, const char *key, uint16_t *out)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NVS_NOT_FOUND : err;
    }
    err = nvs_get_u16(h, key, out);
    nvs_close(h);
    return err;
}

esp_err_t settings_set_u16(const char *ns, const char *key, uint16_t value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u16(h, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
