/*
 * Thin crypto layer over PSA / mbedTLS (ESP-IDF): random numbers, SHA-256, PBKDF2-HMAC-SHA256, the
 * self-signed TLS certificate, and for the app protocol (OLP1, see lamp_pair_kdf.h) ECDH P-256, HMAC-SHA256,
 * HKDF-SHA256 and AES-256-GCM. psa_crypto_init() is done by ESP-IDF at startup.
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
#define CRYPTO_CERT_NAMES_MAX 2 /**< DNS names in one certificate: <slug>.local and <slug> */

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
 * 16-byte random serial number, CN=names[0], SAN DNS=<every name in order> and IP=<ip>, server authentication).
 *
 * @param names      DNS names, e.g. { "front-door.local", "front-door" }; none NULL, empty or containing
 *                   one of , = + \ " < > ;
 * @param name_count 1..CRYPTO_CERT_NAMES_MAX (else ESP_ERR_INVALID_ARG)
 * @param ip         IPv4 address, network byte order as 4 bytes (a.b.c.d)
 * @param key_der    out: private key, SEC1 DER (caller wipes it after use)
 * @param key_len    in: size of key_der (CRYPTO_KEY_DER_MAX), out: length
 * @param crt_der    out: certificate, DER
 * @param crt_len    in: size of crt_der (CRYPTO_CRT_DER_MAX), out: length
 */
esp_err_t crypto_make_cert(const char *const names[], size_t name_count, const uint8_t ip[4], uint8_t *key_der,
                           size_t *key_len, uint8_t *crt_der, size_t *crt_len);

/**
 * Check a certificate: parsable, P-256 key, the SAN contains every one of the names as DNS entry
 * (case-insensitive, exact length) and IP=<ip>.
 * @return true if all of that holds; false for name_count 0 or above CRYPTO_CERT_NAMES_MAX or NULL names
 */
bool crypto_cert_matches(const uint8_t *crt_der, size_t crt_len, const char *const names[], size_t name_count,
                         const uint8_t ip[4]);

/**
 * Check that a private key (DER) belongs to the certificate.
 * @return true if the pair matches
 */
bool crypto_key_matches_cert(const uint8_t *key_der, size_t key_len, const uint8_t *crt_der, size_t crt_len);

/* ---------------------------------------------------------------- ECDH, HMAC, HKDF, AES-GCM (PSA) */

#define CRYPTO_P256_PUB_LEN 65  /**< uncompressed point 0x04 || x || y */
#define CRYPTO_P256_PRIV_LEN 32
#define CRYPTO_ECDH_LEN 32      /**< shared x-coordinate */
#define CRYPTO_AES_KEY_LEN 32
#define CRYPTO_GCM_NONCE_LEN 12
#define CRYPTO_GCM_TAG_LEN 16

/** Ephemeral ECDH key (PSA volatile key). id 0 = none. */
typedef struct {
    uint32_t id;
} crypto_ecdh_key_t;

/** New random P-256 key pair; pub receives the public key. Free with crypto_ecdh_destroy(). */
esp_err_t crypto_ecdh_generate(crypto_ecdh_key_t *key, uint8_t pub[CRYPTO_P256_PUB_LEN]);

/** Import a fixed private scalar (tests). pub receives the public key. */
esp_err_t crypto_ecdh_import(const uint8_t priv[CRYPTO_P256_PRIV_LEN], crypto_ecdh_key_t *key,
                             uint8_t pub[CRYPTO_P256_PUB_LEN]);

/**
 * Shared secret Z (x-coordinate) with the peer's public key.
 * @return ESP_ERR_INVALID_ARG if peer is not a valid point on the curve
 */
esp_err_t crypto_ecdh_shared(const crypto_ecdh_key_t *key, const uint8_t peer[CRYPTO_P256_PUB_LEN],
                             uint8_t z[CRYPTO_ECDH_LEN]);

/** Destroy the key (no-op for id 0); key->id becomes 0. */
void crypto_ecdh_destroy(crypto_ecdh_key_t *key);

/** HMAC-SHA256. key_len 1..64. */
esp_err_t crypto_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len,
                             uint8_t out[CRYPTO_SHA256_LEN]);

/** HKDF-SHA256 (RFC 5869) with 32 bytes of output; info is a text label. */
esp_err_t crypto_hkdf_sha256(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len,
                             const char *info, uint8_t out[32]);

/** AES-256-GCM encrypt; out receives ciphertext || tag (pt_len + 16 bytes). */
esp_err_t crypto_gcm_seal(const uint8_t key[CRYPTO_AES_KEY_LEN], const uint8_t nonce[CRYPTO_GCM_NONCE_LEN],
                          const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t pt_len, uint8_t *out,
                          size_t out_size);

/**
 * AES-256-GCM decrypt of ciphertext || tag; out receives in_len - 16 bytes.
 * @return ESP_ERR_INVALID_RESPONSE if the tag does not match (out is then wiped)
 */
esp_err_t crypto_gcm_open(const uint8_t key[CRYPTO_AES_KEY_LEN], const uint8_t nonce[CRYPTO_GCM_NONCE_LEN],
                          const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t in_len, uint8_t *out,
                          size_t out_size);

/** Wipe memory (not optimised away). */
void crypto_wipe(void *p, size_t n);

#ifdef __cplusplus
}
#endif
