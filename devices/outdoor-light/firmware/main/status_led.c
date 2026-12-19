#include "status_led.h"

#include <stdint.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "web.h"

#define TAG "status_led"
#define TICK_MS 100
#define TASK_STACK 2560

/* A pattern is a row of 100-ms slots, '#' = on, '.' = off, repeated. */
typedef struct {
    const char *slots;
    const char *what; /* for the log */
} pattern_t;

static const pattern_t P_OK = { "#", "on: all fine" };
static const pattern_t P_SETUP = { "##########..........", "slow blink: hotspot waiting for setup" };
static const pattern_t P_CONNECTING = { "##..", "fast blink: connecting to the Wi-Fi" };
static const pattern_t P_BLE_ONLY = { "#############################.",
                                      "on with a short gap every 3 s: Bluetooth only / Wi-Fi not reachable" };
static const pattern_t P_NO_WEB = { "#.#.................", "double flash: Wi-Fi ok, web server not running" };
static const pattern_t P_EXPIRED = { "#.................................................",
                                     "short flash every 5 s: hotspot timed out, re-plug" };

/* XIAO ESP32-S3 user LED: active low */
static void led_set(bool on)
{
    gpio_set_level(CONFIG_OUTDOOR_LIGHT_STATUS_LED_GPIO, on ? 0 : 1);
}

static const pattern_t *current_pattern(void)
{
    net_status_t st;
    net_get_status(&st);
    switch (st.state) {
    case NET_SETUP_IDLE:
    case NET_SETUP_FAILED:
        return &P_SETUP;
    case NET_SETUP_CONNECTING:
        return &P_CONNECTING;
    case NET_SETUP_CONNECTED:
        return &P_OK; /* saved, restart follows */
    case NET_SETUP_EXPIRED:
        return &P_EXPIRED;
    case NET_NORMAL:
    case NET_NO_WIFI:
    default: {
        int8_t rssi;
        if (!net_get_rssi(&rssi)) {
            /* fast blink only during a test and shortly after boot or loss, then steady (no endless blinking) */
            return st.searching ? &P_CONNECTING : &P_BLE_ONLY;
        }
        return web_is_running() ? &P_OK : &P_NO_WEB;
    }
    }
}

static void status_task(void *arg)
{
    (void)arg;
    const pattern_t *shown = NULL;
    size_t slot = 0;
    for (;;) {
        const pattern_t *p = current_pattern();
        if (p != shown) {
            shown = p;
            slot = 0;
            ESP_LOGI(TAG, "%s", p->what);
        }
        if (p->slots[slot] == '\0') {
            slot = 0;
        }
        led_set(p->slots[slot] == '#');
        slot++;
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

esp_err_t status_led_start(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_OUTDOOR_LIGHT_STATUS_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    led_set(false);
    if (xTaskCreate(status_task, "status_led", TASK_STACK, NULL, 1, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
