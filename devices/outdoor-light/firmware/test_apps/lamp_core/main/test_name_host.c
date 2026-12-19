/* Unit tests for lamp name, slug and Host header check. */
#include <string.h>

#include "unity.h"
#include "lamp_host.h"
#include "lamp_name.h"

TEST_CASE("slug: umlauts, spaces and punctuation", "[name]")
{
    char slug[NAME_SLUG_SIZE];
    name_slug("Front Door S\xC3\xBC" "d!", "fallback", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("front-door-sued", slug);
    name_slug("  Gro\xC3\x9F" "e  \xC3\x84pfel--Light 2 ", "fallback", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("grosse-aepfel-light-2", slug);
    name_slug("Outdoor-Light-0A1B", "fallback", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("outdoor-light-0a1b", slug);
}

TEST_CASE("slug: empty or only special characters gives the fallback", "[name]")
{
    char slug[NAME_SLUG_SIZE];
    name_slug("", "outdoor-light-0a1b", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("outdoor-light-0a1b", slug);
    name_slug("!!! ??? \xE2\x98\x80", "outdoor-light-0a1b", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("outdoor-light-0a1b", slug);
    name_slug(NULL, "outdoor-light-0a1b", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_STRING("outdoor-light-0a1b", slug);
}

TEST_CASE("slug: longest valid name fits, small buffer is cut cleanly", "[name]")
{
    char name[NAME_MAX_LEN + 1];
    char slug[NAME_SLUG_SIZE];
    for (int i = 0; i < 16; i++) { /* 16 x "ü" = 32 bytes -> 32 characters "ue" */
        name[2 * i] = (char)0xC3;
        name[2 * i + 1] = (char)0xBC;
    }
    name[NAME_MAX_LEN] = '\0';
    TEST_ASSERT_TRUE(name_valid(name));
    name_slug(name, "x", slug, sizeof(slug));
    TEST_ASSERT_EQUAL_size_t(32, strlen(slug));

    char small[6];
    name_slug("ab cd ef", "x", small, sizeof(small));
    TEST_ASSERT_EQUAL_STRING("ab-cd", small);
    name_slug("abcd efgh", "x", small, sizeof(small));
    TEST_ASSERT_EQUAL_STRING("abcd", small); /* never ends with '-' */
}

TEST_CASE("name: length, control characters and UTF-8", "[name]")
{
    char n32[33];
    char n33[34];
    memset(n32, 'a', 32);
    n32[32] = '\0';
    memset(n33, 'a', 33);
    n33[33] = '\0';
    TEST_ASSERT_TRUE(name_valid("Front Door S\xC3\xBC" "d!"));
    TEST_ASSERT_TRUE(name_valid(n32));
    TEST_ASSERT_FALSE(name_valid(n33));
    TEST_ASSERT_FALSE(name_valid(""));
    TEST_ASSERT_FALSE(name_valid(NULL));
    TEST_ASSERT_FALSE(name_valid("Front\nDoor S\xC3\xBC" "d"));
    TEST_ASSERT_FALSE(name_valid("Tab\there"));
    TEST_ASSERT_FALSE(name_valid("del\x7F"));
    TEST_ASSERT_FALSE(name_valid("c1\xC2\x85"));      /* U+0085 */
    TEST_ASSERT_FALSE(name_valid("bad\xC3"));         /* truncated */
    TEST_ASSERT_FALSE(name_valid("over\xC0\xAF"));    /* overlong */
    TEST_ASSERT_FALSE(name_valid("sur\xED\xA0\x80")); /* surrogate */
}

TEST_CASE("host: allowed names, IPs and ports", "[host]")
{
    TEST_ASSERT_TRUE(host_check_allowed("x.local", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("x.local.", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("X.LOCAL:443", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("front-door.local", "front-door"));
    TEST_ASSERT_TRUE(host_check_allowed("192.168.178.20", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("192.168.178.20:80", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("[::1]", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("[::1]:8443", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("10.0.0.1", NULL));
}

TEST_CASE("host: bare DHCP name, exact match only", "[host]")
{
    TEST_ASSERT_TRUE(host_check_allowed("x", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("X", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("x:80", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("x:443", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("Outdoor-Light-D165:443", "outdoor-light-d165"));

    TEST_ASSERT_FALSE(host_check_allowed("xx", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x-", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("-x", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.evil.com", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.local.evil", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x:", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x:abc", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x:80:80", "x"));
    TEST_ASSERT_FALSE(host_check_allowed(" x", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x ", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.fritz.box:443", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("localhost", "x"));
    TEST_ASSERT_TRUE(host_check_allowed("x.local:443", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x", "xx"));
    TEST_ASSERT_FALSE(host_check_allowed("x", ""));
    TEST_ASSERT_FALSE(host_check_allowed("x", NULL));
    TEST_ASSERT_FALSE(host_check_allowed("localhost", "localhost"));
    TEST_ASSERT_FALSE(host_check_allowed("LOCALHOST", "localhost"));
}

TEST_CASE("host: rejected names", "[host]")
{
    TEST_ASSERT_FALSE(host_check_allowed("x.fritz.box", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("256.1.1.1", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.local:abc", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.local:", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("y.local", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("xx.local", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.local..", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("localhost", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("1.2.3", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("1.2.3.4.", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("[::1", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("[evil.com]", "x"));
    TEST_ASSERT_FALSE(host_check_allowed("", "x"));
    TEST_ASSERT_FALSE(host_check_allowed(NULL, "x"));
    TEST_ASSERT_FALSE(host_check_allowed("x.local", NULL));
}

TEST_CASE("host: strip port", "[host]")
{
    char out[32];
    TEST_ASSERT_TRUE(host_check_strip_port("x.local:80", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("x.local", out);
    TEST_ASSERT_TRUE(host_check_strip_port("[::1]:80", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("[::1]", out);
    TEST_ASSERT_TRUE(host_check_strip_port("10.0.0.1", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("10.0.0.1", out);
    TEST_ASSERT_TRUE(host_check_strip_port("x:80", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("x", out);
    char tiny[4];
    TEST_ASSERT_FALSE(host_check_strip_port("x.local", tiny, sizeof(tiny)));
    TEST_ASSERT_EQUAL_STRING("", tiny);
}

TEST_CASE("text: well-formed UTF-8 without control characters (scanned Wi-Fi names)", "[name]")
{
    TEST_ASSERT_TRUE(text_valid("Home", 32));
    TEST_ASSERT_TRUE(text_valid("M\xC3\xBCller-WLAN", 32));          /* ü in UTF-8 */
    TEST_ASSERT_TRUE(text_valid("\xE2\x82\xAC \xF0\x9F\x92\xA1", 32)); /* euro sign, 4-byte emoji */
    TEST_ASSERT_TRUE(text_valid("\"quote\\", 32));                    /* escaped by cJSON, fine */
    TEST_ASSERT_FALSE(text_valid("M\xFCller-WLAN", 32));              /* Latin-1 ü */
    TEST_ASSERT_FALSE(text_valid("\xC0\xAF", 32));                    /* overlong '/' */
    TEST_ASSERT_FALSE(text_valid("\xE0\x80\xAF", 32));                /* overlong, 3 bytes */
    TEST_ASSERT_FALSE(text_valid("\xF0\x80\x80\xAF", 32));            /* overlong, 4 bytes */
    TEST_ASSERT_FALSE(text_valid("ab\xC3", 32));                      /* truncated at the end */
    TEST_ASSERT_FALSE(text_valid("\xE2\x82x", 32));                   /* truncated inside */
    TEST_ASSERT_FALSE(text_valid("\xED\xA0\x80", 32));                /* surrogate U+D800 */
    TEST_ASSERT_FALSE(text_valid("\xED\xBF\xBF", 32));                /* surrogate U+DFFF */
    TEST_ASSERT_FALSE(text_valid("\xF4\x90\x80\x80", 32));            /* above U+10FFFF */
    TEST_ASSERT_FALSE(text_valid("\x80", 32));                        /* lone continuation byte */
    TEST_ASSERT_FALSE(text_valid("a\tb", 32));
    TEST_ASSERT_FALSE(text_valid("a\x7F", 32));
    TEST_ASSERT_FALSE(text_valid("a\xC2\x85", 32));                   /* C1 control U+0085 */
    TEST_ASSERT_FALSE(text_valid("", 32));
    TEST_ASSERT_FALSE(text_valid(NULL, 32));
    TEST_ASSERT_TRUE(text_valid("12345678901234567890123456789012", 32));
    TEST_ASSERT_FALSE(text_valid("123456789012345678901234567890123", 32));
}
