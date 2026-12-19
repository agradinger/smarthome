#include "weblog.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define LINE_MAX_LEN 256 /* longer lines are cut */

static vprintf_like_t s_orig;
static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t s_lock; /* guards everything below; writers never wait for it */
static char *s_ring;             /* WEBLOG_SIZE bytes, PSRAM */
static size_t s_head;            /* next write position */
static bool s_wrapped;
static bool s_in_esc;            /* inside an ANSI colour sequence */
static char s_line[LINE_MAX_LEN];
static atomic_uint s_dropped;

/* Caller holds s_lock. Append without ANSI colour sequences. */
static void append_locked(const char *text, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        const char ch = text[i];
        if (s_in_esc) {
            s_in_esc = !((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'));
            continue;
        }
        if (ch == '\033') {
            s_in_esc = true;
            continue;
        }
        s_ring[s_head++] = ch;
        if (s_head == WEBLOG_SIZE) {
            s_head = 0;
            s_wrapped = true;
        }
    }
}

static int log_hook(const char *fmt, va_list ap)
{
    if (s_ring != NULL && !xPortInIsrContext() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        if (xSemaphoreTake(s_lock, 0) == pdTRUE) {
            va_list copy;
            va_copy(copy, ap);
            const int n = vsnprintf(s_line, sizeof(s_line), fmt, copy);
            va_end(copy);
            if (n > 0) {
                append_locked(s_line, (size_t)n < sizeof(s_line) ? (size_t)n : sizeof(s_line) - 1);
                if ((size_t)n >= sizeof(s_line)) {
                    append_locked("...\n", 4);
                }
            }
            xSemaphoreGive(s_lock);
        } else {
            atomic_fetch_add(&s_dropped, 1u);
        }
    }
    return s_orig != NULL ? s_orig(fmt, ap) : vprintf(fmt, ap);
}

esp_err_t weblog_init(void)
{
    if (s_ring != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    char *ring = heap_caps_malloc(WEBLOG_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ring == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_ring = ring;
    s_orig = esp_log_set_vprintf(log_hook);
    return ESP_OK;
}

size_t weblog_copy(char *out, size_t size, uint32_t *dropped)
{
    if (dropped != NULL) {
        *dropped = atomic_load(&s_dropped);
    }
    if (out == NULL || size == 0) {
        return 0;
    }
    out[0] = '\0';
    if (s_ring == NULL) {
        return 0;
    }
    size_t n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_wrapped) {
        /* oldest part from head to the end, then the start; skip the first partial line */
        size_t start = s_head;
        while (start < WEBLOG_SIZE && s_ring[start] != '\n') {
            start++;
        }
        if (start < WEBLOG_SIZE) {
            start++;
        }
        const size_t a = WEBLOG_SIZE - start;
        const size_t ca = a < size - 1 ? a : size - 1;
        memcpy(out, s_ring + start, ca);
        n = ca;
        const size_t cb = s_head < size - 1 - n ? s_head : size - 1 - n;
        memcpy(out + n, s_ring, cb);
        n += cb;
    } else {
        n = s_head < size - 1 ? s_head : size - 1;
        memcpy(out, s_ring, n);
    }
    xSemaphoreGive(s_lock);
    out[n] = '\0';
    return n;
}
