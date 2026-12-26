/*
 * Operations of the app, independent of the transport (Bluetooth and gateway links via olp_link.c; HTTPS with the same
 * sealed protocol later).
 *
 * ops_run() executes one op of the op table (lamp_cmd_ops.h) for a caller whose role the transport has already
 * established (session of a paired phone). It is stateless and may be called from any task (olp_worker, httpd);
 * the modules it uses lock themselves. The transport owns the request tree and wipes it (ops_delete_wiped()), sends
 * the reply and only then acts on ctx->restart_after_reply (ops_restart_later()).
 *
 * Ops here: schema.get, state.get, state.set, settings.schema, wifi.*, auth.set_admin, device.get, name.set,
 * auth.user_get, auth.set_user, auth.clear_user, phones.get, phones.forget_all, matrix.test, diag.get, diag.log,
 * reset.accounts. Pairing, session start, hello, auth.elevate and auth.drop stay with the transport (they need its
 * session).
 *
 * Settings events: ops_notify(ids) tells every listener which info items of the settings description changed
 * (OPS_EV_*); olp_worker (Bluetooth, gateway links) and the web page's event stream send them on. Nothing here logs op
 * arguments, passwords or message contents.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_system.h"
#include "lamp_cmd_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Largest message of a transport (Bluetooth: 4096 bytes including the sealed envelope). Replies stay below it. */
#define OPS_MSG_MAX 4096

/* Settings event ids (bit mask): the info item ids of settings_schema.json that changed. */
#define OPS_EV_WIFI (1u << 0)    /**< "wifi" */
#define OPS_EV_PHONES (1u << 1)  /**< "phones" */
#define OPS_EV_USER_PW (1u << 2) /**< "user_pw" */
#define OPS_EV_ALL (OPS_EV_WIFI | OPS_EV_PHONES | OPS_EV_USER_PW)

/** Where a request came from (only used in log lines). */
typedef enum {
    OPS_VIA_BLE,
    OPS_VIA_HTTPS,
    OPS_VIA_LAN, /**< a gateway link (lan.h) */
} ops_transport_t;

/** Per-request context: set by the transport, read and updated by ops_run(). */
typedef struct {
    ops_transport_t transport; /**< in: for the log */
    cmd_role_t role;           /**< in: role of the caller's session (CMD_ROLE_NONE: refused) */
    bool restart_after_reply;  /**< out: call ops_restart_later() once the reply was sent */
} ops_ctx_t;

/** Why an op failed: a code for the app and a text for the user. */
typedef struct {
    const char *code;    /**< "bad_request", "busy", "no_admin", ... (static) */
    const char *message; /**< plain-language text for the user (static) */
} ops_error_t;

/** Restart timer and Wi-Fi listener. Call once in app_main() before olp_link_start(), ble_start() and web_start(). */
esp_err_t ops_init(void);

/**
 * Run one op.
 * @param name  op name (must be in the op table; the caller's role is checked again here)
 * @param args  the request's args object (may be NULL); not changed, not freed
 * @param ctx   in: transport and role; out: flags
 * @param data  out: reply data on success (may be NULL: no data); the caller sends and frees it
 * @param err   out: code and message on failure
 * @return true on success
 */
bool ops_run(const char *name, const cJSON *args, ops_ctx_t *ctx, cJSON **data, ops_error_t *err);

/** Overwrite every string in the tree (a request may hold a password), then free it. NULL is ignored. */
void ops_delete_wiped(cJSON *root);

/** The running image still waits for its confirmation by HTTPS (app_main.c): nothing may restart or cut Wi-Fi. */
bool ops_update_unconfirmed(void);

/** Restart in about a second (the shutdown handlers save the light). From then on ops_restart_pending() is true. */
void ops_restart_later(void);

/** True once a restart was asked for: transports answer "busy" to everything until it happens. */
bool ops_restart_pending(void);

/** Settings event listener: ids is a mask of OPS_EV_*. Runs in the notifier's task, must only mark and wake. */
typedef void (*ops_listener_t)(uint32_t ids);

/** Register a listener (at most 4). @return ESP_ERR_NO_MEM if full */
esp_err_t ops_add_listener(ops_listener_t cb);

/** Tell every listener that the info items in ids changed (any task, never blocks). */
void ops_notify(uint32_t ids);

/** New JSON array of the id names in the mask (["wifi","phones",...]), NULL without memory. */
cJSON *ops_event_ids_json(uint32_t ids);

/** Text for esp_reset_reason() ("power-on", "crash (panic)", ...). */
const char *ops_reset_reason_name(esp_reset_reason_t reason);

#ifdef __cplusplus
}
#endif
