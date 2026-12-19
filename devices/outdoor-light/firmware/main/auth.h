/*
 * Login with two passwords and no user names: admin (everything) and user (light only, optional).
 *
 * Password hashes live in the hub blob (NVS hub/data), sessions in NVS hub/sess (only SHA-256 of the token,
 * role and absolute expiry 30 days after login), so a session survives a power cut. Until the clock is
 * synchronised after a boot stored sessions are accepted; the expiry is checked once the time is known.
 *
 * Tokens are passed as base64url strings (cookie value). Nothing here logs passwords, tokens or hashes.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lamp_auth.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_TOKEN_STR_SIZE (AUTH_TOKEN_B64_LEN + 1)

typedef enum {
    AUTH_SETUP_DONE,         /**< admin password exists */
    AUTH_SETUP_CREATE_ADMIN, /**< no admin password, window open: the first visitor sets it */
    AUTH_SETUP_EXPIRED,      /**< no admin password, window closed: unplug the lamp */
    AUTH_SETUP_DAMAGED,      /**< stored data unreadable (e.g. newer schema): factory reset needed */
} auth_setup_t;

typedef enum {
    AUTH_OK,
    AUTH_ERR_INVALID,  /**< password empty or longer than AUTH_PW_MAX */
    AUTH_ERR_WRONG,    /**< wrong password */
    AUTH_ERR_LOCKED,   /**< too many failed logins, see retry_s */
    AUTH_ERR_NO_ADMIN, /**< not set up yet */
    AUTH_ERR_EXISTS,   /**< admin password already set */
    AUTH_ERR_EXPIRED,  /**< setup window closed */
    AUTH_ERR_SAME,     /**< user password equals the admin password */
    AUTH_ERR_INTERNAL, /**< crypto or storage failed */
    AUTH_ERR_DAMAGED,  /**< stored data unreadable: factory reset needed */
} auth_result_t;

/** Load password hashes and sessions from NVS. Call after settings_init(). */
esp_err_t auth_init(void);

auth_setup_t auth_setup_state(void);

/** True if a user password is set. */
bool auth_has_user(void);

/** True if an admin password is set (also if the stored data is damaged: then it is unknown). */
bool auth_has_admin(void);

/** Set the first admin password (setup window only) and log in: token receives the new session. */
auth_result_t auth_setup_admin(const char *password, char token[AUTH_TOKEN_STR_SIZE]);

/**
 * Log in with a password: checks admin and user (always both, constant time).
 * @param role     out: role on success
 * @param token    out: new session on success
 * @param retry_s  out: seconds until the next try for AUTH_ERR_LOCKED (may be NULL)
 */
auth_result_t auth_login(const char *password, auth_role_t *role, char token[AUTH_TOKEN_STR_SIZE],
                         uint32_t *retry_s);

/**
 * Check the admin password without creating a session (app: auth.elevate). Shares the global, persisted lockout
 * with auth_login(): a wrong password counts as a failed login, a right one resets the count.
 * @param retry_s out: seconds until the next try for AUTH_ERR_LOCKED (may be NULL)
 * @return AUTH_OK, AUTH_ERR_WRONG, AUTH_ERR_LOCKED, AUTH_ERR_NO_ADMIN, AUTH_ERR_INVALID or AUTH_ERR_INTERNAL
 */
auth_result_t auth_verify_admin_password(const char *password, uint32_t *retry_s);

/** Role of a valid session token. */
bool auth_check(const char *token, auth_role_t *role);

/** End one session. */
void auth_logout(const char *token);

/**
 * Set the admin or user password (caller is admin). Ends all sessions of that role; for the admin password
 * a new admin session is created for the caller and returned in new_token (may be NULL otherwise).
 */
auth_result_t auth_set_password(auth_role_t role, const char *password, char new_token[AUTH_TOKEN_STR_SIZE]);

/**
 * Set or change the admin password from an admin phone (app: auth.set_admin). The caller is an authenticated admin,
 * so there is no setup window. Ends all admin web sessions and creates none; the login lockout is not touched.
 * @return AUTH_OK, AUTH_ERR_INVALID, AUTH_ERR_SAME (equals the user password), AUTH_ERR_DAMAGED or AUTH_ERR_INTERNAL
 */
auth_result_t auth_set_admin_from_phone(const char *password, bool *changed);

/** Remove the user password and end all user sessions. */
auth_result_t auth_clear_user(void);

/** True once the clock is valid (synchronised now or kept over a software restart). */
bool auth_time_valid(void);

#ifdef __cplusplus
}
#endif
