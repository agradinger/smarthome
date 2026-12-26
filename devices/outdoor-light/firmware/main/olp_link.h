/*
 * OLP1 over any link: the transport-neutral part of the app protocol (lamp_olp1.h, lamp_cmd_ops.h).
 *
 * A transport (ble.c: Bluetooth connections, lan.c: gateway links over TCP) reassembles complete messages
 * ([kind][body]: 0x01 plain JSON, 0x02 sealed) and hands them to olp_link_submit(); it never parses them. The task
 * olp_worker decrypts, parses and answers them and sends replies and events back through the transport of the
 * message (a switch on olp_link_t: ble_send() or lan_send()).
 *
 * Every peer (one Bluetooth connection or one gateway link) is (link, conn, gen): gen changes with every connection,
 * so a late answer never reaches a later peer. A session of a paired phone (phones.h) belongs to exactly one peer:
 * it ends and its keys are wiped when the peer leaves (olp_link_peer_close()) or its phone is forgotten; counters
 * are per session. At most OLP_LINK_PEERS_MAX peers per link, so at most 4 sessions.
 *
 * hello, session.start, pair.*, auth.elevate and auth.drop are answered here; every other op runs in ops.c
 * (OPS_VIA_BLE or OPS_VIA_LAN). Over a gateway link hello has no mtu and pair.start/nonce/confirm/cancel answer "ble_only": pairing
 * needs the phone next to the light (RSSI measured by ble.c). Sessions get sealed state events
 * {"ev":"state","values":{...}} and settings events {"ev":"settings","ids":[...]} (ops_notify()), each at most every
 * 100 ms. A message dropped because its link's queue is full is answered with a plain "busy" without id: Bluetooth
 * has at most 6 messages waiting in total, each gateway link slot at most 2 (counted per slot, also for messages of a
 * peer that already left), so Bluetooth always keeps its 6 places.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OLP_LINK_BLE, /**< a Bluetooth connection: conn is the NimBLE connection handle */
    OLP_LINK_LAN, /**< a gateway link (lan.h): conn is the link slot */
} olp_link_t;

/** Peers per link (Bluetooth connections, gateway links). */
#define OLP_LINK_PEERS_MAX 2

/**
 * Queue, olp_worker and the light and settings listeners (the slots ble.c used before).
 * Call after light_init(), hub_init(), auth_init(), phones_init(), pair_init() and ops_init(), before ble_start().
 */
esp_err_t olp_link_start(void);

/**
 * A peer connected (any task, never blocks). Its messages are taken from now on.
 * @return ESP_ERR_NO_MEM if the link has no free peer slot, ESP_ERR_INVALID_STATE before olp_link_start()
 */
esp_err_t olp_link_peer_open(olp_link_t link, uint16_t conn, uint32_t gen);

/** A peer left (any task, never blocks): its session and a pairing run of it end soon in olp_worker. */
void olp_link_peer_close(olp_link_t link, uint16_t conn, uint32_t gen);

/**
 * A complete message of the peer (any task, never blocks; the message is copied). Messages of unknown peers are
 * ignored; if the link's queue is full the message is dropped and the peer gets a plain "busy".
 */
void olp_link_submit(olp_link_t link, uint16_t conn, uint32_t gen, const uint8_t *msg, size_t len);

/**
 * True while the peer has a session whose phone proved its key: its first sealed request passed tag, counter and
 * phone checks (any task). session.start alone does not count (a phone id is no secret); false again once the
 * session ends.
 */
bool olp_link_authenticated(olp_link_t link, uint16_t conn, uint32_t gen);

#ifdef __cplusplus
}
#endif
