/* Review edge cases for the login logic and the hub blob (Zelenka). */
#include <string.h>

#include "unity.h"
#include "lamp_auth.h"
#include "lamp_hub.h"

#define E_T0 1767225600LL /* 2026-01-01, valid clock */

TEST_CASE("lock: an expired lock does not reset the count, the next failure doubles", "[auth]")
{
    auth_lock_t l = { 0 };
    int64_t now = 0;
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, auth_lock_fail(&l, now));
    }
    TEST_ASSERT_EQUAL_UINT32(60, auth_lock_fail(&l, now));
    now += 61 * 1000; /* lock over */
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_remaining_s(&l, now));
    TEST_ASSERT_EQUAL_UINT32(120, auth_lock_fail(&l, now));
    TEST_ASSERT_EQUAL_UINT32(120, auth_lock_remaining_s(&l, now));
    TEST_ASSERT_EQUAL_UINT32(1, auth_lock_remaining_s(&l, now + 119 * 1000 + 1));
    /* saturates at 900 s even after many failures */
    for (int i = 0; i < 70000; i++) {
        (void)auth_lock_fail(&l, now);
    }
    TEST_ASSERT_EQUAL_UINT16(UINT16_MAX, l.fails);
    TEST_ASSERT_EQUAL_UINT32(900, auth_lock_fail(&l, now));
    TEST_ASSERT_EQUAL_UINT32(0, auth_lock_fail(NULL, now));
}

TEST_CASE("cookie: too long value, empty value, whitespace and NULL arguments", "[auth]")
{
    char out[AUTH_TOKEN_B64_LEN + 1];
    char long_hdr[128];
    memset(long_hdr, 0, sizeof(long_hdr));
    strcpy(long_hdr, "bl_sess=");
    memset(long_hdr + 8, 'A', AUTH_TOKEN_B64_LEN + 1); /* one character too many */
    TEST_ASSERT_FALSE(auth_cookie_get(long_hdr, "bl_sess", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);

    TEST_ASSERT_TRUE(auth_cookie_get("bl_sess=", "bl_sess", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out); /* the guard treats an empty token as no session */

    TEST_ASSERT_TRUE(auth_cookie_get(" a=1 ;\tbl_sess=abc \t; b=2", "bl_sess", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("abc", out);
    TEST_ASSERT_FALSE(auth_cookie_get("bl_sessX=abc; bl_ses=abc", "bl_sess", out, sizeof(out)));
    TEST_ASSERT_FALSE(auth_cookie_get(NULL, "bl_sess", out, sizeof(out)));
    TEST_ASSERT_FALSE(auth_cookie_get("bl_sess=abc", "bl_sess", NULL, 0));
}

TEST_CASE("sessions: a corrupted count is refused, decode rejects a negative expiry", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN] = { 1 };
    t.count = AUTH_SESS_MAX + 1;
    TEST_ASSERT_FALSE(auth_sess_add(&t, h, AUTH_ROLE_USER, E_T0, true));
    TEST_ASSERT_EQUAL_INT(-1, auth_sess_find(&t, h, E_T0, true)); /* reads at most AUTH_SESS_MAX entries */
    uint8_t buf[AUTH_SESS_BLOB_MAX];
    TEST_ASSERT_EQUAL_size_t(0, auth_sess_encode(&t, buf, sizeof(buf)));

    auth_sess_init(&t);
    TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_USER, E_T0, true));
    const size_t len = auth_sess_encode(&t, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(2 + AUTH_HASH_LEN + 1 + 8, len);
    buf[len - 1] = 0x80; /* top byte of the little-endian expiry: negative */
    auth_sess_table_t d;
    TEST_ASSERT_FALSE(auth_sess_decode(buf, len, &d));
    TEST_ASSERT_FALSE(auth_sess_decode(buf, len - 1, &d));
}

TEST_CASE("sessions: login without clock stays valid with a valid clock until fixed", "[auth]")
{
    auth_sess_table_t t;
    auth_sess_init(&t);
    uint8_t h[AUTH_HASH_LEN] = { 7 };
    TEST_ASSERT_TRUE(auth_sess_add(&t, h, AUTH_ROLE_ADMIN, 0, false));
    TEST_ASSERT_EQUAL_INT64(0, t.items[0].expires);
    TEST_ASSERT_EQUAL_INT(0, auth_sess_find(&t, h, E_T0, true));
    TEST_ASSERT_TRUE(auth_sess_fix_time(&t, E_T0));
    TEST_ASSERT_EQUAL_INT64(E_T0 + AUTH_SESS_TTL_S, t.items[0].expires);
    TEST_ASSERT_FALSE(auth_sess_fix_time(&t, E_T0 + 1)); /* nothing changed: no NVS write */
}

TEST_CASE("hub blob: encode refuses user without admin and bad records; decode rejects trailing byte", "[hub]")
{
    hub_data_t d;
    memset(&d, 0, sizeof(d));
    uint8_t buf[HUB_BLOB_MAX + 1];
    d.has_user = true;
    d.user.alg = AUTH_ALG_PBKDF2_SHA256;
    d.user.iter = 1000;
    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&d, buf, sizeof(buf)));
    d.has_admin = true;
    d.admin.alg = AUTH_ALG_PBKDF2_SHA256;
    d.admin.iter = 0; /* invalid */
    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&d, buf, sizeof(buf)));
    d.admin.iter = 24000;
    const size_t len = hub_data_encode(&d, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(HUB_BLOB_MAX, len);
    TEST_ASSERT_EQUAL_size_t(0, hub_data_encode(&d, buf, len - 1)); /* too small */
    hub_data_t out;
    TEST_ASSERT_TRUE(hub_data_decode(buf, len, &out));
    buf[len] = 0;
    TEST_ASSERT_FALSE(hub_data_decode(buf, len + 1, &out));
    TEST_ASSERT_FALSE(hub_data_decode(buf, 0, &out));
    TEST_ASSERT_FALSE(hub_data_decode(NULL, len, &out));
    buf[2] = 2; /* unknown algorithm in the admin record */
    TEST_ASSERT_FALSE(hub_data_decode(buf, len, &out));
}
