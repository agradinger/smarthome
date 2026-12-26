/*
 * Operations of the BLE protocol and who may call them, plus the replay counter check. Pure C.
 *
 * Plain ops work without a session: hello, session.start, pair.start, pair.nonce, pair.confirm, pair.cancel.
 * Sealed ops need a session (encrypted message of a paired phone):
 *   schema.get, state.get, state.set   any paired phone (user or admin)
 *   auth.elevate, settings.schema      any paired phone
 *   pair.open, auth.drop               admin phones only
 *   wifi.get, wifi.scan, wifi.set,     admin phones only
 *   wifi.forget, auth.set_admin,
 *   device.get, name.set,
 *   auth.user_get, auth.set_user, auth.clear_user,
 *   phones.get, phones.forget_all,
 *   matrix.test, diag.get, diag.log,
 *   reset.accounts
 * A plain op may also be sent sealed.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CMD_ROLE_NONE = 0,  /**< no session */
    CMD_ROLE_USER = 1,  /**< any paired phone */
    CMD_ROLE_ADMIN = 2, /**< admin phone */
} cmd_role_t;

typedef struct {
    const char *name;
    cmd_role_t role; /**< least role of the caller */
    bool sealed;     /**< must arrive in a session */
} cmd_op_t;

typedef enum {
    CMD_OP_OK,
    CMD_OP_UNKNOWN,       /**< "unknown_op" */
    CMD_OP_AUTH_REQUIRED, /**< sealed op sent plain: "auth_required" */
    CMD_OP_FORBIDDEN,     /**< role too low: "forbidden" */
} cmd_op_check_t;

/** Number of ops in the table. */
size_t cmd_op_count(void);

/** Op number i (0..cmd_op_count()-1), NULL beyond. */
const cmd_op_t *cmd_op_at(size_t i);

/** Op by name (exact match), NULL if unknown. */
const cmd_op_t *cmd_op_find(const char *name);

/**
 * May this op run?
 * @param name    op name from the message (NULL counts as unknown)
 * @param sealed  true if the message came in a session
 * @param role    role of the session; ignored for plain messages (no session, CMD_ROLE_NONE)
 * @param op      out: the op on CMD_OP_OK (may be NULL)
 */
cmd_op_check_t cmd_op_check(const char *name, bool sealed, cmd_role_t role, const cmd_op_t **op);

/** Error code string for the reply: "unknown_op", "auth_required", "forbidden"; NULL for CMD_OP_OK. */
const char *cmd_op_error(cmd_op_check_t check);

/* ---------------------------------------------------------------- replay counter */

typedef struct {
    uint64_t last; /**< highest accepted counter */
    bool any;      /**< a counter was accepted already */
} cmd_counter_t;

/** Fresh session: any first counter is accepted (also 0). */
void cmd_counter_reset(cmd_counter_t *c);

/** True if rx is strictly greater than the last accepted counter (or the first one). Changes nothing. */
bool cmd_counter_ok(const cmd_counter_t *c, uint64_t rx);

/**
 * Remember rx as the last accepted counter. Call only after the message was authenticated (tag checked),
 * so a forged message cannot move the counter. @return false (and nothing changes) if !cmd_counter_ok()
 */
bool cmd_counter_commit(cmd_counter_t *c, uint64_t rx);

/* ---------------------------------------------------------------- request size */

/**
 * True if the JSON text nests arrays/objects at most max_depth levels deep. Brackets inside strings (with
 * escapes) do not count; the text is not validated otherwise. Checked before cJSON parses a request, because
 * cJSON recurses once per level and the worker stack is small.
 */
bool cmd_json_depth_ok(const char *text, size_t len, int max_depth);

#ifdef __cplusplus
}
#endif
