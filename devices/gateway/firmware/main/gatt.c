#include "gatt.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "lamp_ble_frame.h"
#include "route.h"

#define ADV_NAME_MAX 29          /* 31 bytes scan response minus length and type of the name field */
#define ADV_ITVL_MIN 480         /* 300 ms in 0.625 ms units */
#define ADV_ITVL_MAX 800         /* 500 ms */
#define SEND_RETRY_MS 10         /* wait when the BLE buffers are full */
#define SEND_BUDGET_MS 1000      /* longest total wait per message */

static const char *TAG = "gatt";

/* e42c001x-3a56-4cf2-afc4-d02c9b039f77, bytes in little-endian order */
#define GATEWAY_UUID(x) \
    BLE_UUID128_INIT(0x77, 0x9f, 0x03, 0x9b, 0x2c, 0xd0, 0xc4, 0xaf, 0xf2, 0x4c, 0x56, 0x3a, (x), 0x00, 0x2c, 0xe4)
static const ble_uuid128_t s_svc_uuid = GATEWAY_UUID(0x11);
static const ble_uuid128_t s_rx_uuid = GATEWAY_UUID(0x12);
static const ble_uuid128_t s_tx_uuid = GATEWAY_UUID(0x13);

/* One connected phone. Fields except reasm are shared with other tasks (gw_gatt_send() etc.): guarded by s_mux. */
typedef struct {
    bool used;
    bool subscribed;   /* TX notifications enabled */
    uint16_t handle;
    uint32_t gen;      /* changes with every connection */
    ble_reasm_t reasm; /* NimBLE host task only */
} conn_t;

static conn_t s_conns[GW_GATT_SLOTS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_next_gen = 1;
static SemaphoreHandle_t s_tx_lock; /* one message at a time on TX, guards s_tx_pkt */
static uint8_t s_tx_pkt[BLE_FRAME_PACKET_MAX];
static uint8_t s_rx_pkt[BLE_FRAME_PACKET_MAX]; /* NimBLE host task only */
static uint16_t s_tx_handle;
static uint8_t s_own_addr_type;
static const char *s_name;
static atomic_bool s_advertising_logged;

static int gap_event(struct ble_gap_event *event, void *arg);

/* ---------------------------------------------------------------- connections */

/* Caller holds s_mux. */
static int slot_by_handle_locked(uint16_t handle)
{
    for (int i = 0; i < GW_GATT_SLOTS; i++) {
        if (s_conns[i].used && s_conns[i].handle == handle) {
            return i;
        }
    }
    return -1;
}

static int conn_count(void)
{
    int n = 0;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < GW_GATT_SLOTS; i++) {
        n += s_conns[i].used ? 1 : 0;
    }
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

/* (slot, gen) still connected: its handle. Caller holds s_mux. */
static bool current_locked(int slot, uint32_t gen, uint16_t *handle)
{
    if (slot < 0 || slot >= GW_GATT_SLOTS || !s_conns[slot].used || s_conns[slot].gen != gen) {
        return false;
    }
    if (handle != NULL) {
        *handle = s_conns[slot].handle;
    }
    return true;
}

/* ---------------------------------------------------------------- advertising (NimBLE host task) */

static void advertise(void)
{
    if (conn_count() >= CONFIG_BT_NIMBLE_MAX_CONNECTIONS || ble_gap_adv_active()) {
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

    /* the name is ASCII ("Athena Gateway XXXX") and fits; cut anyway, never past the field */
    size_t len = strlen(s_name);
    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)(len > ADV_NAME_MAX ? ADV_NAME_MAX : len);
    rsp.name_is_complete = len > ADV_NAME_MAX ? 0 : 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan response: %d", rc);
        return;
    }

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    /* slow advertising (0.625 ms units): leaves the shared radio to Wi-Fi */
    params.itvl_min = ADV_ITVL_MIN;
    params.itvl_max = ADV_ITVL_MAX;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "advertising start: %d", rc);
    } else if (!atomic_exchange(&s_advertising_logged, true)) {
        ESP_LOGI(TAG, "advertising as \"%s\"", s_name);
    }
}

/* ---------------------------------------------------------------- GAP and GATT (NimBLE host task) */

static void on_connect(uint16_t handle)
{
    /* prefer a slot whose last route is fully closed */
    int slot = -1;
    for (int pass = 0; pass < 2 && slot < 0; pass++) {
        for (int i = 0; i < GW_GATT_SLOTS && slot < 0; i++) {
            taskENTER_CRITICAL(&s_mux);
            const bool free_slot = !s_conns[i].used;
            taskEXIT_CRITICAL(&s_mux);
            if (free_slot && (pass == 1 || gw_route_slot_idle(i))) {
                slot = i;
            }
        }
    }
    if (slot < 0) {
        ESP_LOGW(TAG, "no free connection slot, disconnecting %u", handle);
        (void)ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    conn_t *c = &s_conns[slot];
    ble_reasm_reset(&c->reasm);
    taskENTER_CRITICAL(&s_mux);
    c->used = true;
    c->subscribed = false;
    c->handle = handle;
    c->gen = s_next_gen++;
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "connected: %u, slot %d (%d of %d)", handle, slot, conn_count(), CONFIG_BT_NIMBLE_MAX_CONNECTIONS);
}

static void on_disconnect(uint16_t handle, int reason)
{
    int slot;
    taskENTER_CRITICAL(&s_mux);
    slot = slot_by_handle_locked(handle);
    if (slot >= 0) {
        s_conns[slot].used = false; /* the route task sees it and closes the TCP connection */
        s_conns[slot].subscribed = false;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (slot >= 0) {
        ble_reasm_reset(&s_conns[slot].reasm);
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
        advertise(); /* legacy advertising stops on a connection: go on while a connection is free */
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
            taskENTER_CRITICAL(&s_mux);
            const int slot = slot_by_handle_locked(event->subscribe.conn_handle);
            if (slot >= 0) {
                s_conns[slot].subscribed = event->subscribe.cur_notify != 0;
            }
            taskEXIT_CRITICAL(&s_mux);
        }
        return 0;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "connection %u: MTU %u", event->mtu.conn_handle, event->mtu.value);
        return 0;
    default:
        return 0;
    }
}

static int rx_access(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    taskENTER_CRITICAL(&s_mux);
    const int slot = slot_by_handle_locked(conn_handle);
    const uint32_t gen = slot >= 0 ? s_conns[slot].gen : 0;
    taskEXIT_CRITICAL(&s_mux);
    if (slot < 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* reasm is only used here, on the host task; the slot cannot be freed meanwhile (same task) */
    ble_reasm_t *r = &s_conns[slot].reasm;
    const uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > sizeof(s_rx_pkt)) {
        ble_reasm_reset(r);
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint16_t got = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, s_rx_pkt, sizeof(s_rx_pkt), &got) != 0) {
        ble_reasm_reset(r);
        return BLE_ATT_ERR_UNLIKELY;
    }
    const ble_reasm_result_t res = ble_reasm_push(r, s_rx_pkt, got);
    if (res == BLE_REASM_DONE) {
        size_t mlen = 0;
        const uint8_t *msg = ble_reasm_msg(r, &mlen);
        if (msg != NULL) {
            gw_route_submit(slot, gen, msg, mlen);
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

/* ---------------------------------------------------------------- other tasks */

esp_err_t gw_gatt_send(int slot, uint32_t gen, const uint8_t *msg, size_t len)
{
    ESP_RETURN_ON_FALSE(msg != NULL && len > 0 && len <= BLE_FRAME_MSG_MAX, ESP_ERR_INVALID_ARG, TAG, "len");
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_INVALID_STATE, TAG, "not started");

    /* (slot, gen) is checked again after the lock and before every packet: waiting for the lock or for buffers can
     * take up to a second, and meanwhile the phone may leave and another one get the same handle */
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    uint16_t handle = 0;
    esp_err_t err = ESP_OK;
    ble_frag_t f;
    taskENTER_CRITICAL(&s_mux);
    const bool ok = current_locked(slot, gen, &handle) && s_conns[slot].subscribed;
    taskEXIT_CRITICAL(&s_mux);
    if (!ok) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!ble_frag_init(&f, msg, len, ble_frame_packet_size(ble_att_mtu(handle)))) {
        err = ESP_ERR_INVALID_ARG;
    }
    uint32_t waited_ms = 0;
    size_t n;
    while (err == ESP_OK && (n = ble_frag_next(&f, s_tx_pkt)) > 0) {
        for (;;) {
            uint16_t now = 0;
            taskENTER_CRITICAL(&s_mux);
            const bool still = current_locked(slot, gen, &now) && now == handle && s_conns[slot].subscribed;
            taskEXIT_CRITICAL(&s_mux);
            if (!still) {
                err = ESP_ERR_INVALID_STATE; /* the phone left: the rest of the message is dropped */
                break;
            }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(s_tx_pkt, (uint16_t)n);
            int rc = om == NULL ? BLE_HS_ENOMEM : ble_gatts_notify_custom(handle, s_tx_handle, om); /* frees om */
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
    if (err != ESP_OK && ok) {
        ESP_LOGW(TAG, "connection %u: send of %u bytes failed: %s", handle, (unsigned)len, esp_err_to_name(err));
    }
    return err;
}

bool gw_gatt_current(int slot, uint32_t gen)
{
    taskENTER_CRITICAL(&s_mux);
    const bool ok = current_locked(slot, gen, NULL);
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

uint16_t gw_gatt_mtu(int slot, uint32_t gen)
{
    uint16_t handle = 0;
    taskENTER_CRITICAL(&s_mux);
    const bool ok = current_locked(slot, gen, &handle);
    taskEXIT_CRITICAL(&s_mux);
    return ok ? ble_att_mtu(handle) : 0;
}

void gw_gatt_end(int slot, uint32_t gen)
{
    uint16_t handle = 0;
    taskENTER_CRITICAL(&s_mux);
    const bool ok = current_locked(slot, gen, &handle);
    taskEXIT_CRITICAL(&s_mux);
    if (ok) {
        const int rc = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
        if (rc != 0 && rc != BLE_HS_ENOTCONN) {
            ESP_LOGW(TAG, "connection %u: terminate: %d", handle, rc);
        }
    }
}

bool gw_gatt_rssi(int slot, uint32_t gen, int8_t *rssi)
{
    uint16_t handle = 0;
    taskENTER_CRITICAL(&s_mux);
    const bool ok = current_locked(slot, gen, &handle);
    taskEXIT_CRITICAL(&s_mux);
    int8_t v = 0;
    /* a handle reused by the next phone meanwhile would give that phone's RSSI: checked again below */
    if (!ok || ble_gap_conn_rssi(handle, &v) != 0) {
        return false;
    }
    uint16_t now = 0;
    taskENTER_CRITICAL(&s_mux);
    const bool same = current_locked(slot, gen, &now) && now == handle;
    taskEXIT_CRITICAL(&s_mux);
    if (same) {
        *rssi = v;
    }
    return same;
}

/* ---------------------------------------------------------------- start */

esp_err_t gw_gatt_start(const char *name)
{
    ESP_RETURN_ON_FALSE(s_tx_lock == NULL, ESP_ERR_INVALID_STATE, TAG, "already started");
    ESP_RETURN_ON_FALSE(name != NULL && name[0] != '\0', ESP_ERR_INVALID_ARG, TAG, "name");
    s_name = name;
    for (int i = 0; i < GW_GATT_SLOTS; i++) {
        ble_reasm_reset(&s_conns[i].reasm);
    }
    s_tx_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_tx_lock != NULL, ESP_ERR_NO_MEM, TAG, "tx lock");

    ESP_RETURN_ON_ERROR(nimble_port_init(), TAG, "nimble_port_init");
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) {
        rc = ble_gatts_add_svcs(s_svcs);
    }
    ESP_RETURN_ON_FALSE(rc == 0, ESP_FAIL, TAG, "GATT services: %d", rc);
    rc = ble_svc_gap_device_name_set(name);
    if (rc != 0) {
        ESP_LOGW(TAG, "device name: %d", rc); /* not fatal: the scan response carries the name */
    }
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
