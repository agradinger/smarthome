#include "lamp_olp1.h"

#include <string.h>

/* Appends to a bounded buffer; once something does not fit, every later append is ignored and ok is false. */
typedef struct {
    uint8_t *out;
    size_t size;
    size_t len;
    bool ok;
} cat_t;

static void cat(cat_t *c, const void *p, size_t n)
{
    if (!c->ok || p == NULL || n > c->size - c->len) {
        c->ok = false;
        return;
    }
    memcpy(c->out + c->len, p, n);
    c->len += n;
}

static void cat_str(cat_t *c, const char *s)
{
    cat(c, s, strlen(s));
}

static size_t cat_done(const cat_t *c)
{
    return c->ok ? c->len : 0;
}

static cat_t cat_start(uint8_t *out, size_t size)
{
    cat_t c;
    c.out = out;
    c.size = size;
    c.len = 0;
    c.ok = out != NULL;
    return c;
}

bool olp1_pk_format_ok(const uint8_t *pk, size_t len)
{
    return pk != NULL && len == OLP1_PK_LEN && pk[0] == 0x04;
}

size_t olp1_commit_input(const uint8_t pk_d[OLP1_PK_LEN], const uint8_t pk_p[OLP1_PK_LEN],
                         const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size)
{
    cat_t c = cat_start(out, size);
    cat_str(&c, OLP1_L_COMMIT);
    cat(&c, pk_d, OLP1_PK_LEN);
    cat(&c, pk_p, OLP1_PK_LEN);
    cat(&c, n_d, OLP1_NONCE_LEN);
    return cat_done(&c);
}

size_t olp1_sas_input(const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                      const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size)
{
    cat_t c = cat_start(out, size);
    cat_str(&c, OLP1_L_SAS);
    cat(&c, pk_p, OLP1_PK_LEN);
    cat(&c, pk_d, OLP1_PK_LEN);
    cat(&c, n_p, OLP1_NONCE_LEN);
    cat(&c, n_d, OLP1_NONCE_LEN);
    return cat_done(&c);
}

size_t olp1_transcript_input(const char *dev_id, const uint8_t pk_p[OLP1_PK_LEN], const uint8_t pk_d[OLP1_PK_LEN],
                             const uint8_t c_hash[OLP1_HASH_LEN], const uint8_t n_p[OLP1_NONCE_LEN],
                             const uint8_t n_d[OLP1_NONCE_LEN], uint8_t *out, size_t size)
{
    if (dev_id == NULL) {
        return 0;
    }
    const size_t id_len = strlen(dev_id);
    if (id_len < 1 || id_len > OLP1_DEV_ID_MAX) {
        return 0;
    }
    const uint8_t len_byte = (uint8_t)id_len;
    cat_t c = cat_start(out, size);
    cat_str(&c, OLP1_L_TRANSCRIPT);
    cat(&c, &len_byte, 1);
    cat(&c, dev_id, id_len);
    cat(&c, pk_p, OLP1_PK_LEN);
    cat(&c, pk_d, OLP1_PK_LEN);
    cat(&c, c_hash, OLP1_HASH_LEN);
    cat(&c, n_p, OLP1_NONCE_LEN);
    cat(&c, n_d, OLP1_NONCE_LEN);
    return cat_done(&c);
}

size_t olp1_mac_phone_input(const uint8_t t[OLP1_HASH_LEN], uint8_t *out, size_t size)
{
    cat_t c = cat_start(out, size);
    cat_str(&c, OLP1_L_MAC_PHONE);
    cat(&c, t, OLP1_HASH_LEN);
    return cat_done(&c);
}

size_t olp1_mac_light_input(const uint8_t t[OLP1_HASH_LEN], const uint8_t phone_id[OLP1_PHONE_ID_LEN],
                            uint8_t role_byte, uint8_t *out, size_t size)
{
    cat_t c = cat_start(out, size);
    cat_str(&c, OLP1_L_MAC_LIGHT);
    cat(&c, t, OLP1_HASH_LEN);
    cat(&c, phone_id, OLP1_PHONE_ID_LEN);
    cat(&c, &role_byte, 1);
    return cat_done(&c);
}

void olp1_session_salt(const uint8_t n_p[OLP1_NONCE_LEN], const uint8_t n_d[OLP1_NONCE_LEN],
                       uint8_t out[2 * OLP1_NONCE_LEN])
{
    memcpy(out, n_p, OLP1_NONCE_LEN);
    memcpy(out + OLP1_NONCE_LEN, n_d, OLP1_NONCE_LEN);
}

static void put_u64_be(uint64_t v, uint8_t *out)
{
    for (int i = 7; i >= 0; i--) {
        out[i] = (uint8_t)(v & 0xffu);
        v >>= 8;
    }
}

void olp1_sealed_header(uint64_t ctr, uint8_t out[OLP1_HDR_LEN])
{
    out[0] = OLP1_KIND_SEALED;
    put_u64_be(ctr, out + 1);
}

void olp1_gcm_nonce(uint64_t ctr, uint8_t out[OLP1_GCM_NONCE_LEN])
{
    memset(out, 0, 4);
    put_u64_be(ctr, out + 4);
}

bool olp1_sealed_parse(const uint8_t *msg, size_t len, uint64_t *ctr)
{
    if (msg == NULL || len < OLP1_HDR_LEN + OLP1_TAG_LEN || msg[0] != OLP1_KIND_SEALED) {
        return false;
    }
    uint64_t v = 0;
    for (int i = 1; i < OLP1_HDR_LEN; i++) {
        v = (v << 8) | msg[i];
    }
    if (ctr != NULL) {
        *ctr = v;
    }
    return true;
}

void olp1_hex(const uint8_t *in, size_t n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = digits[in[i] >> 4];
        out[2 * i + 1] = digits[in[i] & 0x0fu];
    }
    out[2 * n] = '\0';
}

static int hex_val(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

bool olp1_unhex(const char *in, uint8_t *out, size_t n)
{
    if (in == NULL || out == NULL || strlen(in) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const int hi = hex_val(in[2 * i]);
        const int lo = hex_val(in[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}
