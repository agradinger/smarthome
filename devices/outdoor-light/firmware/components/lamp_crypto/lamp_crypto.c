#include "lamp_crypto.h"

#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "psa/crypto.h"
#include "mbedtls/asn1.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509.h"
#include "mbedtls/x509_crt.h"

#define SERIAL_LEN 16
#define VALID_FROM "20250101000000"
#define VALID_TO "20491231235959"
#define SUBJECT_MAX 96
#define PAIR_TASK_STACK 4096

static const char *TAG = "crypto";

esp_err_t crypto_random(void *buf, size_t len)
{
    if (buf == NULL && len > 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return psa_generate_random((uint8_t *)buf, len) == PSA_SUCCESS ? ESP_OK : ESP_FAIL;
}

esp_err_t crypto_sha256(const void *data, size_t len, uint8_t out[CRYPTO_SHA256_LEN])
{
    if ((data == NULL && len > 0) || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t out_len = 0;
    const psa_status_t st =
        psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)data, len, out, CRYPTO_SHA256_LEN, &out_len);
    return st == PSA_SUCCESS && out_len == CRYPTO_SHA256_LEN ? ESP_OK : ESP_FAIL;
}

/* HMAC-SHA256 with precomputed inner and outer states (RFC 2104): the key blocks are hashed once, every
 * PBKDF2 iteration then costs two SHA-256 compressions. PSA's own PBKDF2 sets the HMAC key up again in every
 * iteration and was about four times slower on the ESP32-S3. */
typedef struct {
    psa_hash_operation_t inner; /* state after (key ^ ipad) */
    psa_hash_operation_t outer; /* state after (key ^ opad) */
} hmac_state_t;

#define SHA256_BLOCK 64

static psa_status_t hmac_init(hmac_state_t *h, const uint8_t *key, size_t key_len)
{
    uint8_t k[SHA256_BLOCK] = { 0 };
    uint8_t pad[SHA256_BLOCK];
    psa_status_t st = PSA_SUCCESS;
    h->inner = psa_hash_operation_init();
    h->outer = psa_hash_operation_init();
    if (key_len > SHA256_BLOCK) {
        size_t n = 0;
        st = psa_hash_compute(PSA_ALG_SHA_256, key, key_len, k, CRYPTO_SHA256_LEN, &n);
    } else if (key_len > 0) {
        memcpy(k, key, key_len);
    }
    for (size_t i = 0; i < SHA256_BLOCK; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x36);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_setup(&h->inner, PSA_ALG_SHA_256);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_update(&h->inner, pad, sizeof(pad));
    }
    for (size_t i = 0; i < SHA256_BLOCK; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x5c);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_setup(&h->outer, PSA_ALG_SHA_256);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_update(&h->outer, pad, sizeof(pad));
    }
    mbedtls_platform_zeroize(k, sizeof(k));
    mbedtls_platform_zeroize(pad, sizeof(pad));
    return st;
}

static void hmac_free(hmac_state_t *h)
{
    psa_hash_abort(&h->inner);
    psa_hash_abort(&h->outer);
}

/* out = HMAC(key, a || b) */
static psa_status_t hmac_run(const hmac_state_t *h, const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len,
                             uint8_t out[CRYPTO_SHA256_LEN])
{
    psa_hash_operation_t op = psa_hash_operation_init();
    uint8_t inner[CRYPTO_SHA256_LEN];
    size_t n = 0;
    psa_status_t st = psa_hash_clone(&h->inner, &op);
    if (st == PSA_SUCCESS && a_len > 0) {
        st = psa_hash_update(&op, a, a_len);
    }
    if (st == PSA_SUCCESS && b_len > 0) {
        st = psa_hash_update(&op, b, b_len);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_finish(&op, inner, sizeof(inner), &n);
    }
    psa_hash_abort(&op);
    if (st == PSA_SUCCESS) {
        st = psa_hash_clone(&h->outer, &op);
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_update(&op, inner, sizeof(inner));
    }
    if (st == PSA_SUCCESS) {
        st = psa_hash_finish(&op, out, CRYPTO_SHA256_LEN, &n);
    }
    psa_hash_abort(&op);
    mbedtls_platform_zeroize(inner, sizeof(inner));
    return st;
}

esp_err_t crypto_pbkdf2_sha256(const void *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                               uint32_t iterations, uint8_t *out, size_t out_len)
{
    if ((password == NULL && password_len > 0) || (salt == NULL && salt_len > 0) || out == NULL || out_len == 0 ||
        iterations == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    hmac_state_t h;
    uint8_t u[CRYPTO_SHA256_LEN];
    uint8_t t[CRYPTO_SHA256_LEN];
    psa_status_t st = hmac_init(&h, (const uint8_t *)password, password_len);
    size_t done = 0;
    for (uint32_t block = 1; st == PSA_SUCCESS && done < out_len; block++) {
        const uint8_t ctr[4] = { (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8),
                                 (uint8_t)block };
        st = hmac_run(&h, salt, salt_len, ctr, sizeof(ctr), u); /* U1 = PRF(P, S || INT(i)) */
        memcpy(t, u, sizeof(t));
        for (uint32_t i = 1; st == PSA_SUCCESS && i < iterations; i++) {
            st = hmac_run(&h, u, sizeof(u), NULL, 0, u); /* Uj = PRF(P, Uj-1) */
            for (size_t k = 0; k < sizeof(t); k++) {
                t[k] ^= u[k];
            }
        }
        const size_t n = out_len - done < sizeof(t) ? out_len - done : sizeof(t);
        memcpy(out + done, t, n);
        done += n;
    }
    hmac_free(&h);
    mbedtls_platform_zeroize(u, sizeof(u));
    mbedtls_platform_zeroize(t, sizeof(t));
    if (st != PSA_SUCCESS) {
        mbedtls_platform_zeroize(out, out_len);
        ESP_LOGE(TAG, "PBKDF2 failed: %d", (int)st);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t run_job(const crypto_pbkdf2_job_t *j)
{
    return crypto_pbkdf2_sha256(j->password, j->password_len, j->salt, j->salt_len, j->iterations, j->out,
                                j->out_len);
}

typedef struct {
    const crypto_pbkdf2_job_t *job;
    SemaphoreHandle_t done;
    esp_err_t result;
} pair_ctx_t;

static void pair_task(void *arg)
{
    pair_ctx_t *ctx = (pair_ctx_t *)arg;
    ctx->result = run_job(ctx->job);
    xSemaphoreGive(ctx->done);
    vTaskDelete(NULL);
}

esp_err_t crypto_pbkdf2_sha256_pair(const crypto_pbkdf2_job_t *a, const crypto_pbkdf2_job_t *b)
{
    if (a == NULL || b == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_FREERTOS_UNICORE
    const bool parallel = false;
#else
    const bool parallel = true;
#endif
    pair_ctx_t ctx = { .job = b, .done = NULL, .result = ESP_FAIL };
    if (parallel) {
        ctx.done = xSemaphoreCreateBinary();
    }
    const BaseType_t other_core = xPortGetCoreID() == 0 ? 1 : 0;
    if (ctx.done == NULL ||
        xTaskCreatePinnedToCore(pair_task, "pbkdf2", PAIR_TASK_STACK, &ctx, uxTaskPriorityGet(NULL), NULL,
                                other_core) != pdPASS) {
        if (ctx.done != NULL) {
            vSemaphoreDelete(ctx.done);
        }
        const esp_err_t ea = run_job(a);
        const esp_err_t eb = run_job(b);
        return ea == ESP_OK ? eb : ea;
    }
    const esp_err_t ea = run_job(a);
    /* the task uses ctx on this stack: never return before it is done */
    xSemaphoreTake(ctx.done, portMAX_DELAY);
    vSemaphoreDelete(ctx.done);
    return ea == ESP_OK ? ctx.result : ea;
}

/* mbedTLS writes DER at the end of the buffer: move it to the start. */
static esp_err_t der_to_front(int ret, uint8_t *buf, size_t size, size_t *len)
{
    if (ret <= 0 || (size_t)ret > size) {
        return ESP_FAIL;
    }
    memmove(buf, buf + size - (size_t)ret, (size_t)ret);
    mbedtls_platform_zeroize(buf + ret, size - (size_t)ret);
    *len = (size_t)ret;
    return ESP_OK;
}

/* 1..CRYPTO_CERT_NAMES_MAX names, none NULL or empty. */
static bool names_present(const char *const names[], size_t name_count)
{
    if (names == NULL || name_count == 0 || name_count > CRYPTO_CERT_NAMES_MAX) {
        return false;
    }
    for (size_t i = 0; i < name_count; i++) {
        if (names[i] == NULL || names[i][0] == '\0') {
            return false;
        }
    }
    return true;
}

esp_err_t crypto_make_cert(const char *const names[], size_t name_count, const uint8_t ip[4], uint8_t *key_der,
                           size_t *key_len, uint8_t *crt_der, size_t *crt_len)
{
    if (!names_present(names, name_count) || ip == NULL || key_der == NULL || key_len == NULL ||
        crt_der == NULL || crt_len == NULL || *key_len < CRYPTO_KEY_DER_MAX || *crt_len < CRYPTO_CRT_DER_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    /* the X.509 name parser treats ',' '=' '+' and '\\' specially; the slug contains none of them */
    for (size_t i = 0; i < name_count; i++) {
        if (strpbrk(names[i], ",=+\\\"<>;") != NULL) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    char subject[SUBJECT_MAX];
    if (snprintf(subject, sizeof(subject), "CN=%s,O=OutdoorLight", names[0]) >= (int)sizeof(subject)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ESP_FAIL;
    mbedtls_svc_key_id_t key_id = MBEDTLS_SVC_KEY_ID_INIT;
    mbedtls_pk_context pk;
    mbedtls_x509write_cert crt;
    mbedtls_pk_init(&pk);
    mbedtls_x509write_crt_init(&crt);

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_status_t st = psa_generate_key(&attr, &key_id);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "key generation failed: %d", (int)st);
        goto out;
    }
    int ret = mbedtls_pk_copy_from_psa(key_id, &pk);
    if (ret != 0) {
        ESP_LOGE(TAG, "pk copy failed: -0x%04x", (unsigned)-ret);
        goto out;
    }

    uint8_t serial[SERIAL_LEN];
    if (crypto_random(serial, sizeof(serial)) != ESP_OK) {
        goto out;
    }
    serial[0] = (uint8_t)((serial[0] & 0x7F) | 0x40); /* positive and exactly 16 bytes long */

    /* SAN: every DNS name in the given order, then the IP */
    mbedtls_x509_san_list san[CRYPTO_CERT_NAMES_MAX + 1];
    memset(san, 0, sizeof(san));
    for (size_t i = 0; i < name_count; i++) {
        san[i].node.type = MBEDTLS_X509_SAN_DNS_NAME;
        san[i].node.san.unstructured_name.p = (unsigned char *)names[i];
        san[i].node.san.unstructured_name.len = strlen(names[i]);
        san[i].next = &san[i + 1];
    }
    san[name_count].node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
    san[name_count].node.san.unstructured_name.p = (unsigned char *)ip;
    san[name_count].node.san.unstructured_name.len = 4;
    san[name_count].next = NULL;

    mbedtls_asn1_sequence eku = { 0 };
    eku.buf.tag = MBEDTLS_ASN1_OID;
    eku.buf.p = (unsigned char *)MBEDTLS_OID_SERVER_AUTH;
    eku.buf.len = MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH);
    eku.next = NULL;

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &pk);
    mbedtls_x509write_crt_set_issuer_key(&crt, &pk);
    ret = mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial));
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_validity(&crt, VALID_FROM, VALID_TO);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_subject_name(&crt, subject);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_issuer_name(&crt, subject);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_ext_key_usage(&crt, &eku);
    }
    if (ret == 0) {
        ret = mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san[0]);
    }
    if (ret != 0) {
        ESP_LOGE(TAG, "certificate fields: -0x%04x", (unsigned)-ret);
        goto out;
    }

    const size_t crt_size = *crt_len;
    ret = mbedtls_x509write_crt_der(&crt, crt_der, crt_size);
    if (der_to_front(ret, crt_der, crt_size, crt_len) != ESP_OK) {
        ESP_LOGE(TAG, "certificate write: -0x%04x", (unsigned)-ret);
        goto out;
    }
    const size_t key_size = *key_len;
    ret = mbedtls_pk_write_key_der(&pk, key_der, key_size);
    if (der_to_front(ret, key_der, key_size, key_len) != ESP_OK) {
        ESP_LOGE(TAG, "key write: -0x%04x", (unsigned)-ret);
        goto out;
    }
    err = ESP_OK;

out:
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&pk);
    if (key_id != MBEDTLS_SVC_KEY_ID_INIT) {
        psa_destroy_key(key_id);
    }
    if (err != ESP_OK) {
        mbedtls_platform_zeroize(key_der, *key_len);
        *key_len = 0;
        *crt_len = 0;
    }
    return err;
}

static bool is_p256(const mbedtls_pk_context *pk)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    bool ok = false;
    if (mbedtls_pk_get_psa_attributes(pk, PSA_KEY_USAGE_VERIFY_HASH, &attr) == 0) {
        const psa_key_type_t type = psa_get_key_type(&attr);
        ok = PSA_KEY_TYPE_IS_ECC(type) && PSA_KEY_TYPE_ECC_GET_FAMILY(type) == PSA_ECC_FAMILY_SECP_R1 &&
             mbedtls_pk_get_bitlen(pk) == 256;
    }
    psa_reset_key_attributes(&attr);
    return ok;
}

bool crypto_cert_matches(const uint8_t *crt_der, size_t crt_len, const char *const names[], size_t name_count,
                         const uint8_t ip[4])
{
    if (crt_der == NULL || crt_len == 0 || !names_present(names, name_count) || ip == NULL) {
        return false;
    }
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    bool found[CRYPTO_CERT_NAMES_MAX] = { false };
    bool ip_ok = false;
    bool key_ok = false;
    if (mbedtls_x509_crt_parse_der(&crt, crt_der, crt_len) == 0) {
        key_ok = is_p256(&crt.pk);
        for (const mbedtls_x509_sequence *cur = &crt.subject_alt_names; cur != NULL && cur->buf.p != NULL;
             cur = cur->next) {
            mbedtls_x509_subject_alternative_name san;
            memset(&san, 0, sizeof(san));
            if (mbedtls_x509_parse_subject_alt_name(&cur->buf, &san) != 0) {
                continue;
            }
            const mbedtls_x509_buf *v = &san.san.unstructured_name;
            if (san.type == MBEDTLS_X509_SAN_DNS_NAME) {
                for (size_t i = 0; i < name_count; i++) {
                    if (v->len == strlen(names[i]) && strncasecmp((const char *)v->p, names[i], v->len) == 0) {
                        found[i] = true;
                    }
                }
            } else if (san.type == MBEDTLS_X509_SAN_IP_ADDRESS && v->len == 4 && memcmp(v->p, ip, 4) == 0) {
                ip_ok = true;
            }
            mbedtls_x509_free_subject_alt_name(&san);
        }
    }
    mbedtls_x509_crt_free(&crt);
    bool names_ok = true;
    for (size_t i = 0; i < name_count; i++) {
        names_ok = names_ok && found[i];
    }
    return key_ok && names_ok && ip_ok;
}

bool crypto_key_matches_cert(const uint8_t *key_der, size_t key_len, const uint8_t *crt_der, size_t crt_len)
{
    if (key_der == NULL || key_len == 0 || crt_der == NULL || crt_len == 0) {
        return false;
    }
    mbedtls_x509_crt crt;
    mbedtls_pk_context key;
    mbedtls_x509_crt_init(&crt);
    mbedtls_pk_init(&key);
    const bool ok = mbedtls_x509_crt_parse_der(&crt, crt_der, crt_len) == 0 &&
                    mbedtls_pk_parse_key(&key, key_der, key_len, NULL, 0) == 0 &&
                    mbedtls_pk_check_pair(&crt.pk, &key) == 0;
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&crt);
    return ok;
}

/* ---------------------------------------------------------------- ECDH, HMAC, HKDF, AES-GCM */

void crypto_wipe(void *p, size_t n)
{
    if (p != NULL && n > 0) {
        mbedtls_platform_zeroize(p, n);
    }
}

static void ecdh_attr_import(psa_key_attributes_t *attr)
{
    psa_set_key_type(attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(attr, 256);
    psa_set_key_usage_flags(attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(attr, PSA_ALG_ECDH);
}

static esp_err_t ecdh_export_pub(crypto_ecdh_key_t *key, uint8_t pub[CRYPTO_P256_PUB_LEN])
{
    size_t len = 0;
    const psa_status_t st = psa_export_public_key((mbedtls_svc_key_id_t)key->id, pub, CRYPTO_P256_PUB_LEN, &len);
    if (st != PSA_SUCCESS || len != CRYPTO_P256_PUB_LEN) {
        crypto_ecdh_destroy(key);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t crypto_ecdh_generate(crypto_ecdh_key_t *key, uint8_t pub[CRYPTO_P256_PUB_LEN])
{
    if (key == NULL || pub == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    key->id = 0;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    ecdh_attr_import(&attr);
    mbedtls_svc_key_id_t id = 0;
    const psa_status_t st = psa_generate_key(&attr, &id);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "ECDH key: %d", (int)st);
        return ESP_FAIL;
    }
    key->id = (uint32_t)id;
    return ecdh_export_pub(key, pub);
}

esp_err_t crypto_ecdh_import(const uint8_t priv[CRYPTO_P256_PRIV_LEN], crypto_ecdh_key_t *key,
                             uint8_t pub[CRYPTO_P256_PUB_LEN])
{
    if (priv == NULL || key == NULL || pub == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    key->id = 0;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    ecdh_attr_import(&attr);
    mbedtls_svc_key_id_t id = 0;
    const psa_status_t st = psa_import_key(&attr, priv, CRYPTO_P256_PRIV_LEN, &id);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        return ESP_ERR_INVALID_ARG;
    }
    key->id = (uint32_t)id;
    return ecdh_export_pub(key, pub);
}

esp_err_t crypto_ecdh_shared(const crypto_ecdh_key_t *key, const uint8_t peer[CRYPTO_P256_PUB_LEN],
                             uint8_t z[CRYPTO_ECDH_LEN])
{
    if (key == NULL || key->id == 0 || peer == NULL || z == NULL || peer[0] != 0x04) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t len = 0;
    const psa_status_t st = psa_raw_key_agreement(PSA_ALG_ECDH, (mbedtls_svc_key_id_t)key->id, peer,
                                                  CRYPTO_P256_PUB_LEN, z, CRYPTO_ECDH_LEN, &len);
    if (st != PSA_SUCCESS || len != CRYPTO_ECDH_LEN) {
        mbedtls_platform_zeroize(z, CRYPTO_ECDH_LEN);
        return st == PSA_ERROR_INVALID_ARGUMENT ? ESP_ERR_INVALID_ARG : ESP_FAIL;
    }
    return ESP_OK;
}

void crypto_ecdh_destroy(crypto_ecdh_key_t *key)
{
    if (key != NULL && key->id != 0) {
        psa_destroy_key((mbedtls_svc_key_id_t)key->id);
        key->id = 0;
    }
}

/* Import raw key bytes as a volatile PSA key. */
static psa_status_t import_raw(psa_key_type_t type, psa_key_usage_t usage, psa_algorithm_t alg, const uint8_t *k,
                               size_t len, mbedtls_svc_key_id_t *id)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, type);
    psa_set_key_usage_flags(&attr, usage);
    psa_set_key_algorithm(&attr, alg);
    const psa_status_t st = psa_import_key(&attr, k, len, id);
    psa_reset_key_attributes(&attr);
    return st;
}

esp_err_t crypto_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len,
                             uint8_t out[CRYPTO_SHA256_LEN])
{
    if (key == NULL || key_len == 0 || key_len > SHA256_BLOCK || (msg == NULL && msg_len > 0) || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_svc_key_id_t id = 0;
    psa_status_t st = import_raw(PSA_KEY_TYPE_HMAC, PSA_KEY_USAGE_SIGN_MESSAGE, PSA_ALG_HMAC(PSA_ALG_SHA_256), key,
                                 key_len, &id);
    size_t len = 0;
    if (st == PSA_SUCCESS) {
        st = psa_mac_compute(id, PSA_ALG_HMAC(PSA_ALG_SHA_256), msg, msg_len, out, CRYPTO_SHA256_LEN, &len);
        psa_destroy_key(id);
    }
    return st == PSA_SUCCESS && len == CRYPTO_SHA256_LEN ? ESP_OK : ESP_FAIL;
}

esp_err_t crypto_hkdf_sha256(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len,
                             const char *info, uint8_t out[32])
{
    if (ikm == NULL || ikm_len == 0 || (salt == NULL && salt_len > 0) || info == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t st = psa_key_derivation_setup(&op, PSA_ALG_HKDF(PSA_ALG_SHA_256));
    if (st == PSA_SUCCESS) {
        st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, salt_len);
    }
    if (st == PSA_SUCCESS) {
        st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SECRET, ikm, ikm_len);
    }
    if (st == PSA_SUCCESS) {
        st = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_INFO, (const uint8_t *)info, strlen(info));
    }
    if (st == PSA_SUCCESS) {
        st = psa_key_derivation_output_bytes(&op, out, 32);
    }
    psa_key_derivation_abort(&op);
    if (st != PSA_SUCCESS) {
        mbedtls_platform_zeroize(out, 32);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t crypto_gcm_seal(const uint8_t key[CRYPTO_AES_KEY_LEN], const uint8_t nonce[CRYPTO_GCM_NONCE_LEN],
                          const uint8_t *aad, size_t aad_len, const uint8_t *pt, size_t pt_len, uint8_t *out,
                          size_t out_size)
{
    if (key == NULL || nonce == NULL || (aad == NULL && aad_len > 0) || (pt == NULL && pt_len > 0) || out == NULL ||
        out_size < pt_len + CRYPTO_GCM_TAG_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_svc_key_id_t id = 0;
    psa_status_t st = import_raw(PSA_KEY_TYPE_AES, PSA_KEY_USAGE_ENCRYPT, PSA_ALG_GCM, key, CRYPTO_AES_KEY_LEN, &id);
    size_t len = 0;
    if (st == PSA_SUCCESS) {
        st = psa_aead_encrypt(id, PSA_ALG_GCM, nonce, CRYPTO_GCM_NONCE_LEN, aad, aad_len, pt, pt_len, out, out_size,
                              &len);
        psa_destroy_key(id);
    }
    return st == PSA_SUCCESS && len == pt_len + CRYPTO_GCM_TAG_LEN ? ESP_OK : ESP_FAIL;
}

esp_err_t crypto_gcm_open(const uint8_t key[CRYPTO_AES_KEY_LEN], const uint8_t nonce[CRYPTO_GCM_NONCE_LEN],
                          const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t in_len, uint8_t *out,
                          size_t out_size)
{
    if (key == NULL || nonce == NULL || (aad == NULL && aad_len > 0) || in == NULL || in_len < CRYPTO_GCM_TAG_LEN ||
        (out == NULL && in_len > CRYPTO_GCM_TAG_LEN) || out_size < in_len - CRYPTO_GCM_TAG_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    mbedtls_svc_key_id_t id = 0;
    psa_status_t st = import_raw(PSA_KEY_TYPE_AES, PSA_KEY_USAGE_DECRYPT, PSA_ALG_GCM, key, CRYPTO_AES_KEY_LEN, &id);
    if (st != PSA_SUCCESS) {
        return ESP_FAIL;
    }
    size_t len = 0;
    st = psa_aead_decrypt(id, PSA_ALG_GCM, nonce, CRYPTO_GCM_NONCE_LEN, aad, aad_len, in, in_len, out, out_size, &len);
    psa_destroy_key(id);
    if (st != PSA_SUCCESS || len != in_len - CRYPTO_GCM_TAG_LEN) {
        crypto_wipe(out, out_size);
        return st == PSA_ERROR_INVALID_SIGNATURE ? ESP_ERR_INVALID_RESPONSE : ESP_FAIL;
    }
    return ESP_OK;
}
