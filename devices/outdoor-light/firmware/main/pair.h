/*
 * Pairing a phone over BLE (OLP1, see app/lib/pairing.js and lamp_olp1.h):
 *
 *   pair.start   {pk_p}   -> {pk_d, c}     gate (window, runs, proximity), commitment to n_d
 *   pair.nonce   {n_p}    -> {n_d}         SAS: the light shows patterns A and B, the phone draws the same picture
 *   pair.confirm {mac_p}  -> {phone_id, role, mac_l}   the user tapped "Matches": phone saved (phones.h)
 *   pair.cancel  {}                        run ends (also on mismatch, timeout and disconnect)
 *
 * The gate (lamp_pair_gate.h) opens for CONFIG_OUTDOOR_LIGHT_PAIR_WINDOW_MIN minutes after a power-on reset only,
 * or when an admin opens it; CONFIG_OUTDOOR_LIGHT_PAIR_RUNS runs per window. Nothing of the gate is saved.
 *
 * pair_status() and pair_open_window() are thread-safe; the pair_run_* functions belong to olp_worker only and take a
 * Bluetooth connection (handle, generation): pairing never runs over a gateway link.
 * Keys and nonces are never logged and are wiped when a run ends.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lamp_olp1.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PAIR_OK,
    PAIR_E_CLOSED,      /**< "pairing_closed": window closed or no runs left */
    PAIR_E_BUSY,        /**< "busy": another phone is pairing */
    PAIR_E_TOO_FAR,     /**< "too_far": RSSI below CONFIG_OUTDOOR_LIGHT_PAIR_MIN_RSSI */
    PAIR_E_FULL,        /**< "phones_full" */
    PAIR_E_BAD_REQUEST, /**< "bad_request": invalid key, wrong step or no run on this connection */
    PAIR_E_TIMEOUT,     /**< "timeout": the run of this connection timed out */
    PAIR_E_MISMATCH,    /**< "mismatch": mac_p wrong (the phone derived other keys) */
    PAIR_E_INTERNAL,    /**< "internal": crypto or storage failed */
} pair_err_t;

/** Error code for the reply ("pairing_closed", ...), NULL for PAIR_OK. */
const char *pair_err_code(pair_err_t e);

/** Plain-language error message for the reply. The app shows its own text for known codes (keep "pairing_closed" in step). */
const char *pair_err_message(pair_err_t e);

/** Gate state at boot. Call once, before ble_start(). */
esp_err_t pair_init(void);

/** Window open and runs left (either may be NULL). */
void pair_status(bool *open, uint8_t *runs_left);

/** Admin request: open a new window with all runs. */
void pair_open_window(void);

/**
 * pair.start of connection (conn, gen). near: result of the proximity check (pair_rssi_near()).
 * A refusal for proximity or a full phone table uses up no run.
 */
pair_err_t pair_run_start(uint16_t conn, uint32_t gen, bool near, const uint8_t pk_p[OLP1_PK_LEN],
                          uint8_t pk_d[OLP1_PK_LEN], uint8_t c[OLP1_HASH_LEN]);

/** pair.nonce: reveals n_d and shows the patterns on the light. */
pair_err_t pair_run_nonce(uint16_t conn, uint32_t gen, const uint8_t n_p[OLP1_NONCE_LEN],
                          uint8_t n_d[OLP1_NONCE_LEN]);

/**
 * pair.confirm: checks mac_p, saves the phone and answers mac_l. near false ends the run with PAIR_E_TOO_FAR.
 * Every result ends the run.
 * @param role  out: PHONE_ROLE_ADMIN or PHONE_ROLE_USER
 */
pair_err_t pair_run_confirm(uint16_t conn, uint32_t gen, bool near, const uint8_t mac_p[OLP1_HASH_LEN],
                            uint8_t phone_id[OLP1_PHONE_ID_LEN], uint8_t *role, uint8_t mac_l[OLP1_HASH_LEN]);

/** End the run of this connection (cancel or disconnect); other connections are ignored. */
void pair_run_cancel(uint16_t conn, uint32_t gen, const char *why);

/**
 * Housekeeping: ends a timed-out run. owner_conn/owner_gen receive the connection of the active run.
 * @return true if a run is active afterwards
 */
bool pair_run_tick(uint16_t *owner_conn, uint32_t *owner_gen);

#ifdef __cplusplus
}
#endif
