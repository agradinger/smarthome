/*
 * Thin crypto layer over PSA / mbedTLS (ESP-IDF): random numbers, SHA-256, PBKDF2-HMAC-SHA256 and the
 * self-signed TLS certificate. psa_crypto_init() is done by ESP-IDF at startup.
 *
 * Nothing here logs key material, passwords or hashes.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CRYPTO_SHA256_LEN 32
#define CRYPTO_KEY_DER_MAX 160  /**< SEC1 DER of a P-256 key pair is about 121 bytes */
#define CRYPTO_CRT_DER_MAX 1024 /**< the certificate is about 500 bytes */

/** Fill buf with random bytes from the hardware RNG (PSA). */
esp_err_t crypto_random(void *buf, size_t len);

/** SHA-256 of data. */
esp_err_t crypto_sha256(const void *data, size_t len, uint8_t out[CRYPTO_SHA256_LEN]);

/** PBKDF2-HMAC-SHA256 (RFC 8018). iterations > 0. */
esp_err_t crypto_pbkdf2_sha256(const void *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                               uint32_t iterations, uint8_t *out, size_t out_len);

/** One PBKDF2 job for crypto_pbkdf2_sha256_pair(). */
typedef struct {
    const void *password;
    size_t password_len;
    const uint8_t *salt;
    size_t salt_len;
    uint32_t iterations;
    uint8_t *out;
    size_t out_len;
} crypto_pbkdf2_job_t;

/**
 * Run two PBKDF2-HMAC-SHA256 derivations at the same time, the second one on the other CPU core
 * (login checks the admin and the user password, always both). Falls back to one after the other if
 * the helper task cannot be started.
 * @return ESP_OK if both succeeded
 */
esp_err_t crypto_pbkdf2_sha256_pair(const crypto_pbkdf2_job_t *a, const crypto_pbkdf2_job_t *b);

/**
 * Create a new P-256 key pair and a self-signed certificate (valid 2025-01-01 .. 2049-12-31,
 * 16-byte random serial number, SAN DNS=<hostname> and IP=<ip>, server authentication).
 *
 * @param hostname   DNS name, e.g. "balkon-sued.local"
 * @param ip         IPv4 address, network byte order as 4 bytes (a.b.c.d)
 * @param key_der    out: private key, SEC1 DER (caller wipes it after use)
 * @param key_len    in: size of key_der (CRYPTO_KEY_DER_MAX), out: length
 * @param crt_der    out: certificate, DER
 * @param crt_len    in: size of crt_der (CRYPTO_CRT_DER_MAX), out: length
 */
esp_err_t crypto_make_cert(const char *hostname, const uint8_t ip[4], uint8_t *key_der, size_t *key_len,
                           uint8_t *crt_der, size_t *crt_len);

/**
 * Check a certificate: parsable, P-256 key and SAN contains DNS=<hostname> (case-insensitive) and IP=<ip>.
 * @return true if all of that holds
 */
bool crypto_cert_matches(const uint8_t *crt_der, size_t crt_len, const char *hostname, const uint8_t ip[4]);

/**
 * Check that a private key (DER) belongs to the certificate.
 * @return true if the pair matches
 */
bool crypto_key_matches_cert(const uint8_t *key_der, size_t key_len, const uint8_t *crt_der, size_t crt_len);

#ifdef __cplusplus
}
#endif
