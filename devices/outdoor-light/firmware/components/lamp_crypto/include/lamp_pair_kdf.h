/*
 * OLP1 crypto: commitment, SAS digest, transcript, keys, confirmation MACs, session keys and sealed messages.
 * The byte layouts come from lamp_olp1.h (pure C, host tested); this file only applies SHA-256, HKDF, HMAC and
 * AES-256-GCM through lamp_crypto (PSA). Keys are never logged.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lamp_olp1.h"

#ifdef __cplusplus
extern "C" {
#endif

/** c = SHA-256("OLP1 commit" || pk_d || pk_p || n_d) */
esp_err_t olp1_commit(const uint8_t pk_d[OLP1_PK_LEN], const uint8_t pk_p[OLP1_PK_LEN],
                      const uint8_t n_d[OLP1_NONCE_LEN], uint8_t c[OLP1_HASH_LEN]);

/** SAS digest = SHA-256("OLP1 sas" || pk_p || pk_d || n_p || n_d) */
esp_err_t olp1_sas_digest(const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                          const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN],
                          uint8_t d[OLP1_HASH_LEN]);

/** T = SHA-256("OLP1 transcript" || len || dev_id || pk_p || pk_d || c || n_p || n_d) */
esp_err_t olp1_transcript(const char *dev_id, const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                          const uint8_t c[OLP1_HASH_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                          const uint8_t n_d[OLP1_NONCE_LEN], uint8_t t[OLP1_HASH_LEN]);

/** K_phone, k_cp, k_cl = HKDF(Z, T, labels). Any output may be NULL. */
esp_err_t olp1_pair_keys(const uint8_t z[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN], uint8_t k_phone[OLP1_KEY_LEN],
                         uint8_t k_cp[OLP1_KEY_LEN], uint8_t k_cl[OLP1_KEY_LEN]);

/** mac_p = HMAC(k_cp, "phone" || T) */
esp_err_t olp1_mac_phone(const uint8_t k_cp[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN],
                         uint8_t mac[OLP1_HASH_LEN]);

/** mac_l = HMAC(k_cl, "light" || T || phone_id || role_byte) */
esp_err_t olp1_mac_light(const uint8_t k_cl[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN],
                         const uint8_t phone_id[OLP1_PHONE_ID_LEN], uint8_t role_byte, uint8_t mac[OLP1_HASH_LEN]);

/** k_p2d, k_d2p = HKDF(K_phone, n_p || n_d, "OLP1 p2d" / "OLP1 d2p") */
esp_err_t olp1_session_keys(const uint8_t k_phone[OLP1_KEY_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                            const uint8_t n_d[OLP1_NONCE_LEN], uint8_t k_p2d[OLP1_KEY_LEN],
                            uint8_t k_d2p[OLP1_KEY_LEN]);

/**
 * Sealed message [0x02][ctr][ciphertext || tag] of pt.
 * @param out      at least OLP1_HDR_LEN + pt_len + OLP1_TAG_LEN bytes
 * @param out_len  out: message length
 */
esp_err_t olp1_seal(const uint8_t key[OLP1_KEY_LEN], uint64_t ctr, const uint8_t *pt, size_t pt_len, uint8_t *out,
                    size_t out_size, size_t *out_len);

/**
 * Open a sealed message. The counter is returned but not checked here (cmd_counter_ok/commit after this).
 * @param pt       at least len - OLP1_HDR_LEN - OLP1_TAG_LEN bytes
 * @return ESP_ERR_INVALID_RESPONSE for a wrong tag, ESP_ERR_INVALID_ARG for a malformed message
 */
esp_err_t olp1_open(const uint8_t key[OLP1_KEY_LEN], const uint8_t *msg, size_t len, uint64_t *ctr, uint8_t *pt,
                    size_t pt_size, size_t *pt_len);

#ifdef __cplusplus
}
#endif
