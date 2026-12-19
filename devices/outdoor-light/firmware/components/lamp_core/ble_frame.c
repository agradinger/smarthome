#include "lamp_ble_frame.h"

#include <string.h>

bool ble_frag_init(ble_frag_t *f, const uint8_t *msg, size_t len, size_t packet_size)
{
    if (f == NULL || msg == NULL || len == 0 || len > BLE_FRAME_MSG_MAX || packet_size < BLE_FRAME_PACKET_MIN ||
        packet_size > BLE_FRAME_PACKET_MAX) {
        return false;
    }
    f->msg = msg;
    f->len = len;
    f->off = 0;
    f->index = 0;
    f->packet = packet_size;
    return true;
}

size_t ble_frag_next(ble_frag_t *f, uint8_t *out)
{
    if (f == NULL || out == NULL || f->msg == NULL || f->off >= f->len) {
        return 0;
    }
    const bool first = f->off == 0;
    const size_t hdr = first ? BLE_FRAME_FIRST_HDR_LEN : BLE_FRAME_HDR_LEN;
    size_t chunk = f->packet - hdr;
    if (chunk > f->len - f->off) {
        chunk = f->len - f->off;
    }
    const bool last = f->off + chunk == f->len;
    uint8_t h = (uint8_t)(f->index & BLE_FRAME_INDEX_MASK);
    if (first) {
        h |= BLE_FRAME_FIRST;
        out[1] = (uint8_t)(f->len >> 8);
        out[2] = (uint8_t)(f->len & 0xffu);
    }
    if (last) {
        h |= BLE_FRAME_LAST;
    }
    out[0] = h;
    memcpy(out + hdr, f->msg + f->off, chunk);
    f->off += chunk;
    f->index = (uint8_t)((f->index + 1u) & BLE_FRAME_INDEX_MASK);
    return hdr + chunk;
}

size_t ble_frame_packet_size(uint16_t mtu)
{
    const size_t min = 23u - BLE_FRAME_ATT_OVERHEAD;
    if (mtu < 23u) {
        return min;
    }
    const size_t p = (size_t)mtu - BLE_FRAME_ATT_OVERHEAD;
    return p > BLE_FRAME_PACKET_MAX ? BLE_FRAME_PACKET_MAX : p;
}

size_t ble_frag_count(size_t len, size_t packet_size)
{
    if (len == 0 || len > BLE_FRAME_MSG_MAX || packet_size < BLE_FRAME_PACKET_MIN || packet_size > BLE_FRAME_PACKET_MAX) {
        return 0;
    }
    const size_t first = packet_size - BLE_FRAME_FIRST_HDR_LEN;
    if (len <= first) {
        return 1;
    }
    const size_t rest = packet_size - BLE_FRAME_HDR_LEN;
    return 1 + (len - first + rest - 1) / rest;
}

void ble_reasm_reset(ble_reasm_t *r)
{
    if (r == NULL) {
        return;
    }
    r->total = 0;
    r->got = 0;
    r->next_index = 0;
    r->active = false;
    r->done = false;
}

static ble_reasm_result_t drop(ble_reasm_t *r)
{
    ble_reasm_reset(r);
    r->dropped++;
    return BLE_REASM_DROPPED;
}

ble_reasm_result_t ble_reasm_push(ble_reasm_t *r, const uint8_t *pkt, size_t len)
{
    if (r == NULL) {
        return BLE_REASM_DROPPED;
    }
    r->done = false;
    if (pkt == NULL || len < BLE_FRAME_HDR_LEN) {
        return drop(r);
    }
    const uint8_t h = pkt[0];
    const bool first = (h & BLE_FRAME_FIRST) != 0;
    const bool last = (h & BLE_FRAME_LAST) != 0;
    const uint8_t index = (uint8_t)(h & BLE_FRAME_INDEX_MASK);
    size_t hdr = BLE_FRAME_HDR_LEN;

    if (first) {
        if (r->active) {
            r->dropped++; /* the unfinished message is replaced */
        }
        ble_reasm_reset(r);
        if (len < BLE_FRAME_FIRST_HDR_LEN || index != 0) {
            return drop(r);
        }
        const size_t total = ((size_t)pkt[1] << 8) | pkt[2];
        if (total == 0 || total > BLE_FRAME_MSG_MAX) {
            return drop(r);
        }
        r->total = total;
        r->active = true;
        hdr = BLE_FRAME_FIRST_HDR_LEN;
    } else if (!r->active || index != r->next_index) {
        return drop(r);
    }

    const size_t payload = len - hdr;
    if (payload > r->total - r->got) {
        return drop(r);
    }
    memcpy(r->buf + r->got, pkt + hdr, payload);
    r->got += payload;
    r->next_index = (uint8_t)((index + 1u) & BLE_FRAME_INDEX_MASK);

    if (r->got < r->total) {
        return last ? drop(r) : BLE_REASM_MORE; /* LAST too early */
    }
    if (!last) {
        return drop(r); /* all data, but no LAST */
    }
    r->active = false;
    r->done = true;
    return BLE_REASM_DONE;
}

const uint8_t *ble_reasm_msg(const ble_reasm_t *r, size_t *len)
{
    if (r == NULL || !r->done) {
        return NULL;
    }
    if (len != NULL) {
        *len = r->total;
    }
    return r->buf;
}
