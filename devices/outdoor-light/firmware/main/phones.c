#include "phones.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "lamp_crypto.h"
#include "settings.h"

static const char *TAG = "phones";

static SemaphoreHandle_t s_lock;
static phone_table_t s_table;

/* Caller holds s_lock. Write the whole table (an empty table is a 2-byte blob). */
static esp_err_t save_locked(void)
{
    uint8_t blob[PHONE_BLOB_MAX];
    const size_t len = phone_table_encode(&s_table, blob, sizeof(blob));
    esp_err_t err = len > 0 ? settings_set_blob(SETTINGS_NS_PHONES, SETTINGS_KEY_PHONES, blob, len) : ESP_FAIL;
    crypto_wipe(blob, sizeof(blob));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t phones_init(void)
{
    ESP_RETURN_ON_FALSE(s_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already initialised");
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_NO_MEM, TAG, "no mutex");
    phone_table_clear(&s_table);
    uint8_t blob[PHONE_BLOB_MAX];
    size_t len = sizeof(blob);
    const esp_err_t err = settings_get_blob(SETTINGS_NS_PHONES, SETTINGS_KEY_PHONES, blob, &len);
    if (err == ESP_OK) {
        if (!phone_table_decode(&s_table, blob, len)) {
            ESP_LOGE(TAG, "stored phones unreadable (%u bytes): ignored until the next pairing or reset", (unsigned)len);
        }
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "read: %s", esp_err_to_name(err));
    }
    crypto_wipe(blob, sizeof(blob));
    uint8_t admins = 0;
    for (uint8_t i = 0; i < s_table.count; i++) {
        admins += s_table.rec[i].role == PHONE_ROLE_ADMIN ? 1 : 0;
    }
    ESP_LOGI(TAG, "%u phones paired (%u admin)", (unsigned)s_table.count, (unsigned)admins);
    return ESP_OK;
}

void phones_count(uint8_t *total, uint8_t *admins)
{
    uint8_t t = 0;
    uint8_t a = 0;
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        t = s_table.count;
        for (uint8_t i = 0; i < s_table.count; i++) {
            a += s_table.rec[i].role == PHONE_ROLE_ADMIN ? 1 : 0;
        }
        xSemaphoreGive(s_lock);
    }
    if (total != NULL) {
        *total = t;
    }
    if (admins != NULL) {
        *admins = a;
    }
}

bool phones_has_admin(void)
{
    uint8_t admins = 0;
    phones_count(NULL, &admins);
    return admins > 0;
}

bool phones_get(const uint8_t id[PHONE_ID_LEN], phone_rec_t *rec)
{
    if (s_lock == NULL || id == NULL || rec == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int i = phone_table_find(&s_table, id);
    if (i >= 0) {
        *rec = s_table.rec[i];
    }
    xSemaphoreGive(s_lock);
    return i >= 0;
}

bool phones_exists(const uint8_t id[PHONE_ID_LEN])
{
    if (s_lock == NULL || id == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool found = phone_table_find(&s_table, id) >= 0;
    xSemaphoreGive(s_lock);
    return found;
}

phone_result_t phones_add(const phone_rec_t *rec)
{
    if (s_lock == NULL) {
        return PHONE_ERR_INVALID;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    phone_result_t res = phone_table_add(&s_table, rec);
    if (res == PHONE_OK && save_locked() != ESP_OK) {
        /* not stored: take it out again, so RAM and NVS agree */
        s_table.count--;
        crypto_wipe(&s_table.rec[s_table.count], sizeof(s_table.rec[0]));
        res = PHONE_ERR_INVALID;
    }
    const uint8_t count = s_table.count;
    xSemaphoreGive(s_lock);
    if (res == PHONE_OK) {
        ESP_LOGI(TAG, "phone added as %s (%u paired)", rec->role == PHONE_ROLE_ADMIN ? "admin" : "user",
                 (unsigned)count);
    }
    return res;
}

phone_result_t phones_drop_admin(const uint8_t id[PHONE_ID_LEN], bool admin_password_set)
{
    if (s_lock == NULL || id == NULL) {
        return PHONE_ERR_INVALID;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const int i = phone_table_find(&s_table, id);
    const uint8_t old = i >= 0 ? s_table.rec[i].role : 0;
    phone_result_t res = phone_table_drop_admin(&s_table, id, admin_password_set);
    if (res == PHONE_OK && i >= 0 && s_table.rec[i].role != old && save_locked() != ESP_OK) {
        s_table.rec[i].role = old; /* not saved: stays admin */
        res = PHONE_ERR_INVALID;
    }
    xSemaphoreGive(s_lock);
    return res;
}

esp_err_t phones_set_role(const uint8_t id[PHONE_ID_LEN], uint8_t role)
{
    ESP_RETURN_ON_FALSE(s_lock != NULL && id != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    ESP_RETURN_ON_FALSE(role == PHONE_ROLE_ADMIN || role == PHONE_ROLE_USER, ESP_ERR_INVALID_ARG, TAG, "role");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    const int i = phone_table_find(&s_table, id);
    if (i >= 0) {
        const uint8_t old = s_table.rec[i].role;
        s_table.rec[i].role = role;
        err = save_locked();
        if (err != ESP_OK) {
            s_table.rec[i].role = old;
        }
    }
    xSemaphoreGive(s_lock);
    return err;
}

esp_err_t phones_forget_all(void)
{
    ESP_RETURN_ON_FALSE(s_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not initialised");
    xSemaphoreTake(s_lock, portMAX_DELAY);
    phone_table_clear(&s_table);
    const esp_err_t err = save_locked();
    xSemaphoreGive(s_lock);
    ESP_LOGW(TAG, "all phones forgotten: %s", esp_err_to_name(err));
    return err;
}
