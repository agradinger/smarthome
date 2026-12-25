/*
 * Gateway link (LAN): the light's end of the BLE gateway (devices/gateway/README.md; rules in the firmware README,
 * "Gateway link (LAN)").
 *
 * TCP port LAN_PORT. Each message is [len u16 BE][OLP1 message] (olp_lan_frame.h), len 1..4096; a bad length or
 * the end of the stream mid-message closes the link. Complete messages go to olp_link_submit() (OLP_LINK_LAN, link
 * slot, generation), answers come back through lan_send(). One task ("lan") serves everything with select().
 *
 * - lan_start() is called by app_main() after web_start() in normal mode only (never in the setup hotspot). It only
 *   arms a 1 s timer; the task, its stack and its buffers are created once HTTPS runs (web_is_running()), so the LAN
 *   link never delays HTTPS or the OTA confirmation and takes no memory in Bluetooth-only mode.
 * - At most LAN_LINKS_MAX links; while they are open the task does not accept() (a further connection waits in the
 *   backlog of 1, unanswered).
 * - A link that is not authenticated (olp_link_authenticated(): a session whose phone sent a valid sealed request)
 *   for LAN_IDLE_MS is closed: LAN_IDLE_MS after accept(), or after its session ended.
 * - TCP_NODELAY, keepalive 30 s idle / 10 s interval / 3 probes. A link that is not authenticated must take every
 *   frame at once (MSG_DONTWAIT), else it is closed; an authenticated link gets at most 1 s per frame, else it is
 *   closed. So only a paired phone can make the worker wait, and only once per session.
 *
 * Sockets (CONFIG_LWIP_MAX_SOCKETS 20, unchanged): HTTPS 6 + listener + control = 8, redirect 3 + 2 = 5, LAN
 * listener + 2 links = 3: 16 of 20 (a connection waiting in the backlog holds one more netconn). mDNS and SNTP use raw
 * PCBs. Nothing of a message is logged, only sizes and errors.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAN_PORT 4280
#define LAN_STR_(x) #x
#define LAN_STR(x) LAN_STR_(x)
#define LAN_PORT_TEXT LAN_STR(LAN_PORT) /**< "4280": mDNS TXT olp */
#define LAN_LINKS_MAX 2
#define LAN_IDLE_MS 10000               /**< time for a successful session.start after accept() */

/** Arm the start of the gateway links (task and port once HTTPS runs). Normal mode only, after web_start(). */
esp_err_t lan_start(void);

/**
 * Send one message to the link (conn = link slot) if it is still generation gen. Blocks at most about 1 s; a send
 * that does not finish closes the link. Called by olp_worker.
 * @return ESP_ERR_INVALID_STATE if the link is gone, ESP_ERR_INVALID_ARG for len 0 or above 4096, ESP_ERR_TIMEOUT
 *         or ESP_FAIL if sending failed (the link is closed)
 */
esp_err_t lan_send(uint16_t conn, uint32_t gen, const uint8_t *msg, size_t len);

/** Open gateway links right now (diagnostics). */
int lan_link_count(void);

#ifdef __cplusplus
}
#endif
