/*
 * Device tests for lamp_crypto: PBKDF2, certificate, and OLP1 (ECDH, HKDF, HMAC, AES-GCM) against
 * app/test/vectors/pair-v1.json. Only public data is logged (lengths, times, pass/fail), never keys.
 *
 * BUILD ONLY: never flash this app onto the installed light. Its partition table differs from the firmware's
 * and flashing it can damage the light's NVS (Wi-Fi, passwords, phones). Use a spare XIAO ESP32-S3 if it has to run.
 */
#include <inttypes.h>
#include <string.h>

#include "unity.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lamp_crypto.h"
#include "lamp_pair.h"
#include "lamp_pair_kdf.h"
#include "psa/crypto.h"

static const char *TAG = "crypto_test";

/* RFC 7914 section 11, PBKDF2-HMAC-SHA256 */
static const uint8_t RFC_C1[64] = {
    0x55, 0xac, 0x04, 0x6e, 0x56, 0xe3, 0x08, 0x9f, 0xec, 0x16, 0x91, 0xc2, 0x25, 0x44, 0xb6, 0x05,
    0xf9, 0x41, 0x85, 0x21, 0x6d, 0xde, 0x04, 0x65, 0xe6, 0x8b, 0x9d, 0x57, 0xc2, 0x0d, 0xac, 0xbc,
    0x49, 0xca, 0x9c, 0xcc, 0xf1, 0x79, 0xb6, 0x45, 0x99, 0x16, 0x64, 0xb3, 0x9d, 0x77, 0xef, 0x31,
    0x7c, 0x71, 0xb8, 0x45, 0xb1, 0xe3, 0x0b, 0xd5, 0x09, 0x11, 0x20, 0x41, 0xd3, 0xa1, 0x97, 0x83,
};
static const uint8_t RFC_C80000[64] = {
    0x4d, 0xdc, 0xd8, 0xf6, 0x0b, 0x98, 0xbe, 0x21, 0x83, 0x0c, 0xee, 0x5e, 0xf2, 0x27, 0x01, 0xf9,
    0x64, 0x1a, 0x44, 0x18, 0xd0, 0x4c, 0x04, 0x14, 0xae, 0xff, 0x08, 0x87, 0x6b, 0x34, 0xab, 0x56,
    0xa1, 0xd4, 0x25, 0xa1, 0x22, 0x58, 0x33, 0x54, 0x9a, 0xdb, 0x84, 0x1b, 0x51, 0xc9, 0xb3, 0x17,
    0x6a, 0x27, 0x2b, 0xde, 0xbb, 0xa1, 0xd0, 0x78, 0x47, 0x8f, 0x62, 0xb3, 0x97, 0xf3, 0x3c, 0x8d,
};

TEST_CASE("PBKDF2-SHA256 RFC 7914 vector, c=1", "[crypto]")
{
    uint8_t out[64];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256("passwd", 6, (const uint8_t *)"salt", 4, 1, out, sizeof(out)));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(RFC_C1, out, sizeof(out));
}

TEST_CASE("PBKDF2-SHA256 RFC 7914 vector, c=80000 (timed)", "[crypto]")
{
    uint8_t out[64];
    const int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK,
                      crypto_pbkdf2_sha256("Password", 8, (const uint8_t *)"NaCl", 4, 80000, out, sizeof(out)));
    const int64_t us = esp_timer_get_time() - t0;
    TEST_ASSERT_EQUAL_HEX8_ARRAY(RFC_C80000, out, sizeof(out));
    ESP_LOGI(TAG, "PBKDF2 80000 iterations, 64 bytes out: %" PRId64 " ms", us / 1000);
}

TEST_CASE("PBKDF2-SHA256 timing for 10000 iterations, 32 bytes out", "[crypto]")
{
    uint8_t salt[16];
    uint8_t out[32];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(salt, sizeof(salt)));
    int64_t best = INT64_MAX;
    for (int i = 0; i < 3; i++) {
        const int64_t t0 = esp_timer_get_time();
        TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256("timing-test", 11, salt, sizeof(salt), 10000, out, sizeof(out)));
        const int64_t us = esp_timer_get_time() - t0;
        best = us < best ? us : best;
    }
    TEST_ASSERT_TRUE(best > 0);
    /* login computes two hashes (admin and user): both together should take at most 1.5 s */
    const int64_t per_login_budget_us = 1500000 / 2;
    ESP_LOGI(TAG, "PBKDF2 10000 iterations: %" PRId64 " us; max iterations for 2 hashes in 1.5 s: %" PRId64,
             best, per_login_budget_us * 10000 / best);
}

/* Reference: PSA's own PBKDF2 (slower, used only to cross-check). */
static int64_t psa_pbkdf2_ref(const uint8_t *pw, size_t pw_len, const uint8_t *salt, size_t salt_len, uint32_t iter,
                              uint8_t *out, size_t out_len)
{
    const int64_t t0 = esp_timer_get_time();
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256)));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, iter));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, salt_len));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD, pw, pw_len));
    TEST_ASSERT_EQUAL(PSA_SUCCESS, psa_key_derivation_output_bytes(&op, out, out_len));
    psa_key_derivation_abort(&op);
    return esp_timer_get_time() - t0;
}

TEST_CASE("PBKDF2 matches PSA reference: 1, 64, 65 and 128 byte passwords, 2000 iterations", "[crypto]")
{
    static const size_t lens[] = { 1, 64, 65, 128 };
    uint8_t pw[128];
    uint8_t salt[16];
    uint8_t a[48];
    uint8_t b[48];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(pw, sizeof(pw)));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(salt, sizeof(salt)));
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        const int64_t t0 = esp_timer_get_time();
        TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256(pw, lens[i], salt, sizeof(salt), 2000, a, sizeof(a)));
        const int64_t own = esp_timer_get_time() - t0;
        const int64_t ref = psa_pbkdf2_ref(pw, lens[i], salt, sizeof(salt), 2000, b, sizeof(b));
        TEST_ASSERT_EQUAL_HEX8_ARRAY(b, a, sizeof(a));
        if (i == 0) {
            ESP_LOGI(TAG, "2000 iterations, 48 bytes: own %" PRId64 " ms, PSA %" PRId64 " ms", own / 1000, ref / 1000);
        }
    }
}

TEST_CASE("PBKDF2 pair on both cores: same results, timing for 2 x 10000 iterations", "[crypto]")
{
    uint8_t salt_a[16];
    uint8_t salt_b[16];
    uint8_t a[32];
    uint8_t b[32];
    uint8_t ra[32];
    uint8_t rb[32];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(salt_a, sizeof(salt_a)));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(salt_b, sizeof(salt_b)));
    const crypto_pbkdf2_job_t ja = { "admin-pw", 8, salt_a, sizeof(salt_a), 10000, a, sizeof(a) };
    const crypto_pbkdf2_job_t jb = { "user-pw", 7, salt_b, sizeof(salt_b), 10000, b, sizeof(b) };
    const int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256_pair(&ja, &jb));
    const int64_t us = esp_timer_get_time() - t0;
    TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256("admin-pw", 8, salt_a, sizeof(salt_a), 10000, ra, sizeof(ra)));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_pbkdf2_sha256("user-pw", 7, salt_b, sizeof(salt_b), 10000, rb, sizeof(rb)));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(ra, a, sizeof(a));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(rb, b, sizeof(b));
    ESP_LOGI(TAG, "PBKDF2 pair 2 x 10000 iterations: %" PRId64 " us; max iterations per hash for 1.5 s: %" PRId64,
             us, 1500000LL * 10000 / us);
}

TEST_CASE("PBKDF2 rejects 0 iterations", "[crypto]")
{
    uint8_t out[32];
    TEST_ASSERT_NOT_EQUAL(ESP_OK, crypto_pbkdf2_sha256("x", 1, (const uint8_t *)"s", 1, 0, out, sizeof(out)));
}

TEST_CASE("SHA-256 of abc", "[crypto]")
{
    static const uint8_t expect[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    uint8_t out[32];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_sha256("abc", 3, out));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expect, out, sizeof(out));
}

TEST_CASE("random bytes differ", "[crypto]")
{
    uint8_t a[32];
    uint8_t b[32];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(a, sizeof(a)));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_random(b, sizeof(b)));
    TEST_ASSERT_FALSE(memcmp(a, b, sizeof(a)) == 0);
}

TEST_CASE("self-signed certificate: P-256, SAN DNS and IP, key matches", "[crypto]")
{
    static uint8_t key[CRYPTO_KEY_DER_MAX];
    static uint8_t crt[CRYPTO_CRT_DER_MAX];
    static const uint8_t ip[4] = { 192, 168, 178, 42 };
    static const uint8_t other_ip[4] = { 192, 168, 178, 43 };
    static const char *const names[] = { "front-door.local", "front-door" };
    static const char *const names_upper[] = { "FRONT-DOOR.local", "Front-Door" };
    static const char *const names_local[] = { "front-door.local" };
    static const char *const names_bare[] = { "front-door" };
    static const char *const names_other[] = { "outdoor-light-0a1b.local", "outdoor-light-0a1b" };
    size_t key_len = sizeof(key);
    size_t crt_len = sizeof(crt);
    const int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, crypto_make_cert(names, 2, ip, key, &key_len, crt, &crt_len));
    const int64_t us = esp_timer_get_time() - t0;
    TEST_ASSERT_GREATER_THAN(100, key_len);
    TEST_ASSERT_GREATER_THAN(300, crt_len);
    TEST_ASSERT_LESS_THAN(CRYPTO_CRT_DER_MAX, crt_len);

    TEST_ASSERT_TRUE(crypto_cert_matches(crt, crt_len, names, 2, ip));
    TEST_ASSERT_TRUE(crypto_cert_matches(crt, crt_len, names_upper, 2, ip));
    TEST_ASSERT_TRUE(crypto_cert_matches(crt, crt_len, names_local, 1, ip));
    TEST_ASSERT_TRUE(crypto_cert_matches(crt, crt_len, names_bare, 1, ip));
    TEST_ASSERT_FALSE(crypto_cert_matches(crt, crt_len, names_other, 2, ip));
    TEST_ASSERT_FALSE(crypto_cert_matches(crt, crt_len, names, 2, other_ip));
    TEST_ASSERT_FALSE(crypto_cert_matches(crt, crt_len, names, 0, ip));
    TEST_ASSERT_TRUE(crypto_key_matches_cert(key, key_len, crt, crt_len));

    /* a second certificate has another key and serial */
    static uint8_t key2[CRYPTO_KEY_DER_MAX];
    static uint8_t crt2[CRYPTO_CRT_DER_MAX];
    size_t key2_len = sizeof(key2);
    size_t crt2_len = sizeof(crt2);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_make_cert(names, 2, ip, key2, &key2_len, crt2, &crt2_len));
    TEST_ASSERT_FALSE(crypto_key_matches_cert(key2, key2_len, crt, crt_len));
    TEST_ASSERT_FALSE(crt_len == crt2_len && memcmp(crt, crt2, crt_len) == 0);

    /* an old certificate with only <slug>.local must be replaced: it does not match both names */
    key2_len = sizeof(key2);
    crt2_len = sizeof(crt2);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_make_cert(names_local, 1, ip, key2, &key2_len, crt2, &crt2_len));
    TEST_ASSERT_TRUE(crypto_cert_matches(crt2, crt2_len, names_local, 1, ip));
    TEST_ASSERT_FALSE(crypto_cert_matches(crt2, crt2_len, names, 2, ip));

    ESP_LOGI(TAG, "certificate: %u bytes DER, P-256, SAN DNS + IP ok, created in %" PRId64 " ms",
             (unsigned)crt_len, us / 1000);
    memset(key, 0, sizeof(key));
    memset(key2, 0, sizeof(key2));
}

TEST_CASE("certificate rejects bad arguments", "[crypto]")
{
    static uint8_t key[CRYPTO_KEY_DER_MAX];
    static uint8_t crt[CRYPTO_CRT_DER_MAX];
    static const uint8_t ip[4] = { 10, 0, 0, 1 };
    static const char *const comma[] = { "a,b.local" };
    static const char *const comma2[] = { "x.local", "a,b" };
    static const char *const empty2[] = { "x.local", "" };
    static const char *const three[] = { "x.local", "x", "y" };
    static const char *const one[] = { "x.local" };
    size_t key_len = sizeof(key);
    size_t crt_len = sizeof(crt);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(comma, 1, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(comma2, 2, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(empty2, 2, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(one, 0, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(three, 3, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(NULL, 1, ip, key, &key_len, crt, &crt_len));
    key_len = 10;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, crypto_make_cert(one, 1, ip, key, &key_len, crt, &crt_len));
    TEST_ASSERT_FALSE(crypto_cert_matches((const uint8_t *)"garbage", 7, one, 1, ip));
    TEST_ASSERT_FALSE(crypto_cert_matches((const uint8_t *)"garbage", 7, one, 0, ip));
    TEST_ASSERT_FALSE(crypto_cert_matches((const uint8_t *)"garbage", 7, NULL, 1, ip));
}

/* ---------------------------------------------------------------- OLP1 (app/test/vectors/pair-v1.json) */

static void hx(const char *hex, uint8_t *out, size_t n)
{
    TEST_ASSERT_EQUAL_UINT32(2 * n, strlen(hex));
    TEST_ASSERT_TRUE(olp1_unhex(hex, out, n));
}

static void expect_hex(const char *hex, const uint8_t *got, size_t n)
{
    static uint8_t want[128];
    TEST_ASSERT_TRUE(n <= sizeof(want));
    hx(hex, want, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, n);
}

#define V_D_P "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721"
#define V_D_D "7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534"
#define V_PK_P "0460fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb67903fe1008b8bc99a41ae9e95628bc64f2f1b20c2d7e9f5177a3c294d4462299"
#define V_PK_D "04ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b23028af61281fd35e2fa7002523acc85a429cb06ee6648325389f59edfce1405141"
#define V_N_P "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"
#define V_N_D "b0b1b2b3b4b5b6b7b8b9babbbcbdbebf"
#define V_DEV_ID "3c84279a1f60"
#define V_PHONE_ID "0011223344556677"
#define V_C "050fc5d71dc3907b7f3b94650cb8f27b8b9a15014b13e0fd53024fbfd3ad2137"
#define V_SAS "ab731597a3d04f10e02d4d7d500c1bd587e5d6dd97188a9b1b6c836e7cdba72d"
#define V_Z "61e109425a7adbb9d0137091cff10a55550b708d14ad0137b80fa0ec1328394f"
#define V_T "db739064d5db9b56ca00660ca0987016ddbf7553f2254820ab9875abd93bd3df"
#define V_K_PHONE "537df817b8f4257eb07266a960a860012d6fa74f43eae85df92e7883140e7c30"
#define V_K_CP "5a1f61c390724ac65eceb8273235f5c16055d71db54d9fa48d94498de3c7a587"
#define V_K_CL "942661443d64147a868928e0c6e7d94c3747684a55f22cef5413064ef4b357b9"
#define V_MAC_P "c394d970c8b995c3aa2189424a430f517eb6efedecb2ba81ae22d65fec48f9de"
#define V_MAC_L "ffb1f1b1dcc9bffa6d56c08e16d4cfa553b4a7295912af261e1d6d90cddb921e"
#define V_S_N_P "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf"
#define V_S_N_D "d0d1d2d3d4d5d6d7d8d9dadbdcdddedf"
#define V_K_P2D "76df3f8e00bd726370cc822b4a83a51b215d33c6be01aa58135cbd7ab28471dd"
#define V_K_D2P "76ca7111a23c84c306a090c1c49713e032ab86120ab1ccc1b019e3ef4eebf63a"
#define V_PT_P2D "{\"id\":7,\"op\":\"state.get\",\"args\":{}}"
#define V_MSG_P2D "0200000000000000011770b3b82f2d97b1ce018c63c8462f6a58f7779d0471aa1b27bc660b85716344329bd90c4d0fe91803b9c87fd67d107eb7c553"
#define V_PT_D2P "{\"ev\":\"state\",\"values\":{\"on\":true,\"brightness\":128}}"
#define V_MSG_D2P "020000000000000001c339b32d0a2bbcf4eb2f5c8f1c7ca4bff5fef2f8ac78add5e6c836ac4090cf4c29ebc50edb146e8296deed40ef66fc1b1222feadbacfe83ce6609a6489397217f4349a1e"

TEST_CASE("ECDH P-256: NIST CAVS known answer and the pair-v1 keys", "[olp1]")
{
    uint8_t d[32], pub[65], peer[65], z[32];
    crypto_ecdh_key_t k = { 0 };
    hx("7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534", d, 32);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_import(d, &k, pub));
    hx("04700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac",
       peer, 65);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_shared(&k, peer, z));
    expect_hex("46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b", z, 32);
    crypto_ecdh_destroy(&k);
    TEST_ASSERT_EQUAL_UINT32(0, k.id);

    /* light side: d_d gives pk_d, Z with pk_p */
    hx(V_D_D, d, 32);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_import(d, &k, pub));
    expect_hex(V_PK_D, pub, 65);
    hx(V_PK_P, peer, 65);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_shared(&k, peer, z));
    expect_hex(V_Z, z, 32);
    /* a point off the curve is rejected */
    peer[40] ^= 0x01;
    TEST_ASSERT_NOT_EQUAL(ESP_OK, crypto_ecdh_shared(&k, peer, z));
    crypto_ecdh_destroy(&k);

    /* phone side gives the same Z */
    hx(V_D_P, d, 32);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_import(d, &k, pub));
    expect_hex(V_PK_P, pub, 65);
    hx(V_PK_D, peer, 65);
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_shared(&k, peer, z));
    expect_hex(V_Z, z, 32);
    crypto_ecdh_destroy(&k);

    /* two fresh keys agree */
    crypto_ecdh_key_t a = { 0 }, b = { 0 };
    uint8_t pa[65], pb[65], za[32], zb[32];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_generate(&a, pa));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_generate(&b, pb));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_shared(&a, pb, za));
    TEST_ASSERT_EQUAL(ESP_OK, crypto_ecdh_shared(&b, pa, zb));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(za, zb, 32);
    crypto_ecdh_destroy(&a);
    crypto_ecdh_destroy(&b);
}

TEST_CASE("OLP1: commit, SAS, transcript, keys, MACs and session keys equal pair-v1", "[olp1]")
{
    uint8_t pk_p[65], pk_d[65], n_p[16], n_d[16], c[32], d[32], t[32], z[32], phone_id[8];
    uint8_t k_phone[32], k_cp[32], k_cl[32], mac[32], k1[32], k2[32];
    hx(V_PK_P, pk_p, 65);
    hx(V_PK_D, pk_d, 65);
    hx(V_N_P, n_p, 16);
    hx(V_N_D, n_d, 16);
    hx(V_Z, z, 32);
    hx(V_PHONE_ID, phone_id, 8);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_commit(pk_d, pk_p, n_d, c));
    expect_hex(V_C, c, 32);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_sas_digest(pk_p, pk_d, n_p, n_d, d));
    expect_hex(V_SAS, d, 32);
    uint8_t a = 0, b = 0;
    pair_sas_from_digest(d, &a, &b);
    TEST_ASSERT_EQUAL_UINT8(27, a);
    TEST_ASSERT_EQUAL_UINT8(4, b);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_transcript(V_DEV_ID, pk_p, pk_d, c, n_p, n_d, t));
    expect_hex(V_T, t, 32);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_pair_keys(z, t, k_phone, k_cp, k_cl));
    expect_hex(V_K_PHONE, k_phone, 32);
    expect_hex(V_K_CP, k_cp, 32);
    expect_hex(V_K_CL, k_cl, 32);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_mac_phone(k_cp, t, mac));
    expect_hex(V_MAC_P, mac, 32);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_mac_light(k_cl, t, phone_id, 1, mac));
    expect_hex(V_MAC_L, mac, 32);
    hx(V_S_N_P, n_p, 16);
    hx(V_S_N_D, n_d, 16);
    TEST_ASSERT_EQUAL(ESP_OK, olp1_session_keys(k_phone, n_p, n_d, k1, k2));
    expect_hex(V_K_P2D, k1, 32);
    expect_hex(V_K_D2P, k2, 32);
}

static void check_sealed(const char *key_hex, const char *pt, const char *msg_hex)
{
    static uint8_t msg[128], want[128], out[128];
    uint8_t key[32];
    hx(key_hex, key, 32);
    const size_t len = strlen(msg_hex) / 2;
    hx(msg_hex, want, len);
    size_t n = 0;
    TEST_ASSERT_EQUAL(ESP_OK, olp1_seal(key, 1, (const uint8_t *)pt, strlen(pt), msg, sizeof(msg), &n));
    TEST_ASSERT_EQUAL_UINT32(len, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, msg, len);
    uint64_t ctr = 0;
    TEST_ASSERT_EQUAL(ESP_OK, olp1_open(key, msg, n, &ctr, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)ctr);
    TEST_ASSERT_EQUAL_UINT32(strlen(pt), n);
    TEST_ASSERT_EQUAL_MEMORY(pt, out, n);
}

TEST_CASE("OLP1: both sealed frames of pair-v1, seal and open", "[olp1]")
{
    check_sealed(V_K_P2D, V_PT_P2D, V_MSG_P2D);
    check_sealed(V_K_D2P, V_PT_D2P, V_MSG_D2P);
}

TEST_CASE("OLP1: tampered ciphertext, header or tag and a wrong key are rejected", "[olp1]")
{
    static uint8_t msg[128], out[128];
    uint8_t key[32];
    hx(V_K_P2D, key, 32);
    const size_t len = strlen(V_MSG_P2D) / 2;
    size_t n = 0;
    uint64_t ctr = 0;
    const size_t positions[] = { 1, 8, 9, 20, len - 1 }; /* counter, counter, ciphertext, ciphertext, tag */
    for (size_t i = 0; i < sizeof(positions) / sizeof(positions[0]); i++) {
        hx(V_MSG_P2D, msg, len);
        msg[positions[i]] ^= 0x01;
        memset(out, 0xaa, sizeof(out));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, olp1_open(key, msg, len, &ctr, out, sizeof(out), &n));
        TEST_ASSERT_EQUAL_UINT32(0, n);
        TEST_ASSERT_EQUAL_HEX8(0, out[0]); /* wiped */
    }
    hx(V_MSG_P2D, msg, len);
    uint8_t wrong[32];
    hx(V_K_D2P, wrong, 32);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, olp1_open(wrong, msg, len, &ctr, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, olp1_open(key, msg, OLP1_HDR_LEN + OLP1_TAG_LEN - 1, &ctr, out, sizeof(out), &n));
    msg[0] = OLP1_KIND_PLAIN;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, olp1_open(key, msg, len, &ctr, out, sizeof(out), &n));
    /* plain GCM: a bad tag through the bare API */
    uint8_t nonce[12] = { 0 }, ct[16 + 4];
    TEST_ASSERT_EQUAL(ESP_OK, crypto_gcm_seal(key, nonce, NULL, 0, (const uint8_t *)"abcd", 4, ct, sizeof(ct)));
    ct[sizeof(ct) - 1] ^= 0x80;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, crypto_gcm_open(key, nonce, NULL, 0, ct, sizeof(ct), out, sizeof(out)));
}

void app_main(void)
{
    UNITY_BEGIN();
    unity_run_all_tests();
    UNITY_END();
}
