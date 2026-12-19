/*
 * Log in RAM for the web page (GET /api/log, admin only): the light is built in, so there is no serial console.
 *
 * Every ESP_LOGx line also goes to a ring buffer of WEBLOG_SIZE bytes in PSRAM; the console output stays as
 * before. Writing never blocks: if another task holds the buffer, the line is only counted as dropped. Lines
 * from interrupts or before the scheduler runs are not kept. The buffer is lost on every restart.
 * Nothing secret may be logged anywhere (keys, passwords, tokens, plaintext of sealed messages).
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEBLOG_SIZE (16 * 1024)

/** Allocate the buffer and hook into esp_log. Call first in app_main(). Without PSRAM the log stays off. */
esp_err_t weblog_init(void);

/**
 * Copy the log, oldest line first, NUL-terminated. When the ring has wrapped, the first partial line is left out.
 * @param dropped  out: lines not kept because the buffer was busy (may be NULL)
 * @return characters written (without the NUL)
 */
size_t weblog_copy(char *out, size_t size, uint32_t *dropped);

#ifdef __cplusplus
}
#endif
