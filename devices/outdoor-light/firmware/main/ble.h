/*
 * Bluetooth LE (NimBLE, peripheral): one GATT service for the app.
 *
 *   service  e42c0001-3a56-4cf2-afc4-d02c9b039f77
 *   RX       e42c0002-...  write / write without response: packets from the phone
 *   TX       e42c0003-...  notify: packets to the phone
 *
 * Packets are framed with lamp_ble_frame.h. A message is [kind][body]: 0x01 plain JSON, 0x02 sealed
 * ([ctr u64 BE][AES-256-GCM ciphertext || tag], lamp_olp1.h). The NimBLE host task only reassembles and queues
 * complete messages; the task ble_worker decrypts, parses and answers them (ops: lamp_cmd_ops.h). hello,
 * session.start, pair.* and auth.elevate are answered here; every other op runs in ops.c (transport-neutral).
 *
 * Plain: hello, pairing (pair.h) and session.start. A session of a paired phone (phones.h) seals everything
 * else; its role is checked per op, the phone's counter after the tag. Sessions are sent sealed state events
 * {"ev":"state","values":{...}} and settings events {"ev":"settings","ids":[...]} (ops_notify()), each at most
 * every 100 ms. Advertising carries the service UUID, the scan response the lamp name (cut to fit). No BLE bonding; the BLE stack stores nothing in NVS (phones.h does).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start NimBLE, the GATT service, advertising and ble_worker.
 * Call after light_init(), hub_init(), auth_init(), phones_init() and pair_init() (so after a factory reset)
 * and before net_start().
 */
esp_err_t ble_start(void);

/**
 * Send one message to a connected phone: fragmented to the connection's packet size and notified on TX.
 * Blocks while the BLE buffers are full (up to about 1 s). Never call it from the NimBLE host task.
 * @return ESP_ERR_INVALID_STATE if the phone is gone or did not subscribe to TX, ESP_ERR_TIMEOUT if the buffers
 *         stayed full, ESP_ERR_INVALID_ARG for len 0 or above 4096
 */
esp_err_t ble_send(uint16_t conn_handle, const uint8_t *msg, size_t len);

/** True once a paired phone's sealed request passed tag, counter and phone checks. Unused until stage C (updates over Bluetooth). */
bool ble_had_authenticated_request(void);

/**
 * True once Bluetooth works: advertising started or a phone connected. Without saved Wi-Fi the light falls back
 * to the setup hotspot if this stays false (net.c, NET_BLE_CHECK_MS).
 */
bool ble_alive(void);

/** Connected phones right now (diagnostics). */
int ble_connection_count(void);

/** RSSI (dBm) read at the last pair.start or pair.confirm. @return false if none was read since boot */
bool ble_last_pair_rssi(int *rssi);

#ifdef __cplusplus
}
#endif
