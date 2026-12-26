/*
 * Paired phones: id, key and role, kept as one versioned blob. Pure C.
 *
 * Blob layout (version 1):
 *   [0]    version (PHONE_TABLE_VERSION)
 *   [1]    count (0..PHONE_MAX)
 *   then count records of PHONE_REC_LEN bytes: id[8], key[32], role
 * The blob length must be exactly 2 + count * PHONE_REC_LEN. The key is secret: callers never log it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PHONE_MAX 8
#define PHONE_ID_LEN 8
#define PHONE_KEY_LEN 32
#define PHONE_ROLE_ADMIN 1
#define PHONE_ROLE_USER 2
#define PHONE_TABLE_VERSION 1
#define PHONE_REC_LEN (PHONE_ID_LEN + PHONE_KEY_LEN + 1)
#define PHONE_BLOB_MAX (2 + PHONE_MAX * PHONE_REC_LEN)

typedef struct {
    uint8_t id[PHONE_ID_LEN];
    uint8_t key[PHONE_KEY_LEN];
    uint8_t role; /**< PHONE_ROLE_ADMIN or PHONE_ROLE_USER */
} phone_rec_t;

typedef struct {
    uint8_t count;
    phone_rec_t rec[PHONE_MAX];
} phone_table_t;

typedef enum {
    PHONE_OK,
    PHONE_ERR_FULL,    /**< PHONE_MAX phones already */
    PHONE_ERR_EXISTS,  /**< id already in the table */
    PHONE_ERR_INVALID, /**< NULL or unknown role */
    PHONE_ERR_NOT_FOUND,  /**< no phone with this id */
    PHONE_ERR_LAST_ADMIN, /**< the only admin phone, and no admin password to become admin again */
} phone_result_t;

/** Remove all phones (keys are overwritten with zeros). */
void phone_table_clear(phone_table_t *t);

/**
 * Write the table as a blob.
 * @return blob length, 0 if out is too small or the table is invalid
 */
size_t phone_table_encode(const phone_table_t *t, uint8_t *out, size_t out_size);

/**
 * Read a blob. Rejects an unknown version, a count above PHONE_MAX, a wrong length, an unknown role and
 * duplicate ids; t is then empty.
 */
bool phone_table_decode(phone_table_t *t, const uint8_t *in, size_t len);

/** Add a phone. */
phone_result_t phone_table_add(phone_table_t *t, const phone_rec_t *rec);

/** Index of the phone with this id, -1 if not found. */
int phone_table_find(const phone_table_t *t, const uint8_t id[PHONE_ID_LEN]);

/** True if at least one admin phone is paired. */
bool phone_table_has_admin(const phone_table_t *t);

/**
 * The phone with this id gives up its admin role ("Sign out as admin"): it becomes a user phone. Refused while no
 * admin password is set and it is the only admin phone, since then nobody could become admin again with a password.
 * A user phone stays as it is (PHONE_OK, nothing changes).
 * @return PHONE_OK, PHONE_ERR_LAST_ADMIN, PHONE_ERR_NOT_FOUND, or PHONE_ERR_INVALID for NULL
 */
phone_result_t phone_table_drop_admin(phone_table_t *t, const uint8_t id[PHONE_ID_LEN], bool admin_password_set);

#ifdef __cplusplus
}
#endif
