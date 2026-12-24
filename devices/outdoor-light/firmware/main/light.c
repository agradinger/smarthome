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
#include "lamp_fx.h"
#include "lamp_matrix.h"
#include "lamp_pair.h"
#include "settings.h"

#define LED_IDLE_MA 1             /* quiescent current of one SK6812 */
#define RMT_RESOLUTION_HZ 10000000 /* 10 MHz, 0.1 us per tick */
#define RMT_DMA_SYMBOLS 1024      /* DMA buffer, transmitted ping-pong */
#define SAVE_DEBOUNCE_MS 3000     /* the light is saved this long after the last change */
#define SAVE_FLUSH_WAIT_MS 500    /* longest wait for the save before a restart */
#define SAVE_TASK_STACK 3072
#define SAVE_TASK_PRIO 2
#define FX_TASK_STACK 3072
#define FX_TASK_PRIO 3
#if CONFIG_FREERTOS_UNICORE
#define FX_TASK_CORE 0
#else
#define FX_TASK_CORE 1 /* Wi-Fi, NimBLE, the BT controller and esp_timer run on core 0 */
#endif
#define FX_FRAME_MS 40 /* 25 frames per second in moving modes */
#define OVERLAY_GROUPS_MAX 5     /* pairing pattern: R, G, B, W, and off for LEDs outside the matrix */
#define OVERLAY_GROUP_OFF 4
#define PAIR_BRIGHTNESS 128
#define LISTENERS_MAX 2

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

/* Temporary group output instead of s_state. PAIR wins: a matrix test cannot replace a pairing pattern. */
typedef enum {
    OVERLAY_NONE = 0,
    OVERLAY_TEST, /* matrix test: two halves */
    OVERLAY_PAIR, /* pairing pattern: four colour groups */
} overlay_owner_t;

static SemaphoreHandle_t s_lock;
static esp_timer_handle_t s_overlay_timer;
static led_strip_handle_t s_strip;
static light_state_t s_state;
static light_pixel_t s_shown;     /* output currently on the LEDs */
static bool s_shown_valid;
static uint32_t s_est_ma;
static bool s_limited;
static overlay_owner_t s_overlay;  /* guarded by s_lock */
static light_state_t s_ov_states[OVERLAY_GROUPS_MAX];
static uint8_t s_ov_groups;        /* used entries of s_ov_states */
static uint8_t s_pair_a, s_pair_b; /* patterns of OVERLAY_PAIR */
static int64_t s_ov_until_us;      /* overlay end (esp_timer time) */
static light_listener_t s_listeners[LISTENERS_MAX];
static size_t s_n_listeners;
static light_pixel_t s_frame[CONFIG_OUTDOOR_LIGHT_LED_COUNT]; /* frame of the light modes, guarded by s_lock */
static uint32_t s_fx_t_ms;         /* animation time of moving modes, guarded by s_lock */
static TaskHandle_t s_fx_task;     /* light_fx: frames of moving modes */

/* Saving (NVS). Never under s_lock and never in the esp_timer task: only the task light_save writes. */
static TaskHandle_t s_save_task;
static SemaphoreHandle_t s_save_lock;  /* guards s_saved, s_have_saved, s_persist_off and the write */
static SemaphoreHandle_t s_flush_done; /* given by light_save after a flush request */
static volatile bool s_flush_req;      /* restart pending: save now, without debounce */
static uint8_t s_saved[LIGHT_SAVED_LEN]; /* raw bytes in NVS, valid if s_have_saved */
static bool s_have_saved;
static bool s_persist_off;             /* set by light_forget_saved(): nothing is written any more */

/* Caller holds s_lock. Group of LED i in the current overlay. */
static uint8_t overlay_group_locked(uint32_t i)
{
    if (s_overlay == OVERLAY_PAIR) {
        const int c = pair_led_color(&s_layout, i, s_pair_a, s_pair_b);
        return c < 0 ? OVERLAY_GROUP_OFF : (uint8_t)c; /* c < 0: LED beyond W x H (LED count larger) */
    }
    return matrix_half_of(&s_layout, i) == MATRIX_LEFT ? 0 : 1;
}

/* Caller holds s_lock. Shows the overlay groups; the normal output is rendered again afterwards. */
static esp_err_t render_overlay_locked(void)
{
    uint32_t counts[OVERLAY_GROUPS_MAX] = { 0 };
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        counts[overlay_group_locked(i)]++;
    }
    const light_state_t *states[OVERLAY_GROUPS_MAX];
    for (uint8_t g = 0; g < OVERLAY_GROUPS_MAX; g++) {
        states[g] = &s_ov_states[g];
    }
    light_pixel_t px[OVERLAY_GROUPS_MAX];
    uint32_t est_ma = 0;
    bool limited = false;
    light_groups_output(states, counts, s_ov_groups, &s_power_cfg, px, &est_ma, &limited);
    s_est_ma = est_ma;
    s_limited = limited;
    s_shown_valid = false; /* forces a full refresh when the normal output returns */
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        const light_pixel_t *p = &px[overlay_group_locked(i)];
        ESP_RETURN_ON_ERROR(led_strip_set_pixel_rgbw(s_strip, i, p->r, p->g, p->b, p->w), TAG, "set pixel");
    }
    return led_strip_refresh(s_strip);
}

/* Caller holds s_lock. One frame of a light mode other than colour (light_fx_frame()), under the current limit. */
static esp_err_t render_frame_locked(void)
{
    light_fx_frame(&s_state, &s_layout, CONFIG_OUTDOOR_LIGHT_LED_COUNT, s_fx_t_ms, s_frame);
    uint32_t est_ma = 0;
    bool limited = false;
    light_pixels_output(s_frame, CONFIG_OUTDOOR_LIGHT_LED_COUNT, s_state.on, s_state.brightness, &s_power_cfg,
                        &est_ma, &limited);
    s_est_ma = est_ma;
    s_limited = limited;
    s_shown_valid = false; /* the uniform skip below does not know this picture */
    /* no log here: this runs 25 times a second, light_fx logs a failure once */
    for (uint32_t i = 0; i < CONFIG_OUTDOOR_LIGHT_LED_COUNT; i++) {
        const light_pixel_t *p = &s_frame[i];
        const esp_err_t err = led_strip_set_pixel_rgbw(s_strip, i, p->r, p->g, p->b, p->w);
        if (err != ESP_OK) {
            return err;
        }
    }
    return led_strip_refresh(s_strip);
}

/* Caller holds s_lock. */
static esp_err_t render_locked(void)
{
    if (s_overlay != OVERLAY_NONE) {
        return render_overlay_locked();
    }
    if (s_state.mode != LIGHT_MODE_COLOR) {
        return render_frame_locked();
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

/*
 * esp_timer task: the overlay time is over, show the normal state again (one refresh, about 10 ms).
 * A callback that was already due when a new overlay started finds a later end time and re-arms for the rest,
 * so it cannot end the new overlay early.
 */
static void overlay_end_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_overlay == OVERLAY_NONE) {
        xSemaphoreGive(s_lock);
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (now < s_ov_until_us) {
        const esp_err_t terr = esp_timer_start_once(s_overlay_timer, (uint64_t)(s_ov_until_us - now));
        xSemaphoreGive(s_lock);
        if (terr != ESP_OK && terr != ESP_ERR_INVALID_STATE) { /* INVALID_STATE: already armed by the new one */
            ESP_LOGE(TAG, "overlay timer: %s", esp_err_to_name(terr));
        }
        return;
    }
    const overlay_owner_t ended = s_overlay;
    s_overlay = OVERLAY_NONE;
    const esp_err_t err = render_locked();
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restore after %s: %s", ended == OVERLAY_PAIR ? "pairing pattern" : "matrix test",
                 esp_err_to_name(err));
    }
}

/* Caller holds s_lock. Show the overlay set up in s_ov_* for ms and arm the end timer. */
static esp_err_t overlay_start_locked(overlay_owner_t owner, uint32_t ms)
{
    esp_timer_stop(s_overlay_timer); /* a running overlay is replaced; not running is fine */
    s_overlay = owner;
    s_ov_until_us = esp_timer_get_time() + (int64_t)ms * 1000;
    esp_err_t err = render_locked();
    const esp_err_t terr = esp_timer_start_once(s_overlay_timer, (uint64_t)ms * 1000ULL);
    if (terr != ESP_OK) {
        s_overlay = OVERLAY_NONE; /* never leave an overlay on without its end */
        (void)render_locked();
        err = terr;
    }
    return err;
}

/* Caller holds s_lock. A picture that stood still was the frame of time 0: start moving from it (e.g. rainbow
 * spread to fade, speed 0 to 1). A moving picture stays where it is when its speed changes. */
static void fx_retime_locked(const light_state_t *before)
{
    if (!light_mode_moves(before->mode, before->speed, before->fade)) {
        s_fx_t_ms = 0;
    } else if (s_state.speed != before->speed) {
        s_fx_t_ms = light_fx_retime(s_state.mode, s_state.fade, &s_layout, s_fx_t_ms, before->speed, s_state.speed);
    }
}

/* Wake light_fx after a change, so it starts or stops drawing frames. Caller must not hold s_lock. */
static void notify_fx(void)
{
    if (s_fx_task != NULL) {
        xTaskNotifyGive(s_fx_task);
    }
}

/*
 * Task light_fx (core 1): while the light is on in a moving mode, one frame every FX_FRAME_MS; otherwise it sleeps
 * until light_set()/light_update() wake it. Overlays (matrix test, pairing pattern) win: no frame while one is shown,
 * its end shows the mode again (render_locked()). Frames neither save nor call the listeners.
 */
static void fx_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    bool failed = false;
    for (;;) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const bool moving = s_state.on && light_mode_moves(s_state.mode, s_state.speed, s_state.fade);
        xSemaphoreGive(s_lock);
        if (!moving) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            last = xTaskGetTickCount();
            continue;
        }
        if (xTaskDelayUntil(&last, pdMS_TO_TICKS(FX_FRAME_MS)) == pdFALSE) {
            last = xTaskGetTickCount(); /* late (lock held long): no burst of catch-up frames */
        }
        esp_err_t err = ESP_OK;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_overlay == OVERLAY_NONE && s_state.on && light_mode_moves(s_state.mode, s_state.speed, s_state.fade)) {
            s_fx_t_ms += FX_FRAME_MS;
            if (s_fx_t_ms >= 0x80000000u) { /* about 24 days on: fold back into one cycle before it wraps */
                s_fx_t_ms = light_fx_retime(s_state.mode, s_state.fade, &s_layout, s_fx_t_ms, s_state.speed,
                                            s_state.speed);
            }
            err = render_locked();
        }
        xSemaphoreGive(s_lock);
        if (err != ESP_OK && !failed) {
            ESP_LOGE(TAG, "frame: %s", esp_err_to_name(err)); /* once per run of failures, not 25 times a second */
        }
        failed = err != ESP_OK;
    }
}

/* Call listeners with the new state, outside s_lock. */
static void notify_listeners(const light_state_t *state)
{
    light_listener_t cbs[LISTENERS_MAX];
    size_t n;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_n_listeners;
    memcpy(cbs, s_listeners, sizeof(cbs));
    xSemaphoreGive(s_lock);
    for (size_t i = 0; i < n; i++) {
        cbs[i](state);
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
            ESP_LOGI(TAG, "light saved: bri %u r %u g %u b %u w %u mode %u r2 %u g2 %u b2 %u speed %u fade %u", now[0],
                     now[1], now[2], now[3], now[4], now[5], now[6], now[7], now[8], now[9], now[10]);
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

    /* saved light (11 bytes; 10 from the firmware before fade, 5 from the one before the light modes); a read error
     * counts as "nothing saved" (default) */
    uint8_t saved[LIGHT_SAVED_LEN] = { 0 };
    size_t saved_len = sizeof(saved);
    const esp_err_t lerr = settings_get_blob(SETTINGS_NS_LIGHT, SETTINGS_KEY_LIGHT, saved, &saved_len);
    if (lerr != ESP_OK && lerr != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "saved light: read: %s", esp_err_to_name(lerr));
    }
    const bool loaded = lerr == ESP_OK && (saved_len == LIGHT_SAVED_LEN || saved_len == LIGHT_SAVED_LEN_V2 ||
                                           saved_len == LIGHT_SAVED_LEN_V1);
    if (loaded && saved_len == LIGHT_SAVED_LEN) {
        memcpy(s_saved, saved, sizeof(saved));
        s_have_saved = true; /* not for an older, shorter light: its first change writes the 11-byte form */
    }
    const light_state_t start = light_from_saved(loaded ? saved : NULL, saved_len);
    /* light_from_saved() only raises the brightness (and turns an unknown mode into colour); a different colour
     * means it fell back to the default */
    const bool restored = loaded && start.brightness >= saved[0] && start.r == saved[1] && start.g == saved[2] &&
                          start.b == saved[3] && start.w == saved[4];

    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "no mutex");
    s_state = start;
    const esp_timer_create_args_t targs = { .callback = overlay_end_cb, .name = "light_overlay" };
    esp_err_t err = esp_timer_create(&targs, &s_overlay_timer);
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
        esp_timer_delete(s_overlay_timer);
        s_overlay_timer = NULL;
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return err;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    err = render_locked();
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "%d LEDs on GPIO %d, light %s: bri %u r %u g %u b %u w %u mode %u, %" PRIu32 " mA",
             CONFIG_OUTDOOR_LIGHT_LED_COUNT, CONFIG_OUTDOOR_LIGHT_LED_GPIO, restored ? "restored" : "default",
             start.brightness, start.r, start.g, start.b, start.w, start.mode, s_est_ma);
    save_start();
    if (xTaskCreatePinnedToCore(fx_task, "light_fx", FX_TASK_STACK, NULL, FX_TASK_PRIO, &s_fx_task, FX_TASK_CORE) !=
        pdPASS) {
        s_fx_task = NULL;
        ESP_LOGE(TAG, "light_fx: task failed, moving modes stand still"); /* every change still shows one frame */
    }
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
    ESP_RETURN_ON_FALSE(light_mode_valid(state->mode), ESP_ERR_INVALID_ARG, TAG, "mode");
    ESP_RETURN_ON_FALSE(state->fade <= 1, ESP_ERR_INVALID_ARG, TAG, "fade");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const light_state_t before = s_state;
    s_state = *state;
    fx_retime_locked(&before);
    const esp_err_t err = render_locked();
    const light_state_t now = s_state;
    xSemaphoreGive(s_lock);
    notify_fx();
    notify_save();
    notify_listeners(&now);
    return err;
}

esp_err_t light_update(const light_change_t *change, light_state_t *result)
{
    ESP_RETURN_ON_FALSE(change != NULL, ESP_ERR_INVALID_ARG, TAG, "change NULL");
    ESP_RETURN_ON_FALSE(!change->has_mode || light_mode_valid(change->value.mode), ESP_ERR_INVALID_ARG, TAG, "mode");
    ESP_RETURN_ON_FALSE(!change->has_fade || change->value.fade <= 1, ESP_ERR_INVALID_ARG, TAG, "fade");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const light_state_t before = s_state;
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
    if (change->has_mode) {
        s_state.mode = change->value.mode;
    }
    if (change->has_r2) {
        s_state.r2 = change->value.r2;
    }
    if (change->has_g2) {
        s_state.g2 = change->value.g2;
    }
    if (change->has_b2) {
        s_state.b2 = change->value.b2;
    }
    if (change->has_speed) {
        s_state.speed = change->value.speed;
    }
    if (change->has_fade) {
        s_state.fade = change->value.fade;
    }
    fx_retime_locked(&before);
    const esp_err_t err = render_locked();
    const light_state_t now = s_state;
    xSemaphoreGive(s_lock);
    if (result != NULL) {
        *result = now;
    }
    notify_fx();
    notify_save();
    notify_listeners(&now);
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

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_overlay == OVERLAY_PAIR) {
        xSemaphoreGive(s_lock);
        ESP_LOGW(TAG, "matrix test refused: pairing pattern shown");
        return ESP_ERR_INVALID_STATE;
    }
    s_ov_states[0] = *left;
    s_ov_states[1] = *right;
    s_ov_groups = 2;
    const esp_err_t err = overlay_start_locked(OVERLAY_TEST, ms);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "two halves for %" PRIu32 " ms", ms);
    return err;
}

esp_err_t light_show_pair_pattern(uint8_t a, uint8_t b, uint32_t ms)
{
    ESP_RETURN_ON_FALSE(a < PAIR_PATTERNS && b < PAIR_PATTERNS && ms > 0, ESP_ERR_INVALID_ARG, TAG, "args");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");

    xSemaphoreTake(s_lock, portMAX_DELAY);
    /* one group per colour, pure channels: R, G, B, and the W channel alone for white */
    memset(s_ov_states, 0, sizeof(s_ov_states));
    for (uint8_t g = 0; g < PAIR_COLORS; g++) {
        s_ov_states[g].on = true;
        s_ov_states[g].brightness = PAIR_BRIGHTNESS;
    }
    s_ov_states[PAIR_COLOR_R].r = 255;
    s_ov_states[PAIR_COLOR_G].g = 255;
    s_ov_states[PAIR_COLOR_B].b = 255;
    s_ov_states[PAIR_COLOR_W].w = 255;
    /* s_ov_states[OVERLAY_GROUP_OFF] stays zero: off */
    s_ov_groups = OVERLAY_GROUPS_MAX;
    s_pair_a = a;
    s_pair_b = b;
    const esp_err_t err = overlay_start_locked(OVERLAY_PAIR, ms);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "pairing pattern for %" PRIu32 " ms", ms); /* the patterns are not logged */
    return err;
}

void light_end_pair_pattern(void)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_overlay != OVERLAY_PAIR) {
        xSemaphoreGive(s_lock);
        return;
    }
    esp_timer_stop(s_overlay_timer);
    s_overlay = OVERLAY_NONE;
    const esp_err_t err = render_locked();
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restore after pairing pattern: %s", esp_err_to_name(err));
    }
}

esp_err_t light_add_listener(light_listener_t cb)
{
    ESP_RETURN_ON_FALSE(cb != NULL, ESP_ERR_INVALID_ARG, TAG, "cb NULL");
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_n_listeners >= LISTENERS_MAX) {
        err = ESP_ERR_NO_MEM;
    } else {
        s_listeners[s_n_listeners++] = cb;
    }
    xSemaphoreGive(s_lock);
    return err;
}
