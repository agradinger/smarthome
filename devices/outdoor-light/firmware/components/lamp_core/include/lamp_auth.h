/*
 * Login logic without crypto and without clock, pure C (testable on the host).
 *
 * There are two roles, each with one password: admin (everything) and user (light only, optional).
 * Hashing (PBKDF2, SHA-256) and random numbers come from the caller; times are passed in.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_PW_MAX 128           /**< technical upper bound of a password in bytes */
#define AUTH_SALT_LEN 16
#define AUTH_HASH_LEN 32
#define AUTH_ALG_PBKDF2_SHA256 1
#define AUTH_ITER_MAX 1000000u    /**< more PBKDF2 iterations are rejected (a login would block for minutes) */
#define AUTH_TOKEN_LEN 32         /**< random session token in bytes */
#define AUTH_TOKEN_B64_LEN 43     /**< base64url length of the token, without padding */
#define AUTH_SESS_MAX 8
#define AUTH_SESS_TTL_S (30LL * 24 * 3600) /**< absolute session lifetime from login */
#define AUTH_TIME_VALID_MIN 1735689600LL   /**< 2025-01-01: an earlier clock is not synchronised */

#define AUTH_LOCK_FREE_FAILS 4    /**< failed logins without a lock */
#define AUTH_LOCK_BASE_S 60       /**< lock after the 5th failure, doubled for every further one */
#define AUTH_LOCK_MAX_S 900

typedef enum {
    AUTH_ROLE_ADMIN = 0,
    AUTH_ROLE_USER = 1,
} auth_role_t;

/** Stored password hash. */
typedef struct {
    uint8_t alg;   /**< AUTH_ALG_PBKDF2_SHA256 */
    uint32_t iter; /**< PBKDF2 iterations, 1..AUTH_ITER_MAX */
    uint8_t salt[AUTH_SALT_LEN];
    uint8_t hash[AUTH_HASH_LEN];
} auth_hash_t;

/** Password rule: 1..AUTH_PW_MAX bytes, nothing else. NULL is invalid. */
bool auth_password_valid(const char *pw);

/** Compare n bytes in constant time. */
bool auth_ct_equal(const void *a, const void *b, size_t n);

/**
 * base64url without padding.
 * @return number of characters written (a NUL follows), 0 if out is too small
 */
size_t auth_b64url_encode(const uint8_t *in, size_t len, char *out, size_t out_size);

/**
 * Decode base64url without padding. Rejects padding, invalid characters and impossible lengths.
 * @return false on invalid input or if out is too small
 */
bool auth_b64url_decode(const char *in, size_t in_len, uint8_t *out, size_t out_size, size_t *out_len);

/**
 * Find a cookie in a Cookie header ("a=1; bl_sess=xyz"). Only whole names match: "xbl_sess" is not "bl_sess".
 * @return false if not found or the value does not fit into out (out is then empty)
 */
bool auth_cookie_get(const char *header, const char *name, char *out, size_t out_size);

/* ---------------------------------------------------------------- lock after failed logins */

typedef struct {
    uint16_t fails;   /**< failed logins since the last success */
    int64_t until_ms; /**< locked until this monotonic time */
} auth_lock_t;

/** Seconds until the lock ends (rounded up), 0 if not locked. */
uint32_t auth_lock_remaining_s(const auth_lock_t *lock, int64_t now_ms);

/** Lock duration in seconds after the given number of failures in a row, 0 = no lock. */
uint32_t auth_lock_duration_s(uint16_t fails);

/** Count a failed login. @return lock duration in seconds that starts now, 0 = no lock */
uint32_t auth_lock_fail(auth_lock_t *lock, int64_t now_ms);

/**
 * After a restart: restore the failure count saved when the last lock began. The lock of that level
 * starts again at now_ms (the monotonic clock restarted). A count without a lock resets everything.
 * @return lock duration in seconds that starts now, 0 = no lock
 */
uint32_t auth_lock_restore(auth_lock_t *lock, uint16_t fails, int64_t now_ms);

/** Successful login: everything forgotten. */
void auth_lock_reset(auth_lock_t *lock);

/* ---------------------------------------------------------------- sessions */

typedef struct {
    uint8_t token_hash[AUTH_HASH_LEN]; /**< SHA-256 of the token, the token itself is never stored */
    uint8_t role;                      /**< auth_role_t */
    int64_t expires;                   /**< Unix time; 0 = login without valid clock, set on sync */
} auth_sess_t;

/** Sessions, oldest first. */
typedef struct {
    uint8_t count;
    auth_sess_t items[AUTH_SESS_MAX];
} auth_sess_table_t;

void auth_sess_init(auth_sess_table_t *t);

/**
 * Add a session. If the table is full, the oldest one is dropped.
 * @param now         Unix time (ignored without valid time)
 * @param time_valid  false: the expiry is set later by auth_sess_fix_time()
 * @return false on invalid arguments
 */
bool auth_sess_add(auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN], uint8_t role, int64_t now,
                   bool time_valid);

/**
 * Find a session by token hash. Without valid time every stored session counts (the expiry is checked after
 * the clock was synchronised); with valid time expired sessions are not found.
 * @return index or -1
 */
int auth_sess_find(const auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN], int64_t now,
                   bool time_valid);

/** Remove the session with this token hash. @return true if one was removed */
bool auth_sess_remove_hash(auth_sess_table_t *t, const uint8_t token_hash[AUTH_HASH_LEN]);

/** Remove all sessions of a role. @return number removed */
size_t auth_sess_remove_role(auth_sess_table_t *t, uint8_t role);

/**
 * Call once the clock is valid: sessions without expiry get now + TTL, expired ones are removed.
 * @return true if the table changed (save it)
 */
bool auth_sess_fix_time(auth_sess_table_t *t, int64_t now);

/** Size of the largest encoded session table. */
#define AUTH_SESS_BLOB_MAX (2 + AUTH_SESS_MAX * (AUTH_HASH_LEN + 1 + 8))

/** Encode for NVS. @return length, 0 if buf is too small */
size_t auth_sess_encode(const auth_sess_table_t *t, uint8_t *buf, size_t size);

/** Decode from NVS; rejects unknown versions, bad lengths and unknown roles. */
bool auth_sess_decode(const uint8_t *buf, size_t len, auth_sess_table_t *t);

#ifdef __cplusplus
}
#endif
