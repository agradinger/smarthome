#include "ble.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "auth.h"
#include "cmd.h"
#include "hub.h"
#include "lamp_ble_frame.h"
#include "lamp_cmd_ops.h"
#include "lamp_core.h"
#include "lamp_crypto.h"
#include "lamp_olp1.h"
#include "lamp_pair_gate.h"
#include "lamp_pair_kdf.h"
#include "lamp_phone.h"
#include "light.h"
#include "net.h"
#include "pair.h"
#include "phones.h"

#define PROTO_VERSION 1
#define BLE_MODEL "outdoor-light"
#define MAX_CONNS CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define QUEUE_DEPTH 6            /* messages plus at most one wake item */
#define EVENT_MIN_MS 100         /* state events at most every 100 ms */
#define IDLE_WAIT_MS 1000        /* housekeeping (pairing timeout, disconnects) at least every second */
#define JSON_DEPTH_MAX 8         /* deepest accepted request nesting */
#define B64_MAX 96               /* base64url of a 65-byte key: 87 characters */
#define WORKER_STACK 8192
#define WORKER_PRIO 3
#define ADV_NAME_MAX 29          /* 31 bytes scan response minus length and type of the name field */
#define ADV_ITVL_MIN 480         /* 300 ms in 0.625 ms units */
#define ADV_ITVL_MAX 800         /* 500 ms */
#define SEND_RETRY_MS 10         /* wait when the BLE buffers are full */
#define SEND_BUDGET_MS 1000      /* longest total wait per message */
#define SCAN_RESULTS 20          /* wifi.scan: at most about 2.2 KB of JSON */
#define SCAN_JSON_BUDGET 3500    /* wifi.scan reply: stop adding networks beyond this (messages: 4096 bytes) */

static const char *TAG = "ble";

/* e42c000x-3a56-4cf2-afc4-d02c9b039f77, bytes in little-endian order */
#define LAMP_UUID(x) \
    BLE_UUID128_INIT(0x77, 0x9f, 0x03, 0x9b, 0x2c, 0xd0, 0xc4, 0xaf, 0xf2, 0x4c, 0x56, 0x3a, (x), 0x00, 0x2c, 0xe4)
static const ble_uuid128_t s_svc_uuid = LAMP_UUID(0x01);
static const ble_uuid128_t s_rx_uuid = LAMP_UUID(0x02);
static const ble_uuid128_t s_tx_uuid = LAMP_UUID(0x03);

/* One connected phone. Fields except reasm are shared with ble_worker: guarded by s_conn_mux. */
typedef struct {
    bool used;
    bool subscribed;   /* TX notifications enabled */
    bool busy_pending; /* a message was dropped because the queue was full: answer "busy" */
    uint16_t handle;
    uint32_t gen;      /* changes with every connection, so a late answer never reaches the next phone */
    ble_reasm_t *reasm; /* NimBLE host task only; PSRAM */
} ble_conn_t;

/* A complete message for ble_worker. data is heap memory, freed by the worker. data NULL: wake item. */
typedef struct {
    uint16_t conn;
    uint32_t gen;
    uint16_t len;
    uint8_t *data;
} ble_msg_t;

static ble_conn_t s_conns[MAX_CONNS];
static portMUX_TYPE s_conn_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_next_gen = 1;
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_tx_lock; /* one message at a time on TX, guards s_tx_pkt */
static uint8_t s_tx_pkt[BLE_FRAME_PACKET_MAX];
static uint8_t s_rx_pkt[BLE_FRAME_PACKET_MAX]; /* NimBLE host task only */
static uint16_t s_tx_handle;
static uint8_t s_own_addr_type;
static atomic_bool s_wake_pending;  /* a wake item is in the queue */
static atomic_bool s_state_dirty;   /* the light changed: send a state event */
static atomic_bool s_settings_dirty; /* the Wi-Fi changed: send a settings event */
static atomic_bool s_had_auth;      /* a sealed request of a paired phone was accepted */
static atomic_bool s_alive;          /* advertising started or a phone connected */
static atomic_bool s_pair_rssi_have; /* diagnostics: RSSI of the last pairing step */
static atomic_int s_pair_rssi;

static int gap_event(struct ble_gap_event *event, void *arg);

/* ---------------------------------------------------------------- connections */

/* Caller holds s_conn_mux. */
static ble_conn_t *conn_find_locked(uint16_t handle)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_conns[i].used && s_conns[i].handle == handle) {
            return &s_conns[i];
        }
    }
    return NULL;
}

static int conn_count(void)
{
    int n = 0;
    taskENTER_CRITICAL(&s_conn_mux);
    for (int i = 0; i < MAX_CONNS; i++) {
        n += s_conns[i].used ? 1 : 0;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    return n;
}

/* True if the connection (handle, gen) still exists. */
static bool conn_alive(uint16_t handle, uint32_t gen)
{
    taskENTER_CRITICAL(&s_conn_mux);
    const ble_conn_t *c = conn_find_locked(handle);
    const bool alive = c != NULL && c->gen == gen;
    taskEXIT_CRITICAL(&s_conn_mux);
    return alive;
}

/* Let ble_worker run its housekeeping soon (any task, never blocks). At most one wake item is queued. */
static void wake_worker(void)
{
    if (s_queue == NULL || atomic_exchange(&s_wake_pending, true)) {
        return;
    }
    const ble_msg_t wake = { 0 };
    if (xQueueSend(s_queue, &wake, 0) != pdTRUE) {
        atomic_store(&s_wake_pending, false); /* queue full: the worker runs anyway */
    }
}

/* ---------------------------------------------------------------- advertising (NimBLE host task) */

static void advertise(void)
{
    if (conn_count() >= MAX_CONNS || ble_gap_adv_active()) {
        return;
    }
    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "advertising data: %d", rc);
        return;
    }

    /* name in the scan response, cut at a UTF-8 character boundary */
    const char *name = hub_name();
    size_t len = strlen(name);
    bool complete = true;
    if (len > ADV_NAME_MAX) {
        len = ADV_NAME_MAX;
        while (len > 0 && ((uint8_t)name[len] & 0xc0u) == 0x80u) {
            len--;
        }
        complete = false;
    }
    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)name;
    rsp.name_len = (uint8_t)len;
    rsp.name_is_complete = complete ? 1 : 0;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan response: %d", rc);
        return;
    }

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* slow advertising (0.625 ms units): leaves the shared radio to Wi-Fi, e.g. during a web update */
    params.itvl_min = ADV_ITVL_MIN;
    params.itvl_max = ADV_ITVL_MAX;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "advertising start: %d", rc);
    } else if (!atomic_exchange(&s_alive, true)) {
        ESP_LOGI(TAG, "advertising");
    }
}

/* ---------------------------------------------------------------- GAP and GATT (NimBLE host task) */

static void on_connect(uint16_t handle)
{
    ble_conn_t *slot = NULL;
    taskENTER_CRITICAL(&s_conn_mux);
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!s_conns[i].used) {
            slot = &s_conns[i];
            slot->used = true;
            slot->subscribed = false;
            slot->busy_pending = false;
            slot->handle = handle;
            slot->gen = s_next_gen++;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (slot == NULL) {
        ESP_LOGW(TAG, "no free connection slot, disconnecting %u", handle);
        (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    ble_reasm_reset(slot->reasm);
    atomic_store(&s_alive, true);
    ESP_LOGI(TAG, "connected: %u (%d of %d)", handle, conn_count(), MAX_CONNS);
}

static void on_disconnect(uint16_t handle, int reason)
{
    taskENTER_CRITICAL(&s_conn_mux);
    ble_conn_t *c = conn_find_locked(handle);
    if (c != NULL) {
        c->used = false;
        c->subscribed = false;
        c->busy_pending = false;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (c != NULL) {
        ble_reasm_reset(c->reasm);
    }
    ESP_LOGI(TAG, "disconnected: %u, reason 0x%x", handle, reason);
    wake_worker(); /* ends the session and a pairing run of this connection */
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            on_connect(event->connect.conn_handle);
        } else {
            ESP_LOGW(TAG, "connect failed: %d", event->connect.status);
        }
        advertise(); /* legacy advertising stops on a connection: go on while a slot is free */
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        on_disconnect(event->disconnect.conn.conn_handle, event->disconnect.reason);
        advertise();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_handle) {
            taskENTER_CRITICAL(&s_conn_mux);
            ble_conn_t *c = conn_find_locked(event->subscribe.conn_handle);
            if (c != NULL) {
                c->subscribed = event->subscribe.cur_notify != 0;
            }
            taskEXIT_CRITICAL(&s_conn_mux);
        }
        return 0;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "connection %u: MTU %u", event->mtu.conn_handle, event->mtu.value);
        return 0;
    default:
        return 0;
    }
}

/* A complete message: copy it and hand it to ble_worker. No parsing here. */
static void queue_message(uint16_t handle, const uint8_t *msg, size_t len)
{
    uint32_t gen = 0;
    taskENTER_CRITICAL(&s_conn_mux);
    ble_conn_t *c = conn_find_locked(handle);
    if (c != NULL) {
        gen = c->gen;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (c == NULL) {
        return;
    }
    ble_msg_t item = { .conn = handle, .gen = gen, .len = (uint16_t)len, .data = NULL };
    item.data = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (item.data != NULL) {
        memcpy(item.data, msg, len);
        if (xQueueSend(s_queue, &item, 0) == pdTRUE) {
            return;
        }
        heap_caps_free(item.data);
    }
    /* queue full (or no memory): drop, ble_worker answers "busy" when it gets to it */
    taskENTER_CRITICAL(&s_conn_mux);
    c = conn_find_locked(handle);
    if (c != NULL && c->gen == gen) {
        c->busy_pending = true;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    ESP_LOGW(TAG, "connection %u: message dropped, worker busy", handle);
}

static int rx_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    ble_conn_t *c = NULL;
    taskENTER_CRITICAL(&s_conn_mux);
    c = conn_find_locked(conn_handle);
    taskEXIT_CRITICAL(&s_conn_mux);
    if (c == NULL) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* c->reasm is only used here, on the host task; the slot cannot be freed meanwhile (same task) */
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > sizeof(s_rx_pkt)) {
        ble_reasm_reset(c->reasm);
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint16_t got = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, s_rx_pkt, sizeof(s_rx_pkt), &got) != 0) {
        ble_reasm_reset(c->reasm);
        return BLE_ATT_ERR_UNLIKELY;
    }
    const ble_reasm_result_t res = ble_reasm_push(c->reasm, s_rx_pkt, got);
    if (res == BLE_REASM_DONE) {
        size_t mlen = 0;
        const uint8_t *msg = ble_reasm_msg(c->reasm, &mlen);
        if (msg != NULL) {
            queue_message(conn_handle, msg, mlen);
        }
    } else if (res == BLE_REASM_DROPPED) {
        ESP_LOGW(TAG, "connection %u: invalid packet, message dropped", conn_handle);
    }
    return 0; /* framing errors are a protocol matter, not an ATT error */
}

static int tx_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)ctxt;
    (void)arg;
    return BLE_ATT_ERR_READ_NOT_PERMITTED; /* notify only */
}

static const struct ble_gatt_chr_def s_chrs[] = {
    {
        .uuid = &s_rx_uuid.u,
        .access_cb = rx_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &s_tx_uuid.u,
        .access_cb = tx_access,
        .flags = BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_tx_handle,
    },
    { 0 },
};

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    { 0 },
};

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) {
        rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "no BLE address: %d", rc);
        return;
    }
    advertise();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason %d", reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run(); /* returns only after nimble_port_stop() */
    nimble_port_freertos_deinit();
}

/* ---------------------------------------------------------------- sending (any task except the host task) */

esp_err_t ble_send(uint16_t conn_handle, const uint8_t *msg, size_t len)
{
    ESP_RETURN_ON_FALSE(msg != NULL && len > 0 && len <= BLE_FRAME_MSG_MAX, ESP_ERR_INVALID_ARG, TAG, "len");
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");

    taskENTER_CRITICAL(&s_conn_mux);
    const ble_conn_t *c = conn_find_locked(conn_handle);
    const bool ok = c != NULL && c->subscribed;
    taskEXIT_CRITICAL(&s_conn_mux);
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    ble_frag_t f;
    esp_err_t err = ESP_OK;
    if (!ble_frag_init(&f, msg, len, ble_frame_packet_size(ble_att_mtu(conn_handle)))) {
        err = ESP_ERR_INVALID_ARG;
    }
    uint32_t waited_ms = 0;
    size_t n;
    while (err == ESP_OK && (n = ble_frag_next(&f, s_tx_pkt)) > 0) {
        for (;;) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(s_tx_pkt, (uint16_t)n);
            int rc = om == NULL ? BLE_HS_ENOMEM : ble_gatts_notify_custom(conn_handle, s_tx_handle, om); /* frees om */
            if (rc == 0) {
                break;
            }
            if (rc != BLE_HS_ENOMEM) {
                err = ESP_ERR_INVALID_STATE; /* e.g. disconnected */
                break;
            }
            if (waited_ms >= SEND_BUDGET_MS) {
                err = ESP_ERR_TIMEOUT;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(SEND_RETRY_MS));
            waited_ms += SEND_RETRY_MS;
        }
    }
    xSemaphoreGive(s_tx_lock);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connection %u: send failed: %s", conn_handle, esp_err_to_name(err));
    }
    return err;
}

/* ---------------------------------------------------------------- ble_worker: sessions */

/* A paired phone's session on one connection. ble_worker only. Keys are wiped when it ends. */
typedef struct {
    bool used;
    uint16_t conn;
    uint32_t gen;
    uint8_t phone_id[PHONE_ID_LEN];
    cmd_role_t role;
    uint8_t k_p2d[OLP1_KEY_LEN];
    uint8_t k_d2p[OLP1_KEY_LEN];
    cmd_counter_t rx; /* counters of the phone, checked after the tag */
    uint64_t tx;      /* next counter of the light, starts at 1 */
} session_t;

static session_t s_sess[MAX_CONNS];

/* One request being answered. sess is set for a sealed request: the answer is sealed as well. */
typedef struct {
    uint16_t conn;
    uint32_t gen;
    double id;
    session_t *sess;
} req_t;

static cmd_role_t role_of(uint8_t phone_role)
{
    return phone_role == PHONE_ROLE_ADMIN ? CMD_ROLE_ADMIN : CMD_ROLE_USER;
}

static session_t *session_find(uint16_t conn, uint32_t gen)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_sess[i].used && s_sess[i].conn == conn && s_sess[i].gen == gen) {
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
    const uint16_t conn = s->conn;
    crypto_wipe(s, sizeof(*s)); /* used becomes false */
    ESP_LOGI(TAG, "connection %u: session ended (%s)", conn, why);
}

/* End sessions and the pairing run of connections that are gone. */
static void reconcile(void)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_sess[i].used && !conn_alive(s_sess[i].conn, s_sess[i].gen)) {
            session_end(&s_sess[i], "disconnected");
        }
    }
    uint16_t pc = 0;
    uint32_t pg = 0;
    if (pair_run_tick(&pc, &pg) && !conn_alive(pc, pg)) {
        pair_run_cancel(pc, pg, "disconnected");
    }
}

/* ---------------------------------------------------------------- ble_worker: sending */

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
    if (*len + OLP1_HDR_LEN + OLP1_TAG_LEN > BLE_FRAME_MSG_MAX) {
        ESP_LOGE(TAG, "reply too long: %u bytes", (unsigned)*len);
        cJSON_free(json);
        return NULL;
    }
    return json;
}

/* Send a JSON object as a plain message ([0x01][JSON]). Takes ownership of obj. */
static void send_plain(uint16_t conn, uint32_t gen, cJSON *obj)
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
    if (conn_alive(conn, gen)) {
        (void)ble_send(conn, msg, jlen + 1);
    }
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
        if (conn_alive(s->conn, s->gen)) {
            (void)ble_send(s->conn, msg, len);
        }
    } else {
        ESP_LOGE(TAG, "connection %u: sealing failed: %s", s->conn, esp_err_to_name(err));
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
    send_plain(r->conn, r->gen, obj);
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

/* {"id":..,"ok":false,"error":{"code","message"[,"retry_after"]}}; r NULL: plain without id (dropped message). */
static void reply_error(const req_t *r, uint16_t conn, uint32_t gen, const char *code, const char *message,
                        int64_t retry_after)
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
        send_plain(conn, gen, o);
    }
}

static void reply_err(const req_t *r, const char *code, const char *message)
{
    reply_error(r, r->conn, r->gen, code, message, -1);
}

static void reply_pair_err(const req_t *r, pair_err_t e)
{
    reply_err(r, pair_err_code(e), pair_err_message(e));
}

/* ---------------------------------------------------------------- ble_worker: arguments */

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

/* Proximity check for pairing: RSSI of the connection, logged every time. */
static bool phone_near(uint16_t conn, const char *step)
{
    int8_t rssi = 0;
    const bool have = ble_gap_conn_rssi(conn, &rssi) == 0;
    const bool near = pair_rssi_near(have, rssi, CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI);
    if (have) {
        atomic_store(&s_pair_rssi, rssi);
        atomic_store(&s_pair_rssi_have, true);
        ESP_LOGI(TAG, "connection %u: %s, RSSI %d dBm (min %d): %s", conn, step, rssi,
                 CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI, near ? "near" : "too far");
    } else {
        ESP_LOGI(TAG, "connection %u: %s, RSSI unknown (min %d): %s", conn, step, CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI,
                 near ? "check off" : "too far");
    }
    return near;
}

/* ---------------------------------------------------------------- ble_worker: operations */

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
    cJSON_AddNumberToObject(data, "mtu", ble_att_mtu(r->conn));
    cJSON_AddStringToObject(dev, "id", hub_id());
    cJSON_AddStringToObject(dev, "name", hub_name());
    cJSON_AddStringToObject(dev, "model", BLE_MODEL);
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
        ESP_LOGW(TAG, "connection %u: session.start of an unknown phone", r->conn);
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

    session_t *slot = session_find(r->conn, r->gen);
    for (int i = 0; slot == NULL && i < MAX_CONNS; i++) {
        if (!s_sess[i].used) {
            slot = &s_sess[i];
        }
    }
    if (slot == NULL) {
        crypto_wipe(&fresh, sizeof(fresh));
        ESP_LOGE(TAG, "connection %u: no session slot", r->conn);
        return;
    }
    fresh.used = true;
    fresh.conn = r->conn;
    fresh.gen = r->gen;
    memcpy(fresh.phone_id, id, sizeof(id));
    fresh.role = role_of(phone_role);
    cmd_counter_reset(&fresh.rx);
    fresh.tx = 1;
    *slot = fresh; /* a running session of this connection is replaced */
    crypto_wipe(&fresh, sizeof(fresh));
    if (r->sess == slot) {
        r->sess = NULL; /* the request's session is gone; nothing more is sent for it */
    }
    ESP_LOGI(TAG, "connection %u: session started (%s)", r->conn, phone_role == PHONE_ROLE_ADMIN ? "admin" : "user");
}

static void op_pair_start(req_t *r, cJSON *args)
{
    uint8_t pk_p[OLP1_PK_LEN];
    if (!arg_bytes(args, "pk_p", pk_p, sizeof(pk_p))) {
        reply_err(r, "bad_request", "pk_p (65 bytes) expected");
        return;
    }
    const bool near = phone_near(r->conn, "pair.start");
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
    const bool near = phone_near(r->conn, "pair.confirm");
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
}

static void op_pair_cancel(req_t *r, cJSON *args)
{
    (void)args;
    pair_run_cancel(r->conn, r->gen, "cancelled");
    reply_ok(r, NULL);
}

static void op_schema_get(req_t *r, cJSON *args)
{
    (void)args;
    cJSON *schema = cmd_schema_json();
    if (schema == NULL) {
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    reply_ok(r, schema);
}

static void op_state_get(req_t *r, cJSON *args)
{
    (void)args;
    const light_state_t s = light_get();
    reply_ok(r, cmd_state_json(&s));
}

static void op_state_set(req_t *r, cJSON *args)
{
    light_change_t change;
    if (!cmd_values_to_change(cJSON_GetObjectItemCaseSensitive(args, "values"), &change)) {
        reply_err(r, "bad_request", CMD_VALUES_ERROR);
        return;
    }
    light_state_t now;
    if (light_update(&change, &now) != ESP_OK) {
        reply_err(r, "internal", "Could not set the light. Please try again");
        return;
    }
    reply_ok(r, cmd_state_json(&now));
}

static void op_pair_open(req_t *r, cJSON *args)
{
    (void)args;
    pair_open_window();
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
        ESP_LOGI(TAG, "connection %u: phone is admin now", r->conn);
        reply_ok(r, role_data("admin"));
        return;
    case AUTH_ERR_INVALID:
        reply_err(r, "bad_request", "The password must be 1 to 128 characters (bytes)");
        return;
    case AUTH_ERR_WRONG:
        reply_err(r, "wrong_password", "The password is wrong");
        return;
    case AUTH_ERR_LOCKED:
        snprintf(msg, sizeof(msg), "Too many failed attempts. Please try again in %" PRIu32 " s", retry_s);
        reply_error(r, r->conn, r->gen, "locked", msg, retry_s);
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

/* ---------------------------------------------------------------- ble_worker: settings (stage B1) */

static void op_settings_schema(req_t *r, cJSON *args)
{
    (void)args;
    cJSON *settings = cmd_settings_schema_json();
    if (settings == NULL) {
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    reply_ok(r, settings);
}

/* The running image still waits for its confirmation by HTTPS (app_main.c): a Wi-Fi change could prevent it. */
static bool update_unconfirmed(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

#define UNCONFIRMED_TEXT "The light is still checking its new software. Please try again in a few minutes"
#define NOT_NOW_TEXT "Not possible right now. Please wait a moment and try again"
#define WIFI_CRED_TEXT "The Wi-Fi name needs 1 to 32 characters, the password 8 to 63 (or none for an open network)"

/* {} -> {state, ssid, ip, rssi, text}; text is a ready sentence for the app. */
static void op_wifi_get(req_t *r, cJSON *args)
{
    (void)args;
    net_status_t st;
    net_get_status(&st);
    char ssid[33];
    net_get_ssid(ssid);
    int8_t rssi = 0;
    const bool have_rssi = net_get_rssi(&rssi);
    const char *state;
    char sentence[128];
    if (net_in_setup()) {
        state = "hotspot";
        snprintf(sentence, sizeof(sentence), "The setup hotspot is open.");
    } else if (st.testing) {
        state = "testing";
        snprintf(sentence, sizeof(sentence), "Testing the connection to %s…", ssid);
    } else if (st.ip[0] != '\0') {
        state = "connected";
        snprintf(sentence, sizeof(sentence), "Connected to %s (%s).", ssid, st.ip);
    } else if (st.saved) {
        state = "connecting";
        snprintf(sentence, sizeof(sentence), "Not connected. The light keeps trying to reach %s.", ssid);
    } else {
        state = "none";
        snprintf(sentence, sizeof(sentence), "No Wi-Fi set up. The light runs on Bluetooth only.");
    }
    char text[sizeof(st.message) + sizeof(sentence) + 1];
    if (st.message[0] != '\0') {
        snprintf(text, sizeof(text), "%s %s", st.message, sentence);
    } else {
        snprintf(text, sizeof(text), "%s", sentence);
    }
    cJSON *data = cJSON_CreateObject();
    if (data == NULL) {
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    cJSON_AddStringToObject(data, "state", state);
    cJSON_AddStringToObject(data, "ssid", ssid);
    cJSON_AddStringToObject(data, "ip", st.ip);
    if (have_rssi) {
        cJSON_AddNumberToObject(data, "rssi", rssi);
    } else {
        cJSON_AddNullToObject(data, "rssi");
    }
    cJSON_AddStringToObject(data, "text", text);
    reply_ok(r, data);
}

/* {} -> {networks:[{ssid, rssi, secure}]}. Blocks the worker for a few seconds, like the web scan. */
static void op_wifi_scan(req_t *r, cJSON *args)
{
    (void)args;
    net_ap_t *aps = heap_caps_calloc(SCAN_RESULTS, sizeof(*aps), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (aps == NULL) {
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    size_t n = 0;
    const esp_err_t err = net_scan(aps, SCAN_RESULTS, &n);
    if (err != ESP_OK) {
        heap_caps_free(aps);
        if (err == ESP_ERR_NO_MEM) {
            reply_err(r, "internal", "The light is low on memory. Please try again");
        } else {
            reply_err(r, "busy", NOT_NOW_TEXT); /* test running, or the radio refused */
        }
        return;
    }
    /* strongest first (at most SCAN_RESULTS: a simple insertion sort) */
    for (size_t i = 1; i < n; i++) {
        const net_ap_t ap = aps[i];
        size_t j = i;
        while (j > 0 && aps[j - 1].rssi < ap.rssi) {
            aps[j] = aps[j - 1];
            j--;
        }
        aps[j] = ap;
    }
    cJSON *data = cJSON_CreateObject();
    cJSON *list = data != NULL ? cJSON_AddArrayToObject(data, "networks") : NULL;
    size_t budget = 32; /* {"networks":[]} and the reply envelope */
    for (size_t i = 0; list != NULL && i < n; i++) {
        /* names are valid UTF-8 without control characters (net_scan()): cJSON escapes at most " and \ */
        const size_t need = 2 * strlen(aps[i].ssid) + 48;
        if (budget + need > SCAN_JSON_BUDGET) {
            break; /* the weakest ones are left out */
        }
        budget += need;
        cJSON *item = cJSON_CreateObject();
        if (item == NULL) {
            break;
        }
        cJSON_AddStringToObject(item, "ssid", aps[i].ssid);
        cJSON_AddNumberToObject(item, "rssi", aps[i].rssi);
        cJSON_AddBoolToObject(item, "secure", aps[i].secure);
        cJSON_AddItemToArray(list, item);
    }
    heap_caps_free(aps);
    if (list == NULL) {
        cJSON_Delete(data);
        reply_err(r, "internal", "The light is low on memory. Please try again");
        return;
    }
    reply_ok(r, data);
}

/* {ssid, password} -> {message} at once; the result follows as a settings event. The request strings (password)
 * are wiped by delete_wiped(); net_connect() wipes its own copy. */
static void op_wifi_set(req_t *r, cJSON *args)
{
    if (update_unconfirmed()) {
        reply_err(r, "busy", UNCONFIRMED_TEXT);
        return;
    }
    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(args, "ssid");
    const cJSON *pw = cJSON_GetObjectItemCaseSensitive(args, "password");
    const char *password = cJSON_IsString(pw) ? pw->valuestring : NULL;
    if (!cJSON_IsString(ssid) || (pw != NULL && !cJSON_IsNull(pw) && password == NULL) ||
        !wifi_cred_valid(ssid->valuestring, password)) {
        reply_err(r, "bad_request", WIFI_CRED_TEXT);
        return;
    }
    const bool hotspot = net_in_setup(); /* emergency path: a successful test restarts the light */
    const esp_err_t err = net_connect(ssid->valuestring, password != NULL ? password : "");
    if (err == ESP_ERR_INVALID_ARG) {
        reply_err(r, "bad_request", WIFI_CRED_TEXT);
        return;
    }
    if (err != ESP_OK) {
        reply_err(r, "busy", NOT_NOW_TEXT);
        return;
    }
    char msg[112];
    snprintf(msg, sizeof(msg), "Testing the connection to %.32s. This can take up to 30 seconds.", ssid->valuestring);
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "message", msg);
    if (hotspot) {
        cJSON_AddTrueToObject(data, "restart");
    }
    ESP_LOGI(TAG, "connection %u: Wi-Fi change requested", r->conn);
    reply_ok(r, data);
}

/* {} -> {message}: forget the Wi-Fi live, the light runs on Bluetooth only. */
static void op_wifi_forget(req_t *r, cJSON *args)
{
    (void)args;
    if (update_unconfirmed()) {
        reply_err(r, "busy", UNCONFIRMED_TEXT);
        return;
    }
    if (net_forget() != ESP_OK) {
        reply_err(r, "busy", NOT_NOW_TEXT);
        return;
    }
    ESP_LOGI(TAG, "connection %u: Wi-Fi forget requested", r->conn);
    cJSON *data = cJSON_CreateObject();
    cJSON_AddStringToObject(data, "message", "Wi-Fi forgotten. The light now runs on Bluetooth only.");
    reply_ok(r, data);
}

/* {password} -> {message}: set or change the web admin password (admin phone, no setup window). */
static void op_auth_set_admin(req_t *r, cJSON *args)
{
    const cJSON *pw = cJSON_GetObjectItemCaseSensitive(args, "password");
    bool changed = false;
    const auth_result_t res = auth_set_admin_from_phone(cJSON_IsString(pw) ? pw->valuestring : NULL, &changed);
    switch (res) {
    case AUTH_OK: {
        cJSON *data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "message",
                                changed ? "Admin password changed. Admins logged in on the web page must log in again."
                                        : "Admin password set. Use it to log in on the light's web page.");
        reply_ok(r, data);
        return;
    }
    case AUTH_ERR_INVALID:
        reply_err(r, "bad_request", "The password must be 1 to 128 characters (bytes)");
        return;
    case AUTH_ERR_SAME:
        reply_err(r, "bad_request", "Admin and user password must be different");
        return;
    case AUTH_ERR_DAMAGED:
        reply_err(r, "damaged",
                  "The light's saved data is damaged. It needs a factory reset: plug it in and unplug it within 5 s, "
                  "four times, then leave it plugged in");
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
} s_handlers[] = {
    { "hello", op_hello },
    { "session.start", op_session_start },
    { "pair.start", op_pair_start },
    { "pair.nonce", op_pair_nonce },
    { "pair.confirm", op_pair_confirm },
    { "pair.cancel", op_pair_cancel },
    { "schema.get", op_schema_get },
    { "state.get", op_state_get },
    { "state.set", op_state_set },
    { "auth.elevate", op_auth_elevate },
    { "pair.open", op_pair_open },
    { "settings.schema", op_settings_schema },
    { "wifi.get", op_wifi_get },
    { "wifi.scan", op_wifi_scan },
    { "wifi.set", op_wifi_set },
    { "wifi.forget", op_wifi_forget },
    { "auth.set_admin", op_auth_set_admin },
};

/* Overwrite every string in the tree (a request may hold a password). Depth is bounded by JSON_DEPTH_MAX. */
static void wipe_strings(cJSON *item)
{
    for (cJSON *it = item; it != NULL; it = it->next) {
        if (cJSON_IsString(it) && it->valuestring != NULL) {
            crypto_wipe(it->valuestring, strlen(it->valuestring));
        }
        if (it->child != NULL) {
            wipe_strings(it->child);
        }
    }
}

static void delete_wiped(cJSON *root)
{
    if (root != NULL) {
        wipe_strings(root);
        cJSON_Delete(root);
    }
}

/* Parse a request; NULL if it nests deeper than JSON_DEPTH_MAX (cJSON recurses per level). */
static cJSON *parse_request(const char *text, size_t len, uint16_t conn)
{
    if (!cmd_json_depth_ok(text, len, JSON_DEPTH_MAX)) {
        ESP_LOGW(TAG, "connection %u: request nested too deep, dropped", conn);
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
        ESP_LOGW(TAG, "connection %u: invalid request", r->conn); /* no id to answer to */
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
    for (size_t i = 0; i < sizeof(s_handlers) / sizeof(s_handlers[0]); i++) {
        if (strcmp(s_handlers[i].name, name) == 0) {
            s_handlers[i].fn(r, args);
            return;
        }
    }
    reply_err(r, "unknown_op", "Unknown operation");
}

static void handle_plain(const ble_msg_t *m)
{
    cJSON *req = parse_request((const char *)m->data + 1, m->len - 1u, m->conn);
    req_t r = { .conn = m->conn, .gen = m->gen, .id = 0, .sess = NULL };
    handle_request(&r, req);
    delete_wiped(req);
}

/* Tag first, then the counter, then the phone (it may have been forgotten), then the op. */
static void handle_sealed(const ble_msg_t *m)
{
    session_t *s = session_find(m->conn, m->gen);
    if (s == NULL) {
        ESP_LOGW(TAG, "connection %u: sealed message without a session, dropped", m->conn);
        return;
    }
    if (m->len < OLP1_HDR_LEN + OLP1_TAG_LEN) {
        ESP_LOGW(TAG, "connection %u: sealed message too short, dropped", m->conn);
        return;
    }
    const size_t pt_size = m->len - OLP1_HDR_LEN - OLP1_TAG_LEN + 1u; /* +1: never 0, room for nothing else */
    uint8_t *pt = heap_caps_malloc(pt_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pt == NULL) {
        ESP_LOGE(TAG, "connection %u: out of memory", m->conn);
        return;
    }
    uint64_t ctr = 0;
    size_t pt_len = 0;
    const esp_err_t err = olp1_open(s->k_p2d, m->data, m->len, &ctr, pt, pt_size, &pt_len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connection %u: sealed message rejected (%s)", m->conn, esp_err_to_name(err));
        heap_caps_free(pt);
        return;
    }
    if (!cmd_counter_commit(&s->rx, ctr)) {
        ESP_LOGW(TAG, "connection %u: replayed counter %" PRIu64 ", dropped", m->conn, ctr);
        crypto_wipe(pt, pt_size);
        heap_caps_free(pt);
        return;
    }
    cJSON *req = parse_request((const char *)pt, pt_len, m->conn);
    crypto_wipe(pt, pt_size);
    heap_caps_free(pt);

    req_t r = { .conn = m->conn, .gen = m->gen, .id = 0, .sess = s };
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
        atomic_store(&s_had_auth, true);
        handle_request(&r, req);
    }
    delete_wiped(req);
}

/* Answer "busy" to every phone whose message was dropped because the queue was full. No id: the message was
 * never parsed (the host task does not parse), so the phone's request runs into its timeout. */
static void send_busy_replies(void)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        bool busy = false;
        uint16_t handle = 0;
        uint32_t gen = 0;
        taskENTER_CRITICAL(&s_conn_mux);
        if (s_conns[i].used && s_conns[i].busy_pending) {
            s_conns[i].busy_pending = false;
            busy = true;
            handle = s_conns[i].handle;
            gen = s_conns[i].gen;
        }
        taskEXIT_CRITICAL(&s_conn_mux);
        if (busy) {
            reply_error(NULL, handle, gen, "busy", "The light is busy, please try again", -1);
        }
    }
}

/* ---------------------------------------------------------------- ble_worker: state events */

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
    for (int i = 0; i < MAX_CONNS; i++) {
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

/* net listener (event or net task): only marks and wakes. */
static void on_net_change(void)
{
    atomic_store(&s_settings_dirty, true);
    wake_worker();
}

/* {"ev":"settings","ids":["wifi"]} sealed to every session of a phone that is still paired: the app reads the
 * info items with these ids again. */
static void send_settings_events(void)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!s_sess[i].used) {
            continue;
        }
        if (!phones_exists(s_sess[i].phone_id)) {
            session_end(&s_sess[i], "phone forgotten");
            continue;
        }
        cJSON *ev = cJSON_CreateObject();
        cJSON *ids = ev != NULL ? cJSON_AddArrayToObject(ev, "ids") : NULL;
        if (ids == NULL) {
            cJSON_Delete(ev);
            return;
        }
        cJSON_AddStringToObject(ev, "ev", "settings");
        cJSON_AddItemToArray(ids, cJSON_CreateString("wifi"));
        send_sealed(&s_sess[i], ev);
    }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Wait at most until a pending, throttled event may go out. */
static TickType_t event_wait(TickType_t wait, atomic_bool *dirty, int64_t last_ms)
{
    if (!atomic_load(dirty)) {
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
        wait = event_wait(wait, &s_state_dirty, last_event_ms);
        wait = event_wait(wait, &s_settings_dirty, last_settings_ms);
        ble_msg_t m;
        if (xQueueReceive(s_queue, &m, wait) == pdTRUE) {
            if (m.data == NULL) {
                atomic_store(&s_wake_pending, false); /* wake item: a disconnect or a state change */
            } else {
                if (conn_alive(m.conn, m.gen)) {
                    if (m.len >= 2 && m.data[0] == OLP1_KIND_PLAIN) {
                        handle_plain(&m);
                    } else if (m.data[0] == OLP1_KIND_SEALED) {
                        handle_sealed(&m);
                    } else {
                        ESP_LOGW(TAG, "connection %u: message kind 0x%02x unknown", m.conn, m.data[0]);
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
        if (atomic_load(&s_settings_dirty) && now_ms() - last_settings_ms >= EVENT_MIN_MS) {
            atomic_store(&s_settings_dirty, false);
            last_settings_ms = now_ms();
            send_settings_events();
        }
    }
}

bool ble_had_authenticated_request(void)
{
    return atomic_load(&s_had_auth);
}

bool ble_alive(void)
{
    return atomic_load(&s_alive);
}

int ble_connection_count(void)
{
    return conn_count();
}

bool ble_last_pair_rssi(int *rssi)
{
    if (!atomic_load(&s_pair_rssi_have)) {
        return false;
    }
    *rssi = atomic_load(&s_pair_rssi);
    return true;
}

/* ---------------------------------------------------------------- start */

esp_err_t ble_start(void)
{
    ESP_RETURN_ON_FALSE(s_queue == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    for (int i = 0; i < MAX_CONNS; i++) {
        s_conns[i].reasm = heap_caps_calloc(1, sizeof(ble_reasm_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_RETURN_ON_FALSE(s_conns[i].reasm != NULL, ESP_ERR_NO_MEM, TAG, "reassembly buffer");
    }
    s_tx_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_NO_MEM, TAG, "tx lock");
    s_queue = xQueueCreate(QUEUE_DEPTH, sizeof(ble_msg_t));
    ESP_RETURN_ON_FALSE(s_queue != NULL, ESP_ERR_NO_MEM, TAG, "queue");
    /* xTaskCreate takes the stack from internal RAM */
    ESP_RETURN_ON_FALSE(xTaskCreate(worker_task, "ble_worker", WORKER_STACK, NULL, WORKER_PRIO, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "worker task");
    if (light_add_listener(on_light_change) != ESP_OK) {
        ESP_LOGW(TAG, "no light listener: the app gets no state events"); /* requests still work */
    }
    if (net_add_listener(on_net_change) != ESP_OK) {
        ESP_LOGW(TAG, "no Wi-Fi listener: the app gets no settings events");
    }

    esp_err_t err = nimble_port_init();
    ESP_RETURN_ON_ERROR(err, TAG, "nimble_port_init");
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) {
        rc = ble_gatts_add_svcs(s_svcs);
    }
    ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "GATT services: %d", rc);
    rc = ble_svc_gap_device_name_set(hub_name());
    if (rc != 0) {
        ESP_LOGW(TAG, "device name: %d", rc); /* not fatal: the scan response carries the name */
    }
    nimble_port_freertos_init(host_task);
    bool open = false;
    pair_status(&open, NULL);
    ESP_LOGI(TAG, "started, pairing window %s", open ? "open" : "closed");
    return ESP_OK;
}
