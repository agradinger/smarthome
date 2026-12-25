#include "olp_lan_frame.h"

#include <string.h>

bool lan_frame_header(size_t len, uint8_t out[LAN_FRAME_HDR_LEN])
{
    if (out == NULL || len == 0 || len > LAN_FRAME_MSG_MAX) {
        return false;
    }
    out[0] = (uint8_t)(len >> 8);
    out[1] = (uint8_t)(len & 0xffu);
    return true;
}

void lan_reasm_reset(lan_reasm_t *r)
{
    if (r == NULL) {
        return;
    }
    r->hdr_got = 0;
    r->total = 0;
    r->got = 0;
    r->done = false;
    r->error = false;
}

lan_reasm_result_t lan_reasm_push(lan_reasm_t *r, const uint8_t *data, size_t len, size_t *used)
{
    if (used != NULL) {
        *used = 0;
    }
    if (r == NULL || (data == NULL && len > 0) || r->error) {
        return LAN_REASM_ERROR;
    }
    if (r->done) {
        /* the previous message was handled: the next one starts with a header */
        r->done = false;
        r->hdr_got = 0;
        r->total = 0;
        r->got = 0;
    }
    size_t off = 0;
    while (off < len) {
        if (r->hdr_got < LAN_FRAME_HDR_LEN) {
            r->hdr[r->hdr_got++] = data[off++];
            if (r->hdr_got == LAN_FRAME_HDR_LEN) {
                r->total = ((size_t)r->hdr[0] << 8) | r->hdr[1];
                if (r->total == 0 || r->total > LAN_FRAME_MSG_MAX) {
                    r->error = true;
                    break;
                }
            }
            continue;
        }
        size_t take = r->total - r->got;
        if (take > len - off) {
            take = len - off;
        }
        memcpy(r->buf + r->got, data + off, take);
        r->got += take;
        off += take;
        if (r->got == r->total) {
            r->done = true;
            break;
        }
    }
    if (used != NULL) {
        *used = off;
    }
    if (r->error) {
        return LAN_REASM_ERROR;
    }
    return r->done ? LAN_REASM_DONE : LAN_REASM_MORE;
}

const uint8_t *lan_reasm_msg(const lan_reasm_t *r, size_t *len)
{
    if (r == NULL || !r->done) {
        return NULL;
    }
    if (len != NULL) {
        *len = r->total;
    }
    return r->buf;
}

bool lan_reasm_busy(const lan_reasm_t *r)
{
    return r != NULL && !r->done && !r->error && r->hdr_got > 0;
}
