#include "gw_core.h"

#include <string.h>

size_t gw_scan_prepare(gw_ap_t *aps, size_t n)
{
    if (aps == NULL) {
        return 0;
    }
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        aps[i].ssid[GW_SSID_MAX] = '\0';
        if (!gw_text_valid(aps[i].ssid, GW_SSID_MAX)) {
            continue; /* hidden (empty), or raw bytes from the air (e.g. Latin-1): JSON and the app need UTF-8 */
        }
        size_t j = 0;
        while (j < kept && strcmp(aps[j].ssid, aps[i].ssid) != 0) {
            j++;
        }
        if (j < kept) {
            if (aps[i].rssi > aps[j].rssi) {
                aps[j] = aps[i]; /* the same network on another access point or band: keep the strongest */
            }
            continue;
        }
        aps[kept++] = aps[i];
    }
    /* strongest first (a short list: insertion sort) */
    for (size_t i = 1; i < kept; i++) {
        const gw_ap_t ap = aps[i];
        size_t j = i;
        while (j > 0 && aps[j - 1].rssi < ap.rssi) {
            aps[j] = aps[j - 1];
            j--;
        }
        aps[j] = ap;
    }
    return kept;
}
