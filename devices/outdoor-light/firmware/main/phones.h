/*
 * Paired phones of the app (BLE), kept in NVS phones/list (lamp_phone.h blob) and in RAM. Thread-safe (mutex).
 * Keys never leave this module except as a copy for one session derivation; they are never logged.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lamp_phone.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Load the table. Call after settings_init() and a factory reset. A damaged blob counts as empty (logged). */
esp_err_t phones_init(void);

/** Number of phones and of admin phones (either may be NULL). */
void phones_count(uint8_t *total, uint8_t *admins);

/** True if at least one paired phone is an admin phone. */
bool phones_has_admin(void);

/** Copy of the phone with this id (caller wipes rec->key after use). @return false if unknown */
bool phones_get(const uint8_t id[PHONE_ID_LEN], phone_rec_t *rec);

/** Add and save. @return PHONE_OK or the reason; ESP errors of saving as PHONE_ERR_INVALID (logged) */
phone_result_t phones_add(const phone_rec_t *rec);

/** Change the role of a phone and save. @return ESP_ERR_NOT_FOUND if unknown */
esp_err_t phones_set_role(const uint8_t id[PHONE_ID_LEN], uint8_t role);

/**
 * "Sign out as admin": the phone becomes a user phone and is saved (phone_table_drop_admin(): refused while no admin
 * password is set and it is the only admin phone). Check and change happen under one lock.
 * @return PHONE_OK, PHONE_ERR_LAST_ADMIN, PHONE_ERR_NOT_FOUND, or PHONE_ERR_INVALID (also if saving failed, logged)
 */
phone_result_t phones_drop_admin(const uint8_t id[PHONE_ID_LEN], bool admin_password_set);

/** True if a phone with this id exists. */
bool phones_exists(const uint8_t id[PHONE_ID_LEN]);

/** Remove all phones (RAM and NVS). Their app sessions end at their next request. */
esp_err_t phones_forget_all(void);

#ifdef __cplusplus
}
#endif
