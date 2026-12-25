/*
 * Message framing over a TCP stream (the light's LAN link, see devices/outdoor-light/firmware/README.md
 * "Gateway link (LAN)"), pure C.
 *
 * Every message is sent as [len u16 big-endian][message] with len 1..LAN_FRAME_MSG_MAX. The message is an OLP1
 * message exactly as over BLE (first byte 0x01 plain or 0x02 sealed); there is no further header.
 *
 * The reassembler takes the stream in chunks of any size (also several messages, or a header split over two
 * chunks). A length of 0 or above LAN_FRAME_MSG_MAX is an error the stream cannot recover from (the frame boundary
 * is lost): it stays in the error state until lan_reasm_reset(), the caller closes the connection. The end of the
 * stream while lan_reasm_busy() is an error as well.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAN_FRAME_HDR_LEN 2u
#define LAN_FRAME_MSG_MAX 4096u /**< same limit as over BLE (BLE_FRAME_MSG_MAX) */

/**
 * The header of a message of len bytes.
 * @return false for len 0 or above LAN_FRAME_MSG_MAX, or out NULL
 */
bool lan_frame_header(size_t len, uint8_t out[LAN_FRAME_HDR_LEN]);

typedef enum {
    LAN_REASM_MORE,  /**< all bytes taken, no message complete */
    LAN_REASM_DONE,  /**< a message is complete (lan_reasm_msg()); bytes after it were not taken */
    LAN_REASM_ERROR, /**< invalid length: close the connection */
} lan_reasm_result_t;

typedef struct {
    uint8_t buf[LAN_FRAME_MSG_MAX];
    uint8_t hdr[LAN_FRAME_HDR_LEN];
    size_t hdr_got; /**< header bytes of the current message received */
    size_t total;   /**< length of the current message (valid once the header is complete) */
    size_t got;     /**< message bytes received */
    bool done;      /**< buf holds a complete message of length total */
    bool error;     /**< invalid length seen: sticky until lan_reasm_reset() */
} lan_reasm_t;

/** Start empty (also clears the error state). */
void lan_reasm_reset(lan_reasm_t *r);

/**
 * Take bytes from the stream. Stops right after a complete message, so the caller handles it and pushes the rest
 * again. A complete message from the previous call is released at the start of the next one.
 * @param used  out: bytes taken from data (may be NULL)
 * @return LAN_REASM_DONE once a message is complete, LAN_REASM_ERROR for an invalid length (also in every later call
 *         until reset, and for r NULL or data NULL with len > 0), else LAN_REASM_MORE
 */
lan_reasm_result_t lan_reasm_push(lan_reasm_t *r, const uint8_t *data, size_t len, size_t *used);

/**
 * The complete message after LAN_REASM_DONE; valid until the next lan_reasm_push() or lan_reasm_reset().
 * @return NULL if no complete message is there
 */
const uint8_t *lan_reasm_msg(const lan_reasm_t *r, size_t *len);

/** True while a message (or its header) is partly received: the end of the stream now is an error. */
bool lan_reasm_busy(const lan_reasm_t *r);

#ifdef __cplusplus
}
#endif
