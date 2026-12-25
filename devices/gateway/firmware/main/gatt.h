/*
 * Bluetooth side of the gateway (NimBLE peripheral, see ../../README.md "Bluetooth (GATT)").
 *
 * Service e42c0011-3a56-4cf2-afc4-d02c9b039f77: RX ...0012... (write, write without response), TX ...0013... (notify),
 * packets as in lamp_ble_frame.h. At most CONFIG_BT_NIMBLE_MAX_CONNECTIONS phones. Each connection lives in a slot
 * (0..GW_GATT_SLOTS-1) with a generation that changes with every connection, so a late message never reaches the
 * next phone. Complete messages go to gw_route_submit(); the gateway never parses them here.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

/* One slot more than connections: a slot whose route is still closing never blocks a new phone. */
#define GW_GATT_SLOTS (CONFIG_BT_NIMBLE_MAX_CONNECTIONS + 1)

/** Start NimBLE and advertise under name (scan response). Call once. */
esp_err_t gw_gatt_start(const char *name);

/**
 * Send one message (1..4096 bytes) to the phone of (slot, gen) as notifications; blocks up to about 1 s while the
 * Bluetooth buffers are full. Any task except the NimBLE host task. One message at a time (internal lock), so
 * messages never interleave.
 * @return ESP_ERR_INVALID_STATE if that connection is gone or has not subscribed to TX
 */
esp_err_t gw_gatt_send(int slot, uint32_t gen, const uint8_t *msg, size_t len);

/** True while the connection (slot, gen) exists. */
bool gw_gatt_current(int slot, uint32_t gen);

/** ATT MTU of the connection (slot, gen); 0 if it is gone. */
uint16_t gw_gatt_mtu(int slot, uint32_t gen);

/** End the connection (slot, gen) if it still exists (the phone connects again). */
void gw_gatt_end(int slot, uint32_t gen);

/** RSSI of the connection (slot, gen) in dBm; false if it is gone or the controller has no value. */
bool gw_gatt_rssi(int slot, uint32_t gen, int8_t *rssi);
