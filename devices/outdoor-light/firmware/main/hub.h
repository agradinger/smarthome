/*
 * Identity of this lamp and the lamp list of the hub. Stage 1: the hub is this lamp alone.
 *
 * name  user-chosen name (NVS dev/name), default "Outdoor-Light-XXXX" (XXXX as in the setup hotspot)
 * slug  host name derived from the name: <slug> (DHCP name in the router's DNS) and <slug>.local (mDNS)
 * id    station MAC as 12 lower-case hex digits
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Load the name and build slug and id. Call after settings_init(), before net_start(). */
esp_err_t hub_init(void);

const char *hub_name(void);
const char *hub_slug(void);
const char *hub_id(void);

/** Host name a name would give (same fallback as at start). */
void hub_slug_for(const char *name, char *out, size_t size);

/** True if id is the id of this lamp. */
bool hub_is_self(const char *id);

#ifdef __cplusplus
}
#endif
