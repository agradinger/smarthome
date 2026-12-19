/*
 * OLP1 against app/test/vectors/pair-v1.json (produced by the app's independent node:crypto generator).
 *
 * The production code here only builds the byte layouts (lamp_olp1.h); this test hashes them with its own small
 * SHA-256 / HMAC / HKDF (test-only, FIPS 180-4, RFC 2104, RFC 5869), so on the host it proves that labels, field
 * order and salts match the app. ECDH and AES-GCM run on the device (test_apps/lamp_crypto, build only).
 * Also: the sealed frame layout and GATT packets, base64url wire forms, the SAS mapping and the two logical
 * pictures from app/lib/patterns.js.
 */
#include <string.h>

#include "unity.h"
#include "lamp_auth.h"
#include "lamp_ble_frame.h"
#include "lamp_olp1.h"
#include "lamp_pair.h"
#include "lamp_phone.h"

/* ---------------------------------------------------------------- test-only SHA-256, HMAC, HKDF */

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    size_t buf_len;
    uint64_t total;
} t_sha_t;

static const uint32_t T_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
    0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
    0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2,
};

static uint32_t t_rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static void t_sha_block(t_sha_t *s, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
    }
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = t_rotr(w[i - 15], 7) ^ t_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = t_rotr(w[i - 2], 17) ^ t_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t t1 = h + (t_rotr(e, 6) ^ t_rotr(e, 11) ^ t_rotr(e, 25)) + ((e & f) ^ (~e & g)) + T_K[i] + w[i];
        const uint32_t t2 = (t_rotr(a, 2) ^ t_rotr(a, 13) ^ t_rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void t_sha_init(t_sha_t *s)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, iv, sizeof(iv));
    s->buf_len = 0;
    s->total = 0;
}

static void t_sha_update(t_sha_t *s, const uint8_t *p, size_t n)
{
    s->total += n;
    while (n > 0) {
        const size_t take = 64 - s->buf_len < n ? 64 - s->buf_len : n;
        memcpy(s->buf + s->buf_len, p, take);
        s->buf_len += take;
        p += take;
        n -= take;
        if (s->buf_len == 64) {
            t_sha_block(s, s->buf);
            s->buf_len = 0;
        }
    }
}

static void t_sha_final(t_sha_t *s, uint8_t out[32])
{
    const uint64_t bits = s->total * 8u;
    const uint8_t one = 0x80;
    const uint8_t zero = 0;
    t_sha_update(s, &one, 1);
    while (s->buf_len != 56) {
        t_sha_update(s, &zero, 1);
    }
    uint8_t len[8];
    for (int i = 0; i < 8; i++) {
        len[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    t_sha_update(s, len, 8);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
}

static void t_sha256(const uint8_t *p, size_t n, uint8_t out[32])
{
    t_sha_t s;
    t_sha_init(&s);
    t_sha_update(&s, p, n);
    t_sha_final(&s, out);
}

static void t_hmac(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t n, uint8_t out[32])
{
    uint8_t k[64] = { 0 };
    uint8_t pad[64];
    uint8_t inner[32];
    if (key_len > 64) {
        t_sha256(key, key_len, k);
    } else {
        memcpy(k, key, key_len);
    }
    t_sha_t s;
    for (int i = 0; i < 64; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x36);
    }
    t_sha_init(&s);
    t_sha_update(&s, pad, 64);
    t_sha_update(&s, msg, n);
    t_sha_final(&s, inner);
    for (int i = 0; i < 64; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x5c);
    }
    t_sha_init(&s);
    t_sha_update(&s, pad, 64);
    t_sha_update(&s, inner, 32);
    t_sha_final(&s, out);
}

/* HKDF-SHA256 with 32 bytes of output (one expand block). */
static void t_hkdf(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len, const char *info,
                   uint8_t out[32])
{
    uint8_t prk[32];
    uint8_t msg[64];
    t_hmac(salt, salt_len, ikm, ikm_len, prk);
    const size_t info_len = strlen(info);
    memcpy(msg, info, info_len);
    msg[info_len] = 0x01;
    t_hmac(prk, 32, msg, info_len + 1, out);
}

/* ---------------------------------------------------------------- vectors (pair-v1.json) */

static const char *V_PK_P = "0460fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb67903fe1008b8bc99a41ae9"
                            "e95628bc64f2f1b20c2d7e9f5177a3c294d4462299";
static const char *V_PK_D = "04ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b23028af61281fd35e2fa70025"
                            "23acc85a429cb06ee6648325389f59edfce1405141";
static const char *V_N_P = "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf";
static const char *V_N_D = "b0b1b2b3b4b5b6b7b8b9babbbcbdbebf";
static const char *V_DEV_ID = "3c84279a1f60";
static const char *V_PHONE_ID = "0011223344556677";
static const char *V_C = "050fc5d71dc3907b7f3b94650cb8f27b8b9a15014b13e0fd53024fbfd3ad2137";
static const char *V_SAS = "ab731597a3d04f10e02d4d7d500c1bd587e5d6dd97188a9b1b6c836e7cdba72d";
static const char *V_Z = "61e109425a7adbb9d0137091cff10a55550b708d14ad0137b80fa0ec1328394f";
static const char *V_T = "db739064d5db9b56ca00660ca0987016ddbf7553f2254820ab9875abd93bd3df";
static const char *V_K_PHONE = "537df817b8f4257eb07266a960a860012d6fa74f43eae85df92e7883140e7c30";
static const char *V_K_CP = "5a1f61c390724ac65eceb8273235f5c16055d71db54d9fa48d94498de3c7a587";
static const char *V_K_CL = "942661443d64147a868928e0c6e7d94c3747684a55f22cef5413064ef4b357b9";
static const char *V_MAC_P = "c394d970c8b995c3aa2189424a430f517eb6efedecb2ba81ae22d65fec48f9de";
static const char *V_MAC_L = "ffb1f1b1dcc9bffa6d56c08e16d4cfa553b4a7295912af261e1d6d90cddb921e";
static const char *V_S_N_P = "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf";
static const char *V_S_N_D = "d0d1d2d3d4d5d6d7d8d9dadbdcdddedf";
static const char *V_SALT = "c0c1c2c3c4c5c6c7c8c9cacbcccdcecfd0d1d2d3d4d5d6d7d8d9dadbdcdddedf";
static const char *V_K_P2D = "76df3f8e00bd726370cc822b4a83a51b215d33c6be01aa58135cbd7ab28471dd";
static const char *V_K_D2P = "76ca7111a23c84c306a090c1c49713e032ab86120ab1ccc1b019e3ef4eebf63a";

static const char *V_MSG_P2D = "0200000000000000011770b3b82f2d97b1ce018c63c8462f6a58f7779d0471aa1b27bc660b8571634432"
                               "9bd90c4d0fe91803b9c87fd67d107eb7c553";
static const char *V_PKT_P2D[] = { "80003c0200000000000000011770b3b82f2d97b1", "01ce018c63c8462f6a58f7779d0471aa1b27bc66",
                                   "020b85716344329bd90c4d0fe91803b9c87fd67d", "43107eb7c553" };
static const char *V_MSG_D2P = "020000000000000001c339b32d0a2bbcf4eb2f5c8f1c7ca4bff5fef2f8ac78add5e6c836ac4090cf4c"
                               "29ebc50edb146e8296deed40ef66fc1b1222feadbacfe83ce6609a6489397217f4349a1e";
static const char *V_PKT_D2P[] = { "80004d020000000000000001c339b32d0a2bbcf4", "01eb2f5c8f1c7ca4bff5fef2f8ac78add5e6c836",
                                   "02ac4090cf4c29ebc50edb146e8296deed40ef66", "03fc1b1222feadbacfe83ce6609a6489397217f4",
                                   "44349a1e" };

/* Decode a hex vector of known length (asserts). */
static void hx(const char *hex, uint8_t *out, size_t n)
{
    TEST_ASSERT_EQUAL_UINT32(2 * n, strlen(hex));
    TEST_ASSERT_TRUE(olp1_unhex(hex, out, n));
}

static uint8_t s_buf[OLP1_INPUT_MAX];

typedef struct {
    uint8_t pk_p[OLP1_PK_LEN], pk_d[OLP1_PK_LEN], n_p[16], n_d[16], c[32], t[32], z[32], phone_id[8];
} vec_t;

static void load(vec_t *v)
{
    hx(V_PK_P, v->pk_p, OLP1_PK_LEN);
    hx(V_PK_D, v->pk_d, OLP1_PK_LEN);
    hx(V_N_P, v->n_p, 16);
    hx(V_N_D, v->n_d, 16);
    hx(V_C, v->c, 32);
    hx(V_T, v->t, 32);
    hx(V_Z, v->z, 32);
    hx(V_PHONE_ID, v->phone_id, 8);
}

static void expect_hex(const char *hex, const uint8_t *got, size_t n)
{
    uint8_t want[64];
    hx(hex, want, n);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(want, got, n);
}

TEST_CASE("olp1: test SHA-256 / HMAC know their FIPS and RFC 4231 answers", "[olp1]")
{
    uint8_t d[32];
    t_sha256((const uint8_t *)"abc", 3, d);
    expect_hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", d, 32);
    uint8_t key[20];
    memset(key, 0x0b, sizeof(key));
    t_hmac(key, sizeof(key), (const uint8_t *)"Hi There", 8, d);
    expect_hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", d, 32);
}

TEST_CASE("olp1: commit, sas digest and transcript match the app vectors", "[olp1]")
{
    static vec_t v;
    load(&v);
    uint8_t d[32];

    size_t n = olp1_commit_input(v.pk_d, v.pk_p, v.n_d, s_buf, sizeof(s_buf));
    TEST_ASSERT_EQUAL_UINT32(11 + 65 + 65 + 16, n);
    t_sha256(s_buf, n, d);
    expect_hex(V_C, d, 32);

    n = olp1_sas_input(v.pk_p, v.pk_d, v.n_p, v.n_d, s_buf, sizeof(s_buf));
    TEST_ASSERT_EQUAL_UINT32(8 + 65 + 65 + 16 + 16, n);
    t_sha256(s_buf, n, d);
    expect_hex(V_SAS, d, 32);
    uint8_t a = 0;
    uint8_t b = 0;
    pair_sas_from_digest(d, &a, &b);
    TEST_ASSERT_EQUAL_UINT8(27, a);
    TEST_ASSERT_EQUAL_UINT8(4, b);

    n = olp1_transcript_input(V_DEV_ID, v.pk_p, v.pk_d, v.c, v.n_p, v.n_d, s_buf, sizeof(s_buf));
    TEST_ASSERT_EQUAL_UINT32(15 + 1 + 12 + 65 + 65 + 32 + 16 + 16, n);
    t_sha256(s_buf, n, d);
    expect_hex(V_T, d, 32);

    /* invalid input and too small buffers give 0 */
    TEST_ASSERT_EQUAL_UINT32(0, olp1_transcript_input("", v.pk_p, v.pk_d, v.c, v.n_p, v.n_d, s_buf, sizeof(s_buf)));
    TEST_ASSERT_EQUAL_UINT32(0, olp1_transcript_input(NULL, v.pk_p, v.pk_d, v.c, v.n_p, v.n_d, s_buf, sizeof(s_buf)));
    TEST_ASSERT_EQUAL_UINT32(0, olp1_commit_input(v.pk_d, v.pk_p, v.n_d, s_buf, 156));
    TEST_ASSERT_EQUAL_UINT32(0, olp1_commit_input(v.pk_d, v.pk_p, v.n_d, NULL, 0));
    TEST_ASSERT_TRUE(olp1_pk_format_ok(v.pk_p, OLP1_PK_LEN));
    TEST_ASSERT_FALSE(olp1_pk_format_ok(v.pk_p, 64));
    v.pk_p[0] = 0x02;
    TEST_ASSERT_FALSE(olp1_pk_format_ok(v.pk_p, OLP1_PK_LEN));
}

TEST_CASE("olp1: keys, mac_p, mac_l and session keys match the app vectors", "[olp1]")
{
    static vec_t v;
    load(&v);
    uint8_t k_phone[32], k_cp[32], k_cl[32], mac[32];
    t_hkdf(v.z, 32, v.t, 32, OLP1_L_PHONE_KEY, k_phone);
    t_hkdf(v.z, 32, v.t, 32, OLP1_L_CONFIRM_PHONE, k_cp);
    t_hkdf(v.z, 32, v.t, 32, OLP1_L_CONFIRM_LIGHT, k_cl);
    expect_hex(V_K_PHONE, k_phone, 32);
    expect_hex(V_K_CP, k_cp, 32);
    expect_hex(V_K_CL, k_cl, 32);

    size_t n = olp1_mac_phone_input(v.t, s_buf, sizeof(s_buf));
    TEST_ASSERT_EQUAL_UINT32(5 + 32, n);
    t_hmac(k_cp, 32, s_buf, n, mac);
    expect_hex(V_MAC_P, mac, 32);

    n = olp1_mac_light_input(v.t, v.phone_id, PHONE_ROLE_ADMIN, s_buf, sizeof(s_buf));
    TEST_ASSERT_EQUAL_UINT32(5 + 32 + 8 + 1, n);
    t_hmac(k_cl, 32, s_buf, n, mac);
    expect_hex(V_MAC_L, mac, 32);

    uint8_t sn_p[16], sn_d[16], salt[32], k[32];
    hx(V_S_N_P, sn_p, 16);
    hx(V_S_N_D, sn_d, 16);
    olp1_session_salt(sn_p, sn_d, salt);
    expect_hex(V_SALT, salt, 32);
    t_hkdf(k_phone, 32, salt, 32, OLP1_L_P2D, k);
    expect_hex(V_K_P2D, k, 32);
    t_hkdf(k_phone, 32, salt, 32, OLP1_L_D2P, k);
    expect_hex(V_K_D2P, k, 32);
}

/* Frame the sealed message at packet size 20 and compare with the vector packets, then reassemble them. */
static void check_frame(const char *msg_hex, const char *const pkts[], size_t n_pkts)
{
    static uint8_t msg[128];
    static ble_reasm_t r;
    const size_t len = strlen(msg_hex) / 2;
    TEST_ASSERT_TRUE(len <= sizeof(msg));
    hx(msg_hex, msg, len);

    uint64_t ctr = 0;
    TEST_ASSERT_TRUE(olp1_sealed_parse(msg, len, &ctr));
    TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)ctr);
    uint8_t hdr[OLP1_HDR_LEN], nonce[OLP1_GCM_NONCE_LEN];
    olp1_sealed_header(ctr, hdr);
    olp1_gcm_nonce(ctr, nonce);
    expect_hex("020000000000000001", hdr, OLP1_HDR_LEN); /* aad */
    TEST_ASSERT_EQUAL_HEX8_ARRAY(hdr, msg, OLP1_HDR_LEN);
    expect_hex("000000000000000000000001", nonce, OLP1_GCM_NONCE_LEN);

    ble_frag_t f;
    uint8_t pkt[20], want[20];
    TEST_ASSERT_TRUE(ble_frag_init(&f, msg, len, 20));
    ble_reasm_reset(&r);
    size_t i = 0;
    size_t pl;
    ble_reasm_result_t res = BLE_REASM_MORE;
    while ((pl = ble_frag_next(&f, pkt)) > 0) {
        TEST_ASSERT_TRUE(i < n_pkts);
        TEST_ASSERT_EQUAL_UINT32(strlen(pkts[i]) / 2, pl);
        hx(pkts[i], want, pl);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(want, pkt, pl);
        res = ble_reasm_push(&r, want, pl);
        i++;
    }
    TEST_ASSERT_EQUAL_UINT32(n_pkts, i);
    TEST_ASSERT_EQUAL(BLE_REASM_DONE, res);
    size_t got = 0;
    const uint8_t *m = ble_reasm_msg(&r, &got);
    TEST_ASSERT_EQUAL_UINT32(len, got);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(msg, m, len);
}

TEST_CASE("olp1: sealed frames, header, nonce and 20-byte GATT packets match the app vectors", "[olp1]")
{
    check_frame(V_MSG_P2D, V_PKT_P2D, sizeof(V_PKT_P2D) / sizeof(V_PKT_P2D[0]));
    check_frame(V_MSG_D2P, V_PKT_D2P, sizeof(V_PKT_D2P) / sizeof(V_PKT_D2P[0]));
    uint8_t m[OLP1_HDR_LEN + OLP1_TAG_LEN] = { OLP1_KIND_SEALED };
    TEST_ASSERT_TRUE(olp1_sealed_parse(m, sizeof(m), NULL));
    TEST_ASSERT_FALSE(olp1_sealed_parse(m, sizeof(m) - 1, NULL)); /* shorter than header + tag */
    m[0] = OLP1_KIND_PLAIN;
    TEST_ASSERT_FALSE(olp1_sealed_parse(m, sizeof(m), NULL));
    uint8_t h[OLP1_HDR_LEN];
    olp1_sealed_header(0x0102030405060708ULL, h);
    expect_hex("020102030405060708", h, OLP1_HDR_LEN);
}

TEST_CASE("olp1: base64url wire forms and phone id hex match the app", "[olp1]")
{
    const struct {
        const char *b64;
        const char *hex;
        size_t n;
    } w[] = { /* not static: the V_* strings are variables, not constant expressions in C */
        { "BGD-1LolWp0xyWHrdMY1bWjASbiSO2H6bOZpYi5g8p-2eQP-EAi4vJmkGunpVii8ZPLxsgwtfp9Rd6PClNRGIpk", V_PK_P, 65 },
        { "BOrSGFkBGeiHaykUb_icphdwxO27-X04zjhe0oHYprIwKK9hKB_TXi-nACUjrMhaQpywbuZkgyU4n1nt_OFAUUE", V_PK_D, 65 },
        { "BQ_F1x3DkHt_O5RlDLjye4uaFQFLE-D9UwJPv9OtITc", V_C, 32 },
        { "oKGio6SlpqeoqaqrrK2urw", V_N_P, 16 },
        { "sLGys7S1tre4ubq7vL2-vw", V_N_D, 16 },
        { "w5TZcMi5lcOqIYlCSkMPUX627-3ssrqBriLWX-xI-d4", V_MAC_P, 32 },
        { "_7HxsdzJv_ptVsCOFtTPpVO0pylZEq8mHh1tkM3bkh4", V_MAC_L, 32 },
    };
    for (size_t i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        uint8_t bin[65];
        uint8_t want[65];
        size_t n = 0;
        TEST_ASSERT_TRUE(auth_b64url_decode(w[i].b64, strlen(w[i].b64), bin, sizeof(bin), &n));
        TEST_ASSERT_EQUAL_UINT32(w[i].n, n);
        hx(w[i].hex, want, n);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(want, bin, n);
        char enc[96];
        TEST_ASSERT_EQUAL_UINT32(strlen(w[i].b64), auth_b64url_encode(want, n, enc, sizeof(enc)));
        TEST_ASSERT_EQUAL_STRING(w[i].b64, enc);
    }
    uint8_t id[8];
    char hex[17];
    TEST_ASSERT_TRUE(olp1_unhex("0011223344556677", id, 8));
    olp1_hex(id, 8, hex);
    TEST_ASSERT_EQUAL_STRING("0011223344556677", hex);
    TEST_ASSERT_TRUE(olp1_unhex("ABCDEFabcdef0123", id, 8));
    olp1_hex(id, 8, hex);
    TEST_ASSERT_EQUAL_STRING("abcdefabcdef0123", hex);
    TEST_ASSERT_FALSE(olp1_unhex("001122334455667", id, 8));   /* 15 digits */
    TEST_ASSERT_FALSE(olp1_unhex("00112233445566778", id, 8)); /* 17 digits */
    TEST_ASSERT_FALSE(olp1_unhex("00112233445566zz", id, 8));
    TEST_ASSERT_FALSE(olp1_unhex(NULL, id, 8));
}

/* The two logical 32 x 8 pictures from app/lib/patterns.js (row 0 first). */
static void check_layout(uint8_t a, uint8_t b, const char *outer, const char *centre)
{
    static const char letters[] = "RGBW";
    for (uint16_t y = 0; y < 8; y++) {
        const char *want = (y < 2 || y >= 6) ? outer : centre;
        char row[33];
        for (uint16_t x = 0; x < 32; x++) {
            const int c = pair_xy_color(32, 8, x, y, a, b);
            TEST_ASSERT_TRUE(c >= 0 && c < 4);
            row[x] = letters[c];
        }
        row[32] = '\0';
        TEST_ASSERT_EQUAL_STRING(want, row);
    }
}

TEST_CASE("olp1: logical pictures equal the app's layout() for (14, 9) and (27, 4)", "[olp1]")
{
    check_layout(14, 9, "RRRRGGGGBBBBWWWWWWWWBBBBGGGGRRRR", "RRRRRRRRWWWWWWWWWWWWWWWWRRRRRRRR");
    check_layout(27, 4, "GGGGBBBBBBBBWWWWWWWWBBBBBBBBGGGG", "RRRRRRRRGGGGGGGGGGGGGGGGRRRRRRRR");
    TEST_ASSERT_EQUAL_INT(-1, pair_xy_color(32, 8, 32, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, pair_xy_color(32, 8, 0, 8, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, pair_xy_color(0, 8, 0, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(-1, pair_xy_color(32, 8, 0, 0, 35, 0));
}
