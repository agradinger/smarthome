/* Unit tests for the login logic (sessions, lock, cookie, base64url, password rule) and the hub blob. */
#include <string.h>

#include "unity.h"
#include "lamp_auth.h"
#include "lamp_hub.h"

#define T0 1767225600LL /* 2026-01-01, valid clock */

static void fill_hash(uint8_t h[AUTH_HASH_LEN], uint8_t seed)
{
    for (int i = 0; i < AUTH_HASH_LEN; i++) {
        h[i] = (uint8_t)(seed * 31 + i);
    }
}

TEST_CASE("sessions: add and find, absolute expiry after 30 days", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN];
    fill_hash(h, 1);
    TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_ADMIN, T0, true));
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, h, T0, true));
    TEST_ASSERT_EQUAL_UINT8(AUTH_ROLE_ADMIN, t.items[0].role);
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, h, T0 + AUTH_SESS_TTL_S - 1, true));
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, h, T0 + AUTH_SESS_TTL_S, true));
    /* use does not extend the session */
    TEST_ASSERT_EQUAL_INT64(T0 + AUTH_SESS_TTL_S, t.items[0].expires);
}

TEST_CASE("sessions: wrong token of the same length is not found", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN];
    uint8_t wrong[AUTH_HASH_LEN];
    fill_hash(h, 1);
    memcpy(wrong, h, sizeof(wrong));
    wrong[AUTH_HASH_LEN - 1] ^= 0x01;
    TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_USER, T0, true));
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, wrong, T0, true));
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, wrong, 0, false));
}

TEST_CASE("sessions: the 9th drops the oldest", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN];
    for (uint8_t i = 0; i < 9; i++) {
        fill_hash(h, i);
        TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_USER, T0 + i, true));
    }
    TEST_ASSERT_EQUAL_UINT8(AUTH_SESS_MAX, t.count);
    fill_hash(h, 0);
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, h, T0, true));
    fill_hash(h, 1);
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, h, T0, true));
    fill_hash(h, 8);
    TEST_ASSERT_EQUAL_INT(7, auth_sess_find(&t, h, T0, true));
}

TEST_CASE("sessions: remove by role and by token", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN];
    for (uint8_t i = 0; i < 6; i++) {
        fill_hash(h, i);
        TEST_ASSERT_TRUE(auth_sess_add(&t, h, (i % 2) ? AUTH_ROLE_USER : AUTH_ROLE_ADMIN, T0, true));
    }
    TEST_ASSERT_EQUAL_size_t(3, auth_sess_remove_role(&t, AUTH_ROLE_USER));
    TEST_ASSERT_EQUAL_UINT8(3, t.count);
    for (uint8_t i = 0; i < t.count; i++) {
        TEST_ASSERT_EQUAL_UINT8(AUTH_ROLE_ADMIN, t.items[i].role);
    }
    fill_hash(h, 2);
    TEST_ASSERT_TRUE(auth_sess_remove_hash(&t, h));
    TEST_ASSERT_FALSE(auth_sess_remove_hash(&t, h));
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, h, T0, true));
    fill_hash(h, 4);
    TEST_ASSERT_EQUAL_INT(1, auth_sess_find(&t, h, T0, true));
    TEST_ASSERT_EQUAL_size_t(0, auth_sess_remove_role(&t, AUTH_ROLE_USER));
}

TEST_CASE("sessions: without clock accepted, expiry set on sync, expired removed", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t old_h[AUTH_HASH_LEN];
    uint8_t new_h[AUTH_HASH_LEN];
    fill_hash(old_h, 1);
    fill_hash(new_h, 2);
    TEST_ASSERT_TRUE(auth_sess_add(&t, old_h, AUTH_ROLE_ADMIN, T0, true)); /* before a power cut */
    TEST_ASSERT_TRUE(auth_sess_add(&t, new_h, AUTH_ROLE_USER, 5, false));  /* login, clock not set yet */
    TEST_ASSERT_EQUAL_INT64(0, t.items[1].expires);

    /* clock not synchronised: both accepted */
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, old_h, 10, false));
    TEST_ASSERT_EQUAL_INT(1, auth_sess_find(&t, new_h, 10, false));

    /* synchronised 31 days later: the old one is gone, the new one runs 30 days from the sync */
    const int64_t sync = T0 + 31LL * 86400;
    TEST_ASSERT_TRUE(auth_sess_fix_time(&t, sync));
    TEST_ASSERT_EQUAL_UINT8(1, t.count);
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, new_h, sync, true));
    TEST_ASSERT_EQUAL_INT64(sync + AUTH_SESS_TTL_S, t.items[0].expires);
    TEST_ASSERT_FALSE(auth_sess_fix_time(&t, sync + 1));
}

TEST_CASE("sessions: NVS encoding round trip and rejects", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_table_t back;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN];
    for (uint8_t i = 0; i < AUTH_SESS_MAX; i++) {
        fill_hash(h, i);
        TEST_ASSERT_TRUE(auth_sess_add(&t, h, (uint8_t)(i % 2), T0 + i * 1000, i != 3));
    }
    uint8_t buf[AUTH_SESS_BLOB_MAX];
    const size_t len = auth_sess_encode(&t, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(AUTH_SESS_BLOB_MAX, len);
    TEST_ASSERT_TRUE(auth_sess_decode(buf, len, &back));
    TEST_ASSERT_EQUAL_UINT8(t.count, back.count);
    for (uint8_t i = 0; i < t.count; i++) {
        TEST_ASSERT_EQUAL_MEMORY(t.items[i].token_hash, back.items[i].token_hash, AUTH_HASH_LEN);
        TEST_ASSERT_EQUAL_UINT8(t.items[i].role, back.items[i].role);
        TEST_ASSERT_EQUAL_INT64(t.items[i].expires, back.items[i].expires);
    }

    auth_sess_init(&t);
    TEST_ASSERT_EQUAL_size_t(2, auth_sess_encode(&t, buf, sizeof(buf)));
    TEST_ASSERT_TRUE(auth_sess_decode(buf, 2, &back));
    TEST_ASSERT_EQUAL_UINT8(0, back.count);

    TEST_ASSERT_EQUAL_size_t(0, auth_sess_encode(&t, buf, 1)); /* too small */
    TEST_ASSERT_FALSE(auth_sess_decode(buf, len, &back)); /* length does not match count 0 */
    buf[0] = 2;
    TEST_ASSERT_FALSE(auth_sess_decode(buf, 2, &back)); /* unknown version */

    auth_sess_init(&t);
    fill_hash(h, 9);
    TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_USER, T0, true));
    const size_t l1 = auth_sess_encode(&t, buf, sizeof(buf));
    buf[2 + AUTH_HASH_LEN] = 2; /* role 2 */
    TEST_ASSERT_FALSE(auth_sess_decode(buf, l1, &back));
    TEST_ASSERT_FALSE(auth_sess_decode(buf, l1 - 1, &back)); /* truncated */
}

TEST_CASE("lock: 4 free, 5th locks 60 s, then doubled up to 900 s, success resets", "[auth]")
{
    auth_lock_t l = { 0, 0 };
    int64_t now = 1000;
    for (int i = 0; i < AUTH_LOCK_FREE_FAILS; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, now));
        TEST_ASSERT_EQUAL_UINT32(0, auth_lock_fail(&l, now));
    }
    static const uint32_t expect[] = { 60, 120, 240, 480, 900, 900 };
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        TEST_ASSERT_EQUAL_UINT32(expect[i], auth_lock_fail(&l, now));
        TEST_ASSERT_EQUAL_UINT32(expect[i], auth_lock_remaining_s(&l, now));
        TEST_ASSERT_EQUAL_UINT32(1, auth_lock_remaining_s(&l, now + (int64_t)expect[i] * 1000 - 1));
        now += (int64_t)expect[i] * 1000;
        TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, now));
    }
    auth_lock_reset(&l);
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, now));
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_fail(&l, now)); /* counting starts again */
}

TEST_CASE("cookie: finds bl_sess, ignores xbl_sess", "[auth]")
{
    char v[48];
    TEST_ASSERT_TRUE(auth_cookie_get("bl_sess=abc", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("abc", v);
    TEST_ASSERT_TRUE(auth_cookie_get("xbl_sess=evil; bl_sess=good", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("good", v);
    TEST_ASSERT_TRUE(auth_cookie_get("a=1;bl_sess=x2 ;c=3", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("x2", v);
    TEST_ASSERT_FALSE(auth_cookie_get("xbl_sess=evil", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_EQUAL_STRING("", v);
    TEST_ASSERT_FALSE(auth_cookie_get("bl_sess_x=1; bl_ses=2", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_FALSE(auth_cookie_get("", "bl_sess", v, sizeof(v)));
    TEST_ASSERT_FALSE(auth_cookie_get(NULL, "bl_sess", v, sizeof(v)));
    char tiny[3];
    TEST_ASSERT_FALSE(auth_cookie_get("bl_sess=abc", "bl_sess", tiny, sizeof(tiny)));
}

TEST_CASE("base64url: token round trip and rejects", "[auth]")
{
    uint8_t tok[AUTH_TOKEN_LEN];
    for (int i = 0; i < AUTH_TOKEN_LEN; i++) {
        tok[i] = (uint8_t)(i * 37 + 250);
    }
    char s[AUTH_TOKEN_B64_LEN + 1];
    TEST_ASSERT_EQUAL_size_t(AUTH_TOKEN_B64_LEN, auth_b64url_encode(tok, sizeof(tok), s, sizeof(s)));
    TEST_ASSERT_NULL(strchr(s, '+'));
    TEST_ASSERT_NULL(strchr(s, '/'));
    TEST_ASSERT_NULL(strchr(s, '='));
    uint8_t back[AUTH_TOKEN_LEN];
    size_t n = 0;
    TEST_ASSERT_TRUE(auth_b64url_decode(s, strlen(s), back, sizeof(back), &n));
    TEST_ASSERT_EQUAL_size_t(AUTH_TOKEN_LEN, n);
    TEST_ASSERT_EQUAL_MEMORY(tok, back, AUTH_TOKEN_LEN);

    char small[AUTH_TOKEN_B64_LEN];
    TEST_ASSERT_EQUAL_size_t(0, auth_b64url_encode(tok, sizeof(tok), small, sizeof(small)));

    uint8_t out[8];
    TEST_ASSERT_TRUE(auth_b64url_decode("Zm9vYg", 6, out, sizeof(out), &n)); /* "foob" */
    TEST_ASSERT_EQUAL_size_t(4, n);
    TEST_ASSERT_EQUAL_MEMORY("foob", out, 4);
    TEST_ASSERT_FALSE(auth_b64url_decode("Zm9vYh", 6, out, sizeof(out), &n)); /* non-zero spare bits */
    TEST_ASSERT_FALSE(auth_b64url_decode("Zm9v+g", 6, out, sizeof(out), &n));
    TEST_ASSERT_FALSE(auth_b64url_decode("Zm9vYg==", 8, out, sizeof(out), &n));
    TEST_ASSERT_FALSE(auth_b64url_decode("Zm9vY", 5, out, sizeof(out), &n));
    TEST_ASSERT_FALSE(auth_b64url_decode("Zm9vYmFyYmF6", 12, out, sizeof(out), &n)); /* 9 > 8 */
}

TEST_CASE("password rule: 1..128 bytes, nothing else", "[auth]")
{
    char p128[129];
    char p129[130];
    memset(p128, 'p', 128);
    p128[128] = '\0';
    memset(p129, 'p', 129);
    p129[129] = '\0';
    TEST_ASSERT_TRUE(auth_password_valid("1"));
    TEST_ASSERT_TRUE(auth_password_valid("   "));
    TEST_ASSERT_TRUE(auth_password_valid("tab\tand\nnewline"));
    TEST_ASSERT_TRUE(auth_password_valid(p128));
    TEST_ASSERT_FALSE(auth_password_valid(p129));
    TEST_ASSERT_FALSE(auth_password_valid(""));
    TEST_ASSERT_FALSE(auth_password_valid(NULL));
}

TEST_CASE("constant time compare", "[auth]")
{
    TEST_ASSERT_TRUE(auth_ct_equal("abcd", "abcd", 4));
    TEST_ASSERT_FALSE(auth_ct_equal("abcd", "abce", 4));
    TEST_ASSERT_TRUE(auth_ct_equal("x", "y", 0));
}

static void make_hash(auth_hash_t *h, uint8_t seed)
{
    h->alg = AUTH_ALG_PBKDF2_SHA256;
    h->iter = 100000u + seed;
    for (int i = 0; i < AUTH_SALT_LEN; i++) {
        h->salt[i] = (uint8_t)(seed + i);
    }
    fill_hash(h->hash, seed);
}

TEST_CASE("hub blob: round trip without, with admin and with both passwords", "[hub]")
{
    uint8_t buf[HUB_BLOB_MAX];
    hub_data_t d;
    hub_data_t back;
    memset(&d, 0, sizeof(d));

    size_t len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(2, len);
    memset(&back, 0xAA, sizeof(back));
    TEST_ASSERT_TRUE(hub_data_decode(buf, len, &back));
    TEST_ASSERT_FALSE(back.has_admin);
    TEST_ASSERT_FALSE(back.has_user);

    d.has_admin = true;
    make_hash(&d.admin, 1);
    len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(2 + HUB_HASH_RECORD_LEN, len);
    TEST_ASSERT_TRUE(hub_data_decode(buf, len, &back));
    TEST_ASSERT_TRUE(back.has_admin);
    TEST_ASSERT_FALSE(back.has_user);
    TEST_ASSERT_EQUAL_MEMORY(&d.admin, &back.admin, sizeof(d.admin));

    d.has_user = true;
    make_hash(&d.user, 2);
    len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(HUB_BLOB_MAX, len);
    TEST_ASSERT_TRUE(hub_data_decode(buf, len, &back));
    TEST_ASSERT_TRUE(back.has_admin);
    TEST_ASSERT_TRUE(back.has_user);
    TEST_ASSERT_EQUAL_UINT8(AUTH_ALG_PBKDF2_SHA256, back.user.alg);
    TEST_ASSERT_EQUAL_UINT32(100002u, back.user.iter);
    TEST_ASSERT_EQUAL_MEMORY(d.user.salt, back.user.salt, AUTH_SALT_LEN);
    TEST_ASSERT_EQUAL_MEMORY(d.user.hash, back.user.hash, AUTH_HASH_LEN);
    TEST_ASSERT_EQUAL_MEMORY(d.admin.hash, back.admin.hash, AUTH_HASH_LEN);

    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&d, buf, HUB_BLOB_MAX - 1)); /* too small */
}

TEST_CASE("hub blob: rejects wrong schema, truncated data, bad flags and records", "[hub]")
{
    uint8_t buf[HUB_BLOB_MAX + 1];
    hub_data_t d;
    hub_data_t back;
    memset(&d, 0, sizeof(d));
    d.has_admin = true;
    d.has_user = true;
    make_hash(&d.admin, 1);
    make_hash(&d.user, 2);
    const size_t len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(HUB_BLOB_MAX, len);

    hub_data_t untouched;
    memset(&back, 0x55, sizeof(back));
    memcpy(&untouched, &back, sizeof(back));
    TEST_ASSERT_FALSE(hub_data_decode(buf, len - 1, &back));
    TEST_ASSERT_FALSE(hub_data_decode(buf, 1, &back));
    TEST_ASSERT_FALSE(hub_data_decode(buf, 0, &back));
    buf[len] = 0;
    TEST_ASSERT_FALSE(hub_data_decode(buf, len + 1, &back)); /* trailing byte */
    TEST_ASSERT_EQUAL_MEMORY(&untouched, &back, sizeof(back)); /* not written on failure */

    buf[0] = 2;
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));
    buf[0] = 0;
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));
    buf[0] = HUB_SCHEMA;

    buf[1] = 0x07; /* unknown flag */
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));
    buf[1] = 0x02; /* user without admin */
    TEST_ASSERT_FALSE(hub_data_decode(buf, 2 + HUB_HASH_RECORD_LEN, &back));
    buf[1] = 0x03;

    buf[2] = 2; /* unknown algorithm */
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));
    buf[2] = AUTH_ALG_PBKDF2_SHA256;
    buf[3] = buf[4] = buf[5] = buf[6] = 0; /* 0 iterations */
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));

    hub_data_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.has_user = true; /* user without admin cannot be encoded */
    make_hash(&bad.user, 3);
    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&bad, buf, sizeof(buf)));
}

TEST_CASE("hub blob: iterations above 1000000 are rejected, 1000000 is accepted", "[hub]")
{
    uint8_t buf[HUB_BLOB_MAX];
    hub_data_t d;
    hub_data_t back;
    memset(&d, 0, sizeof(d));
    d.has_admin = true;
    make_hash(&d.admin, 4);
    d.admin.iter = AUTH_ITER_MAX;
    const size_t len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(2 + HUB_HASH_RECORD_LEN, len);
    TEST_ASSERT_TRUE(hub_data_decode(buf, len, &back));
    TEST_ASSERT_EQUAL_UINT32(AUTH_ITER_MAX, back.admin.iter);

    const uint32_t big = AUTH_ITER_MAX + 1;
    for (int b = 0; b < 4; b++) {
        buf[3 + b] = (uint8_t)(big >> (8 * b)); /* iter follows schema, flags and alg */
    }
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));
    buf[3] = buf[4] = buf[5] = buf[6] = 0xFF; /* UINT32_MAX */
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &back));

    d.admin.iter = big; /* not encoded either */
    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&d, buf, sizeof(buf)));
}

TEST_CASE("lock: restore after restart starts the lock of the saved level again", "[auth]")
{
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_duration_s(0));
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_duration_s(4));
    TEST_ASSERT_EQUAL_UINT32(60, auth_lock_duration_s(5));
    TEST_ASSERT_EQUAL_UINT32(120, auth_lock_duration_s(6));
    TEST_ASSERT_EQUAL_UINT32(900, auth_lock_duration_s(9));
    TEST_ASSERT_EQUAL_UINT32(900, auth_lock_duration_s(UINT16_MAX));

    auth_lock_t l = { 0, 0 };
    const int64_t boot = 1500;
    TEST_ASSERT_EQUAL_UINT32(120, auth_lock_restore(&l, 6, boot));
    TEST_ASSERT_EQUAL_UINT16(6, l.fails);
    TEST_ASSERT_EQUAL_UINT32(120, auth_lock_remaining_s(&l, boot));
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, boot + 120 * 1000));
    TEST_ASSERT_EQUAL_UINT32(240, auth_lock_fail(&l, boot + 120 * 1000)); /* next level continues */

    /* a count without a lock (or a damaged value 0) restores nothing */
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_restore(&l, 4, boot));
    TEST_ASSERT_EQUAL_UINT16(0, l.fails);
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, boot));
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_restore(NULL, 6, boot));
}
