/*
 * Host header check against DNS rebinding, pure C.
 *
 * Allowed are an IPv4 address, a bracketed IPv6 address, the bare <slug> (exact, as resolved by the router's
 * DNS) or <slug>.local (with or without the trailing dot), each with an optional numeric port.
 * Longer router names such as <slug>.fritz.box (any <slug>.<other>) are rejected.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @param host  value of the Host header (NULL or empty is rejected)
 * @param slug  own host name without ".local"; allows <slug> and <slug>.local (NULL or empty allows only IP
 *              addresses, "localhost" is never accepted as a bare name)
 * @return true if the host is allowed
 */
bool host_check_allowed(const char *host, const char *slug);

/**
 * Copy the host without the port ("[::1]:80" -> "[::1]", "x.local:8080" -> "x.local").
 * @return false if out is too small (out is then empty)
 */
bool host_check_strip_port(const char *host, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
