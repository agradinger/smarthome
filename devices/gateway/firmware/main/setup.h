/*
 * Wi-Fi from the app (see ../../README.md "Wi-Fi from the app" and "Setup window"): the ops gateway.wifi.scan, .set
 * and .forget, the Wi-Fi and setup fields of gateway.hello, and the ephemeral P-256 key of each Bluetooth connection
 * that opens the password box.
 *
 * All functions run in the up task of the slot (route.c). The key of a slot is only ever touched by that task, so it
 * needs no lock.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "gw_core.h"

/** An op error: code and message for the reply. */
typedef struct {
    const char *code;
    const char *message;
} gw_setup_err_t;

/** What a successful set or forget does after its reply went out (gw_setup_apply). Holds the password: wiped there. */
typedef struct {
    bool pending;
    bool forget;
    char ssid[GW_SSID_MAX + 1];
    char pass[GW_PASS_MAX + 1];
} gw_setup_apply_t;

/** Note the reset reason (a power-on opens the setup window). Call once at the start. */
void gw_setup_start(void);

/** Add wifi, ssid, ip, wifi_error, pk, setup_open and setup_min_left to the gateway.hello data d. Makes the key of
 *  (slot, gen) on the first hello of that connection. */
void gw_setup_hello(int slot, uint32_t gen, cJSON *d);

/** gateway.wifi.scan: {networks:[...]}, or NULL with err set. */
cJSON *gw_setup_scan(gw_setup_err_t *err);

/** gateway.wifi.set {ssid, box}: {message} and apply filled, or NULL with err set. */
cJSON *gw_setup_set(int slot, uint32_t gen, const cJSON *args, gw_setup_apply_t *apply, gw_setup_err_t *err);

/** gateway.wifi.forget: {message} and apply filled, or NULL with err set. */
cJSON *gw_setup_forget(int slot, uint32_t gen, gw_setup_apply_t *apply, gw_setup_err_t *err);

/** Run a pending set or forget, then wipe apply. */
void gw_setup_apply(gw_setup_apply_t *apply);

/** Destroy the slot's key if its connection is gone (called by the up task at least once a second). */
void gw_setup_tick(int slot);
