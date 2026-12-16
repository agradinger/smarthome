#include "tls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lamp_crypto.h"
#include "lamp_name.h"
#include "settings.h"

#define HOST_SIZE (NAME_SLUG_SIZE + sizeof(".local"))

static const char *TAG = "tls";

static void wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

void tls_free(tls_cert_t *cert)
{
    if (cert == NULL) {
        return;
    }
    if (cert->key != NULL) {
        wipe(cert->key, CRYPTO_KEY_DER_MAX);
        free(cert->key);
    }
    free(cert->crt);
    memset(cert, 0, sizeof(*cert));
}

esp_err_t tls_ensure(const char *slug, const uint8_t ip[4], tls_cert_t *out)
{
    if (slug == NULL || slug[0] == '\0' || ip == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    char host[HOST_SIZE];
    if (snprintf(host, sizeof(host), "%s.local", slug) >= (int)sizeof(host)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* <slug>.local for mDNS and the bare <slug> as resolved by the router's DNS */
    const char *const names[] = { host, slug };
    const size_t name_count = sizeof(names) / sizeof(names[0]);

    out->key = calloc(1, CRYPTO_KEY_DER_MAX);
    out->crt = calloc(1, CRYPTO_CRT_DER_MAX);
    if (out->key == NULL || out->crt == NULL) {
        tls_free(out);
        return ESP_ERR_NO_MEM;
    }

    size_t key_len = CRYPTO_KEY_DER_MAX;
    size_t crt_len = CRYPTO_CRT_DER_MAX;
    const bool have_key = settings_get_blob(SETTINGS_NS_DEV, SETTINGS_KEY_TLS_KEY, out->key, &key_len) == ESP_OK;
    const bool have_crt = settings_get_blob(SETTINGS_NS_DEV, SETTINGS_KEY_TLS_CRT, out->crt, &crt_len) == ESP_OK;
    if (have_key && have_crt && crypto_cert_matches(out->crt, crt_len, names, name_count, ip) &&
        crypto_key_matches_cert(out->key, key_len, out->crt, crt_len)) {
        out->key_len = key_len;
        out->crt_len = crt_len;
        ESP_LOGI(TAG, "certificate for %s / %s / %u.%u.%u.%u loaded", host, slug, ip[0], ip[1], ip[2], ip[3]);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "%s: creating a new certificate for %s / %s / %u.%u.%u.%u",
             have_key && have_crt ? "name or IP changed" : "no certificate", host, slug, ip[0], ip[1], ip[2], ip[3]);
    wipe(out->key, CRYPTO_KEY_DER_MAX);
    key_len = CRYPTO_KEY_DER_MAX;
    crt_len = CRYPTO_CRT_DER_MAX;
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = crypto_make_cert(names, name_count, ip, out->key, &key_len, out->crt, &crt_len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "certificate creation failed: %s", esp_err_to_name(err));
        tls_free(out);
        return err;
    }
    out->key_len = key_len;
    out->crt_len = crt_len;
    /* certificate first: a key without a matching certificate is replaced on the next start anyway */
    err = settings_set_blob(SETTINGS_NS_DEV, SETTINGS_KEY_TLS_CRT, out->crt, crt_len);
    if (err == ESP_OK) {
        err = settings_set_blob(SETTINGS_NS_DEV, SETTINGS_KEY_TLS_KEY, out->key, key_len);
    }
    if (err != ESP_OK) {
        /* still usable now, a new one is made at the next start */
        ESP_LOGW(TAG, "saving the certificate failed: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "certificate created in %d ms (P-256, %u bytes)", (int)((esp_timer_get_time() - t0) / 1000),
             (unsigned)crt_len);
    return ESP_OK;
}
