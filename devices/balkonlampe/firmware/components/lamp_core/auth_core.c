#include "lamp_auth.h"

#include <string.h>

#define SESS_BLOB_VERSION 1
#define SESS_RECORD_LEN (AUTH_HASH_LEN + 1 + 8)

bool auth_password_valid(const char *pw)
{
    if (pw == NULL) {
        return false;
    }
    size_t n = 0;
    while (n <= AUTH_PW_MAX && pw[n] != '\0') {
        n++;
    }
    return n >= 1 && n <= AUTH_PW_MAX;
}

bool auth_ct_equal(const void *a, const void *b, size_t n)
{
    const volatile uint8_t *x = (const volatile uint8_t *)a;
    const volatile uint8_t *y = (const volatile uint8_t *)b;
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(x[i] ^ y[i]);
    }
    return diff == 0;
}

/* ---------------------------------------------------------------- base64url */

static const char B64URL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

size_t auth_b64url_encode(const uint8_t *in, size_t len, char *out, size_t out_size)
{
    const size_t need = (len / 3) * 4 + (len % 3 == 0 ? 0 : len % 3 + 1);
    if (out == NULL || (in == NULL && len > 0) || out_size < need + 1) {
        if (out != NULL && out_size > 0) {
            out[0] = '\0';
        }
        return 0;
    }
    size_t o = 0;
    size_t i = 0;
    for (; i + 3 <= len; i += 3) {
        const uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = B64URL[(v >> 18) & 63];
        out[o++] = B64URL[(v >> 12) & 63];
        out[o++] = B64URL[(v >> 6) & 63];
        out[o++] = B64URL[v & 63];
    }
    if (len - i == 1) {
        const uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = B64URL[(v >> 18) & 63];
        out[o++] = B64URL[(v >> 12) & 63];
    } else if (len - i == 2) {
        const uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = B64URL[(v >> 18) & 63];
        out[o++] = B64URL[(v >> 12) & 63];
        out[o++] = B64URL[(v >> 6) & 63];
    }
    out[o] = '\0';
    return o;
}

static int b64url_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '-') {
        return 62;
    }
    if (c == '_') {
        return 63;
    }
    return -1;
}

bool auth_b64url_decode(const char *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len)
{
    if (in == NULL || out == NULL || out_len == NULL || in_len % 4 == 1) {
        return false;
    }
    const size_t need = (in_len / 4) * 3 + (in_len % 4 == 0 ? 0 : in_len % 4 - 1);
    if (need > out_size) {
        return false;
    }
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < in_len; i++) {
        const int v = b64url_value(in[i]);
        if (v < 0) {
            return false;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    /* leftover bits of the last character must be zero (canonical encoding) */
    if ((acc & ((1u << bits) - 1)) != 0) {
        return false;
    }
    *out_len = o;
    return true;
}

/* ---------------------------------------------------------------- cookie */

bool auth_cookie_get(const char *header, const char *name, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    if (header == NULL || name == NULL || name[0] == '\0') {
        return false;
    }
    const size_t name_len = strlen(name);
    const char *p = header;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ';') {
            p++;
        }
        const char *pair = p;
        while (*p != '\0' && *p != ';') {
            p++;
        }
        const size_t pair_len = (size_t)(p - pair);
        if (pair_len > name_len && strncmp(pair, name, name_len) == 0 && pair[name_len] == '=') {
            const char *val = pair + name_len + 1;
            size_t val_len = pair_len - name_len - 1;
            while (val_len > 0 && (val[val_len - 1] == ' ' || val[val_len - 1] == '\t')) {
                val_len--;
            }
            if (val_len >= out_size) {
                return false;
            }
            memcpy(out, val, val_len);
            out[val_len] = '\0';
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------- lock */

uint32_t auth_lock_remaining_s(const auth_lock_t *lock, int64_t now_ms)
{
    if (lock == NULL || now_ms >= lock->until_ms) {
        return 0;
    }
    return (uint32_t)((lock->until_ms - now_ms + 999) / 1000);
}

uint32_t auth_lock_duration_s(uint16_t fails)
{
    if (fails <= AUTH_LOCK_FREE_FAILS) {
        return 0;
    }
    uint32_t secs = AUTH_LOCK_BASE_S;
    for (uint16_t i = AUTH_LOCK_FREE_FAILS + 1; i < fails && secs < AUTH_LOCK_MAX_S; i++) {
        secs *= 2;
    }
    return secs > AUTH_LOCK_MAX_S ? AUTH_LOCK_MAX_S : secs;
}

uint32_t auth_lock_fail(auth_lock_t *lock, int64_t now_ms)
{
    if (lock == NULL) {
        return 0;
    }
    if (lock->fails < UINT16_MAX) {
        lock->fails++;
    }
    const uint32_t secs = auth_lock_duration_s(lock->fails);
    if (secs > 0) {
        lock->until_ms = now_ms + (int64_t)secs * 1000;
    }
    return secs;
}

uint32_t auth_lock_restore(auth_lock_t *lock, uint16_t fails, int64_t now_ms)
{
    if (lock == NULL) {
        return 0;
    }
    const uint32_t secs = auth_lock_duration_s(fails);
    if (secs == 0) {
        auth_lock_reset(lock);
        return 0;
    }
    lock->fails = fails;
    lock->until_ms = now_ms + (int64_t)secs * 1000;
    return secs;
}

void auth_lock_reset(auth_lock_t *lock)
{
    if (lock != NULL) {
        lock->fails = 0;
        lock->until_ms = 0;
    }
}

/* ---------------------------------------------------------------- sessions */

void auth_sess_init(auth_sess_table_t *t)
{
    if (t != NULL) {
        memset(t, 0, sizeof(*t));
    }
}

static void sess_remove_at(auth_sess_table_t *t, size_t i)
{
    memmove(&t->items[i], &t->items[i + 1], (t->count - i - 1) * sizeof(t->items[0]));
    t->count--;
    memset(&t->items[t->count], 0, sizeof(t->items[0]));
}

bool auth_sess_add(auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN], uint8_t role, int64_t now,
                   bool time_valid)
{
    if (t == NULL || token_hash == NULL || role > AUTH_ROLE_USER || t->count > AUTH_SESS_MAX) {
        return false;
    }
    if (t->count == AUTH_SESS_MAX) {
        sess_remove_at(t, 0); /* oldest first */
    }
    auth_sess_t *s = &t->items[t->count++];
    memcpy(s->token_hash, token_hash, AUTH_HASH_LEN);
    s->role = role;
    s->expires = time_valid ? now + AUTH_SESS_TTL_S : 0;
    return true;
}

int auth_sess_find(const auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN], int64_t now,
                   bool time_valid)
{
    if (t == NULL || token_hash == NULL) {
        return -1;
    }
    int found = -1;
    for (size_t i = 0; i < t->count && i < AUTH_SESS_MAX; i++) {
        /* every entry is compared, so the time does not depend on the position */
        if (auth_ct_equal(t->items[i].token_hash, token_hash, AUTH_HASH_LEN) && found < 0) {
            found = (int)i;
        }
    }
    if (found >= 0 && time_valid && t->items[found].expires != 0 && now >= t->items[found].expires) {
        return -1;
    }
    return found;
}

bool auth_sess_remove_hash(auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN])
{
    if (t == NULL || token_hash == NULL) {
        return false;
    }
    for (size_t i = 0; i < t->count; i++) {
        if (auth_ct_equal(t->items[i].token_hash, token_hash, AUTH_HASH_LEN)) {
            sess_remove_at(t, i);
            return true;
        }
    }
    return false;
}

size_t auth_sess_remove_role(auth_sess_table_t *t, uint8_t role)
{
    if (t == NULL) {
        return 0;
    }
    size_t removed = 0;
    size_t i = 0;
    while (i < t->count) {
        if (t->items[i].role == role) {
            sess_remove_at(t, i);
            removed++;
        } else {
            i++;
        }
    }
    return removed;
}

bool auth_sess_fix_time(auth_sess_table_t *t, int64_t now)
{
    if (t == NULL) {
        return false;
    }
    bool changed = false;
    size_t i = 0;
    while (i < t->count) {
        if (t->items[i].expires == 0) {
            t->items[i].expires = now + AUTH_SESS_TTL_S;
            changed = true;
        }
        if (now >= t->items[i].expires) {
            sess_remove_at(t, i);
            changed = true;
        } else {
            i++;
        }
    }
    return changed;
}

size_t auth_sess_encode(const auth_sess_table_t *t, uint8_t *buf, size_t size)
{
    if (t == NULL || buf == NULL || t->count > AUTH_SESS_MAX) {
        return 0;
    }
    const size_t len = 2 + (size_t)t->count * SESS_RECORD_LEN;
    if (size < len) {
        return 0;
    }
    size_t o = 0;
    buf[o++] = SESS_BLOB_VERSION;
    buf[o++] = t->count;
    for (size_t i = 0; i < t->count; i++) {
        const auth_sess_t *s = &t->items[i];
        memcpy(buf + o, s->token_hash, AUTH_HASH_LEN);
        o += AUTH_HASH_LEN;
        buf[o++] = s->role;
        const uint64_t e = (uint64_t)s->expires;
        for (int b = 0; b < 8; b++) {
            buf[o++] = (uint8_t)(e >> (8 * b));
        }
    }
    return o;
}

bool auth_sess_decode(const uint8_t *buf, size_t len, auth_sess_table_t *t)
{
    if (buf == NULL || t == NULL || len < 2 || buf[0] != SESS_BLOB_VERSION || buf[1] > AUTH_SESS_MAX ||
        len != 2 + (size_t)buf[1] * SESS_RECORD_LEN) {
        return false;
    }
    auth_sess_table_t tmp;
    auth_sess_init(&tmp);
    size_t o = 2;
    for (size_t i = 0; i < buf[1]; i++) {
        auth_sess_t *s = &tmp.items[i];
        memcpy(s->token_hash, buf + o, AUTH_HASH_LEN);
        o += AUTH_HASH_LEN;
        s->role = buf[o++];
        if (s->role > AUTH_ROLE_USER) {
            return false;
        }
        uint64_t e = 0;
        for (int b = 0; b < 8; b++) {
            e |= (uint64_t)buf[o++] << (8 * b);
        }
        s->expires = (int64_t)e;
        if (s->expires < 0) {
            return false;
        }
    }
    tmp.count = buf[1];
    *t = tmp;
    return true;
}
