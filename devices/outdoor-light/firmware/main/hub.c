#include "hub.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "lamp_name.h"
#include "settings.h"

#define ID_SIZE 13

static const char *TAG = "hub";

static char s_name[NAME_MAX_LEN + 1];
static char s_slug[NAME_SLUG_SIZE];
static char s_id[ID_SIZE];
static char s_def_slug[NAME_SLUG_SIZE];

esp_err_t hub_init(void)
{
    uint8_t ap_mac[6] = { 0 };
    uint8_t sta_mac[6] = { 0 };
    esp_err_t err = esp_read_mac(ap_mac, ESP_MAC_WIFI_SOFTAP);
    if (err == ESP_OK) {
        err = esp_read_mac(sta_mac, ESP_MAC_WIFI_STA);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MAC: %s", esp_err_to_name(err));
    }
    snprintf(s_id, sizeof(s_id), "%02x%02x%02x%02x%02x%02x", sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3],
             sta_mac[4], sta_mac[5]);

    char def_name[NAME_MAX_LEN + 1];
    snprintf(def_name, sizeof(def_name), "Outdoor-Light-%02X%02X", ap_mac[4], ap_mac[5]);
    name_slug(def_name, "outdoor-light", s_def_slug, sizeof(s_def_slug));

    const esp_err_t name_err = settings_get_str(SETTINGS_NS_DEV, SETTINGS_KEY_NAME, s_name, sizeof(s_name));
    if (name_err != ESP_OK || !name_valid(s_name)) {
        if (name_err != ESP_ERR_NVS_NOT_FOUND && name_err != ESP_OK) {
            ESP_LOGW(TAG, "stored name unreadable: %s", esp_err_to_name(name_err));
        }
        snprintf(s_name, sizeof(s_name), "%s", def_name);
    }
    name_slug(s_name, s_def_slug, s_slug, sizeof(s_slug));
    ESP_LOGI(TAG, "name \"%s\", host %s (mDNS %s.local), id %s", s_name, s_slug, s_slug, s_id);
    return err;
}

const char *hub_name(void)
{
    return s_name;
}

const char *hub_slug(void)
{
    return s_slug;
}

const char *hub_id(void)
{
    return s_id;
}

bool hub_is_self(const char *id)
{
    return id != NULL && strcmp(id, s_id) == 0;
}

void hub_slug_for(const char *name, char *out, size_t size)
{
    name_slug(name, s_def_slug, out, size);
}
