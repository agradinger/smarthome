#include "lamp_hub.h"

#include <string.h>

#define FLAG_ADMIN 0x01
#define FLAG_USER 0x02

static bool hash_ok(const auth_hash_t *h)
{
    return h->alg == AUTH_ALG_PBKDF2_SHA256 && h->iter > 0 && h->iter <= AUTH_ITER_MAX;
}

static size_t put_hash(uint8_t *p, const auth_hash_t *h)
{
    size_t o = 0;
    p[o++] = h->alg;
    for (int b = 0; b < 4; b++) {
        p[o++] = (uint8_t)(h->iter >> (8 * b));
    }
    memcpy(p + o, h->salt, AUTH_SALT_LEN);
    o += AUTH_SALT_LEN;
    memcpy(p + o, h->hash, AUTH_HASH_LEN);
    o += AUTH_HASH_LEN;
    return o;
}

static size_t get_hash(const uint8_t *p, auth_hash_t *h)
{
    size_t o = 0;
    h->alg = p[o++];
    h->iter = 0;
    for (int b = 0; b < 4; b++) {
        h->iter |= (uint32_t)p[o++] << (8 * b);
    }
    memcpy(h->salt, p + o, AUTH_SALT_LEN);
    o += AUTH_SALT_LEN;
    memcpy(h->hash, p + o, AUTH_HASH_LEN);
    o += AUTH_HASH_LEN;
    return o;
}

size_t hub_data_encode(const hub_data_t *d, uint8_t *buf, size_t size)
{
    if (d == NULL || buf == NULL || (d->has_user && !d->has_admin) || (d->has_admin && !hash_ok(&d->admin)) ||
        (d->has_user && !hash_ok(&d->user))) {
        return 0;
    }
    const size_t len = 2 + (d->has_admin ? HUB_HASH_RECORD_LEN : 0) + (d->has_user ? HUB_HASH_RECORD_LEN : 0);
    if (size < len) {
        return 0;
    }
    size_t o = 0;
    buf[o++] = HUB_SCHEMA;
    buf[o++] = (uint8_t)((d->has_admin ? FLAG_ADMIN : 0) | (d->has_user ? FLAG_USER : 0));
    if (d->has_admin) {
        o += put_hash(buf + o, &d->admin);
    }
    if (d->has_user) {
        o += put_hash(buf + o, &d->user);
    }
    return o;
}

static bool decode_v1(const uint8_t *buf, size_t len, hub_data_t *out)
{
    if (len < 2) {
        return false;
    }
    const uint8_t flags = buf[1];
    if ((flags & ~(FLAG_ADMIN | FLAG_USER)) != 0 || ((flags & FLAG_USER) && !(flags & FLAG_ADMIN))) {
        return false;
    }
    hub_data_t d;
    memset(&d, 0, sizeof(d));
    d.has_admin = (flags & FLAG_ADMIN) != 0;
    d.has_user = (flags & FLAG_USER) != 0;
    const size_t need = 2 + (d.has_admin ? HUB_HASH_RECORD_LEN : 0) + (d.has_user ? HUB_HASH_RECORD_LEN : 0);
    if (len != need) {
        return false;
    }
    size_t o = 2;
    if (d.has_admin) {
        o += get_hash(buf + o, &d.admin);
        if (!hash_ok(&d.admin)) {
            return false;
        }
    }
    if (d.has_user) {
        o += get_hash(buf + o, &d.user);
        if (!hash_ok(&d.user)) {
            return false;
        }
    }
    *out = d;
    return true;
}

bool hub_data_decode(const uint8_t *buf, size_t len, hub_data_t *d)
{
    if (buf == NULL || d == NULL || len < 1) {
        return false;
    }
    switch (buf[0]) {
    case 1:
        return decode_v1(buf, len, d);
    default:
        return false; /* unknown (newer) schema: never guess */
    }
}
