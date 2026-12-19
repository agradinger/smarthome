#include "lamp_net_policy.h"

net_boot_mode_t net_boot_mode(bool wifi_saved, bool ble_ok, bool force_hotspot)
{
    if (wifi_saved) {
        return NET_BOOT_STATION;
    }
    return ble_ok && !force_hotspot ? NET_BOOT_BLE_ONLY : NET_BOOT_HOTSPOT;
}

uint32_t wifi_backoff_next(uint32_t prev_ms, int64_t since_loss_ms)
{
    if (since_loss_ms >= WIFI_BACKOFF_FAST_FOR_MS) {
        return WIFI_BACKOFF_SLOW_MS;
    }
    if (prev_ms == 0) {
        return WIFI_BACKOFF_MIN_MS;
    }
    if (prev_ms >= WIFI_BACKOFF_MAX_MS / 2) {
        return WIFI_BACKOFF_MAX_MS;
    }
    return prev_ms * 2;
}

bool wifi_led_searching(bool test_running, bool wifi_saved, int64_t since_loss_ms)
{
    if (test_running) {
        return true;
    }
    return wifi_saved && since_loss_ms < WIFI_SEARCH_BLINK_MS;
}
