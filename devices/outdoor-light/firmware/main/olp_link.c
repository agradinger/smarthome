#include "olp_link.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "auth.h"
#include "ble.h"
#include "cmd.h"
#include "hub.h"
#include "lamp_cmd_ops.h"
#include "lamp_crypto.h"
#include "lamp_olp1.h"
#include "lamp_pair_kdf.h"
#include "lamp_phone.h"
#include "lan.h"
#include "light.h"
#include "ops.h"
#include "pair.h"
#include "phones.h"

#define PROTO_VERSION 1
#define DEVICE_MODEL "outdoor-light"
#define LINKS 2                  /* OLP_LINK_BLE, OLP_LINK_LAN */
#define SESSIONS_MAX (LINKS * OLP_LINK_PEERS_MAX)
#define BLE_QUEUED_MAX 6         /* Bluetooth messages waiting, all connections together (as before the gateway) */
#define LAN_QUEUED_MAX 2         /* messages waiting per gateway link */
#define QUEUE_DEPTH (BLE_QUEUED_MAX + LAN_LINKS_MAX * LAN_QUEUED_MAX + 1) /* plus at most one wake item */
#define EVENT_MIN_MS 100         /* state events at most every 100 ms */
#define IDLE_WAIT_MS 1000        /* housekeeping (pairing timeout, disconnects) at least every second */
#define JSON_DEPTH_MAX 8         /* deepest accepted request nesting */
#define B64_MAX 96               /* base64url of a 65-byte key: 87 characters */
#define WORKER_STACK 8192
#define WORKER_PRIO 3

_Static_assert(CONFIG_BT_NIMBLE_MAX_CONNECTIONS <= OLP_LINK_PEERS_MAX, "a peer slot per Bluetooth connection");
_Static_assert(LAN_LINKS_MAX <= OLP_LINK_PEERS_MAX, "a peer slot per gateway link");

static const char *TAG = "olp";

/* One peer of a link. Guarded by s_mux (the NimBLE host task and the lan task call in). */
typedef struct {
    bool used;
    bool busy_pending;  /* a message was dropped because the queue was full: answer "busy" */
    bool authenticated; /* its session's phone proved its key (a sealed request passed tag and counter) */
    uint16_t conn;
    uint32_t gen;
} peer_t;

/* A complete message for olp_worker. data is heap memory, freed by the worker. data NULL: wake item. */
typedef struct {
    uint8_t link;
    uint16_t conn;
    uint32_t gen;
    uint16_t len;
    uint8_t *data;
} olp_msg_t;

static peer_t s_peers[LINKS][OLP_LINK_PEERS_MAX];
/* Queue places in use, guarded by s_mux. Counted per Bluetooth link / per gateway link slot, never per generation and
 * never reset when a peer leaves: its messages stay in the queue until the worker takes them, so Bluetooth always
 * keeps its BLE_QUEUED_MAX places whatever gateway peers do. */
static unsigned s_ble_queued;
static unsigned s_lan_queued[OLP_LINK_PEERS_MAX];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_queue;
static atomic_bool s_wake_pending; /* a wake item is in the queue */
static atomic_bool s_state_dirty;  /* the light changed: send a state event */
static atomic_uint s_settings_ids; /* settings that changed (OPS_EV_*): send a settings event */

/* Log prefix of a peer: Bluetooth keeps its old log lines. */
static const char *link_name(olp_link_t link)
{
    return link == OLP_LINK_LAN ? "gateway link" : "connection";
}

/* ---------------------------------------------------------------- peers */

/* Caller holds s_mux. */
static peer_t *peer_find_locked(olp_link_t link, uint16_t conn, uint32_t gen)
{
    if ((unsigned)link >= LINKS) {
        return NULL;
    }
    for (int i = 0; i < OLP_LINK_PEERS_MAX; i++) {
        peer_t *p = &s_peers[link][i];
        if (p->used && p->conn == conn && p->gen == gen) {
            return p;
        }
    }
    return NULL;
}

/* True if the peer (link, conn, gen) still exists. */
static bool peer_alive(olp_link_t link, uint16_t conn, uint32_t gen)
{
    taskENTER_CRITICAL(&s_mux);
    const bool alive = peer_find_locked(link, conn, gen) != NULL;
    taskEXIT_CRITICAL(&s_mux);
    return alive;
}

/* Let olp_worker run its housekeeping soon (any task, never blocks). At most one wake item is queued. */
static void wake_worker(void)
{
    if (s_queue == NULL || atomic_exchange(&s_wake_pending, true)) {
        return;
    }
    const olp_msg_t wake = { 0 };
    if (xQueueSend(s_queue, &wake, 0) != pdTRUE) {
        atomic_store(&s_wake_pending, false); /* queue full: the worker runs anyway */
    }
}

esp_err_t olp_link_peer_open(olp_link_t link, uint16_t conn, uint32_t gen)
{
    if (s_queue == NULL || (unsigned)link >= LINKS) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < OLP_LINK_PEERS_MAX; i++) {
        peer_t *p = &s_peers[link][i];
        if (!p->used) {
            *p = (peer_t){ .used = true, .conn = conn, .gen = gen };
            err = ESP_OK;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return err;
}

void olp_link_peer_close(olp_link_t link, uint16_t conn, uint32_t gen)
{
    taskENTER_CRITICAL(&s_mux);
    peer_t *p = peer_find_locked(link, conn, gen);
    if (p != NULL) {
        *p = (peer_t){ 0 }; /* its queued messages are dropped by the worker (peer gone) */
    }
    taskEXIT_CRITICAL(&s_mux);
    wake_worker(); /* ends the session and a pairing run of this peer */
}

bool olp_link_authenticated(olp_link_t link, uint16_t conn, uint32_t gen)
{
    taskENTER_CRITICAL(&s_mux);
    const peer_t *p = peer_find_locked(link, conn, gen);
    const bool ok = p != NULL && p->authenticated;
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

static void peer_set_authenticated(olp_link_t link, uint16_t conn, uint32_t gen, bool ok)
{
    taskENTER_CRITICAL(&s_mux);
    peer_t *p = peer_find_locked(link, conn, gen);
    if (p != NULL) {
        p->authenticated = ok;
    }
    taskEXIT_CRITICAL(&s_mux);
}

/* Caller holds s_mux. The queue counter of the link (Bluetooth: all connections; gateway: the slot), NULL if none. */
static unsigned *queue_count_locked(olp_link_t link, uint16_t conn)
{
    if (link == OLP_LINK_BLE) {
        return &s_ble_queued;
    }
    return conn < OLP_LINK_PEERS_MAX ? &s_lan_queued[conn] : NULL;
}

/* A message left the queue (taken by the worker, or it never got in): whatever peer generation it belonged to. */
static void queue_release(olp_link_t link, uint16_t conn)
{
    taskENTER_CRITICAL(&s_mux);
    unsigned *n = queue_count_locked(link, conn);
    if (n != NULL && *n > 0) {
        (*n)--;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void olp_link_submit(olp_link_t link, uint16_t conn, uint32_t gen, const uint8_t *msg, size_t len)
{
    if (s_queue == NULL || msg == NULL || len == 0 || len > OPS_MSG_MAX) {
        return;
    }
    taskENTER_CRITICAL(&s_mux);
    peer_t *p = peer_find_locked(link, conn, gen);
    const bool known = p != NULL;
    unsigned *n = known ? queue_count_locked(link, conn) : NULL;
    const bool room = n != NULL && *n < (link == OLP_LINK_BLE ? BLE_QUEUED_MAX : LAN_QUEUED_MAX);
    if (room) {
        (*n)++;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!known) {
        return; /* the peer is gone */
    }
    if (room) {
        olp_msg_t item = { .link = (uint8_t)link, .conn = conn, .gen = gen, .len = (uint16_t)len, .data = NULL };
        item.data = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (item.data != NULL) {
            memcpy(item.data, msg, len);
            if (xQueueSend(s_queue, &item, 0) == pdTRUE) {
                return;
            }
            heap_caps_free(item.data);
        }
        queue_release(link, conn);
    }
    /* queue full (or no memory): drop, olp_worker answers "busy" when it gets to it. Logged once per busy reply,
     * not per dropped message (a peer can send hundreds of tiny messages per TCP segment). */
    bool first = false;
    taskENTER_CRITICAL(&s_mux);
    p = peer_find_locked(link, conn, gen);
    if (p != NULL) {
        first = !p->busy_pending;
        p->busy_pending = true;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (first) {
        ESP_LOGW(TAG, "%s %u: message dropped, worker busy", link_name(link), conn);
    }
    wake_worker();
}

/* ---------------------------------------------------------------- olp_worker: sessions */

/* A paired phone's session on one peer. olp_worker only. Keys are wiped when it ends. */
typedef struct {
    bool used;
    olp_link_t link;
    uint16_t conn;
    uint32_t gen;
    uint8_t phone_id[PHONE_ID_LEN];
    cmd_role_t role;
    uint8_t k_p2d[OLP1_KEY_LEN];
    uint8_t k_d2p[OLP1_KEY_LEN];
    cmd_counter_t rx; /* counters of the phone, checked after the tag */
    uint64_t tx;      /* next counter of the light, starts at 1 */
} session_t;

static session_t s_sess[SESSIONS_MAX];

/* One request being answered. sess is set for a sealed request: the answer is sealed as well. */
typedef struct {
    olp_link_t link;
    uint16_t conn;
    uint32_t gen;
    double id;
    session_t *sess;
} req_t;

static cmd_role_t role_of(uint8_t phone_role)
{
    return phone_role == PHONE_ROLE_ADMIN ? CMD_ROLE_ADMIN : CMD_ROLE_USER;
}

static session_t *session_find(olp_link_t link, uint16_t conn, uint32_t gen)
{
    for (int i = 0; i < SESSIONS_MAX; i++) {
        if (s_sess[i].used && s_sess[i].link == link && s_sess[i].conn == conn && s_sess[i].gen == gen) {
            return &s_sess[i];
        }
    }
    return NULL;
}

static void session_end(session_t *s, const char *why)
{
    if (s == NULL || !s->used) {
        return;
    }
    const olp_link_t link = s->link;
    const uint16_t conn = s->conn;
    const uint32_t gen = s->gen;
    crypto_wipe(s, sizeof(*s)); /* used becomes false */
    peer_set_authenticated(link, conn, gen, false); /* a gateway link without a session closes after LAN_IDLE_MS */
    ESP_LOGI(TAG, "%s %u: session ended (%s)", link_name(link), conn, why);
}

/* End sessions and the pairing run of peers that are gone. */
static void reconcile(void)
{
    for (int i = 0; i < SESSIONS_MAX; i++) {
        if (s_sess[i].used && !peer_alive(s_sess[i].link, s_sess[i].conn, s_sess[i].gen)) {
            session_end(&s_sess[i], "disconnected");
        }
    }
    uint16_t pc = 0;
    uint32_t pg = 0;
    /* pairing runs only over Bluetooth */
    if (pair_run_tick(&pc, &pg) && !peer_alive(OLP_LINK_BLE, pc, pg)) {
        pair_run_cancel(pc, pg, "disconnected");
    }
}

/* ---------------------------------------------------------------- olp_worker: sending */

/* Hand a message to the peer's transport if the peer still exists. */
static void link_send(olp_link_t link, uint16_t conn, uint32_t gen, const uint8_t *msg, size_t len)
{
    if (!peer_alive(link, conn, gen)) {
        return;
    }
    switch (link) {
    case OLP_LINK_BLE:
        (void)ble_send(conn, gen, msg, len);
        break;
    case OLP_LINK_LAN:
        (void)lan_send(conn, gen, msg, len);
        break;
    }
}

/* JSON text of obj (deleted here), NULL without memory or if too long for a message. */
static char *print_json(cJSON *obj, size_t *len)
{
    char *json = obj != NULL ? cJSON_PrintUnformatted(obj) : NULL;
    cJSON_Delete(obj);
    if (json == NULL) {
        ESP_LOGE(TAG, "reply: out of memory");
        return NULL;
    }
    *len = strlen(json);
    if (*len + OLP1_HDR_LEN + OLP1_TAG_LEN > OPS_MSG_MAX) {
        ESP_LOGE(TAG, "reply too long: %u bytes", (unsigned)*len);
        cJSON_free(json);
        return NULL;
    }
    return json;
}

/* Send a JSON object as a plain message ([0x01][JSON]). Takes ownership of obj. */
static void send_plain(olp_link_t link, uint16_t conn, uint32_t gen, cJSON *obj)
{
    size_t jlen = 0;
    char *json = print_json(obj, &jlen);
    if (json == NULL) {
        return;
    }
    uint8_t *msg = heap_caps_malloc(jlen + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (msg == NULL) {
        cJSON_free(json);
        ESP_LOGE(TAG, "reply: out of memory");
        return;
    }
    msg[0] = OLP1_KIND_PLAIN;
    memcpy(msg + 1, json, jlen);
    cJSON_free(json);
    link_send(link, conn, gen, msg, jlen + 1);
    heap_caps_free(msg);
}

/* Send a JSON object sealed with the session's d2p key ([0x02][ctr][ct||tag]). Takes ownership of obj. */
static void send_sealed(session_t *s, cJSON *obj)
{
    size_t jlen = 0;
    char *json = print_json(obj, &jlen);
    if (json == NULL) {
        return;
    }
    const size_t size = OLP1_HDR_LEN + jlen + OLP1_TAG_LEN;
    uint8_t *msg = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t len = 0;
    esp_err_t err = msg != NULL ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = olp1_seal(s->k_d2p, s->tx, (const uint8_t *)json, jlen, msg, size, &len);
    }
    crypto_wipe(json, jlen);
    cJSON_free(json);
    if (err == ESP_OK) {
        s->tx++; /* never reuse a counter, even if sending fails */
        link_send(s->link, s->conn, s->gen, msg, len);
    } else {
        ESP_LOGE(TAG, "%s %u: sealing failed: %s", link_name(s->link), s->conn, esp_err_to_name(err));
    }
    heap_caps_free(msg);
}

/* Send in the request's way: sealed in its session, else plain. Takes ownership of obj. */
static void send_reply(const req_t *r, cJSON *obj)
{
    if (r->sess != NULL) {
        if (r->sess->used) {
            send_sealed(r->sess, obj);
        } else {
            cJSON_Delete(obj); /* the session ended meanwhile: nothing to seal with */
        }
        return;
    }
    send_plain(r->link, r->conn, r->gen, obj);
}

/* {"id":..,"ok":true,"data":data}; takes ownership of data (NULL: no data). */
static void reply_ok(const req_t *r, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();
    if (o == NULL) {
        cJSON_Delete(data);
        ESP_LOGE(TAG, "reply: out of memory");
        return;
    }
    cJSON_AddNumberToObject(o, "id", r->id);
    cJSON_AddTrueToObject(o, "ok");
    if (data != NULL) {
        cJSON_AddItemToObject(o, "data", data);
    }
    send_reply(r, o);
}

/* {"id":..,"ok":false,"error":{"code","message"[,"retry_after"]}}; r NULL: plain without id to (link, conn, gen)
 * (dropped message). */
static void reply_error(const req_t *r, olp_link_t link, uint16_t conn, uint32_t gen, const char *code,
                        const char *message, int64_t retry_after)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *e = cJSON_CreateObject();
    if (o == NULL || e == NULL) {
        cJSON_Delete(o);
        cJSON_Delete(e);
        ESP_LOGE(TAG, "reply: out of memory");
        return;
    }
    if (r != NULL) {
        cJSON_AddNumberToObject(o, "id", r->id);
    }
    cJSON_AddFalseToObject(o, "ok");
    cJSON_AddStringToObject(e, "code", code);
    cJSON_AddStringToObject(e, "message", message);
    if (retry_after >= 0) {
        cJSON_AddNumberToObject(e, "retry_after", (double)retry_after);
    }
    cJSON_AddItemToObject(o, "error", e);
    if (r != NULL) {
        send_reply(r, o);
    } else {
        send_plain(link, conn, gen, o);
    }
}

static void reply_err(const req_t *r, const char *code, const char *message)
{
    reply_error(r, r->link, r->conn, r->gen, code, message, -1);
}

static void reply_pair_err(const req_t *r, pair_err_t e)
{
    reply_err(r, pair_err_code(e), pair_err_message(e));
}

/* ---------------------------------------------------------------- olp_worker: arguments */

/* base64url argument of exactly n bytes. */
static bool arg_bytes(const cJSON *args, const char *key, uint8_t *out, size_t n)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(args, key);
    size_t got = 0;
    return cJSON_IsString(v) && v->valuestring != NULL &&
           auth_b64url_decode(v->valuestring, strlen(v->valuestring), out, n, &got) && got == n;
}

/* Add n bytes as base64url. */
static void add_b64(cJSON *o, const char *key, const uint8_t *in, size_t n)
{
    char buf[B64_MAX];
    if (auth_b64url_encode(in, n, buf, sizeof(buf)) > 0) {
        cJSON_AddStringToObject(o, key, buf);
    }
}

/* Phone id argument: 16 hex digits. */
static bool arg_phone_id(const cJSON *args, const char *key, uint8_t id[PHONE_ID_LEN])
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(args, key);
    return cJSON_IsString(v) && v->valuestring != NULL && strlen(v->valuestring) == OLP1_PHONE_ID_HEX_LEN &&
           olp1_unhex(v->valuestring, id, PHONE_ID_LEN);
}

/* ---------------------------------------------------------------- olp_worker: operations */

static void op_hello(req_t *r, cJSON *args)
{
    (void)args;
    cJSON *data = cJSON_CreateObject();
    cJSON *dev = cJSON_AddObjectToObject(data, "dev");
    cJSON *pairing = cJSON_AddObjectToObject(data, "pairing");
    cJSON *ops = cJSON_AddArrayToObject(data, "ops");
    if (data == NULL || dev == NULL || pairing == NULL || ops == NULL) {
        cJSON_Delete(data);
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    cJSON_AddNumberToObject(data, "proto", PROTO_VERSION);
    if (r->link == OLP_LINK_BLE) {
        cJSON_AddNumberToObject(data, "mtu", ble_conn_mtu(r->conn)); /* a gateway has its own packet size */
    }
    cJSON_AddStringToObject(dev, "id", hub_id());
    cJSON_AddStringToObject(dev, "name", hub_name());
    cJSON_AddStringToObject(dev, "model", DEVICE_MODEL);
    cJSON_AddStringToObject(dev, "fw", esp_app_get_description()->version);
    bool open = false;
    uint8_t runs_left = 0;
    pair_status(&open, &runs_left);
    cJSON_AddBoolToObject(pairing, "open", open);
    cJSON_AddNumberToObject(pairing, "runs_left", runs_left);
    cJSON_AddNumberToObject(pairing, "window_min", CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN);
    for (size_t i = 0; i < cmd_op_count(); i++) {
        cJSON_AddItemToArray(ops, cJSON_CreateString(cmd_op_at(i)->name));
    }
    reply_ok(r, data);
}

static void op_session_start(req_t *r, cJSON *args)
{
    uint8_t id[PHONE_ID_LEN];
    uint8_t n_p[OLP1_NONCE_LEN];
    if (!arg_phone_id(args, "phone_id", id) || !arg_bytes(args, "n_p", n_p, sizeof(n_p))) {
        reply_err(r, "bad_request", "phone_id (16 hex digits) and n_p (16 bytes) expected");
        return;
    }
    phone_rec_t rec;
    if (!phones_get(id, &rec)) {
        ESP_LOGW(TAG, "%s %u: session.start of an unknown phone", link_name(r->link), r->conn);
        reply_err(r, "auth_required", "This light does not know this phone. Pair it again");
        return;
    }
    session_t fresh;
    memset(&fresh, 0, sizeof(fresh));
    uint8_t n_d[OLP1_NONCE_LEN];
    esp_err_t err = crypto_random(n_d, sizeof(n_d));
    if (err == ESP_OK) {
        err = olp1_session_keys(rec.key, n_p, n_d, fresh.k_p2d, fresh.k_d2p);
    }
    const uint8_t phone_role = rec.role;
    crypto_wipe(&rec, sizeof(rec));
    if (err != ESP_OK) {
        crypto_wipe(&fresh, sizeof(fresh));
        ESP_LOGE(TAG, "session keys: %s", esp_err_to_name(err));
        reply_err(r, "internal", "Internal error, please try again");
        return;
    }
    cJSON *data = cJSON_CreateObject();
    add_b64(data, "n_d", n_d, sizeof(n_d));
    reply_ok(r, data); /* answered in the request's way, before the new keys apply */

    session_t *slot = session_find(r->link, r->conn, r->gen);
    for (int i = 0; slot == NULL && i < SESSIONS_MAX; i++) {
        if (!s_sess[i].used) {
            slot = &s_sess[i];
        }
    }
    if (slot == NULL) {
        crypto_wipe(&fresh, sizeof(fresh));
        ESP_LOGE(TAG, "%s %u: no session slot", link_name(r->link), r->conn);
        return;
    }
    fresh.used = true;
    fresh.link = r->link;
    fresh.conn = r->conn;
    fresh.gen = r->gen;
    memcpy(fresh.phone_id, id, sizeof(id));
    fresh.role = role_of(phone_role);
    cmd_counter_reset(&fresh.rx);
    fresh.tx = 1;
    *slot = fresh; /* a running session of this peer is replaced */
    crypto_wipe(&fresh, sizeof(fresh));
    if (r->sess == slot) {
        r->sess = NULL; /* the request's session is gone; nothing more is sent for it */
    }
    /* new keys: the peer counts as authenticated only after its first sealed request (proves K_phone) */
    peer_set_authenticated(r->link, r->conn, r->gen, false);
    ESP_LOGI(TAG, "%s %u: session started (%s)", link_name(r->link), r->conn,
             phone_role == PHONE_ROLE_ADMIN ? "admin" : "user");
}

/* The pair.* handlers below run for Bluetooth only (handle_request answers "ble_only" otherwise): r->conn is a
 * NimBLE connection handle. */

static void op_pair_start(req_t *r, cJSON *args)
{
    uint8_t pk_p[OLP1_PK_LEN];
    if (!arg_bytes(args, "pk_p", pk_p, sizeof(pk_p))) {
        reply_err(r, "bad_request", "pk_p (65 bytes) expected");
        return;
    }
    const bool near = ble_phone_near(r->conn, "pair.start");
    uint8_t pk_d[OLP1_PK_LEN];
    uint8_t c[OLP1_HASH_LEN];
    const pair_err_t e = pair_run_start(r->conn, r->gen, near, pk_p, pk_d, c);
    if (e != PAIR_OK) {
        ESP_LOGI(TAG, "connection %u: pair.start refused: %s", r->conn, pair_err_code(e));
        reply_pair_err(r, e);
        return;
    }
    cJSON *data = cJSON_CreateObject();
    add_b64(data, "pk_d", pk_d, sizeof(pk_d));
    add_b64(data, "c", c, sizeof(c));
    reply_ok(r, data);
}

static void op_pair_nonce(req_t *r, cJSON *args)
{
    uint8_t n_p[OLP1_NONCE_LEN];
    if (!arg_bytes(args, "n_p", n_p, sizeof(n_p))) {
        pair_run_cancel(r->conn, r->gen, "bad request");
        reply_err(r, "bad_request", "n_p (16 bytes) expected");
        return;
    }
    uint8_t n_d[OLP1_NONCE_LEN];
    const pair_err_t e = pair_run_nonce(r->conn, r->gen, n_p, n_d);
    if (e != PAIR_OK) {
        reply_pair_err(r, e);
        return;
    }
    cJSON *data = cJSON_CreateObject();
    add_b64(data, "n_d", n_d, sizeof(n_d));
    reply_ok(r, data);
}

static void op_pair_confirm(req_t *r, cJSON *args)
{
    uint8_t mac_p[OLP1_HASH_LEN];
    if (!arg_bytes(args, "mac_p", mac_p, sizeof(mac_p))) {
        pair_run_cancel(r->conn, r->gen, "bad request");
        reply_err(r, "bad_request", "mac_p (32 bytes) expected");
        return;
    }
    const bool near = ble_phone_near(r->conn, "pair.confirm");
    uint8_t id[OLP1_PHONE_ID_LEN];
    uint8_t role = 0;
    uint8_t mac_l[OLP1_HASH_LEN];
    const pair_err_t e = pair_run_confirm(r->conn, r->gen, near, mac_p, id, &role, mac_l);
    if (e != PAIR_OK) {
        ESP_LOGW(TAG, "connection %u: pair.confirm refused: %s", r->conn, pair_err_code(e));
        reply_pair_err(r, e);
        return;
    }
    char hex[OLP1_PHONE_ID_HEX_LEN + 1];
    olp1_hex(id, sizeof(id), hex);
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "phone_id", hex);
    cJSON_AddStringToObject(data, "role", role == PHONE_ROLE_ADMIN ? "admin" : "user");
    add_b64(data, "mac_l", mac_l, sizeof(mac_l));
    reply_ok(r, data);
    ESP_LOGI(TAG, "connection %u: phone %s paired as %s", r->conn, hex, role == PHONE_ROLE_ADMIN ? "admin" : "user");
    ops_notify(OPS_EV_PHONES);
}

static void op_pair_cancel(req_t *r, cJSON *args)
{
    (void)args;
    pair_run_cancel(r->conn, r->gen, "cancelled");
    reply_ok(r, NULL);
}

static void op_pair_open(req_t *r, cJSON *args)
{
    (void)args;
    pair_open_window();
    ops_notify(OPS_EV_PHONES);
    bool open = false;
    uint8_t runs_left = 0;
    pair_status(&open, &runs_left);
    char msg[96];
    snprintf(msg, sizeof(msg), "Pairing is open for %d minutes (%u tries). Pair the new phone now, close to the light.",
             CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN, (unsigned)runs_left);
    cJSON *data = cJSON_CreateObject();
    cJSON_AddBoolToObject(data, "open", open);
    cJSON_AddNumberToObject(data, "runs_left", runs_left);
    cJSON_AddNumberToObject(data, "window_min", CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN);
    cJSON_AddStringToObject(data, "message", msg);
    reply_ok(r, data);
}

static cJSON *role_data(const char *role)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "role", role);
    return data;
}

/* {password}: the admin password makes this phone an admin phone (saved). Counts toward the login lockout. */
static void op_auth_elevate(req_t *r, cJSON *args)
{
    session_t *s = r->sess; /* sealed op: set by the op table check */
    if (s == NULL) {
        reply_err(r, "auth_required", "A paired session is required");
        return;
    }
    const cJSON *pw = cJSON_GetObjectItemCaseSensitive(args, "password");
    const char *password = cJSON_IsString(pw) ? pw->valuestring : NULL;
    if (s->role == CMD_ROLE_ADMIN) {
        reply_ok(r, role_data("admin"));
        return;
    }
    uint32_t retry_s = 0;
    const auth_result_t res = auth_verify_admin_password(password, &retry_s);
    char msg[80];
    switch (res) {
    case AUTH_OK:
        if (phones_set_role(s->phone_id, PHONE_ROLE_ADMIN) != ESP_OK) {
            reply_err(r, "internal", "Saving failed. Please try again");
            return;
        }
        s->role = CMD_ROLE_ADMIN;
        ESP_LOGI(TAG, "%s %u: phone is admin now", link_name(r->link), r->conn);
        ops_notify(OPS_EV_PHONES);
        reply_ok(r, role_data("admin"));
        return;
    case AUTH_ERR_INVALID:
        reply_err(r, "bad_request", "The password needs 1 to 128 characters");
        return;
    case AUTH_ERR_WRONG:
        reply_err(r, "wrong_password", "The password is wrong");
        return;
    case AUTH_ERR_LOCKED:
        snprintf(msg, sizeof(msg), "Too many failed attempts. Please try again in %" PRIu32 " s", retry_s);
        reply_error(r, r->link, r->conn, r->gen, "locked", msg, retry_s);
        return;
    case AUTH_ERR_NO_ADMIN:
        reply_err(r, "no_admin",
                  "This light has no admin password yet. An admin phone can set one under Settings → Admin password, "
                  "or it can be set on the light's web page");
        return;
    default:
        reply_err(r, "internal", "Internal error, please try again");
        return;
    }
}

/* {}: "Sign out as admin". This phone becomes a user phone (saved); its session is a user session from the next
 * request on. Refused while no admin password is set and this is the only admin phone. */
static void op_auth_drop(req_t *r, cJSON *args)
{
    (void)args;
    session_t *s = r->sess; /* sealed admin op: set by the op table check */
    if (s == NULL) {
        reply_err(r, "auth_required", "A paired session is required");
        return;
    }
    /* only a valid admin password counts: a damaged one (auth_has_admin() true) could not be used to become admin
     * again, so the last admin phone must stay */
    switch (phones_drop_admin(s->phone_id, auth_setup_state() == AUTH_SETUP_DONE)) {
    case PHONE_OK: {
        s->role = CMD_ROLE_USER;
        ESP_LOGI(TAG, "%s %u: phone is a user phone now", link_name(r->link), r->conn);
        ops_notify(OPS_EV_PHONES);
        cJSON *data = role_data("user");
        cJSON_AddStringToObject(data, "message",
                                "This phone is a user phone now. You can become admin again with the admin password.");
        reply_ok(r, data);
        return;
    }
    case PHONE_ERR_LAST_ADMIN:
        reply_err(r, "last_admin", "Set an admin password first, so you can become admin again.");
        return;
    case PHONE_ERR_NOT_FOUND:
        reply_err(r, "auth_required", "This light no longer knows this phone. Pair it again");
        return;
    default:
        reply_err(r, "internal", "Saving failed. Please try again");
        return;
    }
}

typedef void (*op_fn_t)(req_t *r, cJSON *args);

static const struct {
    const char *name;
    op_fn_t fn;
    bool ble_only; /* needs the phone next to the light (RSSI): never over a gateway link */
} s_handlers[] = {
    { "hello", op_hello, false },
    { "session.start", op_session_start, false },
    { "pair.start", op_pair_start, true },
    { "pair.nonce", op_pair_nonce, true },
    { "pair.confirm", op_pair_confirm, true },
    { "pair.cancel", op_pair_cancel, true },
    { "auth.elevate", op_auth_elevate, false },
    { "auth.drop", op_auth_drop, false },
    { "pair.open", op_pair_open, false },
};

/* Parse a request; NULL if it nests deeper than JSON_DEPTH_MAX (cJSON recurses per level). */
static cJSON *parse_request(const char *text, size_t len, olp_link_t link, uint16_t conn)
{
    if (!cmd_json_depth_ok(text, len, JSON_DEPTH_MAX)) {
        ESP_LOGW(TAG, "%s %u: request nested too deep, dropped", link_name(link), conn);
        return NULL;
    }
    return cJSON_ParseWithLength(text, len);
}

/* Answer one parsed request. r->sess is set for a sealed request. */
static void handle_request(req_t *r, cJSON *req)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(req, "id");
    const cJSON *op = cJSON_GetObjectItemCaseSensitive(req, "op");
    if (!cJSON_IsObject(req) || !cJSON_IsNumber(id)) {
        ESP_LOGW(TAG, "%s %u: invalid request", link_name(r->link), r->conn); /* no id to answer to */
        return;
    }
    r->id = id->valuedouble;
    cJSON *args = cJSON_GetObjectItemCaseSensitive(req, "args");
    if (args != NULL && !cJSON_IsObject(args)) {
        reply_err(r, "bad_request", "args must be an object");
        return;
    }
    const char *name = cJSON_IsString(op) ? op->valuestring : NULL;
    const cmd_op_check_t check = cmd_op_check(name, r->sess != NULL, r->sess != NULL ? r->sess->role : CMD_ROLE_NONE,
                                              NULL);
    if (check != CMD_OP_OK) {
        reply_err(r, cmd_op_error(check),
                  check == CMD_OP_AUTH_REQUIRED ? "A paired session is required"
                  : check == CMD_OP_FORBIDDEN   ? "Only an admin phone may do that"
                                                : "Unknown operation");
        return;
    }
    if (ops_restart_pending()) {
        reply_err(r, "busy", "The light is restarting. Please wait a moment");
        return;
    }
    for (size_t i = 0; i < sizeof(s_handlers) / sizeof(s_handlers[0]); i++) {
        if (strcmp(s_handlers[i].name, name) == 0) {
            if (s_handlers[i].ble_only && r->link != OLP_LINK_BLE) {
                reply_err(r, "ble_only", "Pairing works only over Bluetooth, next to the light");
                return;
            }
            s_handlers[i].fn(r, args);
            return;
        }
    }
    /* every other op is transport-neutral (ops.c): only sealed ops are left, so r->sess is set */
    ops_ctx_t ctx = {
        .transport = r->link == OLP_LINK_LAN ? OPS_VIA_LAN : OPS_VIA_BLE,
        .role = r->sess != NULL ? r->sess->role : CMD_ROLE_NONE,
    };
    cJSON *data = NULL;
    ops_error_t e;
    if (ops_run(name, args, &ctx, &data, &e)) {
        reply_ok(r, data);
    } else {
        reply_err(r, e.code, e.message);
    }
    if (ctx.restart_after_reply) {
        ops_restart_later(); /* the reply is sent (or the peer is gone) */
    }
}

static void handle_plain(const olp_msg_t *m)
{
    const olp_link_t link = (olp_link_t)m->link;
    cJSON *req = parse_request((const char *)m->data + 1, m->len - 1u, link, m->conn);
    req_t r = { .link = link, .conn = m->conn, .gen = m->gen, .id = 0, .sess = NULL };
    handle_request(&r, req);
    ops_delete_wiped(req);
}

/* Tag first, then the counter, then the phone (it may have been forgotten), then the op. */
static void handle_sealed(const olp_msg_t *m)
{
    const olp_link_t link = (olp_link_t)m->link;
    session_t *s = session_find(link, m->conn, m->gen);
    if (s == NULL) {
        ESP_LOGW(TAG, "%s %u: sealed message without a session, dropped", link_name(link), m->conn);
        return;
    }
    if (m->len < OLP1_HDR_LEN + OLP1_TAG_LEN) {
        ESP_LOGW(TAG, "%s %u: sealed message too short, dropped", link_name(link), m->conn);
        return;
    }
    const size_t pt_size = m->len - OLP1_HDR_LEN - OLP1_TAG_LEN + 1u; /* +1: never 0, room for nothing else */
    uint8_t *pt = heap_caps_malloc(pt_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pt == NULL) {
        ESP_LOGE(TAG, "%s %u: out of memory", link_name(link), m->conn);
        return;
    }
    uint64_t ctr = 0;
    size_t pt_len = 0;
    const esp_err_t err = olp1_open(s->k_p2d, m->data, m->len, &ctr, pt, pt_size, &pt_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s %u: sealed message rejected (%s)", link_name(link), m->conn, esp_err_to_name(err));
        heap_caps_free(pt);
        return;
    }
    if (!cmd_counter_commit(&s->rx, ctr)) {
        ESP_LOGW(TAG, "%s %u: replayed counter %" PRIu64 ", dropped", link_name(link), m->conn, ctr);
        crypto_wipe(pt, pt_size);
        heap_caps_free(pt);
        return;
    }
    cJSON *req = parse_request((const char *)pt, pt_len, link, m->conn);
    crypto_wipe(pt, pt_size);
    heap_caps_free(pt);

    req_t r = { .link = link, .conn = m->conn, .gen = m->gen, .id = 0, .sess = s };
    phone_rec_t rec;
    if (!phones_get(s->phone_id, &rec)) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(req, "id");
        if (cJSON_IsNumber(id)) {
            r.id = id->valuedouble;
            reply_err(&r, "auth_required", "This light no longer knows this phone. Pair it again");
        }
        session_end(s, "phone forgotten");
    } else {
        s->role = role_of(rec.role); /* an elevation by another session counts at once */
        crypto_wipe(&rec, sizeof(rec));
        peer_set_authenticated(link, m->conn, m->gen, true); /* tag, counter and phone passed */
        if (link == OLP_LINK_BLE) {
            ble_note_authenticated_request(); /* Bluetooth only, see ble_had_authenticated_request() */
        }
        handle_request(&r, req);
    }
    ops_delete_wiped(req);
}

/* Answer "busy" to every peer whose message was dropped because its queue was full. No id: the message was
 * never parsed (the transports do not parse), so the phone's request runs into its timeout. */
static void send_busy_replies(void)
{
    for (int l = 0; l < LINKS; l++) {
        for (int i = 0; i < OLP_LINK_PEERS_MAX; i++) {
            bool busy = false;
            uint16_t conn = 0;
            uint32_t gen = 0;
            taskENTER_CRITICAL(&s_mux);
            peer_t *p = &s_peers[l][i];
            if (p->used && p->busy_pending) {
                p->busy_pending = false;
                busy = true;
                conn = p->conn;
                gen = p->gen;
            }
            taskEXIT_CRITICAL(&s_mux);
            if (busy) {
                reply_error(NULL, (olp_link_t)l, conn, gen, "busy", "The light is busy, please try again", -1);
            }
        }
    }
}

/* ---------------------------------------------------------------- olp_worker: state events */

/* light listener (any task): only marks and wakes. */
static void on_light_change(const light_state_t *state)
{
    (void)state;
    atomic_store(&s_state_dirty, true);
    wake_worker();
}

/* {"ev":"state","values":{...}} sealed to every session of a phone that is still paired. */
static void send_state_events(void)
{
    const light_state_t st = light_get();
    for (int i = 0; i < SESSIONS_MAX; i++) {
        if (!s_sess[i].used) {
            continue;
        }
        if (!phones_exists(s_sess[i].phone_id)) {
            session_end(&s_sess[i], "phone forgotten"); /* no more state for a forgotten phone */
            continue;
        }
        cJSON *ev = cJSON_CreateObject();
        if (ev == NULL) {
            return;
        }
        cJSON_AddStringToObject(ev, "ev", "state");
        cJSON *values = cmd_state_json(&st);
        if (values != NULL) {
            cJSON_AddItemToObject(ev, "values", values);
        }
        send_sealed(&s_sess[i], ev);
    }
}

/* ops listener (any task): only marks and wakes. */
static void on_settings_change(uint32_t ids)
{
    atomic_fetch_or(&s_settings_ids, ids);
    wake_worker();
}

/* {"ev":"settings","ids":[...]} sealed to every session of a phone that is still paired: the app reads the
 * info items with these ids again. */
static void send_settings_events(uint32_t mask)
{
    for (int i = 0; i < SESSIONS_MAX; i++) {
        if (!s_sess[i].used) {
            continue;
        }
        if (!phones_exists(s_sess[i].phone_id)) {
            session_end(&s_sess[i], "phone forgotten");
            continue;
        }
        cJSON *ev = cJSON_CreateObject();
        cJSON *ids = ops_event_ids_json(mask);
        if (ev == NULL || ids == NULL) {
            cJSON_Delete(ev);
            cJSON_Delete(ids);
            return;
        }
        cJSON_AddStringToObject(ev, "ev", "settings");
        cJSON_AddItemToObject(ev, "ids", ids);
        send_sealed(&s_sess[i], ev);
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Wait at most until a pending, throttled event may go out. */
static TickType_t event_wait(TickType_t wait, bool dirty, int64_t last_ms)
{
    if (!dirty) {
        return wait;
    }
    const int64_t due = last_ms + EVENT_MIN_MS - now_ms();
    const TickType_t t = due > 0 ? pdMS_TO_TICKS((uint32_t)due) + 1 : 0;
    return t < wait ? t : wait;
}

static void worker_task(void *arg)
{
    (void)arg;
    int64_t last_event_ms = -EVENT_MIN_MS;
    int64_t last_settings_ms = -EVENT_MIN_MS;
    for (;;) {
        TickType_t wait = pdMS_TO_TICKS(IDLE_WAIT_MS);
        wait = event_wait(wait, atomic_load(&s_state_dirty), last_event_ms);
        wait = event_wait(wait, atomic_load(&s_settings_ids) != 0, last_settings_ms);
        olp_msg_t m;
        if (xQueueReceive(s_queue, &m, wait) == pdTRUE) {
            if (m.data == NULL) {
                atomic_store(&s_wake_pending, false); /* wake item: a peer left, a state change or a busy reply */
            } else {
                const olp_link_t link = (olp_link_t)m.link;
                queue_release(link, m.conn);
                if (peer_alive(link, m.conn, m.gen)) {
                    if (m.len >= 2 && m.data[0] == OLP1_KIND_PLAIN) {
                        handle_plain(&m);
                    } else if (m.data[0] == OLP1_KIND_SEALED) {
                        handle_sealed(&m);
                    } else {
                        ESP_LOGW(TAG, "%s %u: message kind 0x%02x unknown", link_name(link), m.conn, m.data[0]);
                    }
                }
                crypto_wipe(m.data, m.len);
                heap_caps_free(m.data);
            }
        }
        reconcile();
        send_busy_replies();
        if (atomic_load(&s_state_dirty) && now_ms() - last_event_ms >= EVENT_MIN_MS) {
            atomic_store(&s_state_dirty, false);
            last_event_ms = now_ms();
            send_state_events();
        }
        if (atomic_load(&s_settings_ids) != 0 && now_ms() - last_settings_ms >= EVENT_MIN_MS) {
            const uint32_t mask = atomic_exchange(&s_settings_ids, 0u);
            last_settings_ms = now_ms();
            send_settings_events(mask);
        }
    }
}

/* ---------------------------------------------------------------- start */

esp_err_t olp_link_start(void)
{
    ESP_RETURN_ON_FALSE(s_queue == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    QueueHandle_t q = xQueueCreate(QUEUE_DEPTH, sizeof(olp_msg_t));
    ESP_RETURN_ON_FALSE(q != NULL, ESP_ERR_NO_MEM, TAG, "queue");
    s_queue = q;
    /* xTaskCreate takes the stack from internal RAM */
    if (xTaskCreate(worker_task, "olp_worker", WORKER_STACK, NULL, WORKER_PRIO, NULL) != pdPASS) {
        s_queue = NULL;
        vQueueDelete(q);
        ESP_LOGE(TAG, "worker task: no memory");
        return ESP_ERR_NO_MEM;
    }
    if (light_add_listener(on_light_change) != ESP_OK) {
        ESP_LOGW(TAG, "no light listener: the app gets no state events"); /* requests still work */
    }
    if (ops_add_listener(on_settings_change) != ESP_OK) {
        ESP_LOGW(TAG, "no settings listener: the app gets no settings events"); /* requests still work */
    }
    return ESP_OK;
}
