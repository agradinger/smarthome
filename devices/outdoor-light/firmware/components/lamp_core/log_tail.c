#include "lamp_log_tail.h"

#include <stdint.h>
#include <string.h>

/* Length of the well-formed UTF-8 sequence at p (1..4), 0 if the byte there does not start one. */
static size_t utf8_seq(const uint8_t *p, size_t avail)
{
    const uint8_t c = p[0];
    size_t n;
    uint8_t lo = 0x80u;
    uint8_t hi = 0xbfu;
    if (c < 0x80u) {
        return 1;
    } else if (c >= 0xc2u && c <= 0xdfu) {
        n = 2;
    } else if (c >= 0xe0u && c <= 0xefu) {
        n = 3;
        if (c == 0xe0u) {
            lo = 0xa0u; /* no overlong forms */
        } else if (c == 0xedu) {
            hi = 0x9fu; /* no surrogates */
        }
    } else if (c >= 0xf0u && c <= 0xf4u) {
        n = 4;
        if (c == 0xf0u) {
            lo = 0x90u;
        } else if (c == 0xf4u) {
            hi = 0x8fu; /* nothing above U+10FFFF */
        }
    } else {
        return 0;
    }
    if (avail < n || p[1] < lo || p[1] > hi) {
        return 0;
    }
    for (size_t i = 2; i < n; i++) {
        if (p[i] < 0x80u || p[i] > 0xbfu) {
            return 0;
        }
    }
    return n;
}

size_t log_tail_json_len(const char *text, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; text != NULL && i < len; i++) {
        const char ch = text[i];
        n += (ch == '\n' || ch == '"' || ch == '\\') ? 2u : 1u;
    }
    return n;
}

size_t log_tail(const char *log, size_t len, size_t max_raw, size_t json_budget, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return 0;
    }
    out[0] = '\0';
    if (log == NULL || len == 0) {
        return 0;
    }
    size_t keep = max_raw < out_size - 1 ? max_raw : out_size - 1;
    if (keep > len) {
        keep = len;
    }
    size_t start = len - keep;
    if (start > 0 && log[start - 1] != '\n') {
        /* start inside a line: begin with the next one */
        while (start < len && log[start] != '\n') {
            start++;
        }
        start = start < len ? start + 1 : len;
    }

    /* copy byte for byte: well-formed sequences stay, everything else unsafe becomes '?' */
    const uint8_t *src = (const uint8_t *)log + start;
    const size_t avail = len - start;
    size_t n = 0;
    while (n < avail) {
        const uint8_t c = src[n];
        if (c == '\n') {
            out[n++] = '\n';
            continue;
        }
        if (c < 0x20u || c == 0x7fu) {
            out[n++] = '?';
            continue;
        }
        const size_t seq = utf8_seq(src + n, avail - n);
        if (seq == 0) {
            out[n++] = '?';
            continue;
        }
        memcpy(out + n, src + n, seq);
        n += seq;
    }

    /* too long as JSON: drop whole lines from the front (cuts never split a UTF-8 sequence) */
    size_t from = 0;
    size_t json = log_tail_json_len(out, n);
    while (json > json_budget && from < n) {
        size_t next = from;
        while (next < n && out[next] != '\n') {
            next++;
        }
        next = next < n ? next + 1 : n;
        json -= log_tail_json_len(out + from, next - from);
        from = next;
    }
    if (from > 0) {
        memmove(out, out + from, n - from);
        n -= from;
    }
    out[n] = '\0';
    return n;
}
