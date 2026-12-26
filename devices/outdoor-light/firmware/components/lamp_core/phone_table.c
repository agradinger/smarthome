#include "lamp_phone.h"

#include <string.h>

static bool role_valid(uint8_t role)
{
    return role == PHONE_ROLE_ADMIN || role == PHONE_ROLE_USER;
}

void phone_table_clear(phone_table_t *t)
{
    if (t != NULL) {
        memset(t, 0, sizeof(*t));
    }
}

size_t phone_table_encode(const phone_table_t *t, uint8_t *out, size_t out_size)
{
    if (t == NULL || out == NULL || t->count > PHONE_MAX) {
        return 0;
    }
    const size_t len = 2u + (size_t)t->count * PHONE_REC_LEN;
    if (out_size < len) {
        return 0;
    }
    for (uint8_t i = 0; i < t->count; i++) {
        if (!role_valid(t->rec[i].role)) {
            return 0;
        }
    }
    out[0] = PHONE_TABLE_VERSION;
    out[1] = t->count;
    uint8_t *p = out + 2;
    for (uint8_t i = 0; i < t->count; i++) {
        memcpy(p, t->rec[i].id, PHONE_ID_LEN);
        memcpy(p + PHONE_ID_LEN, t->rec[i].key, PHONE_KEY_LEN);
        p[PHONE_ID_LEN + PHONE_KEY_LEN] = t->rec[i].role;
        p += PHONE_REC_LEN;
    }
    return len;
}

bool phone_table_decode(phone_table_t *t, const uint8_t *in, size_t len)
{
    if (t == NULL) {
        return false;
    }
    phone_table_clear(t);
    if (in == NULL || len < 2 || in[0] != PHONE_TABLE_VERSION || in[1] > PHONE_MAX ||
        len != 2u + (size_t)in[1] * PHONE_REC_LEN) {
        return false;
    }
    const uint8_t count = in[1];
    const uint8_t *p = in + 2;
    for (uint8_t i = 0; i < count; i++) {
        phone_rec_t rec;
        memcpy(rec.id, p, PHONE_ID_LEN);
        memcpy(rec.key, p + PHONE_ID_LEN, PHONE_KEY_LEN);
        rec.role = p[PHONE_ID_LEN + PHONE_KEY_LEN];
        const phone_result_t r = phone_table_add(t, &rec);
        memset(&rec, 0, sizeof(rec));
        if (r != PHONE_OK) {
            phone_table_clear(t);
            return false;
        }
        p += PHONE_REC_LEN;
    }
    return true;
}

phone_result_t phone_table_add(phone_table_t *t, const phone_rec_t *rec)
{
    if (t == NULL || rec == NULL || !role_valid(rec->role) || t->count > PHONE_MAX) {
        return PHONE_ERR_INVALID;
    }
    if (phone_table_find(t, rec->id) >= 0) {
        return PHONE_ERR_EXISTS;
    }
    if (t->count == PHONE_MAX) {
        return PHONE_ERR_FULL;
    }
    t->rec[t->count] = *rec;
    t->count++;
    return PHONE_OK;
}

int phone_table_find(const phone_table_t *t, const uint8_t id[PHONE_ID_LEN])
{
    if (t == NULL || id == NULL) {
        return -1;
    }
    for (uint8_t i = 0; i < t->count && i < PHONE_MAX; i++) {
        if (memcmp(t->rec[i].id, id, PHONE_ID_LEN) == 0) {
            return i;
        }
    }
    return -1;
}

bool phone_table_has_admin(const phone_table_t *t)
{
    if (t == NULL) {
        return false;
    }
    for (uint8_t i = 0; i < t->count && i < PHONE_MAX; i++) {
        if (t->rec[i].role == PHONE_ROLE_ADMIN) {
            return true;
        }
    }
    return false;
}

phone_result_t phone_table_drop_admin(phone_table_t *t, const uint8_t id[PHONE_ID_LEN], bool admin_password_set)
{
    if (t == NULL || id == NULL) {
        return PHONE_ERR_INVALID;
    }
    const int me = phone_table_find(t, id);
    if (me < 0) {
        return PHONE_ERR_NOT_FOUND;
    }
    if (t->rec[me].role != PHONE_ROLE_ADMIN) {
        return PHONE_OK;
    }
    bool other_admin = false;
    for (uint8_t i = 0; i < t->count && i < PHONE_MAX; i++) {
        if ((int)i != me && t->rec[i].role == PHONE_ROLE_ADMIN) {
            other_admin = true;
        }
    }
    if (!admin_password_set && !other_admin) {
        return PHONE_ERR_LAST_ADMIN;
    }
    t->rec[me].role = PHONE_ROLE_USER;
    return PHONE_OK;
}
