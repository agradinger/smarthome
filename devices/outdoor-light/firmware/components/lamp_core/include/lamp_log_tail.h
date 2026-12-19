/*
 * The end of the RAM log for a size-limited reply (app: diag.log). Pure C.
 *
 * The text starts at a line start, keeps '\n', turns every other control character (U+0000..U+001F, DEL) and every
 * byte that is not part of well-formed UTF-8 into '?', and drops whole lines from the front until the text, written
 * as a JSON string, fits the budget. So the reply is always valid UTF-8 (the app decodes strictly) and never longer
 * than a message may be.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Length of text as the body of a JSON string the way cJSON writes it after log_tail(): '\n', '"' and '\\' take
 * two bytes, every other byte one.
 */
size_t log_tail_json_len(const char *text, size_t len);

/**
 * Copy the end of a log.
 * @param log          log text, oldest first (need not be NUL-terminated; may be NULL if len is 0)
 * @param len          its length in bytes
 * @param max_raw      at most this many bytes of the log's end are used
 * @param json_budget  the result's log_tail_json_len() is at most this
 * @param out          receives the text, NUL-terminated
 * @param out_size     size of out (at least 1); at most out_size - 1 bytes are used
 * @return bytes written without the NUL (0 if nothing fits or out is NULL)
 */
size_t log_tail(const char *log, size_t len, size_t max_raw, size_t json_budget, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
