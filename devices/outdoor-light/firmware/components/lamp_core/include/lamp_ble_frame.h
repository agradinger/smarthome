/*
 * Message framing over BLE GATT packets (writes and notifications), pure C.
 *
 * Every packet starts with one header byte:
 *   bit 7  FIRST  first fragment of a message
 *   bit 6  LAST   last fragment of a message
 *   bit 0-5       fragment index mod 64 (0 in the FIRST fragment, then 1, 2, ... 63, 0, 1, ...)
 * The FIRST fragment carries the total message length (2 bytes, big-endian) right after the header.
 * Messages are 1..BLE_FRAME_MSG_MAX bytes. Packets are at most BLE_FRAME_PACKET_MAX bytes (largest ATT value),
 * so the packet size is min(ATT MTU - 3, 512). The fragmenter puts at least one payload byte into every packet.
 *
 * The reassembler drops the whole message on any error: empty packet, wrong index, fragment without a message in
 * progress (missing FIRST), FIRST shorter than 3 bytes or with index != 0, length 0 or above BLE_FRAME_MSG_MAX,
 * more data than announced, LAST before all data arrived, all data without LAST. A FIRST fragment always starts
 * a new message; a message still in progress is dropped. (Same rules as app/lib/frame.js.)
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_FRAME_MSG_MAX 4096u
#define BLE_FRAME_FIRST 0x80u
#define BLE_FRAME_LAST 0x40u
#define BLE_FRAME_INDEX_MASK 0x3fu
#define BLE_FRAME_HDR_LEN 1u        /**< header byte of every packet */
#define BLE_FRAME_FIRST_HDR_LEN 3u  /**< header byte plus total length in the FIRST packet */
#define BLE_FRAME_ATT_OVERHEAD 3u   /**< ATT bytes of a write/notification: packet size = ATT MTU - 3 */
#define BLE_FRAME_PACKET_MIN 4u     /**< smallest usable packet: FIRST header plus one byte */
#define BLE_FRAME_PACKET_MAX 512u   /**< largest ATT attribute value */

/* ---------------------------------------------------------------- fragmenter */

typedef struct {
    const uint8_t *msg;
    size_t len;
    size_t off;      /**< bytes already sent */
    uint8_t index;   /**< index of the next fragment (mod 64) */
    size_t packet;   /**< bytes per packet */
} ble_frag_t;

/**
 * Prepare fragmenting msg into packets of at most packet_size bytes (ATT MTU - 3).
 * msg must stay valid until the last packet was taken.
 * @return false for len 0, len > BLE_FRAME_MSG_MAX, packet_size outside BLE_FRAME_PACKET_MIN..MAX or NULL
 */
bool ble_frag_init(ble_frag_t *f, const uint8_t *msg, size_t len, size_t packet_size);

/**
 * Next packet.
 * @param out      buffer of at least the packet_size given to ble_frag_init()
 * @return packet length, 0 when all packets were taken
 */
size_t ble_frag_next(ble_frag_t *f, uint8_t *out);

/** Packet size for an ATT MTU: min(mtu - 3, 512), at least 20 (MTU 23 is the BLE minimum). */
size_t ble_frame_packet_size(uint16_t mtu);

/** Number of packets for a message of len bytes (0 if ble_frag_init() would reject it). */
size_t ble_frag_count(size_t len, size_t packet_size);

/* ---------------------------------------------------------------- reassembler */

typedef enum {
    BLE_REASM_MORE,    /**< fragment taken, message not complete yet */
    BLE_REASM_DONE,    /**< message complete: ble_reasm_msg() */
    BLE_REASM_DROPPED, /**< invalid fragment: the message in progress (if any) and this fragment are dropped */
} ble_reasm_result_t;

typedef struct {
    uint8_t buf[BLE_FRAME_MSG_MAX];
    size_t total;       /**< announced length of the message in progress */
    size_t got;         /**< bytes received so far */
    uint8_t next_index; /**< expected index of the next fragment */
    bool active;        /**< a message is in progress */
    bool done;          /**< buf holds a complete message of length total */
    uint32_t dropped;   /**< number of dropped messages and stray fragments, for logging */
} ble_reasm_t;

/** Start empty. */
void ble_reasm_reset(ble_reasm_t *r);

/** Take one packet as received from a GATT write. */
ble_reasm_result_t ble_reasm_push(ble_reasm_t *r, const uint8_t *pkt, size_t len);

/**
 * The complete message after BLE_REASM_DONE; valid until the next ble_reasm_push() or ble_reasm_reset().
 * @return NULL if no complete message is there
 */
const uint8_t *ble_reasm_msg(const ble_reasm_t *r, size_t *len);

#ifdef __cplusplus
}
#endif
