/*
 * Messages of the phones (see ../../README.md "Messages"): kind 0x10 control messages are answered here
 * (gateway.hello, gateway.route), kinds 0x01 and 0x02 go byte for byte to the routed light over TCP as LAN frames
 * ([len u16 BE][message], olp_lan_frame.h), every LAN frame from the light of kind 0x01 or 0x02 goes back as one
 * Bluetooth message (any other kind is dropped).
 * No parsing of forwarded messages, no keys of the light.
 *
 * One route per Bluetooth connection (slot, gen). It ends with either side: the end of the TCP connection ends the
 * Bluetooth connection, the end of the Bluetooth connection closes the TCP connection.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define GW_KIND_PLAIN 0x01u
#define GW_KIND_SEALED 0x02u
#define GW_KIND_GATEWAY 0x10u

/** Start the route tasks. name is the gateway's name for gateway.hello (kept, not copied). Call once, before
 *  gw_gatt_start(). */
esp_err_t gw_route_start(const char *name);

/** A complete message from the phone of (slot, gen); copied. NimBLE host task; never blocks. */
void gw_route_submit(int slot, uint32_t gen, const uint8_t *msg, size_t len);

/** True if the slot has no route open and no message in work: preferred for a new connection. */
bool gw_route_slot_idle(int slot);

/** Log the free heap and the stack high-water marks of the gateway's tasks (once after the start, once after the
 *  first route closed). */
void gw_route_log_ram(const char *when);
