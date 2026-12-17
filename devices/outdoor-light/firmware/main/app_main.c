/*
 * Outdoor Light firmware: SK6812 RGBW matrix on a XIAO ESP32-S3.
 * Light comes on with the last brightness and colour (default: white, brightness 60 %); Wi-Fi, web and OTA follow.
 */
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "auth.h"
#include "hub.h"
#include "light.h"
#include "net.h"
#include "settings.h"
#include "status_led.h"
#include "web.h"

#define ROLLBACK_TIMEOUT_MS (5 * 60 * 1000)

static const char *TAG = "main";

static bool ota_pending_verify(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

void app_main(void)
{
    ESP_ERROR_CHECK(settings_init());

    /* 5 quick power cycles: factory reset before anything reads the settings */
    const bool factory_reset = settings_power_cycle_check();
    if (factory_reset) {
        ESP_ERROR_CHECK(settings_factory_reset());
    }

    esp_err_t err = light_init();
    if (err != ESP_OK) {
        /* keep going: web and OTA stay reachable to fix it */
        ESP_LOGE(TAG, "light init: %s", esp_err_to_name(err));
    }

    const bool pending = ota_pending_verify();
    if (pending) {
        ESP_LOGW(TAG, "new firmware: confirmed after IP + HTTPS, else rollback in 5 min");
    }

    err = hub_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hub init: %s", esp_err_to_name(err));
    }
    err = auth_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "auth init: %s", esp_err_to_name(err));
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    const net_identity_t identity = {
        .name = hub_name(),
        .slug = hub_slug(),
        .id = hub_id(),
        .version = esp_app_get_description()->version,
    };
    err = net_start(factory_reset, &identity);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start: %s", esp_err_to_name(err));
    }
    err = web_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "web start: %s", esp_err_to_name(err));
    }
    err = status_led_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "status LED: %s", esp_err_to_name(err));
    }

    if (pending) {
        const int64_t start_ms = esp_timer_get_time() / 1000;
        bool ok = net_wait_ip(pdMS_TO_TICKS(ROLLBACK_TIMEOUT_MS));
        if (ok) {
            const int64_t left_ms = ROLLBACK_TIMEOUT_MS - (esp_timer_get_time() / 1000 - start_ms);
            ok = left_ms > 0 && web_wait_running(pdMS_TO_TICKS((uint32_t)left_ms));
        }
        if (ok) {
            err = esp_ota_mark_app_valid_cancel_rollback();
            ESP_LOGI(TAG, "firmware confirmed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGE(TAG, "no IP or HTTPS within 5 min: rolling back");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
    }
}
