/*
 * Shared helpers of web.c (servers, setup endpoints, redirect) and web_api.c (HTTPS API).
 * Error texts in the JSON are plain English, for display on the page.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "esp_http_server.h"

#define WEB_POST_HEADER "X-Outdoor-Light"
#define WEB_HTTP_401 "401 Unauthorized"
#define WEB_HTTP_403 "403 Forbidden"
#define WEB_HTTP_409 "409 Conflict"
#define WEB_HTTP_429 "429 Too Many Requests"

/* EMBED_TXTFILES adds a terminating NUL that is not part of the file, EMBED_FILES does not */
extern const char web_index_html_start[] asm("_binary_index_html_start");
extern const char web_index_html_end[] asm("_binary_index_html_end");
extern const char web_setup_html_start[] asm("_binary_setup_html_start");
extern const char web_setup_html_end[] asm("_binary_setup_html_end");
extern const char web_manifest_start[] asm("_binary_manifest_webmanifest_start");
extern const char web_manifest_end[] asm("_binary_manifest_webmanifest_end");
extern const char web_icon192_start[] asm("_binary_icon_192_png_start");
extern const char web_icon192_end[] asm("_binary_icon_192_png_end");
extern const char web_icon512_start[] asm("_binary_icon_512_png_start");
extern const char web_icon512_end[] asm("_binary_icon_512_png_end");
extern const char web_ui_js_start[] asm("_binary_ui_js_start"); /* app/ui.js, shared with the app */
extern const char web_ui_js_end[] asm("_binary_ui_js_end");

/** memset that the compiler must not drop. */
void web_wipe(void *p, size_t n);

/** Headers against framing, sniffing and referrer leaks (every response). */
void web_security_headers(httpd_req_t *req);

/** Send a cJSON object (deleted here) with the status line. */
esp_err_t web_send_json(httpd_req_t *req, const char *status, cJSON *root);
esp_err_t web_send_error(httpd_req_t *req, const char *status, const char *message);
esp_err_t web_send_ok(httpd_req_t *req, const char *status, const char *message);

/** Host header is an IP, the bare <slug> or <slug>.local (never <slug>.fritz.box or another suffix). */
bool web_host_allowed(httpd_req_t *req);

/** Sends 403 and returns false if the Host header is not allowed. */
bool web_check_host(httpd_req_t *req);

/** Header X-Outdoor-Light: 1 present (a cross-site form or fetch cannot send it without a preflight). */
bool web_post_header_ok(httpd_req_t *req);

/** Host check and custom header for a POST; sends 403 and returns false otherwise. */
bool web_post_allowed(httpd_req_t *req);

/**
 * Read the whole body into buf (NUL-terminated). Sends an error and returns -1 on failure.
 * The caller wipes buf if it may hold a password.
 */
int web_read_body(httpd_req_t *req, char *buf, size_t size);

/** Restart after delay_ms (lets the response go out first). */
void web_restart_later(uint32_t delay_ms);

/** Register the HTTPS API handlers (web_api.c). */
esp_err_t web_api_register(httpd_handle_t server);

/** Start the live state stream task (web_sse.c). Called by web_api_register(); repeated calls do nothing. */
esp_err_t web_sse_init(void);

/**
 * Take over an authorised GET /api/events as a Server-Sent Events stream. At most 2 streams; a third gets 503.
 * token is the session token: it is checked again before every send and the stream closes once it fails.
 */
esp_err_t web_sse_begin(httpd_req_t *req, const char *token);
