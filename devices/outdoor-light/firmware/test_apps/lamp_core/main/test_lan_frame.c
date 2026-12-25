/* Unit tests for the LAN framing ([len u16 BE][message], shared/components/olp_frame/include/olp_lan_frame.h). */
#include <string.h>

#include "unity.h"
#include "olp_lan_frame.h"

/* large buffers are static: the device test task has a small stack */
static lan_reasm_t s_lan;
static uint8_t s_lan_msg[LAN_FRAME_MSG_MAX];
static uint8_t s_lan_stream[2 * (LAN_FRAME_HDR_LEN + LAN_FRAME_MSG_MAX)];

static void lan_fill(size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; i++) {
        s_lan_msg[i] = (uint8_t)(i * 13u + seed);
    }
}

/* Header and message of len bytes at s_lan_stream + off; returns the bytes written. */
static size_t lan_put(size_t off, size_t len, uint8_t seed)
{
    lan_fill(len, seed);
    TEST_ASSERT_TRUE(lan_frame_header(len, s_lan_stream + off));
    memcpy(s_lan_stream + off + LAN_FRAME_HDR_LEN, s_lan_msg, len);
    return LAN_FRAME_HDR_LEN + len;
}

/* Feed one framed message of len bytes in chunks of chunk bytes; exactly the last chunk completes it. */
static void lan_round_trip(size_t len, size_t chunk)
{
    const size_t total = lan_put(0, len, (uint8_t)len);
    lan_reasm_reset(&s_lan);
    size_t off = 0;
    lan_reasm_result_t res = LAN_REASM_MORE;
    while (off < total) {
        TEST_ASSERT_EQUAL(LAN_REASM_MORE, res); /* nothing completes before the last byte */
        TEST_ASSERT_EQUAL(off > 0, lan_reasm_busy(&s_lan));
        size_t n = total - off < chunk ? total - off : chunk;
        size_t used = 0;
        res = lan_reasm_push(&s_lan, s_lan_stream + off, n, &used);
        TEST_ASSERT_EQUAL_UINT32(n, used);
        off += used;
    }
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, res);
    TEST_ASSERT_FALSE(lan_reasm_busy(&s_lan));
    size_t got = 0;
    const uint8_t *m = lan_reasm_msg(&s_lan, &got);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(len, got);
    TEST_ASSERT_EQUAL_MEMORY(s_lan_msg, m, len);
}

TEST_CASE("lan frame: header is the length big-endian, 1..4096 only", "[lan]")
{
    uint8_t h[LAN_FRAME_HDR_LEN] = { 0xaa, 0xaa };
    TEST_ASSERT_TRUE(lan_frame_header(1, h));
    TEST_ASSERT_EQUAL_HEX8(0x00, h[0]);
    TEST_ASSERT_EQUAL_HEX8(0x01, h[1]);
    TEST_ASSERT_TRUE(lan_frame_header(0x0123, h));
    TEST_ASSERT_EQUAL_HEX8(0x01, h[0]);
    TEST_ASSERT_EQUAL_HEX8(0x23, h[1]);
    TEST_ASSERT_TRUE(lan_frame_header(4096, h));
    TEST_ASSERT_EQUAL_HEX8(0x10, h[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, h[1]);
    TEST_ASSERT_FALSE(lan_frame_header(0, h));
    TEST_ASSERT_FALSE(lan_frame_header(4097, h));
    TEST_ASSERT_FALSE(lan_frame_header(10, NULL));
}

TEST_CASE("lan frame: round trip in chunks of any size", "[lan]")
{
    const size_t lens[] = { 1, 2, 3, 100, 511, 512, 513, 1460, 4095, 4096 };
    const size_t chunks[] = { 1, 2, 3, 7, 64, 1460, 5000 };
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        for (size_t j = 0; j < sizeof(chunks) / sizeof(chunks[0]); j++) {
            lan_round_trip(lens[i], chunks[j]);
        }
    }
}

TEST_CASE("lan frame: length 0 is an error that stays until reset", "[lan]")
{
    const uint8_t zero[] = { 0x00, 0x00, 0x01, 0x05, 0x01 };
    lan_reasm_reset(&s_lan);
    size_t used = 99;
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, zero, sizeof(zero), &used));
    TEST_ASSERT_EQUAL_UINT32(2, used); /* nothing after the bad header is taken */
    TEST_ASSERT_NULL(lan_reasm_msg(&s_lan, NULL));
    TEST_ASSERT_FALSE(lan_reasm_busy(&s_lan));
    /* a valid message afterwards does not help: the frame boundary is lost */
    const size_t n = lan_put(0, 5, 1);
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, s_lan_stream, n, &used));
    TEST_ASSERT_EQUAL_UINT32(0, used);
    /* reset clears it */
    lan_reasm_reset(&s_lan);
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream, n, &used));
    TEST_ASSERT_EQUAL_UINT32(n, used);
}

TEST_CASE("lan frame: length 4097 and above is an error", "[lan]")
{
    const uint8_t over[] = { 0x10, 0x01, 0x02 };
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, over, sizeof(over), &used));
    TEST_ASSERT_EQUAL_UINT32(2, used);
    const uint8_t max[] = { 0xff, 0xff };
    lan_reasm_reset(&s_lan);
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, max, sizeof(max), NULL));
    /* split: the error shows once the second header byte arrives */
    lan_reasm_reset(&s_lan);
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, over, 1, &used));
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan));
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, over + 1, 2, &used));
    TEST_ASSERT_EQUAL_UINT32(1, used);
}

TEST_CASE("lan frame: two messages in one chunk", "[lan]")
{
    size_t total = lan_put(0, 300, 7);
    total += lan_put(total, 4096, 9); /* s_lan_msg now holds the second message */
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream, total, &used));
    TEST_ASSERT_EQUAL_UINT32(LAN_FRAME_HDR_LEN + 300, used);
    size_t got = 0;
    const uint8_t *m = lan_reasm_msg(&s_lan, &got);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(300, got);
    TEST_ASSERT_EQUAL_MEMORY(s_lan_stream + LAN_FRAME_HDR_LEN, m, 300);

    const size_t off = used;
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream + off, total - off, &used));
    TEST_ASSERT_EQUAL_UINT32(total - off, used);
    m = lan_reasm_msg(&s_lan, &got);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(4096, got);
    TEST_ASSERT_EQUAL_MEMORY(s_lan_msg, m, 4096);

    /* the next push releases the message; nothing new is complete */
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream, 0, &used));
    TEST_ASSERT_EQUAL_UINT32(0, used);
    TEST_ASSERT_NULL(lan_reasm_msg(&s_lan, NULL));
    TEST_ASSERT_FALSE(lan_reasm_busy(&s_lan));
}

TEST_CASE("lan frame: a bad length right after a complete message in the same chunk", "[lan]")
{
    size_t total = lan_put(0, 10, 4);
    s_lan_stream[total++] = 0x00; /* length 0 */
    s_lan_stream[total++] = 0x00;
    s_lan_stream[total++] = 0x01;
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream, total, &used));
    TEST_ASSERT_EQUAL_UINT32(LAN_FRAME_HDR_LEN + 10, used); /* the good message is delivered first */
    size_t got = 0;
    TEST_ASSERT_NOT_NULL(lan_reasm_msg(&s_lan, &got));
    TEST_ASSERT_EQUAL_UINT32(10, got);
    const size_t off = used;
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, s_lan_stream + off, total - off, &used));
    TEST_ASSERT_EQUAL_UINT32(LAN_FRAME_HDR_LEN, used);
    TEST_ASSERT_NULL(lan_reasm_msg(&s_lan, NULL));
    TEST_ASSERT_FALSE(lan_reasm_busy(&s_lan));
}

TEST_CASE("lan frame: end of stream mid-body is busy", "[lan]")
{
    lan_put(0, 100, 6);
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream, LAN_FRAME_HDR_LEN, &used));
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan)); /* header only */
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream + LAN_FRAME_HDR_LEN, 99, &used));
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan)); /* one byte missing */
    TEST_ASSERT_NULL(lan_reasm_msg(&s_lan, NULL));
}

TEST_CASE("lan frame: a header split over two chunks", "[lan]")
{
    const size_t total = lan_put(0, 0x0102, 3);
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream, 1, &used));
    TEST_ASSERT_EQUAL_UINT32(1, used);
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan)); /* the end of the stream now would be an error */
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream + 1, 1, &used));
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan));
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream + 2, total - 2, &used));
    size_t got = 0;
    TEST_ASSERT_NOT_NULL(lan_reasm_msg(&s_lan, &got));
    TEST_ASSERT_EQUAL_UINT32(0x0102, got);
}

TEST_CASE("lan frame: reset drops a message in progress", "[lan]")
{
    const size_t total = lan_put(0, 50, 5);
    lan_reasm_reset(&s_lan);
    size_t used = 0;
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, s_lan_stream, 20, &used));
    TEST_ASSERT_TRUE(lan_reasm_busy(&s_lan));
    lan_reasm_reset(&s_lan);
    TEST_ASSERT_FALSE(lan_reasm_busy(&s_lan));
    TEST_ASSERT_NULL(lan_reasm_msg(&s_lan, NULL));
    TEST_ASSERT_EQUAL(LAN_REASM_DONE, lan_reasm_push(&s_lan, s_lan_stream, total, &used));
    size_t got = 0;
    const uint8_t *m = lan_reasm_msg(&s_lan, &got);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(50, got);
    TEST_ASSERT_EQUAL_MEMORY(s_lan_msg, m, 50);
}

TEST_CASE("lan frame: invalid arguments", "[lan]")
{
    size_t used = 7;
    const uint8_t b = 1;
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(NULL, &b, 1, &used));
    TEST_ASSERT_EQUAL_UINT32(0, used);
    lan_reasm_reset(&s_lan);
    TEST_ASSERT_EQUAL(LAN_REASM_ERROR, lan_reasm_push(&s_lan, NULL, 1, &used));
    TEST_ASSERT_EQUAL(LAN_REASM_MORE, lan_reasm_push(&s_lan, NULL, 0, &used));
    TEST_ASSERT_NULL(lan_reasm_msg(NULL, NULL));
    TEST_ASSERT_FALSE(lan_reasm_busy(NULL));
    lan_reasm_reset(NULL); /* no crash */
}
