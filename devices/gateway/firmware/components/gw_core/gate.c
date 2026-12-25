#include "gw_core.h"

static bool window_open(bool power_on, int64_t uptime_ms)
{
    return power_on && uptime_ms >= 0 && uptime_ms < GW_SETUP_WINDOW_MS;
}

bool gw_setup_open(bool wifi_saved, bool power_on, int64_t uptime_ms)
{
    return !wifi_saved || window_open(power_on, uptime_ms);
}

int gw_setup_minutes_left(bool power_on, int64_t uptime_ms)
{
    if (!window_open(power_on, uptime_ms)) {
        return 0;
    }
    const int64_t left = GW_SETUP_WINDOW_MS - uptime_ms;
    return (int)((left + 60000 - 1) / 60000);
}

gw_gate_t gw_gate(bool wifi_saved, bool power_on, int64_t uptime_ms, bool have_rssi, int rssi)
{
    if (!gw_setup_open(wifi_saved, power_on, uptime_ms)) {
        return GW_GATE_LOCKED;
    }
    if (!have_rssi || rssi < GW_MIN_RSSI) {
        return GW_GATE_TOO_FAR;
    }
    return GW_GATE_OK;
}
