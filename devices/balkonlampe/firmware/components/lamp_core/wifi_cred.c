#include "lamp_core.h"

#include <stddef.h>

/* Length of s, but stops counting after max + 1 characters. */
static size_t bounded_len(const char *s, size_t max)
{
    size_t n = 0;
    while (n <= max && s[n] != '\0') {
        n++;
    }
    return n;
}

bool wifi_cred_valid(const char *ssid, const char *pw)
{
    if (ssid == NULL) {
        return false;
    }
    const size_t ssid_len = bounded_len(ssid, 32);
    if (ssid_len < 1 || ssid_len > 32) {
        return false;
    }
    if (pw == NULL) {
        return true;
    }
    const size_t pw_len = bounded_len(pw, 63);
    return pw_len == 0 || (pw_len >= 8 && pw_len <= 63);
}
