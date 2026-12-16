/*
 * Hub data blob (NVS namespace "hub", key "data"), pure C.
 *
 * Schema 1: the admin password hash and the optional user password hash. Written as a whole.
 * Layout: schema u8, flags u8 (bit 0 admin, bit 1 user), then per present hash
 * alg u8, iter u32 little endian, salt[16], hash[32]. Stage 2 adds fields with a new schema number;
 * the decoder reads every known schema and rejects unknown ones.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lamp_auth.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_SCHEMA 1
#define HUB_HASH_RECORD_LEN (1 + 4 + AUTH_SALT_LEN + AUTH_HASH_LEN)
#define HUB_BLOB_MAX (2 + 2 * HUB_HASH_RECORD_LEN)

typedef struct {
    bool has_admin; /**< false: not set up yet */
    bool has_user;  /**< user password is optional, needs an admin password */
    auth_hash_t admin;
    auth_hash_t user;
} hub_data_t;

/** Encode the current schema. @return length, 0 on invalid data or if buf is too small */
size_t hub_data_encode(const hub_data_t *d, uint8_t *buf, size_t size);

/** Decode. Rejects unknown schemas, unknown flags, a user hash without admin hash, bad hash records,
 *  truncated data and trailing bytes. d is only written on success. */
bool hub_data_decode(const uint8_t *buf, size_t len, hub_data_t *d);

#ifdef __cplusplus
}
#endif
