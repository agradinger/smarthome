/*
 * OLP1 (pairing and session protocol of the app) without crypto: labels, the byte layout of every hash, MAC and
 * HKDF input, the sealed frame layout and hex. Pure C, host tested against app/test/vectors/pair-v1.json.
 * The crypto (SHA-256, HMAC, HKDF, ECDH, AES-GCM) is in components/lamp_crypto (lamp_pair_kdf.h).
 *
 * Pairing (phone = P, light = D, fresh P-256 keys per run, pk = 65-byte uncompressed point):
 *   c      = SHA-256("OLP1 commit" || pk_d || pk_p || n_d)                 light commits before seeing n_p
 *   sas    = SHA-256("OLP1 sas" || pk_p || pk_d || n_p || n_d)             -> pair_sas_from_digest() -> (A, B)
 *   T      = SHA-256("OLP1 transcript" || len(dev_id) || dev_id || pk_p || pk_d || c || n_p || n_d)
 *   Z      = ECDH x-coordinate (32 bytes)
 *   K_phone, k_cp, k_cl = HKDF-SHA256(IKM Z, salt T, info "OLP1 phone key" / "OLP1 confirm phone" / "... light")
 *   mac_p  = HMAC(k_cp, "phone" || T)
 *   mac_l  = HMAC(k_cl, "light" || T || phone_id(8) || role_byte)
 * Session: k_p2d / k_d2p = HKDF-SHA256(IKM K_phone, salt n_p || n_d, info "OLP1 p2d" / "OLP1 d2p").
 * Messages: plain [0x01][JSON]; sealed [0x02][ctr u64 BE][AES-256-GCM ciphertext || tag(16)],
 *           nonce = 4 zero bytes || ctr, AAD = the first 9 bytes.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OLP1_PK_LEN 65
#define OLP1_NONCE_LEN 16
#define OLP1_HASH_LEN 32
#define OLP1_KEY_LEN 32
#define OLP1_PHONE_ID_LEN 8
#define OLP1_PHONE_ID_HEX_LEN 16
#define OLP1_DEV_ID_MAX 255
#define OLP1_KIND_PLAIN 0x01
#define OLP1_KIND_SEALED 0x02
#define OLP1_HDR_LEN 9
#define OLP1_TAG_LEN 16
#define OLP1_GCM_NONCE_LEN 12
#define OLP1_INPUT_MAX 512 /**< largest hash/MAC input (transcript with a 255-byte dev_id: 465) */

#define OLP1_L_COMMIT "OLP1 commit"
#define OLP1_L_SAS "OLP1 sas"
#define OLP1_L_TRANSCRIPT "OLP1 transcript"
#define OLP1_L_PHONE_KEY "OLP1 phone key"
#define OLP1_L_CONFIRM_PHONE "OLP1 confirm phone"
#define OLP1_L_CONFIRM_LIGHT "OLP1 confirm light"
#define OLP1_L_P2D "OLP1 p2d"
#define OLP1_L_D2P "OLP1 d2p"
#define OLP1_L_MAC_PHONE "phone"
#define OLP1_L_MAC_LIGHT "light"

/** pk is a 65-byte uncompressed point (0x04 prefix). Whether it is on the curve is checked by ECDH. */
bool olp1_pk_format_ok(const uint8_t *pk, size_t len);

/* Builders: write the input into out, return its length, 0 if out is too small or an argument is invalid. */
size_t olp1_commit_input(const uint8_t pk_d[OLP1_PK_LEN], const uint8_t pk_p[OLP1_PK_LEN],
                         const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size);
size_t olp1_sas_input(const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                      const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size);
/** dev_id: 1..255 bytes (the lamp id as text, e.g. "3c84279a1f60"). */
size_t olp1_transcript_input(const char *dev_id, const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                             const uint8_t c[OLP1_HASH_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                             const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size);
size_t olp1_mac_phone_input(const uint8_t t[OLP1_HASH_LEN], uint8_t *out, size_t size);
size_t olp1_mac_light_input(const uint8_t t[OLP1_HASH_LEN], const uint8_t phone_id[OLP1_PHONE_ID_LEN],
                            uint8_t role_byte, uint8_t *out, size_t size);

/** Session salt n_p || n_d. */
void olp1_session_salt(const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN],
                       uint8_t out[2 * OLP1_NONCE_LEN]);

/** Sealed header [0x02][ctr BE] (also the AAD). */
void olp1_sealed_header(uint64_t ctr, uint8_t out[OLP1_HDR_LEN]);

/** GCM nonce 4 zero bytes || ctr BE. */
void olp1_gcm_nonce(uint64_t ctr, uint8_t out[OLP1_GCM_NONCE_LEN]);

/**
 * Check a sealed message: kind 0x02 and at least header plus tag.
 * @param ctr out: counter from the header (may be NULL)
 */
bool olp1_sealed_parse(const uint8_t *msg, size_t len, uint64_t *ctr);

/** Lower-case hex of n bytes; out gets 2n characters and a NUL. */
void olp1_hex(const uint8_t *in, size_t n, char *out);

/** Exactly 2n hex digits (either case) into n bytes. @return false otherwise */
bool olp1_unhex(const char *in, uint8_t *out, size_t n);

#ifdef __cplusplus
}
#endif
