/* Unit tests for the Wi-Fi policy: boot mode, reconnect backoff and the status LED hint. */
#include "unity.h"
#include "lamp_net_policy.h"

TEST_CASE("boot mode: saved Wi-Fi is station, else Bluetooth only, hotspot only without Bluetooth", "[net]")
{
    /* saved Wi-Fi always wins: a failed Bluetooth never stops Wi-Fi, the force flag is ignored */
    TEST_ASSERT_EQUAL(NET_BOOT_STATION, net_boot_mode(true, true, false));
    TEST_ASSERT_EQUAL(NET_BOOT_STATION, net_boot_mode(true, false, false));
    TEST_ASSERT_EQUAL(NET_BOOT_STATION, net_boot_mode(true, true, true));
    TEST_ASSERT_EQUAL(NET_BOOT_STATION, net_boot_mode(true, false, true));
    /* fresh, factory reset, Wi-Fi forgotten */
    TEST_ASSERT_EQUAL(NET_BOOT_BLE_ONLY, net_boot_mode(false, true, false));
    /* emergency path: Bluetooth failed at start, or never came up in the previous boot */
    TEST_ASSERT_EQUAL(NET_BOOT_HOTSPOT, net_boot_mode(false, false, false));
    TEST_ASSERT_EQUAL(NET_BOOT_HOTSPOT, net_boot_mode(false, true, true));
    TEST_ASSERT_EQUAL(NET_BOOT_HOTSPOT, net_boot_mode(false, false, true));
}

TEST_CASE("backoff: 2 s doubling to 60 s for 10 min since boot or loss, then 300 s", "[net]")
{
    const uint32_t expect[] = { 2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000 };
    uint32_t prev = 0;
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        prev = wifi_backoff_next(prev, (int64_t)i * 1000);
        TEST_ASSERT_EQUAL_UINT32(expect[i], prev);
    }
    /* the boundary: still doubling just before 10 min, fixed from 10 min on */
    TEST_ASSERT_EQUAL_UINT32(60000, wifi_backoff_next(60000, 10LL * 60 * 1000 - 1));
    TEST_ASSERT_EQUAL_UINT32(300000, wifi_backoff_next(60000, 10LL * 60 * 1000));
    TEST_ASSERT_EQUAL_UINT32(300000, wifi_backoff_next(0, 10LL * 60 * 1000));
    TEST_ASSERT_EQUAL_UINT32(300000, wifi_backoff_next(300000, 3LL * 60 * 60 * 1000));
    /* after a loss the count starts again; a large previous delay inside the window is capped */
    TEST_ASSERT_EQUAL_UINT32(2000, wifi_backoff_next(0, 0));
    TEST_ASSERT_EQUAL_UINT32(60000, wifi_backoff_next(300000, 5000));
    TEST_ASSERT_EQUAL_UINT32(2000, wifi_backoff_next(0, -5)); /* clock oddities count as "just lost" */
    TEST_ASSERT_EQUAL_UINT32(60000, wifi_backoff_next(UINT32_MAX, 0));
}

TEST_CASE("LED: fast blink only during a test and 2 min after boot or loss of a saved Wi-Fi", "[net]")
{
    TEST_ASSERT_TRUE(wifi_led_searching(true, false, 0));
    TEST_ASSERT_TRUE(wifi_led_searching(true, true, 60LL * 60 * 1000));
    TEST_ASSERT_TRUE(wifi_led_searching(false, true, 0));
    TEST_ASSERT_TRUE(wifi_led_searching(false, true, 2LL * 60 * 1000 - 1));
    TEST_ASSERT_FALSE(wifi_led_searching(false, true, 2LL * 60 * 1000));
    TEST_ASSERT_FALSE(wifi_led_searching(false, false, 0)); /* Bluetooth only: steady, no blinking */
}
