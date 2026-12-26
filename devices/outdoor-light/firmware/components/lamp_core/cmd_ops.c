#include "lamp_cmd_ops.h"

#include <string.h>

static const cmd_op_t s_ops[] = {
    { "hello", CMD_ROLE_NONE, false },
    { "session.start", CMD_ROLE_NONE, false },
    { "pair.start", CMD_ROLE_NONE, false },
    { "pair.nonce", CMD_ROLE_NONE, false },
    { "pair.confirm", CMD_ROLE_NONE, false },
    { "pair.cancel", CMD_ROLE_NONE, false },
    { "schema.get", CMD_ROLE_USER, true },
    { "state.get", CMD_ROLE_USER, true },
    { "state.set", CMD_ROLE_USER, true },
    { "auth.elevate", CMD_ROLE_USER, true },
    { "auth.drop", CMD_ROLE_ADMIN, true },
    { "pair.open", CMD_ROLE_ADMIN, true },
    { "settings.schema", CMD_ROLE_USER, true },
    { "wifi.get", CMD_ROLE_ADMIN, true },
    { "wifi.scan", CMD_ROLE_ADMIN, true },
    { "wifi.set", CMD_ROLE_ADMIN, true },
    { "wifi.forget", CMD_ROLE_ADMIN, true },
    { "auth.set_admin", CMD_ROLE_ADMIN, true },
    { "device.get", CMD_ROLE_ADMIN, true },
    { "name.set", CMD_ROLE_ADMIN, true },
    { "auth.user_get", CMD_ROLE_ADMIN, true },
    { "auth.set_user", CMD_ROLE_ADMIN, true },
    { "auth.clear_user", CMD_ROLE_ADMIN, true },
    { "phones.get", CMD_ROLE_ADMIN, true },
    { "phones.forget_all", CMD_ROLE_ADMIN, true },
    { "matrix.test", CMD_ROLE_ADMIN, true },
    { "diag.get", CMD_ROLE_ADMIN, true },
    { "diag.log", CMD_ROLE_ADMIN, true },
    { "reset.accounts", CMD_ROLE_ADMIN, true },
};

size_t cmd_op_count(void)
{
    return sizeof(s_ops) / sizeof(s_ops[0]);
}

const cmd_op_t *cmd_op_at(size_t i)
{
    return i < cmd_op_count() ? &s_ops[i] : NULL;
}

const cmd_op_t *cmd_op_find(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < cmd_op_count(); i++) {
        if (strcmp(s_ops[i].name, name) == 0) {
            return &s_ops[i];
        }
    }
    return NULL;
}

cmd_op_check_t cmd_op_check(const char *name, bool sealed, cmd_role_t role, const cmd_op_t **op)
{
    if (op != NULL) {
        *op = NULL;
    }
    const cmd_op_t *o = cmd_op_find(name);
    if (o == NULL) {
        return CMD_OP_UNKNOWN;
    }
    const cmd_role_t caller = sealed ? role : CMD_ROLE_NONE;
    if (o->sealed && (!sealed || caller == CMD_ROLE_NONE)) {
        return CMD_OP_AUTH_REQUIRED;
    }
    if (caller < o->role) {
        return CMD_OP_FORBIDDEN;
    }
    if (op != NULL) {
        *op = o;
    }
    return CMD_OP_OK;
}

const char *cmd_op_error(cmd_op_check_t check)
{
    switch (check) {
    case CMD_OP_UNKNOWN:
        return "unknown_op";
    case CMD_OP_AUTH_REQUIRED:
        return "auth_required";
    case CMD_OP_FORBIDDEN:
        return "forbidden";
    case CMD_OP_OK:
    default:
        return NULL;
    }
}

void cmd_counter_reset(cmd_counter_t *c)
{
    if (c != NULL) {
        c->last = 0;
        c->any = false;
    }
}

bool cmd_counter_ok(const cmd_counter_t *c, uint64_t rx)
{
    return c != NULL && (!c->any || rx > c->last);
}

bool cmd_counter_commit(cmd_counter_t *c, uint64_t rx)
{
    if (!cmd_counter_ok(c, rx)) {
        return false;
    }
    c->last = rx;
    c->any = true;
    return true;
}

bool cmd_json_depth_ok(const char *text, size_t len, int max_depth)
{
    if (text == NULL) {
        return false;
    }
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (size_t i = 0; i < len; i++) {
        const char ch = text[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
        } else if (ch == '"') {
            in_string = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > max_depth) {
                return false;
            }
        } else if ((ch == '}' || ch == ']') && depth > 0) {
            depth--;
        }
    }
    return true;
}
