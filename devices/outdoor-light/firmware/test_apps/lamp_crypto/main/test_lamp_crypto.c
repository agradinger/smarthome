/*
 * Device tests for lamp_crypto. Flash, then read the console: the timing lines give the PBKDF2 speed for
 * CONFIG_OUTDOOR_LIGHT_PBKDF2_ITERATIONS. Only public data is logged (lengths, times, pass/fail), never keys.
 */
#include <inttypes.h>
#include <string.h>

#include "unity.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lamp_crypto.h"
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

void app_main(void)
{
    UNITY_BEGIN();
    unity_run_all_tests();
    UNITY_END();
}
