/*
 * GET /api/events: Server-Sent Events with the light's state for the page.
 *
 *   event: state            at most every 100 ms after a change, data = state object plus "id"
 *   event: settings         after a settings change (ops_notify()), data = {"ids":[...]} only (OPS_EV_* names)
 *   : ka                    comment every 20 s, so dead sockets are found
 *
 * The request is taken over with httpd_req_async_handler_begin(); one task (web_sse) sends to all streams.
 * At most SSE_MAX streams; the session token is checked before every send and the stream closes when it is
 * no longer valid (logout, password change, expiry). Closing runs in the httpd task (httpd_queue_work).
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "auth.h"
#include "cmd.h"
#include "hub.h"
#include "light.h"
#include "ops.h"
#include "web_internal.h"

#define SSE_MAX 2
#define SSE_EVENT_MIN_MS 100
#define SSE_KEEPALIVE_MS (20 * 1000)
#define SSE_TASK_STACK 6144
#define SSE_TASK_PRIO 4
#define SSE_HELLO "retry: 3000\n\n"
#define SSE_KA ": ka\n\n"

static const char *TAG = "web_sse";

typedef struct {
    bool used;   /* slot taken (also while the handler sets it up) */
    bool active; /* owned by the sse task */
    httpd_req_t *req; /* async copy */
    char token[AUTH_TOKEN_STR_SIZE];
    int64_t last_send_ms;
} stream_t;

static stream_t s_streams[SSE_MAX];
static SemaphoreHandle_t s_lock; /* guards used/active; the rest belongs to the slot's owner */
static TaskHandle_t s_task;
static atomic_bool s_dirty;
static atomic_uint s_settings_ids; /* settings that changed (OPS_EV_*) */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* httpd task: finish the async request and close its socket (the client reconnects on its own). */
static void close_work(void *arg)
{
    httpd_req_t *req = arg;
    httpd_handle_t hd = req->handle;
    const int fd = httpd_req_to_sockfd(req);
    httpd_req_async_handler_complete(req);
    if (fd >= 0) {
        httpd_sess_trigger_close(hd, fd);
    }
}

/* Owner of the slot: hand the socket back and free the slot. */
static void stream_close(stream_t *st, const char *why)
{
    httpd_req_t *req = st->req;
    httpd_handle_t hd = req->handle;
    web_wipe(st->token, sizeof(st->token));
    st->req = NULL;
    if (httpd_queue_work(hd, close_work, req) != ESP_OK) {
        close_work(req); /* the work queue is full: do it here */
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    st->active = false;
    st->used = false;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "stream closed (%s)", why);
}

/* "event: state" with the current state; NULL without memory. Caller frees with free(). */
static char *state_event(size_t *len)
{
    const light_state_t s = light_get();
    cJSON *o = cmd_state_json(&s);
    if (o == NULL) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "id", hub_id());
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (json == NULL) {
        return NULL;
    }
    const size_t size = strlen(json) + 24;
    char *buf = malloc(size);
    if (buf != NULL) {
        const int n = snprintf(buf, size, "event: state\ndata: %s\n\n", json);
        *len = n > 0 ? (size_t)n : 0;
    }
    cJSON_free(json);
    return buf;
}

/* "event: settings" with the ids only; NULL without memory. Caller frees with free(). */
static char *settings_event(uint32_t ids, size_t *len)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *arr = ops_event_ids_json(ids);
    if (o == NULL || arr == NULL) {
        cJSON_Delete(o);
        cJSON_Delete(arr);
        return NULL;
    }
    cJSON_AddItemToObject(o, "ids", arr);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (json == NULL) {
        return NULL;
    }
    const size_t size = strlen(json) + 28;
    char *buf = malloc(size);
    if (buf != NULL) {
        const int n = snprintf(buf, size, "event: settings\ndata: %s\n\n", json);
        *len = n > 0 ? (size_t)n : 0;
    }
    cJSON_free(json);
    return buf;
}

/* Send one chunk if the session is still valid. @return false if the stream must close */
static bool stream_send(stream_t *st, const char *data, size_t len, const char **why)
{
    if (!auth_check(st->token, NULL)) {
        *why = "session ended";
        return false;
    }
    if (httpd_resp_send_chunk(st->req, data, (ssize_t)len) != ESP_OK) {
        *why = "send failed";
        return false;
    }
    st->last_send_ms = now_ms();
    return true;
}

static void sse_task(void *arg)
{
    (void)arg;
    int64_t last_event_ms = -SSE_EVENT_MIN_MS;
    for (;;) {
        /* sleep until a change (notification), the next event slot or the next keep-alive */
        int64_t wait_ms = SSE_KEEPALIVE_MS;
        const int64_t now = now_ms();
        stream_t *mine[SSE_MAX];
        size_t n = 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < SSE_MAX; i++) {
            if (s_streams[i].active) {
                mine[n++] = &s_streams[i];
            }
        }
        xSemaphoreGive(s_lock);
        for (size_t i = 0; i < n; i++) {
            const int64_t due = mine[i]->last_send_ms + SSE_KEEPALIVE_MS - now;
            wait_ms = due < wait_ms ? due : wait_ms;
        }
        if (atomic_load(&s_dirty)) {
            const int64_t due = last_event_ms + SSE_EVENT_MIN_MS - now;
            wait_ms = due < wait_ms ? due : wait_ms;
        }
        if (atomic_load(&s_settings_ids) != 0) {
            wait_ms = 0; /* rare: no throttle */
        }
        if (wait_ms > 0) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((uint32_t)wait_ms) + 1);
        }

        /* the list may have grown meanwhile */
        n = 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        for (int i = 0; i < SSE_MAX; i++) {
            if (s_streams[i].active) {
                mine[n++] = &s_streams[i];
            }
        }
        xSemaphoreGive(s_lock);

        char *event = NULL;
        size_t event_len = 0;
        if (atomic_load(&s_dirty) && now_ms() - last_event_ms >= SSE_EVENT_MIN_MS) {
            atomic_store(&s_dirty, false);
            last_event_ms = now_ms();
            if (n > 0) {
                event = state_event(&event_len);
            }
        }
        char *settings = NULL;
        size_t settings_len = 0;
        const uint32_t ids = atomic_exchange(&s_settings_ids, 0u);
        if (ids != 0 && n > 0) {
            settings = settings_event(ids, &settings_len);
        }
        for (size_t i = 0; i < n; i++) {
            stream_t *st = mine[i];
            const char *why = NULL;
            bool ok = true;
            if (event != NULL) {
                ok = stream_send(st, event, event_len, &why);
            }
            if (ok && settings != NULL) {
                ok = stream_send(st, settings, settings_len, &why); /* token checked first, as for every send */
            }
            if (ok && now_ms() - st->last_send_ms >= SSE_KEEPALIVE_MS) {
                ok = stream_send(st, SSE_KA, strlen(SSE_KA), &why);
            }
            if (!ok) {
                stream_close(st, why);
            }
        }
        free(event);
        free(settings);
    }
}

/* light listener (any task): only marks and wakes. */
static void on_light_change(const light_state_t *state)
{
    (void)state;
    atomic_store(&s_dirty, true);
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

/* ops listener (any task): only marks and wakes. */
static void on_settings_change(uint32_t ids)
{
    atomic_fetch_or(&s_settings_ids, ids);
    if (s_task != NULL) {
        xTaskNotifyGive(s_task);
    }
}

esp_err_t web_sse_init(void)
{
    if (s_lock != NULL) {
        return ESP_OK; /* HTTPS was started again */
    }
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "lock");
    ESP_RETURN_ON_FALSE(xTaskCreate(sse_task, "web_sse", SSE_TASK_STACK, NULL, SSE_TASK_PRIO, &s_task) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    if (light_add_listener(on_light_change) != ESP_OK) {
        ESP_LOGW(TAG, "no light listener: the page falls back to polling"); /* streams still send keep-alives */
    }
    if (ops_add_listener(on_settings_change) != ESP_OK) {
        ESP_LOGW(TAG, "no settings listener: the page gets no settings events");
    }
    return ESP_OK;
}

esp_err_t web_sse_begin(httpd_req_t *req, const char *token)
{
    if (s_lock == NULL || s_task == NULL) {
        return web_send_error(req, "503 Service Unavailable", "Live updates are not available");
    }
    stream_t *st = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SSE_MAX; i++) {
        if (!s_streams[i].used) {
            st = &s_streams[i];
            st->used = true;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    if (st == NULL) {
        httpd_resp_set_hdr(req, "Retry-After", "30");
        return web_send_error(req, "503 Service Unavailable", "Too many live connections");
    }

    httpd_resp_set_type(req, "text/event-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    web_security_headers(req);
    httpd_req_t *copy = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &copy);
    if (err != ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        st->used = false;
        xSemaphoreGive(s_lock);
        ESP_LOGE(TAG, "async begin: %s", esp_err_to_name(err));
        return web_send_error(req, HTTPD_500, "Not enough memory. Please try again");
    }
    strlcpy(st->token, token, sizeof(st->token));
    st->req = copy;

    /* headers and the first state right away (httpd task); then the sse task owns the stream */
    size_t len = 0;
    char *event = state_event(&len);
    err = httpd_resp_send_chunk(copy, SSE_HELLO, (ssize_t)strlen(SSE_HELLO));
    if (err == ESP_OK && event != NULL) {
        err = httpd_resp_send_chunk(copy, event, (ssize_t)len);
    }
    free(event);
    if (err != ESP_OK) {
        web_wipe(st->token, sizeof(st->token));
        st->req = NULL;
        httpd_req_async_handler_complete(copy);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        st->used = false;
        xSemaphoreGive(s_lock);
        return ESP_FAIL; /* httpd closes the socket */
    }
    st->last_send_ms = now_ms();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    st->active = true;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
    ESP_LOGI(TAG, "stream opened");
    return ESP_OK;
}
