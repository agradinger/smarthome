#include "lamp_pair_gate.h"

#include <stddef.h>
#include <string.h>

#include "lamp_phone.h"

/* An active run whose timeout passed no longer blocks others. */
static bool run_alive(const pair_gate_t *g, int64_t now_ms)
{
    return g->run_active && now_ms < g->run_until_ms;
}

void pair_gate_init(pair_gate_t *g, bool is_poweron, int64_t now_ms, int64_t window_ms, uint8_t max_runs)
{
    if (g == NULL) {
        return;
    }
    memset(g, 0, sizeof(*g));
    g->window_ms = window_ms > 0 ? window_ms : PAIR_GATE_WINDOW_MS;
    g->max_runs = max_runs > 0 ? max_runs : (uint8_t)PAIR_GATE_MAX_RUNS;
    if (is_poweron) {
        g->open = true;
        g->open_until_ms = now_ms + g->window_ms;
    }
}

void pair_gate_open_admin(pair_gate_t *g, int64_t now_ms)
{
    if (g == NULL) {
        return;
    }
    g->open = true;
    g->open_until_ms = now_ms + g->window_ms;
    if (run_alive(g, now_ms)) {
        g->runs_used = 1; /* the active run keeps its slot */
    } else {
        g->runs_used = 0;
        g->run_active = false;
    }
}

bool pair_gate_is_open(const pair_gate_t *g, int64_t now_ms)
{
    return g != NULL && g->open && now_ms < g->open_until_ms;
}

uint8_t pair_gate_runs_left(const pair_gate_t *g, int64_t now_ms)
{
    if (!pair_gate_is_open(g, now_ms) || g->runs_used >= g->max_runs) {
        return 0;
    }
    return (uint8_t)(g->max_runs - g->runs_used);
}

pair_gate_result_t pair_gate_begin(pair_gate_t *g, uint16_t conn, bool near, int64_t now_ms)
{
    if (!pair_gate_is_open(g, now_ms)) {
        return PAIR_GATE_CLOSED;
    }
    if (run_alive(g, now_ms)) {
        return PAIR_GATE_BUSY;
    }
    if (g->runs_used >= g->max_runs) {
        return PAIR_GATE_NO_RUNS;
    }
    if (!near) {
        return PAIR_GATE_TOO_FAR; /* checked last: refused without using up a run */
    }
    g->runs_used++;
    g->run_active = true;
    g->run_conn = conn;
    g->run_until_ms = now_ms + PAIR_GATE_RUN_TIMEOUT_MS;
    return PAIR_GATE_OK;
}

bool pair_gate_run_valid(const pair_gate_t *g, uint16_t conn, int64_t now_ms)
{
    return g != NULL && run_alive(g, now_ms) && g->run_conn == conn;
}

void pair_gate_end(pair_gate_t *g, uint16_t conn)
{
    if (g != NULL && g->run_active && g->run_conn == conn) {
        g->run_active = false;
    }
}

bool pair_rssi_near(bool have, int rssi, int min_rssi)
{
    if (min_rssi <= PAIR_RSSI_OFF) {
        return true;
    }
    if (!have || rssi == PAIR_RSSI_UNAVAILABLE) {
        return false;
    }
    return rssi >= min_rssi;
}

uint8_t pair_role_for(bool has_admin_password, bool has_admin_phone)
{
    return (!has_admin_password && !has_admin_phone) ? PHONE_ROLE_ADMIN : PHONE_ROLE_USER;
}
