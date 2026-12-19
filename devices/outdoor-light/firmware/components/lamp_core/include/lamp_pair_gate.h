/*
 * Pairing gate: when a phone may start pairing over BLE. Pure C, RAM only (nothing is saved), clock injected.
 *
 * The gate opens for a window (default PAIR_GATE_WINDOW_MS) at boot, but only after a power-on reset (unplug and
 * plug in the lamp), and when an admin asks for it (pair_gate_open_admin()). While it is open, at most max_runs
 * (default PAIR_GATE_MAX_RUNS) pairing runs may start. Only one run is active at a time; it belongs to one BLE
 * connection and ends at the latest PAIR_GATE_RUN_TIMEOUT_MS after its start. A run started inside the window
 * may finish after the window closed (within its timeout).
 *
 * Proximity: a run starts only if the phone is near (pair_rssi_near()). A phone that is too far away gets
 * PAIR_GATE_TOO_FAR and does not use up a run.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAIR_GATE_WINDOW_MS (5LL * 60 * 1000)
#define PAIR_GATE_MAX_RUNS 3u
#define PAIR_GATE_RUN_TIMEOUT_MS (120LL * 1000)
#define PAIR_RSSI_OFF (-100)        /**< threshold at or below which the proximity check is off */
#define PAIR_RSSI_UNAVAILABLE 127   /**< HCI value for "RSSI not available" */

typedef struct {
    int64_t open_until_ms; /**< window end (monotonic ms); closed if not open */
    bool open;
    uint8_t runs_used;     /**< runs started in the current window */
    bool run_active;
    uint16_t run_conn;     /**< connection handle of the active run */
    int64_t run_until_ms;  /**< timeout of the active run */
    int64_t window_ms;     /**< length of a window */
    uint8_t max_runs;      /**< runs per window */
} pair_gate_t;

typedef enum {
    PAIR_GATE_OK,       /**< run started */
    PAIR_GATE_CLOSED,   /**< window not open (or over) */
    PAIR_GATE_NO_RUNS,  /**< all runs of this window used */
    PAIR_GATE_BUSY,     /**< another run is active */
    PAIR_GATE_TOO_FAR,  /**< phone not near enough; no run used */
} pair_gate_result_t;

/**
 * State at boot: open for the window only if is_poweron.
 * @param window_ms  window length, <= 0 gives PAIR_GATE_WINDOW_MS
 * @param max_runs   runs per window, 0 gives PAIR_GATE_MAX_RUNS
 */
void pair_gate_init(pair_gate_t *g, bool is_poweron, int64_t now_ms, int64_t window_ms, uint8_t max_runs);

/** Admin request: open for a new window with all runs available. An active run continues and counts. */
void pair_gate_open_admin(pair_gate_t *g, int64_t now_ms);

/** True while the window is open. */
bool pair_gate_is_open(const pair_gate_t *g, int64_t now_ms);

/** Runs that may still start now (0 if the window is closed). */
uint8_t pair_gate_runs_left(const pair_gate_t *g, int64_t now_ms);

/**
 * Start a run for this connection. Checked in this order: CLOSED, BUSY, NO_RUNS, TOO_FAR (near false).
 * Only PAIR_GATE_OK uses up a run.
 */
pair_gate_result_t pair_gate_begin(pair_gate_t *g, uint16_t conn, bool near, int64_t now_ms);

/** True if conn owns the active run and it has not timed out. */
bool pair_gate_run_valid(const pair_gate_t *g, uint16_t conn, int64_t now_ms);

/** End the run of conn (done, cancelled or disconnected). Other connections are ignored. The run stays counted. */
void pair_gate_end(pair_gate_t *g, uint16_t conn);

/**
 * Proximity decision: rssi >= min_rssi. With min_rssi <= PAIR_RSSI_OFF the check is off (always near).
 * Otherwise an unknown RSSI (have false or PAIR_RSSI_UNAVAILABLE) counts as too far.
 */
bool pair_rssi_near(bool have, int rssi, int min_rssi);

/**
 * Role of a newly paired phone: admin only if the lamp has neither an admin password nor an admin phone,
 * else user. @return PHONE_ROLE_ADMIN (1) or PHONE_ROLE_USER (2)
 */
uint8_t pair_role_for(bool has_admin_password, bool has_admin_phone);

#ifdef __cplusplus
}
#endif
