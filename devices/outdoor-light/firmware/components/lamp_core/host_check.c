#include "lamp_host.h"

#include <string.h>

/* ASCII case-insensitive comparison of n bytes. */
static bool equal_nocase(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char x = a[i];
        char y = b[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

/* Dotted IPv4 address, four decimal parts 0..255. */
static bool is_ipv4(const char *s, size_t len)
{
    int parts = 0;
    size_t i = 0;
    while (i < len) {
        unsigned v = 0;
        size_t digits = 0;
        while (i < len && s[i] >= '0' && s[i] <= '9' && digits < 4) {
            v = v * 10 + (unsigned)(s[i] - '0');
            i++;
            digits++;
        }
        if (digits == 0 || digits > 3 || v > 255) {
            return false;
        }
        parts++;
        if (i == len) {
            break;
        }
        if (s[i] != '.' || parts == 4) {
            return false;
        }
        i++;
        if (i == len) {
            return false; /* trailing dot */
        }
    }
    return parts == 4;
}

/* Bracketed IPv6 literal contents: hex digits, ':' and '.' only. */
static bool is_ipv6(const char *s, size_t len)
{
    if (len < 2) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const char c = s[i];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex && c != ':' && c != '.') {
            return false;
        }
    }
    return true;
}

/* Port suffix ":digits" or nothing. */
static bool is_port_suffix(const char *s)
{
    if (*s == '\0') {
        return true;
    }
    if (*s != ':' || s[1] == '\0') {
        return false;
    }
    for (s++; *s != '\0'; s++) {
        if (*s < '0' || *s > '9') {
            return false;
        }
    }
    return true;
}

/* Length of the host part without the port, 0 if malformed. */
static size_t name_part_len(const char *host)
{
    if (host[0] == '[') {
        const char *close = strchr(host, ']');
        return close != NULL ? (size_t)(close - host) + 1 : 0;
    }
    const char *colon = strchr(host, ':');
    return colon != NULL ? (size_t)(colon - host) : strlen(host);
}

bool host_check_allowed(const char *host, const char *slug)
{
    if (host == NULL || host[0] == '\0') {
        return false;
    }
    const size_t name_len = name_part_len(host);
    if (name_len == 0 || !is_port_suffix(host + name_len)) {
        return false;
    }
    if (host[0] == '[') {
        return is_ipv6(host + 1, name_len - 2);
    }
    if (is_ipv4(host, name_len)) {
        return true;
    }
    if (slug == NULL || slug[0] == '\0') {
        return false;
    }
    static const char suffix[] = ".local";
    const size_t slug_len = strlen(slug);
    /* Bare DHCP name as served by the router's DNS: exact match only, never <slug>.<anything>. */
    static const char localhost[] = "localhost";
    if (name_len == slug_len) {
        if (slug_len == sizeof(localhost) - 1 && equal_nocase(slug, localhost, slug_len)) {
            return false;
        }
        return equal_nocase(host, slug, slug_len);
    }
    const size_t local_len = slug_len + sizeof(suffix) - 1;
    if (name_len != local_len && !(name_len == local_len + 1 && host[local_len] == '.')) {
        return false;
    }
    return equal_nocase(host, slug, slug_len) && equal_nocase(host + slug_len, suffix, sizeof(suffix) - 1);
}

bool host_check_strip_port(const char *host, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    if (host == NULL) {
        return false;
    }
    const size_t n = name_part_len(host);
    if (n == 0 || n >= out_size) {
        return false;
    }
    memcpy(out, host, n);
    out[n] = '\0';
    return true;
}
