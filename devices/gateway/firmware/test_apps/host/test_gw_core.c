/* Host tests of the pure gateway parts (components/gw_core). */
#include <stdint.h>
#include <string.h>

#include "gw_core.h"
#include "unity.h"

#define MIN_MS (60LL * 1000)

TEST_CASE("gate: no Wi-Fi saved is open at any time, a saved one only 10 min after a power-on", "[gw]")
{
    TEST_ASSERT_TRUE(gw_setup_open(false, false, 100 * MIN_MS));
    TEST_ASSERT_TRUE(gw_setup_open(true, true, 0));
    TEST_ASSERT_TRUE(gw_setup_open(true, true, 10 * MIN_MS - 1));
    TEST_ASSERT_FALSE(gw_setup_open(true, true, 10 * MIN_MS));
    TEST_ASSERT_FALSE(gw_setup_open(true, false, 1000)); /* software reset, crash, watchdog: no window */
    TEST_ASSERT_FALSE(gw_setup_open(true, true, -1));
}

TEST_CASE("gate: minutes left round up and end at 0", "[gw]")
{
    TEST_ASSERT_EQUAL_INT(10, gw_setup_minutes_left(true, 0));
    TEST_ASSERT_EQUAL_INT(10, gw_setup_minutes_left(true, 1));
    TEST_ASSERT_EQUAL_INT(9, gw_setup_minutes_left(true, MIN_MS));
    TEST_ASSERT_EQUAL_INT(1, gw_setup_minutes_left(true, 10 * MIN_MS - 1));
    TEST_ASSERT_EQUAL_INT(0, gw_setup_minutes_left(true, 10 * MIN_MS));
    TEST_ASSERT_EQUAL_INT(0, gw_setup_minutes_left(false, 0));
}

TEST_CASE("gate: locked before too_far, RSSI -75 is near, unknown is too far", "[gw]")
{
    TEST_ASSERT_EQUAL_INT(GW_GATE_LOCKED, gw_gate(true, false, 0, true, -40));
    TEST_ASSERT_EQUAL_INT(GW_GATE_LOCKED, gw_gate(true, true, 10 * MIN_MS, false, 0));
    TEST_ASSERT_EQUAL_INT(GW_GATE_OK, gw_gate(true, true, 0, true, -75));
    TEST_ASSERT_EQUAL_INT(GW_GATE_TOO_FAR, gw_gate(true, true, 0, true, -76));
    TEST_ASSERT_EQUAL_INT(GW_GATE_TOO_FAR, gw_gate(false, false, 0, false, 0));
    TEST_ASSERT_EQUAL_INT(GW_GATE_OK, gw_gate(false, false, 99 * MIN_MS, true, -60));
}

TEST_CASE("text: UTF-8 without control characters, length in bytes", "[gw]")
{
    TEST_ASSERT_TRUE(gw_text_valid("Home", 32));
    TEST_ASSERT_TRUE(gw_text_valid("Wohnzimmer \xC3\xBC", 32));
    TEST_ASSERT_FALSE(gw_text_valid("", 32));
    TEST_ASSERT_FALSE(gw_text_valid("bad\xFC", 32));      /* Latin-1 */
    TEST_ASSERT_FALSE(gw_text_valid("a\nb", 32));
    TEST_ASSERT_FALSE(gw_text_valid("\xC0\x80", 32));     /* overlong */
    TEST_ASSERT_FALSE(gw_text_valid("\xED\xA0\x80", 32)); /* surrogate */
    TEST_ASSERT_FALSE(gw_text_valid("123456789", 8));
    TEST_ASSERT_FALSE(gw_text_valid(NULL, 8));
}

TEST_CASE("password: none, 8 to 63 characters, or 64 hex digits", "[gw]")
{
    char hex[65];
    memset(hex, 'a', 64);
    hex[64] = '\0';
    TEST_ASSERT_TRUE(gw_password_ok(""));
    TEST_ASSERT_TRUE(gw_password_ok("12345678"));
    TEST_ASSERT_FALSE(gw_password_ok("1234567"));
    TEST_ASSERT_TRUE(gw_password_ok(hex));
    hex[10] = 'x';
    TEST_ASSERT_FALSE(gw_password_ok(hex));
    TEST_ASSERT_FALSE(gw_password_ok(NULL));
}

TEST_CASE("base64url: round trip of every length, rejects bad input", "[gw]")
{
    uint8_t in[70];
    for (size_t i = 0; i < sizeof(in); i++) {
        in[i] = (uint8_t)(i * 37 + 11);
    }
    for (size_t len = 0; len <= sizeof(in); len++) {
        char enc[100];
        uint8_t dec[70];
        gw_b64url_encode(in, len, enc);
        TEST_ASSERT_EQUAL_size_t(gw_b64url_len(len), strlen(enc));
        TEST_ASSERT_EQUAL_size_t(len, gw_b64url_decode(enc, strlen(enc), dec, sizeof(dec)));
        if (len > 0) {
            TEST_ASSERT_EQUAL_MEMORY(in, dec, len);
        }
    }
    uint8_t out[8];
    TEST_ASSERT_EQUAL_size_t(3, gw_b64url_decode("-_-_", 4, out, sizeof(out)));
    TEST_ASSERT_EQUAL_HEX8(0xfb, out[0]);
    TEST_ASSERT_EQUAL_size_t(SIZE_MAX, gw_b64url_decode("ab+/", 4, out, sizeof(out))); /* not the url alphabet */
    TEST_ASSERT_EQUAL_size_t(SIZE_MAX, gw_b64url_decode("abc=", 4, out, sizeof(out))); /* padding */
    TEST_ASSERT_EQUAL_size_t(SIZE_MAX, gw_b64url_decode("a", 1, out, sizeof(out)));    /* bad length */
    TEST_ASSERT_EQUAL_size_t(SIZE_MAX, gw_b64url_decode("AB", 2, out, sizeof(out)));   /* trailing bits */
    TEST_ASSERT_EQUAL_size_t(SIZE_MAX, gw_b64url_decode("AAAAAAAAAAAA", 12, out, 8)); /* too long */
    TEST_ASSERT_EQUAL_size_t(1, gw_b64url_decode("AA", 2, out, sizeof(out)));
}

TEST_CASE("scan: hidden and invalid names out, each SSID once at its strongest, strongest first", "[gw]")
{
    gw_ap_t aps[6];
    memset(aps, 0, sizeof(aps));
    const struct {
        const char *ssid;
        int8_t rssi;
    } in[6] = { { "Home", -70 }, { "", -30 }, { "Office", -50 }, { "Home", -40 }, { "bad\xFC", -20 }, { "Cafe", -90 } };
    for (int i = 0; i < 6; i++) {
        strcpy(aps[i].ssid, in[i].ssid);
        aps[i].rssi = in[i].rssi;
        aps[i].secure = i != 5;
    }
    const size_t n = gw_scan_prepare(aps, 6);
    TEST_ASSERT_EQUAL_size_t(3, n);
    TEST_ASSERT_EQUAL_STRING("Home", aps[0].ssid);
    TEST_ASSERT_EQUAL_INT(-40, aps[0].rssi);
    TEST_ASSERT_EQUAL_STRING("Office", aps[1].ssid);
    TEST_ASSERT_EQUAL_STRING("Cafe", aps[2].ssid);
    TEST_ASSERT_FALSE(aps[2].secure);
    TEST_ASSERT_EQUAL_size_t(0, gw_scan_prepare(NULL, 3));
}

/* app/test/vectors/gw-wifi-v1.json: the app's base64url of the box decodes in C to the vector's bytes (salt = pk ||
 * pk_app, iv), and the gateway's encoding of pk is the string the app reads. */
static void hex_to(const char *hex, uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned v = 0;
        for (int k = 0; k < 2; k++) {
            const char c = hex[2 * i + (size_t)k];
            v = v * 16u + (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10);
        }
        out[i] = (uint8_t)v;
    }
}

TEST_CASE("base64url: the gw-wifi-v1 vector box decodes to the vector's bytes", "[gw]")
{
    static const char *PK = "BDK9s29ipMD6zviOIcHSiPKkq9mVtb36eF4dIdiHPRR11x_Gy4coDXilARRnaHwLFPS8X2bYBTl_64nk1S0GZAc";
    static const char *PK_APP = "BA6NcsqZEa6aemCyKFlWmDEn-XrsqK9kFqEoiWyvRBhzyLYR6EBj8wnko8_6aVUKvVFtGGi2ukzjCjhPs2nnxDI";
    static const char *SALT = "0432bdb36f62a4c0facef88e21c1d288f2a4abd995b5bdfa785e1d21d8873d1475d71fc6cb87280d78a5011467687c0b14f4bc5f66d805397feb89e4d52d066407040e8d72ca9911ae9a7a60b2285956983127f97aeca8af6416a128896caf441873c8b611e84063f309e4a3cffa69550abd516d1868b6ba4ce30a384fb369e7c432";
    static const char *CT = "NBl9AwlfKWEjggqdL9BNrOhV1Ajs1_G-PNQN6mlpjDRhTr0l-OSw1G9fxNvDC4wh9rX0T3bXBbocp2-ugdqGByS4";
    uint8_t salt[130];
    hex_to(SALT, salt, sizeof(salt));
    uint8_t pk[65];
    uint8_t pk_app[65];
    TEST_ASSERT_EQUAL_size_t(65, gw_b64url_decode(PK, strlen(PK), pk, sizeof(pk)));
    TEST_ASSERT_EQUAL_size_t(65, gw_b64url_decode(PK_APP, strlen(PK_APP), pk_app, sizeof(pk_app)));
    TEST_ASSERT_EQUAL_MEMORY(salt, pk, 65);
    TEST_ASSERT_EQUAL_MEMORY(salt + 65, pk_app, 65);
    char enc[96];
    gw_b64url_encode(pk, sizeof(pk), enc);
    TEST_ASSERT_EQUAL_STRING(PK, enc);
    uint8_t iv[12];
    const uint8_t want_iv[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    TEST_ASSERT_EQUAL_size_t(12, gw_b64url_decode("AQIDBAUGBwgJCgsM", 16, iv, sizeof(iv)));
    TEST_ASSERT_EQUAL_MEMORY(want_iv, iv, 12);
    uint8_t ct[416];
    /* {"ssid":"Home Wi-Fi ü","pass":"correct horse 42"} is 50 bytes of UTF-8: ciphertext plus the 16-byte tag */
    TEST_ASSERT_EQUAL_size_t(50 + 16, gw_b64url_decode(CT, strlen(CT), ct, sizeof(ct)));
}
