#include "lamp_name.h"

#include <stdint.h>
#include <string.h>

/* Length of a well-formed UTF-8 sequence at s (at most max bytes available) and its code point,
 * 0 if malformed (overlong, surrogate, above U+10FFFF, truncated). */
static size_t utf8_seq(const unsigned char *s, size_t max, uint32_t *cp)
{
    const unsigned char c = s[0];
    size_t len;
    uint32_t v;
    uint32_t min;
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        len = 2;
        v = c & 0x1Fu;
        min = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        len = 3;
        v = c & 0x0Fu;
        min = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        len = 4;
        v = c & 0x07u;
        min = 0x10000;
    } else {
        return 0;
    }
    if (len > max) {
        return 0;
    }
    for (size_t i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return 0;
        }
        v = (v << 6) | (s[i] & 0x3Fu);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
        return 0;
    }
    *cp = v;
    return len;
}

bool name_valid(const char *name)
{
    return text_valid(name, NAME_MAX_LEN);
}

bool text_valid(const char *text, size_t max_len)
{
    if (text == NULL) {
        return false;
    }
    const size_t len = strlen(text);
    if (len < 1 || len > max_len) {
        return false;
    }
    const unsigned char *s = (const unsigned char *)text;
    size_t i = 0;
    while (i < len) {
        uint32_t cp = 0;
        const size_t n = utf8_seq(s + i, len - i, &cp);
        if (n == 0 || cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) {
            return false;
        }
        i += n;
    }
    return true;
}

/* Replacement for the German special letters (lower and upper case), NULL for any other code point. */
static const char *umlaut(uint32_t cp)
{
    switch (cp) {
    case 0xE4: /* ä */
    case 0xC4: /* Ä */
        return "ae";
    case 0xF6: /* ö */
    case 0xD6: /* Ö */
        return "oe";
    case 0xFC: /* ü */
    case 0xDC: /* Ü */
        return "ue";
    case 0xDF:   /* ß */
    case 0x1E9E: /* ẞ */
        return "ss";
    default:
        return NULL;
    }
}

void name_slug(const char *name, const char *fallback, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return;
    }
    size_t o = 0;
    bool dash = false; /* a separator is pending */
    if (name != NULL) {
        const unsigned char *s = (const unsigned char *)name;
        const size_t len = strlen(name);
        size_t i = 0;
        while (i < len && o + 1 < out_size) {
            uint32_t cp = 0;
            size_t n = utf8_seq(s + i, len - i, &cp);
            if (n == 0) {
                n = 1; /* malformed byte: treat as a separator */
                cp = '-';
            }
            i += n;

            char buf[3] = { 0 };
            if (cp >= 'A' && cp <= 'Z') {
                buf[0] = (char)(cp - 'A' + 'a');
            } else if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9')) {
                buf[0] = (char)cp;
            } else {
                const char *u = umlaut(cp);
                if (u == NULL) {
                    dash = o > 0; /* no leading '-' */
                    continue;
                }
                memcpy(buf, u, 2);
            }
            const size_t add = strlen(buf) + (dash ? 1 : 0);
            if (o + add + 1 > out_size) {
                break;
            }
            if (dash) {
                out[o++] = '-';
                dash = false;
            }
            memcpy(out + o, buf, strlen(buf));
            o += strlen(buf);
        }
    }
    out[o] = '\0'; /* a pending '-' is never written, so there is no trailing '-' */
    if (o == 0 && fallback != NULL) {
        const size_t fl = strlen(fallback);
        const size_t n = fl < out_size - 1 ? fl : out_size - 1;
        memcpy(out, fallback, n);
        out[n] = '\0';
    }
}
