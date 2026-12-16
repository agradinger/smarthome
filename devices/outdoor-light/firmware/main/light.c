#include "light.h"

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "led_strip.h"
#include "lamp_matrix.h"
#include "settings.h"

#define LED_IDLE_MA 1             /* quiescent current of one SK6812 */
#define RMT_RESOLUTION_HZ 10000000 /* 10 MHz, 0.1 us per tick */
#define RMT_DMA_SYMBOLS 1024      /* DMA buffer, transmitted ping-pong */
#define SAVE_DEBOUNCE_MS 3000     /* the light is saved this long after the last change */
#define SAVE_FLUSH_WAIT_MS 500    /* longest wait for the save before a restart */
#define SAVE_TASK_STACK 3072
#define SAVE_TASK_PRIO 2

static const char *TAG = "light";

static const light_power_cfg_t s_power_cfg = {
    .current_limit_ma = CONFIG_OUTDOOR_LIGHT_CURRENT_LIMIT_MA,
    .ma_per_channel = CONFIG_OUTDOOR_LIGHT_MA_PER_CHANNEL,
    .idle_ma = LED_IDLE_MA,
};

static const matrix_layout_t s_layout = {
    .width = CONFIG_OUTDOOR_LIGHT_MATRIX_WIDTH,
    .height = CONFIG_OUTDOOR_LIGHT_MATRIX_HEIGHT,
#if CONFIG_OUTDOOR_LIGHT_MATRIX_VERTICAL
    .vertical = true,
#else
    .vertical = false,
#endif
#if CONFIG_OUTDOOR_LIGHT_MATRIX_SERPENTINE
    .serpentine = true,
#else
    .serpentine = false,
#endif
};

static SemaphoreHandle_t s_lock;
static esp_timer_handle_t s_halves_timer;
static led_strip_handle_t s_strip;
static light_state_t s_state;
static light_pixel_t s_shown;     /* output currently on the LEDs */
static bool s_shown_valid;
static uint32_t s_est_ma;
static bool s_limited;
static bool s_halves_on;          /* temporary two-half output (matrix test) instead of s_state */
static light_state_t s_half_left;
static light_state_t s_half_right;

/* Saving (NVS). Never under s_lock and never in the esp_timer task: only the task light_save writes. */
static TaskHandle_t s_save_task;
static SemaphoreHandle_t s_save_lock;  /* guards s_saved, s_have_saved, s_persist_off and the write */
static SemaphoreHandle_t s_flush_done; /* given by light_save after a flush request */
static volatile bool s_flush_req;      /* restart pending: save now, without debounce */
static uint8_t s_saved[LIGHT_SAVED_LEN]; /* raw bytes in NVS, valid if s_have_saved */
static bool s_have_saved;
static bool s_persist_off;             /* set by light_forget_saved(): nothing is written any more */

/* Caller holds s_lock. Shows the two halves; the normal output is rendered again afterwards. */
static esp_err_t render_halves_locked(void)
{
    uint32_t n_left = 0;
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        n_left += matrix_half_of(&s_layout, i) == MATRIX_LEFT ? 1 : 0;
    }
    light_pixel_t left;
    light_pixel_t right;
    uint32_t est_ma = 0;
    bool limited = false;
    light_halves_output(&s_half_left, &s_half_right, &s_power_cfg, n_left, CONFIG_OUTDOOR_LIGHT_LED_COUNT - n_left, &left,
                        &right, &est_ma, &limited);
    s_est_ma = est_ma;
    s_limited = limited;
    s_shown_valid = false; /* forces a full refresh when the normal output returns */
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        const light_pixel_t *px = matrix_half_of(&s_layout, i) == MATRIX_LEFT ? &left : &right;
        ESP_RETURN_ON_ERROR(led_strip_set_pixel_rgbw(s_strip, i, px->r, px->g, px->b, px->w), TAG, "set pixel");
    }
    return led_strip_refresh(s_strip);
}

/* Caller holds s_lock. */
static esp_err_t render_locked(void)
{
    if (s_halves_on) {
        return render_halves_locked();
    }
    uint32_t est_ma = 0;
    bool limited = false;
    const light_pixel_t px = light_output(&s_state, &s_power_cfg, CONFIG_OUTDOOR_LIGHT_LED_COUNT, &est_ma, &limited);
    s_est_ma = est_ma;
    s_limited = limited;

    if (s_shown_valid && memcmp(&px, &s_shown, sizeof(px)) == 0) {
        return ESP_OK;
    }
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        ESP_RETURN_ON_ERROR(led_strip_set_pixel_rgbw(s_strip, i, px.r, px.g, px.b, px.w), TAG, "set pixel");
    }
    ESP_RETURN_ON_ERROR(led_strip_refresh(s_strip), TAG, "refresh");
    s_shown = px;
    s_shown_valid = true;
    return ESP_OK;
}

/* esp_timer task: the matrix test is over, show the normal state again (one refresh, about 10 ms). */
static void halves_end_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_halves_on = false;
    const esp_err_t err = render_locked();
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restore after matrix test: %s", esp_err_to_name(err));
    }
}

/* Task light_save: writes the light 3 s after the last change, or at once on a flush request. */
static void save_if_changed(void)
{
    xSemaphoreTake(s_save_lock, portMAX_DELAY);
    const light_state_t s = light_get(); /* takes s_lock only briefly; the write below is outside it */
    uint8_t now[LIGHT_SAVED_LEN];
    light_to_saved(&s, now);
    if (!s_persist_off && (!s_have_saved || memcmp(now, s_saved, sizeof(now)) != 0)) {
        const esp_err_t err = settings_set_blob(SETTINGS_NS_LIGHT, SETTINGS_KEY_LIGHT, now, sizeof(now));
        if (err == ESP_OK) {
            memcpy(s_saved, now, sizeof(now));
            s_have_saved = true;
            ESP_LOGI(TAG, "light saved: bri %u r %u g %u b %u w %u", now[0], now[1], now[2], now[3], now[4]);
        } else {
            ESP_LOGE(TAG, "light save: %s", esp_err_to_name(err));
        }
    }
    xSemaphoreGive(s_save_lock);
}

static void save_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* debounce: wait until nothing changed for SAVE_DEBOUNCE_MS, unless a restart is pending */
        while (!s_flush_req && ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SAVE_DEBOUNCE_MS)) > 0) {
        }
        const bool flush = s_flush_req;
        save_if_changed();
        if (flush) {
            s_flush_req = false;
            xSemaphoreGive(s_flush_done);
        }
    }
}

/* Wake light_save after a change; it compares with the saved bytes itself. Caller must not hold s_lock. */
static void notify_save(void)
{
    if (s_save_task != NULL) {
        xTaskNotifyGive(s_save_task);
    }
}

/* Shutdown handler (esp_restart): let light_save write a pending change now. Writes nothing itself, so it
 * may run in any task, including esp_timer. */
static void light_flush_on_restart(void)
{
    if (s_save_task == NULL || xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
        xTaskGetCurrentTaskHandle() == s_save_task) {
        return;
    }
    (void)xSemaphoreTake(s_flush_done, 0); /* drop a stale signal */
    s_flush_req = true;
    xTaskNotifyGive(s_save_task);
    if (xSemaphoreTake(s_flush_done, pdMS_TO_TICKS(SAVE_FLUSH_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "light save before restart: timeout");
    }
}

/* Start light_save and the shutdown handler. On failure the lamp works on, without saving. */
static void save_start(void)
{
    s_save_lock = xSemaphoreCreateMutex();
    s_flush_done = xSemaphoreCreateBinary();
    if (s_save_lock == NULL || s_flush_done == NULL) {
        ESP_LOGE(TAG, "light save: no semaphore, light is not saved");
        return;
    }
    if (xTaskCreate(save_task, "light_save", SAVE_TASK_STACK, NULL, SAVE_TASK_PRIO, &s_save_task) != pdPASS) {
        s_save_task = NULL;
        ESP_LOGE(TAG, "light save: task failed, light is not saved");
        return;
    }
    const esp_err_t err = esp_register_shutdown_handler(light_flush_on_restart);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "light save: shutdown handler: %s, changes of the last 3 s are lost on restart",
                 esp_err_to_name(err));
    }
}

esp_err_t light_init(void)
{
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already initialised");

    /* saved light; a read error counts as "nothing saved" (default) */
    uint8_t saved[LIGHT_SAVED_LEN] = { 0 };
    size_t saved_len = sizeof(saved);
    const esp_err_t lerr = settings_get_blob(SETTINGS_NS_LIGHT, SETTINGS_KEY_LIGHT, saved, &saved_len);
    if (lerr != ESP_OK && lerr != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "saved light: read: %s", esp_err_to_name(lerr));
    }
    const bool loaded = lerr == ESP_OK && saved_len == LIGHT_SAVED_LEN;
    if (loaded) {
        memcpy(s_saved, saved, sizeof(saved));
        s_have_saved = true;
    }
    const light_state_t start = light_from_saved(loaded ? saved : NULL, LIGHT_SAVED_LEN);
    /* light_from_saved() only raises the brightness; any other difference means it fell back to the default */
    const bool restored = loaded && start.brightness >= saved[0] && start.r == saved[1] && start.g == saved[2] &&
                          start.b == saved[3] && start.w == saved[4];

    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "no mutex");
    s_state = start;
    const esp_timer_create_args_t targs = { .callback = halves_end_cb, .name = "light_halves" };
    esp_err_t err = esp_timer_create(&targs, &s_halves_timer);
    if (err != ESP_OK) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return err;
    }

    const led_strip_config_t strip_cfg = {
        .strip_gpio_num = CONFIG_OUTDOOR_LIGHT_LED_GPIO,
        .max_leds = CONFIG_OUTDOOR_LIGHT_LED_COUNT,
        .led_model = LED_MODEL_SK6812,
#if CONFIG_OUTDOOR_LIGHT_LED_ORDER_RGBW
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_RGBW,
#else
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRBW,
#endif
    };
    const led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RESOLUTION_HZ,
        .mem_block_symbols = RMT_DMA_SYMBOLS,
        .flags.with_dma = true,
    };
    err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED driver: %s", esp_err_to_name(err));
        esp_timer_delete(s_halves_timer);
        s_halves_timer = NULL;
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return err;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    err = render_locked();
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "%d LEDs on GPIO %d, light %s: bri %u r %u g %u b %u w %u, %" PRIu32 " mA", CONFIG_OUTDOOR_LIGHT_LED_COUNT,
             CONFIG_OUTDOOR_LIGHT_LED_GPIO, restored ? "restored" : "default", start.brightness, start.r, start.g, start.b,
             start.w, s_est_ma);
    save_start();
    return err;
}

light_state_t light_get(void)
{
    if (s_lock == NULL) {
        return light_default();
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const light_state_t s = s_state;
    xSemaphoreGive(s_lock);
    return s;
}

esp_err_t light_set(const light_state_t *state)
{
    ESP_RETURN_ON_FALSE(state != NULL, ESP_ERR_INVALID_ARG, TAG, "state NULL");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state = *state;
    const esp_err_t err = render_locked();
    xSemaphoreGive(s_lock);
    notify_save();
    return err;
}

esp_err_t light_update(const light_change_t *change, light_state_t *result)
{
    ESP_RETURN_ON_FALSE(change != NULL, ESP_ERR_INVALID_ARG, TAG, "change NULL");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (change->has_on) {
        s_state.on = change->value.on;
    }
    if (change->has_brightness) {
        s_state.brightness = change->value.brightness;
    }
    if (change->has_r) {
        s_state.r = change->value.r;
    }
    if (change->has_g) {
        s_state.g = change->value.g;
    }
    if (change->has_b) {
        s_state.b = change->value.b;
    }
    if (change->has_w) {
        s_state.w = change->value.w;
    }
    const esp_err_t err = render_locked();
    if (result != NULL) {
        *result = s_state;
    }
    xSemaphoreGive(s_lock);
    notify_save();
    return err;
}

void light_forget_saved(void)
{
    if (s_save_lock == NULL) {
        s_persist_off = true;
        return;
    }
    xSemaphoreTake(s_save_lock, portMAX_DELAY); /* a running write finishes first */
    s_persist_off = true;
    xSemaphoreGive(s_save_lock);
}

void light_get_power(uint32_t *est_ma, bool *limited)
{
    uint32_t ma = 0;
    bool lim = false;
    if (s_lock == NULL) {
        const light_state_t def = light_default();
        (void)light_output(&def, &s_power_cfg, CONFIG_OUTDOOR_LIGHT_LED_COUNT, &ma, &lim);
    } else {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        ma = s_est_ma;
        lim = s_limited;
        xSemaphoreGive(s_lock);
    }
    if (est_ma != NULL) {
        *est_ma = ma;
    }
    if (limited != NULL) {
        *limited = lim;
    }
}

esp_err_t light_show_halves(const light_state_t *left, const light_state_t *right, uint32_t ms)
{
    ESP_RETURN_ON_FALSE(left != NULL && right != NULL && ms > 0, ESP_ERR_INVALID_ARG, TAG, "args");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    esp_timer_stop(s_halves_timer); /* a running test is replaced */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_half_left = *left;
    s_half_right = *right;
    s_halves_on = true;
    esp_err_t err = render_locked();
    xSemaphoreGive(s_lock);
    const esp_err_t terr = esp_timer_start_once(s_halves_timer, (uint64_t)ms * 1000ULL);
    if (terr != ESP_OK) {
        halves_end_cb(NULL); /* never leave the test pattern on */
        err = terr;
    }
    ESP_LOGI(TAG, "two halves for %" PRIu32 " ms", ms);
    return err;
}
