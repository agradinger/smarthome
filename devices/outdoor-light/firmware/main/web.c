#include "web.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "hub.h"
#include "lamp_host.h"
#include "net.h"
#include "tls.h"
#include "web_internal.h"

#define JSON_BODY_MAX 256
#define RECV_MAX_TIMEOUTS 5
#define SCAN_RESULTS 20
#define HOST_HDR_MAX 72
#define HTTPS_TASK_STACK 8192
#define HTTPS_RETRY_MS 10000
#define BIT_RUNNING BIT0

static const char *TAG = "web";

static httpd_handle_t s_http;  /* port 80: setup (setup mode) or redirect to HTTPS (normal mode) */
static httpd_handle_t s_https; /* port 443, normal mode */
static EventGroupHandle_t s_events;

/* ---------------------------------------------------------------- shared helpers */

void web_wipe(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}

void web_security_headers(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
}

esp_err_t web_send_json(httpd_req_t *req, const char *status, cJSON *root)
{
    char *text = root != NULL ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (text == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    web_security_headers(req);
    const esp_err_t err = httpd_resp_sendstr(req, text);
    cJSON_free(text);
    return err;
}

esp_err_t web_send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "error", message);
    }
    return web_send_json(req, status, root);
}

esp_err_t web_send_ok(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddBoolToObject(root, "ok", true);
        if (message != NULL) {
            cJSON_AddStringToObject(root, "message", message);
        }
    }
    return web_send_json(req, status, root);
}

/* DNS rebinding protection: the Host header must be an IP address, the bare <slug> (router DNS) or
 * <slug>.local (the setup hotspot 192.168.4.1 is an IP address as well). <slug>.fritz.box is rejected. */
bool web_host_allowed(httpd_req_t *req)
{
    char host[HOST_HDR_MAX] = { 0 };
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    return host_check_allowed(host, hub_slug());
}

bool web_check_host(httpd_req_t *req)
{
    if (web_host_allowed(req)) {
        return true;
    }
    char msg[192];
    snprintf(msg, sizeof(msg), "Address not allowed. Use https://%s, https://%s.local or the light's IP address",
             hub_slug(), hub_slug());
    web_send_error(req, WEB_HTTP_403, msg);
    return false;
}

bool web_post_header_ok(httpd_req_t *req)
{
    char val[4] = { 0 };
    return httpd_req_get_hdr_value_str(req, WEB_POST_HEADER, val, sizeof(val)) == ESP_OK && strcmp(val, "1") == 0;
}

bool web_post_allowed(httpd_req_t *req)
{
    if (!web_check_host(req)) {
        return false;
    }
    if (!web_post_header_ok(req)) {
        web_send_error(req, WEB_HTTP_403, "Request not allowed: header " WEB_POST_HEADER " missing");
        return false;
    }
    return true;
}

int web_read_body(httpd_req_t *req, char *buf, size_t size)
{
    if (req->content_len == 0 || req->content_len >= size) {
        web_send_error(req, HTTPD_400, "Request empty or too large");
        return -1;
    }
    size_t have = 0;
    int timeouts = 0;
    while (have < req->content_len) {
        const int r = httpd_req_recv(req, buf + have, req->content_len - have);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts <= RECV_MAX_TIMEOUTS) {
            continue;
        }
        if (r <= 0) {
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, NULL);
            return -1;
        }
        have += (size_t)r;
    }
    buf[have] = '\0';
    return (int)have;
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

void web_restart_later(uint32_t delay_ms)
{
    static esp_timer_handle_t timer;
    if (timer == NULL) {
        const esp_timer_create_args_t args = { .callback = restart_cb, .name = "restart" };
        if (esp_timer_create(&args, &timer) != ESP_OK) {
            esp_restart();
        }
    }
    esp_timer_stop(timer);
    if (esp_timer_start_once(timer, (uint64_t)delay_ms * 1000ULL) != ESP_OK) {
        esp_restart();
    }
}

/* ---------------------------------------------------------------- setup mode (HTTP only) */

/* Everything unknown goes to the captive portal. */
static esp_err_t captive_redirect(httpd_req_t *req)
{
    char location[40] = "/";
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    esp_netif_ip_info_t ip = { 0 };
    if (ap != NULL && esp_netif_get_ip_info(ap, &ip) == ESP_OK && ip.ip.addr != 0) {
        char ip_str[16];
        esp_ip4addr_ntoa(&ip.ip, ip_str, sizeof(ip_str));
        snprintf(location, sizeof(location), "http://%s/", ip_str);
    }
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", location);
    /* iOS needs content in the response to detect the captive portal */
    return httpd_resp_sendstr(req, "Redirect to the captive portal");
}

static esp_err_t setup_404_handler(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;
    return captive_redirect(req);
}

static esp_err_t setup_root_get(httpd_req_t *req)
{
    if (!web_host_allowed(req)) {
        return captive_redirect(req); /* any name typed in the browser: redirect to the hotspot IP */
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    web_security_headers(req);
    return httpd_resp_send(req, web_setup_html_start, web_setup_html_end - web_setup_html_start - 1);
}

static esp_err_t wifi_scan_get(httpd_req_t *req)
{
    if (!web_check_host(req)) {
        return ESP_OK;
    }
    net_ap_t *aps = calloc(SCAN_RESULTS, sizeof(*aps));
    if (aps == NULL) {
        return web_send_error(req, HTTPD_500, "Not enough memory. Please try again");
    }
    size_t n = 0;
    const esp_err_t err = net_scan(aps, SCAN_RESULTS, &n);
    if (err != ESP_OK) {
        free(aps);
        if (err == ESP_ERR_INVALID_STATE) {
            return web_send_error(req, WEB_HTTP_409, "Not possible right now. Please wait a moment");
        }
        return web_send_error(req, HTTPD_500, "Wi-Fi scan failed. Please try again");
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *list = root != NULL ? cJSON_AddArrayToObject(root, "networks") : NULL;
    for (size_t i = 0; list != NULL && i < n; i++) {
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            break;
        }
        cJSON_AddStringToObject(item, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(item, "secure", aps[i].secure);
        cJSON_AddItemToArray(list, item);
    }
    free(aps);
    return web_send_json(req, HTTPD_200, root);
}

static esp_err_t wifi_connect_post(httpd_req_t *req)
{
    if (!web_post_allowed(req)) {
        return ESP_OK;
    }
    char buf[JSON_BODY_MAX];
    const int len = web_read_body(req, buf, sizeof(buf));
    if (len < 0) {
        web_wipe(buf, sizeof(buf));
        return ESP_OK;
    }
    cJSON *root = cJSON_ParseWithLength(buf, (size_t)len);
    web_wipe(buf, sizeof(buf)); /* holds the password */

    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (cJSON_IsObject(root)) {
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
        cJSON *pw = cJSON_GetObjectItemCaseSensitive(root, "password");
        const bool pw_ok = pw == NULL || cJSON_IsString(pw);
        if (cJSON_IsString(ssid) && pw_ok) {
            err = net_connect(ssid->valuestring, pw != NULL ? pw->valuestring : "");
        }
        if (cJSON_IsString(pw) && pw->valuestring != NULL) {
            web_wipe(pw->valuestring, strlen(pw->valuestring));
        }
    }
    cJSON_Delete(root);

    if (err == ESP_ERR_INVALID_ARG) {
        return web_send_error(req, HTTPD_400, "Wi-Fi name: 1-32 characters, password: empty or 8-63 characters");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return web_send_error(req, WEB_HTTP_409, "Not possible right now. Please wait a moment");
    }
    if (err != ESP_OK) {
        return web_send_error(req, HTTPD_500, "Could not connect. Please try again");
    }
    return web_send_ok(req, "202 Accepted", NULL);
}

static const char *state_name(net_state_t st)
{
    switch (st) {
    case NET_SETUP_IDLE:
        return "idle";
    case NET_SETUP_CONNECTING:
        return "connecting";
    case NET_SETUP_CONNECTED:
        return "connected";
    case NET_SETUP_FAILED:
        return "failed";
    case NET_SETUP_EXPIRED:
        return "expired";
    case NET_NORMAL:
        return "normal";
    case NET_NO_WIFI:
        return "no_wifi";
    }
    return "unknown";
}

static esp_err_t wifi_status_get(httpd_req_t *req)
{
    if (!web_check_host(req)) {
        return ESP_OK;
    }
    net_status_t st;
    net_get_status(&st);
    char host_local[48];
    snprintf(host_local, sizeof(host_local), "%s.local", hub_slug());
    cJSON *root = cJSON_CreateObject();
    if (root != NULL) {
        cJSON_AddStringToObject(root, "state", state_name(st.state));
        cJSON_AddStringToObject(root, "ip", st.ip);
        cJSON_AddStringToObject(root, "host", hub_slug());
        cJSON_AddStringToObject(root, "host_local", host_local);
        cJSON_AddStringToObject(root, "name", hub_name());
        cJSON_AddStringToObject(root, "message", st.message);
    }
    return web_send_json(req, HTTPD_200, root);
}

static esp_err_t start_setup_server(void)
{
    /* Captive portal traffic produces lots of invalid requests */
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 10;
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = 6;
    cfg.max_resp_headers = 10;
    ESP_RETURN_ON_ERROR(httpd_start(&s_http, &cfg), TAG, "httpd start");

    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = setup_root_get },
        { .uri = "/api/wifi/scan", .method = HTTP_GET, .handler = wifi_scan_get },
        { .uri = "/api/wifi/connect", .method = HTTP_POST, .handler = wifi_connect_post },
        { .uri = "/api/wifi/status", .method = HTTP_GET, .handler = wifi_status_get },
    };
    esp_err_t err = ESP_OK;
    for (size_t i = 0; err == ESP_OK && i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(s_http, &uris[i]);
    }
    if (err == ESP_OK) {
        err = httpd_register_err_handler(s_http, HTTPD_404_NOT_FOUND, setup_404_handler);
    }
    if (err != ESP_OK) {
        httpd_stop(s_http);
        s_http = NULL;
        return err;
    }
    xEventGroupSetBits(s_events, BIT_RUNNING);
    ESP_LOGI(TAG, "setup page on http port 80");
    return ESP_OK;
}

/* ---------------------------------------------------------------- normal mode: port 80 redirects to HTTPS */

static esp_err_t redirect_handler(httpd_req_t *req)
{
    char host[HOST_HDR_MAX] = { 0 };
    char name[HOST_HDR_MAX];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
        !host_check_allowed(host, hub_slug()) || !host_check_strip_port(host, name, sizeof(name))) {
        httpd_resp_set_status(req, WEB_HTTP_403);
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "Address not allowed");
    }
    const size_t len = strlen("https://") + strlen(name) + strlen(req->uri) + 1;
    char *location = malloc(len);
    if (location == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    snprintf(location, len, "https://%s%s", name, req->uri);
    httpd_resp_set_status(req, "308 Permanent Redirect");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, NULL, 0);
    free(location);
    return err;
}

static esp_err_t start_redirect_server(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 3;
    cfg.stack_size = 4096;
    cfg.max_uri_handlers = 3;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    ESP_RETURN_ON_ERROR(httpd_start(&s_http, &cfg), TAG, "httpd start");
    static const httpd_method_t methods[] = { HTTP_GET, HTTP_HEAD, HTTP_POST };
    esp_err_t err = ESP_OK;
    for (size_t i = 0; err == ESP_OK && i < sizeof(methods) / sizeof(methods[0]); i++) {
        const httpd_uri_t uri = { .uri = "/*", .method = methods[i], .handler = redirect_handler };
        err = httpd_register_uri_handler(s_http, &uri);
    }
    if (err != ESP_OK) {
        httpd_stop(s_http);
        s_http = NULL;
        return err;
    }
    ESP_LOGI(TAG, "port 80 redirects to https");
    return ESP_OK;
}

/* ---------------------------------------------------------------- normal mode: HTTPS */

static bool sta_ip(uint8_t ip[4])
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info = { 0 };
    if (sta == NULL || esp_netif_get_ip_info(sta, &info) != ESP_OK || info.ip.addr == 0) {
        return false;
    }
    /* esp_ip4_addr_t holds the address in network byte order */
    memcpy(ip, &info.ip.addr, 4);
    return true;
}

static esp_err_t start_https(const uint8_t ip[4])
{
    tls_cert_t cert;
    ESP_RETURN_ON_ERROR(tls_ensure(hub_slug(), ip, &cert), TAG, "certificate");

    httpd_ssl_config_t cfg = HTTPD_SSL_CONFIG_DEFAULT();
    cfg.httpd.max_open_sockets = 6;
    cfg.httpd.lru_purge_enable = true;
    cfg.httpd.stack_size = 10240;
    cfg.httpd.max_uri_handlers = 28; /* 25 registered (web_api.c); one pointer each */
    cfg.httpd.max_resp_headers = 12;
    cfg.port_secure = 443;
    cfg.servercert = cert.crt;
    cfg.servercert_len = cert.crt_len;
    cfg.prvtkey_pem = cert.key; /* DER is accepted as well */
    cfg.prvtkey_len = cert.key_len;
    esp_err_t err = httpd_ssl_start(&s_https, &cfg); /* copies certificate and key */
    tls_free(&cert);
    ESP_RETURN_ON_ERROR(err, TAG, "httpd_ssl_start");

    err = web_api_register(s_https);
    if (err != ESP_OK) {
        httpd_ssl_stop(s_https);
        s_https = NULL;
        return err;
    }
    return ESP_OK;
}

/* Waits for the IP (the certificate names it), then starts HTTPS. */
static void https_task(void *arg)
{
    (void)arg;
    uint8_t ip[4] = { 0 };
    for (;;) {
        net_wait_ip(portMAX_DELAY);
        if (!sta_ip(ip)) {
            vTaskDelay(pdMS_TO_TICKS(1000)); /* lost again: wait for the next one */
            continue;
        }
        const esp_err_t err = start_https(ip);
        if (err == ESP_OK) {
            break;
        }
        ESP_LOGE(TAG, "HTTPS start failed: %s, retry in %d s", esp_err_to_name(err), HTTPS_RETRY_MS / 1000);
        vTaskDelay(pdMS_TO_TICKS(HTTPS_RETRY_MS));
    }
    /* No restart on a later IP change: a restart would switch the light on (default).
       The certificate's IP entry follows on the next normal start; <slug> and <slug>.local stay valid. */
    xEventGroupSetBits(s_events, BIT_RUNNING);
    ESP_LOGI(TAG, "HTTPS running: https://%s (https://%s.local, %u.%u.%u.%u)", hub_slug(), hub_slug(), ip[0], ip[1],
             ip[2], ip[3]);
    vTaskDelete(NULL);
}

/* ---------------------------------------------------------------- start */

esp_err_t web_start(void)
{
    ESP_RETURN_ON_FALSE(s_events == NULL, ESP_ERR_INVALID_STATE, TAG, "already running");
    s_events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(s_events != NULL, ESP_ERR_NO_MEM, TAG, "no memory");

    if (net_in_setup()) {
        return start_setup_server();
    }
    const esp_err_t err = start_redirect_server();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "redirect server: %s", esp_err_to_name(err)); /* HTTPS works without it */
    }
    ESP_RETURN_ON_FALSE(xTaskCreate(https_task, "https_start", HTTPS_TASK_STACK, NULL, 5, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

bool web_is_running(void)
{
    return s_events != NULL && (xEventGroupGetBits(s_events) & BIT_RUNNING) != 0;
}

bool web_wait_running(TickType_t timeout)
{
    if (s_events == NULL) {
        return false;
    }
    return (xEventGroupWaitBits(s_events, BIT_RUNNING, pdFALSE, pdTRUE, timeout) & BIT_RUNNING) != 0;
}
