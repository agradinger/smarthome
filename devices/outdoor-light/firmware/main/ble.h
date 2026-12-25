/*
 * Bluetooth LE (NimBLE, peripheral): one GATT service for the app.
 *
 *   service  e42c0001-3a56-4cf2-afc4-d02c9b039f77
 *   RX       e42c0002-...  write / write without response: packets from the phone
 *   TX       e42c0003-...  notify: packets to the phone
 *
 * Packets are framed with lamp_ble_frame.h. A message is [kind][body]: 0x01 plain JSON, 0x02 sealed
 * ([ctr u64 BE][AES-256-GCM ciphertext || tag], lamp_olp1.h). The NimBLE host task only reassembles complete
 * messages and hands them to olp_link_submit() (OLP_LINK_BLE, connection handle, generation); olp_link.c decrypts,
 * parses and answers them through ble_send(). This file keeps NimBLE, GATT, advertising, the connection table, the
 * ATT MTU and the RSSI check of pairing (ble_phone_near()).
 *
 * Advertising carries the service UUID, the scan response the lamp name (cut to fit). No BLE bonding; the BLE stack
 * stores nothing in NVS (phones.h does).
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
 * Start NimBLE, the GATT service and advertising.
 * Call after light_init(), hub_init(), auth_init(), phones_init() and pair_init() (so after a factory reset), after
 * olp_link_start() and before net_start().
 */
esp_err_t ble_start(void);

/**
 * Send one message to a connected phone (connection handle and its generation, olp_link_peer_open()): fragmented to
 * the connection's packet size and notified on TX.
 * Blocks while the BLE buffers are full (up to about 1 s). Never call it from the NimBLE host task.
 * @return ESP_ERR_INVALID_STATE if the phone is gone (or the handle belongs to a later connection) or did not
 *         subscribe to TX, ESP_ERR_TIMEOUT if the buffers stayed full, ESP_ERR_INVALID_ARG for len 0 or above 4096
 */
esp_err_t ble_send(uint16_t conn_handle, uint32_t gen, const uint8_t *msg, size_t len);

/**
 * True once a paired phone's sealed request over Bluetooth passed tag, counter and phone checks (a gateway link does
 * not count). Unused until stage C (updates over Bluetooth).
 */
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

/* For olp_link.c (olp_worker) only. */

/** ATT MTU of the connection (hello.mtu). */
uint16_t ble_conn_mtu(uint16_t conn_handle);

/** Proximity check of a pairing step: reads and logs the connection's RSSI (ble_last_pair_rssi()). */
bool ble_phone_near(uint16_t conn_handle, const char *step);

/** A sealed request over Bluetooth was accepted (ble_had_authenticated_request()). */
void ble_note_authenticated_request(void);

#ifdef __cplusplus
}
#endif
