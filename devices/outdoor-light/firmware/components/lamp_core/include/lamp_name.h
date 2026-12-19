/*
 * Lamp name and host name (slug), pure C.
 *
 * The name is shown to the user ("Front Door"), the slug is the DHCP/mDNS host name ("front-door",
 * reachable as front-door through the router's DNS and as front-door.local through mDNS).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum name length in bytes (UTF-8). */
#define NAME_MAX_LEN 32
/** Buffer size for a slug including the terminating NUL (a slug is never longer than the name). */
#define NAME_SLUG_SIZE (NAME_MAX_LEN + 1)

/**
 * Check a lamp name: 1..32 bytes of well-formed UTF-8 without control characters
 * (U+0000..U+001F, U+007F..U+009F). NULL is invalid.
 */
bool name_valid(const char *name);

/**
 * Check a text for JSON and display: 1..max_len bytes of well-formed UTF-8 (no overlong forms, surrogates, code
 * points above U+10FFFF or truncated sequences) without control characters (U+0000..U+001F, U+007F..U+009F).
 * NULL is invalid. Used for the lamp name and for scanned Wi-Fi names (raw bytes from the air).
 */
bool text_valid(const char *text, size_t max_len);

/**
 * Build the host name from a name: ASCII letters in lower case and digits are kept, ä/ö/ü/ß become
 * ae/oe/ue/ss, every other run of characters becomes one '-'. Leading and trailing '-' are removed.
 * If nothing is left (or name is NULL), the fallback is copied instead.
 *
 * @param name      lamp name (should be valid, any string is handled safely)
 * @param fallback  slug used if the name gives an empty slug (must not be NULL)
 * @param out       output buffer
 * @param out_size  size of out, at least 1; NAME_SLUG_SIZE always fits a valid name
 */
void name_slug(const char *name, const char *fallback, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
