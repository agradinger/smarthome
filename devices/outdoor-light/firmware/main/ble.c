#include "ble.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "hub.h"
#include "lamp_ble_frame.h"
#include "lamp_pair_gate.h"
#include "olp_link.h"
#include "pair.h"

#define MAX_CONNS CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define ADV_NAME_MAX 29          /* 31 bytes scan response minus length and type of the name field */
#define ADV_ITVL_MIN 480         /* 300 ms in 0.625 ms units */
#define ADV_ITVL_MAX 800         /* 500 ms */
#define SEND_RETRY_MS 10         /* wait when the BLE buffers are full */
#define SEND_BUDGET_MS 1000      /* longest total wait per message */

static const char *TAG = "ble";

/* e42c000x-3a56-4cf2-afc4-d02c9b039f77, bytes in little-endian order */
#define LAMP_UUID(x) \
    BLE_UUID128_INIT(0x77, 0x9f, 0x03, 0x9b, 0x2c, 0xd0, 0xc4, 0xaf, 0xf2, 0x4c, 0x56, 0x3a, (x), 0x00, 0x2c, 0xe4)
static const ble_uuid128_t s_svc_uuid = LAMP_UUID(0x01);
static const ble_uuid128_t s_rx_uuid = LAMP_UUID(0x02);
static const ble_uuid128_t s_tx_uuid = LAMP_UUID(0x03);

/* One connected phone. Fields except reasm are shared with olp_worker (ble_send()): guarded by s_conn_mux. */
typedef struct {
    bool used;
    bool subscribed;   /* TX notifications enabled */
    uint16_t handle;
    uint32_t gen;      /* changes with every connection, so a late answer never reaches the next phone */
    ble_reasm_t *reasm; /* NimBLE host task only; PSRAM */
} ble_conn_t;

static ble_conn_t s_conns[MAX_CONNS];
static portMUX_TYPE s_conn_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_next_gen = 1;
static SemaphoreHandle_t s_tx_lock; /* one message at a time on TX, guards s_tx_pkt */
static uint8_t s_tx_pkt[BLE_FRAME_PACKET_MAX];
static uint8_t s_rx_pkt[BLE_FRAME_PACKET_MAX]; /* NimBLE host task only */
static uint16_t s_tx_handle;
static uint8_t s_own_addr_type;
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
            slot->handle = handle;
            slot->gen = s_next_gen++;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (slot != NULL && olp_link_peer_open(OLP_LINK_BLE, handle, slot->gen) != ESP_OK) {
        taskENTER_CRITICAL(&s_conn_mux);
        slot->used = false;
        taskEXIT_CRITICAL(&s_conn_mux);
        slot = NULL;
    }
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
    uint32_t gen = 0;
    taskENTER_CRITICAL(&s_conn_mux);
    ble_conn_t *c = conn_find_locked(handle);
    if (c != NULL) {
        c->used = false;
        c->subscribed = false;
        gen = c->gen;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (c != NULL) {
        ble_reasm_reset(c->reasm);
        olp_link_peer_close(OLP_LINK_BLE, handle, gen); /* ends the session and a pairing run of this connection */
    }
    ESP_LOGI(TAG, "disconnected: %u, reason 0x%x", handle, reason);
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

/* A complete message: hand it to olp_worker (copied there). No parsing here. */
static void queue_message(uint16_t handle, const uint8_t *msg, size_t len)
{
    uint32_t gen = 0;
    taskENTER_CRITICAL(&s_conn_mux);
    const ble_conn_t *c = conn_find_locked(handle);
    if (c != NULL) {
        gen = c->gen;
    }
    taskEXIT_CRITICAL(&s_conn_mux);
    if (c == NULL) {
        return;
    }
    olp_link_submit(OLP_LINK_BLE, handle, gen, msg, len); /* queue full: dropped, olp_worker answers "busy" */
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

esp_err_t ble_send(uint16_t conn_handle, uint32_t gen, const uint8_t *msg, size_t len)
{
    ESP_RETURN_ON_FALSE(msg != NULL && len > 0 && len <= BLE_FRAME_MSG_MAX, ESP_ERR_INVALID_ARG, TAG, "len");
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");

    taskENTER_CRITICAL(&s_conn_mux);
    const ble_conn_t *c = conn_find_locked(conn_handle);
    const bool ok = c != NULL && c->gen == gen && c->subscribed; /* a reused handle is another phone */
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

/* ---------------------------------------------------------------- for olp_link (olp_worker) */

uint16_t ble_conn_mtu(uint16_t conn_handle)
{
    return ble_att_mtu(conn_handle);
}

/* Proximity check for pairing: RSSI of the connection, logged every time. */
bool ble_phone_near(uint16_t conn_handle, const char *step)
{
    int8_t rssi = 0;
    const bool have = ble_gap_conn_rssi(conn_handle, &rssi) == 0;
    const bool near = pair_rssi_near(have, rssi, CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI);
    if (have) {
        atomic_store(&s_pair_rssi, rssi);
        atomic_store(&s_pair_rssi_have, true);
        ESP_LOGI(TAG, "connection %u: %s, RSSI %d dBm (min %d): %s", conn_handle, step, rssi,
                 CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI, near ? "near" : "too far");
    } else {
        ESP_LOGI(TAG, "connection %u: %s, RSSI unknown (min %d): %s", conn_handle, step,
                 CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI, near ? "check off" : "too far");
    }
    return near;
}

void ble_note_authenticated_request(void)
{
    atomic_store(&s_had_auth, true);
}

/* ---------------------------------------------------------------- state */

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
    ESP_RETURN_ON_FALSE(s_tx_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");

    for (int i = 0; i < MAX_CONNS; i++) {
        s_conns[i].reasm = heap_caps_calloc(1, sizeof(ble_reasm_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_RETURN_ON_FALSE(s_conns[i].reasm != NULL, ESP_ERR_NO_MEM, TAG, "reassembly buffer");
    }
    s_tx_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_NO_MEM, TAG, "tx lock");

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
