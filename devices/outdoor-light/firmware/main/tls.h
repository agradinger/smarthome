/*
 * TLS certificate of the lamp: self-signed P-256, created on the device and kept in NVS (dev/tls_key,
 * dev/tls_crt, DER). A new one is made if it is missing, broken, or does not name <slug>.local, <slug> and
 * the current IP address.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *key; /**< private key, DER (heap, wiped by tls_free) */
    size_t key_len;
    uint8_t *crt; /**< certificate, DER (heap) */
    size_t crt_len;
} tls_cert_t;

/**
 * Load the certificate, or create and save a new one.
 * @param slug  host name without ".local"
 * @param ip    station IPv4 address as 4 bytes a.b.c.d
 * @param out   filled on success; release with tls_free()
 */
esp_err_t tls_ensure(const char *slug, const uint8_t ip[4], tls_cert_t *out);

/** Wipe and free the buffers. */
void tls_free(tls_cert_t *cert);

#ifdef __cplusplus
}
#endif
