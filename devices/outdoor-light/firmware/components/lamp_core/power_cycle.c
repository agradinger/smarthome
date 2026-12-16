#include "lamp_core.h"

#include <stddef.h>

uint8_t power_cycle_next(uint8_t prev, bool is_poweron, uint8_t threshold, bool *trigger)
{
    if (trigger != NULL) {
        *trigger = false;
    }
    if (!is_poweron) {
        /* Software reset, watchdog, brownout ...: does not count, the sequence stays as it was.
         * The stable-uptime timer clears the counter anyway. */
        return prev;
    }
    const uint8_t next = prev < UINT8_MAX ? (uint8_t)(prev + 1) : UINT8_MAX;
    if (threshold > 0 && next >= threshold) {
        if (trigger != NULL) {
            *trigger = true;
        }
        return 0;
    }
    return next;
}
