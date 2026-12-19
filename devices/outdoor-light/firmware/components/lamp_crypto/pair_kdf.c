#include "lamp_pair_kdf.h"

#include <string.h>

#include "lamp_crypto.h"

/* Hash a layout built by a lamp_olp1 builder (len 0 = builder rejected the input). */
static esp_err_t hash_built(uint8_t *buf, size_t len, uint8_t out[OLP1_HASH_LEN])
{
    const esp_err_t err = len > 0 ? crypto_sha256(buf, len, out) : ESP_ERR_INVALID_ARG;
    crypto_wipe(buf, OLP1_INPUT_MAX);
    return err;
}

esp_err_t olp1_commit(const uint8_t pk_d[OLP1_PK_LEN], const uint8_t pk_p[OLP1_PK_LEN],
                      const uint8_t n_d[OLP1_NONCE_LEN], uint8_t c[OLP1_HASH_LEN])
{
    uint8_t buf[OLP1_INPUT_MAX];
    return hash_built(buf, olp1_commit_input(pk_d, pk_p, n_d, buf, sizeof(buf)), c);
}

esp_err_t olp1_sas_digest(const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                          const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN],
                          uint8_t d[OLP1_HASH_LEN])
{
    uint8_t buf[OLP1_INPUT_MAX];
    return hash_built(buf, olp1_sas_input(pk_p, pk_d, n_p, n_d, buf, sizeof(buf)), d);
}

esp_err_t olp1_transcript(const char *dev_id, const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                          const uint8_t c[OLP1_HASH_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                          const uint8_t n_d[OLP1_NONCE_LEN], uint8_t t[OLP1_HASH_LEN])
{
    uint8_t buf[OLP1_INPUT_MAX];
    return hash_built(buf, olp1_transcript_input(dev_id, pk_p, pk_d, c, n_p, n_d, buf, sizeof(buf)), t);
}

esp_err_t olp1_pair_keys(const uint8_t z[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN], uint8_t k_phone[OLP1_KEY_LEN],
                         uint8_t k_cp[OLP1_KEY_LEN], uint8_t k_cl[OLP1_KEY_LEN])
{
    esp_err_t err = ESP_OK;
    if (err == ESP_OK && k_phone != NULL) {
        err = crypto_hkdf_sha256(z, OLP1_KEY_LEN, t, OLP1_HASH_LEN, OLP1_L_PHONE_KEY, k_phone);
    }
    if (err == ESP_OK && k_cp != NULL) {
        err = crypto_hkdf_sha256(z, OLP1_KEY_LEN, t, OLP1_HASH_LEN, OLP1_L_CONFIRM_PHONE, k_cp);
    }
    if (err == ESP_OK && k_cl != NULL) {
        err = crypto_hkdf_sha256(z, OLP1_KEY_LEN, t, OLP1_HASH_LEN, OLP1_L_CONFIRM_LIGHT, k_cl);
    }
    return err;
}

esp_err_t olp1_mac_phone(const uint8_t k_cp[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN], uint8_t mac[OLP1_HASH_LEN])
{
    uint8_t buf[OLP1_INPUT_MAX];
    const size_t n = olp1_mac_phone_input(t, buf, sizeof(buf));
    return n > 0 ? crypto_hmac_sha256(k_cp, OLP1_KEY_LEN, buf, n, mac) : ESP_ERR_INVALID_ARG;
}

esp_err_t olp1_mac_light(const uint8_t k_cl[OLP1_KEY_LEN], const uint8_t t[OLP1_HASH_LEN],
                         const uint8_t phone_id[OLP1_PHONE_ID_LEN], uint8_t role_byte, uint8_t mac[OLP1_HASH_LEN])
{
    uint8_t buf[OLP1_INPUT_MAX];
    const size_t n = olp1_mac_light_input(t, phone_id, role_byte, buf, sizeof(buf));
    return n > 0 ? crypto_hmac_sha256(k_cl, OLP1_KEY_LEN, buf, n, mac) : ESP_ERR_INVALID_ARG;
}

esp_err_t olp1_session_keys(const uint8_t k_phone[OLP1_KEY_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                            const uint8_t n_d[OLP1_NONCE_LEN], uint8_t k_p2d[OLP1_KEY_LEN],
                            uint8_t k_d2p[OLP1_KEY_LEN])
{
    uint8_t salt[2 * OLP1_NONCE_LEN];
    olp1_session_salt(n_p, n_d, salt);
    esp_err_t err = crypto_hkdf_sha256(k_phone, OLP1_KEY_LEN, salt, sizeof(salt), OLP1_L_P2D, k_p2d);
    if (err == ESP_OK) {
        err = crypto_hkdf_sha256(k_phone, OLP1_KEY_LEN, salt, sizeof(salt), OLP1_L_D2P, k_d2p);
    }
    return err;
}

esp_err_t olp1_seal(const uint8_t key[OLP1_KEY_LEN], uint64_t ctr, const uint8_t *pt, size_t pt_len, uint8_t *out,
                    size_t out_size, size_t *out_len)
{
    if (out == NULL || out_len == NULL || out_size < OLP1_HDR_LEN + pt_len + OLP1_TAG_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t nonce[OLP1_GCM_NONCE_LEN];
    olp1_sealed_header(ctr, out);
    olp1_gcm_nonce(ctr, nonce);
    const esp_err_t err =
        crypto_gcm_seal(key, nonce, out, OLP1_HDR_LEN, pt, pt_len, out + OLP1_HDR_LEN, out_size - OLP1_HDR_LEN);
    *out_len = err == ESP_OK ? OLP1_HDR_LEN + pt_len + OLP1_TAG_LEN : 0;
    return err;
}

esp_err_t olp1_open(const uint8_t key[OLP1_KEY_LEN], const uint8_t *msg, size_t len, uint64_t *ctr, uint8_t *pt,
                    size_t pt_size, size_t *pt_len)
{
    uint64_t c = 0;
    if (!olp1_sealed_parse(msg, len, &c) || pt_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t nonce[OLP1_GCM_NONCE_LEN];
    olp1_gcm_nonce(c, nonce);
    const esp_err_t err = crypto_gcm_open(key, nonce, msg, OLP1_HDR_LEN, msg + OLP1_HDR_LEN, len - OLP1_HDR_LEN, pt,
                                          pt_size);
    *pt_len = err == ESP_OK ? len - OLP1_HDR_LEN - OLP1_TAG_LEN : 0;
    if (err == ESP_OK && ctr != NULL) {
        *ctr = c;
    }
    return err;
}
