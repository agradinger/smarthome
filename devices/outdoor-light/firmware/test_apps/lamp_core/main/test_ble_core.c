/* Unit tests for the BLE framing, the pairing gate, the phone table, the op table and the replay counter. */
#include <string.h>

#include "unity.h"
#include "lamp_ble_frame.h"
#include "lamp_cmd_ops.h"
#include "lamp_pair_gate.h"
#include "lamp_phone.h"

/* large buffers are static: the device test task has a small stack */
static ble_reasm_t s_reasm;
static uint8_t s_msg[BLE_FRAME_MSG_MAX + 1];
static uint8_t s_pkt[520];

static void fill_msg(size_t len)
{
    for (size_t i = 0; i < len; i++) {
        s_msg[i] = (uint8_t)(i * 7u + 3u);
    }
}

/* Fragment s_msg[0..len) and feed every packet to the reassembler; checks headers and sizes on the way. */
static void round_trip(size_t len, size_t packet)
{
    fill_msg(len);
    ble_frag_t f;
    TEST_ASSERT_TRUE(ble_frag_init(&f, s_msg, len, packet));
    ble_reasm_reset(&s_reasm);
    size_t n = 0;
    size_t plen;
    ble_reasm_result_t res = BLE_REASM_MORE;
    while ((plen = ble_frag_next(&f, s_pkt)) > 0) {
        TEST_ASSERT_TRUE(plen <= packet);
        const uint8_t h = s_pkt[0];
        TEST_ASSERT_EQUAL_UINT8(n % 64u, h & BLE_FRAME_INDEX_MASK);
        TEST_ASSERT_EQUAL(n == 0, (h & BLE_FRAME_FIRST) != 0);
        if (n == 0) {
            TEST_ASSERT_EQUAL_UINT32(len, ((uint32_t)s_pkt[1] << 8) | s_pkt[2]);
        }
        TEST_ASSERT_EQUAL(BLE_REASM_MORE, res); /* nothing completes before the last packet */
        res = ble_reasm_push(&s_reasm, s_pkt, plen);
        n++;
        TEST_ASSERT_EQUAL(res == BLE_REASM_DONE, (h & BLE_FRAME_LAST) != 0);
    }
    TEST_ASSERT_EQUAL(BLE_REASM_DONE, res);
    TEST_ASSERT_EQUAL_UINT32(ble_frag_count(len, packet), n);
    size_t got = 0;
    const uint8_t *m = ble_reasm_msg(&s_reasm, &got);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_EQUAL_UINT32(len, got);
    TEST_ASSERT_EQUAL_MEMORY(s_msg, m, len);
    TEST_ASSERT_EQUAL_UINT32(0, s_reasm.dropped);
}

TEST_CASE("ble frame: round trip at MTU 23, 185 and 517", "[ble]")
{
    const size_t mtus[] = { 23, 185, 517 };
    const size_t lens[] = { 1, 17, 18, 19, 179, 180, 181, 509, 510, 1000, 4095, 4096 };
    for (size_t i = 0; i < sizeof(mtus) / sizeof(mtus[0]); i++) {
        for (size_t j = 0; j < sizeof(lens) / sizeof(lens[0]); j++) {
            round_trip(lens[j], ble_frame_packet_size((uint16_t)mtus[i]));
        }
    }
    /* MTU 23: 17 bytes in the first packet, 19 in every further one; 4096 bytes need 216 packets (index wraps) */
    TEST_ASSERT_EQUAL_UINT32(1, ble_frag_count(17, 20));
    TEST_ASSERT_EQUAL_UINT32(2, ble_frag_count(18, 20));
    TEST_ASSERT_EQUAL_UINT32(2, ble_frag_count(36, 20));
    TEST_ASSERT_EQUAL_UINT32(3, ble_frag_count(37, 20));
    TEST_ASSERT_EQUAL_UINT32(1 + (4096 - 17 + 18) / 19, ble_frag_count(4096, 20));
    /* MTU 517: packets are capped at 512 (largest ATT value), 509 bytes fit into the first */
    TEST_ASSERT_EQUAL_UINT32(20, ble_frame_packet_size(23));
    TEST_ASSERT_EQUAL_UINT32(182, ble_frame_packet_size(185));
    TEST_ASSERT_EQUAL_UINT32(512, ble_frame_packet_size(517));
    TEST_ASSERT_EQUAL_UINT32(20, ble_frame_packet_size(0));
    TEST_ASSERT_EQUAL_UINT32(1, ble_frag_count(509, 512));
    TEST_ASSERT_EQUAL_UINT32(2, ble_frag_count(510, 512));
    TEST_ASSERT_EQUAL_UINT32(0, ble_frag_count(10, 513));
}

TEST_CASE("ble frame: fragmenter rejects empty, too long and tiny packets", "[ble]")
{
    ble_frag_t f;
    fill_msg(10);
    TEST_ASSERT_FALSE(ble_frag_init(&f, s_msg, 0, 20));
    TEST_ASSERT_FALSE(ble_frag_init(&f, s_msg, BLE_FRAME_MSG_MAX + 1, 20));
    TEST_ASSERT_FALSE(ble_frag_init(&f, s_msg, 10, 3));
    TEST_ASSERT_FALSE(ble_frag_init(&f, s_msg, 10, BLE_FRAME_PACKET_MAX + 1));
    TEST_ASSERT_FALSE(ble_frag_init(&f, NULL, 10, 20));
    TEST_ASSERT_FALSE(ble_frag_init(NULL, s_msg, 10, 20));
    TEST_ASSERT_EQUAL_UINT32(0, ble_frag_count(0, 20));
    TEST_ASSERT_EQUAL_UINT32(0, ble_frag_count(BLE_FRAME_MSG_MAX + 1, 20));
    /* smallest packet: one byte per FIRST packet, three per further one */
    TEST_ASSERT_TRUE(ble_frag_init(&f, s_msg, 4, 4));
    TEST_ASSERT_EQUAL_UINT32(4, ble_frag_next(&f, s_pkt));
    TEST_ASSERT_EQUAL_HEX8(BLE_FRAME_FIRST | 0, s_pkt[0]);
    TEST_ASSERT_EQUAL_UINT32(4, ble_frag_next(&f, s_pkt));
    TEST_ASSERT_EQUAL_HEX8(BLE_FRAME_LAST | 1, s_pkt[0]);
    TEST_ASSERT_EQUAL_UINT32(0, ble_frag_next(&f, s_pkt));
    /* single packet: FIRST and LAST, length big-endian */
    TEST_ASSERT_TRUE(ble_frag_init(&f, s_msg, 3, 20));
    TEST_ASSERT_EQUAL_UINT32(6, ble_frag_next(&f, s_pkt));
    TEST_ASSERT_EQUAL_HEX8(0xc0, s_pkt[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, s_pkt[1]);
    TEST_ASSERT_EQUAL_HEX8(0x03, s_pkt[2]);
}

/* Packets of a 40-byte message at packet size 20: [0] FIRST 17 bytes, [1] 19 bytes, [2] LAST 4 bytes. */
static size_t pkt_first(uint8_t *p, uint16_t total, size_t payload)
{
    p[0] = BLE_FRAME_FIRST;
    p[1] = (uint8_t)(total >> 8);
    p[2] = (uint8_t)(total & 0xff);
    memset(p + 3, 0x41, payload);
    return 3 + payload;
}

static size_t pkt_next(uint8_t *p, uint8_t hdr, size_t payload)
{
    p[0] = hdr;
    memset(p + 1, 0x42, payload);
    return 1 + payload;
}

TEST_CASE("ble frame: reassembler drops bad index, missing FIRST, too long, LAST early or late", "[ble]")
{
    uint8_t p[32];
    size_t n;
    ble_reasm_reset(&s_reasm);
    s_reasm.dropped = 0;

    /* missing FIRST */
    n = pkt_next(p, BLE_FRAME_LAST | 1, 4);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));
    TEST_ASSERT_NULL(ble_reasm_msg(&s_reasm, NULL));

    /* bad index: 2 instead of 1 */
    n = pkt_first(p, 40, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, 2, 19);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));
    /* the rest of that message is dropped too: no message in progress */
    n = pkt_next(p, BLE_FRAME_LAST | 2, 4);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* FIRST with an index other than 0 */
    n = pkt_first(p, 10, 10);
    p[0] |= BLE_FRAME_LAST | 1;
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* over 4096 and length 0 */
    n = pkt_first(p, BLE_FRAME_MSG_MAX + 1, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));
    n = pkt_first(p, 0, 0);
    p[0] |= BLE_FRAME_LAST;
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* LAST too early: 17 + 19 of 40 bytes */
    n = pkt_first(p, 40, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, BLE_FRAME_LAST | 1, 19);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* LAST too late: all 40 bytes, but no LAST */
    n = pkt_first(p, 40, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, 1, 19);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, 2, 4);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* more data than announced */
    n = pkt_first(p, 20, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, BLE_FRAME_LAST | 1, 4);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, n));

    /* empty packet, FIRST without full length */
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, 0));
    n = pkt_first(p, 40, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(&s_reasm, p, 2));

    /* fragments without payload are allowed (as in app/lib/frame.js), they only advance the index */
    n = pkt_first(p, 2, 0);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, 1, 0);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_next(p, BLE_FRAME_LAST | 2, 2);
    TEST_ASSERT_EQUAL(BLE_REASM_DONE, ble_reasm_push(&s_reasm, p, n));

    /* a new FIRST replaces an unfinished message; the new one completes */
    n = pkt_first(p, 40, 17);
    TEST_ASSERT_EQUAL(BLE_REASM_MORE, ble_reasm_push(&s_reasm, p, n));
    n = pkt_first(p, 5, 5);
    p[0] |= BLE_FRAME_LAST;
    TEST_ASSERT_EQUAL(BLE_REASM_DONE, ble_reasm_push(&s_reasm, p, n));
    size_t len = 0;
    TEST_ASSERT_NOT_NULL(ble_reasm_msg(&s_reasm, &len));
    TEST_ASSERT_EQUAL_UINT32(5, len);
    TEST_ASSERT_TRUE(s_reasm.dropped > 0);

    /* after all this a normal message still works */
    s_reasm.dropped = 0;
    round_trip(40, 20);
    TEST_ASSERT_EQUAL(BLE_REASM_DROPPED, ble_reasm_push(NULL, p, n));
}

/* ---------------------------------------------------------------- gate */

#define T0 1000000LL

TEST_CASE("pair gate: open after power-on only, closes after 5 min", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, false, T0, 0, 0);
    TEST_ASSERT_FALSE(pair_gate_is_open(&g, T0));
    TEST_ASSERT_EQUAL_UINT8(0, pair_gate_runs_left(&g, T0));
    TEST_ASSERT_EQUAL(PAIR_GATE_CLOSED, pair_gate_begin(&g, 1, true, T0));

    pair_gate_init(&g, true, T0, 0, 0);
    TEST_ASSERT_TRUE(pair_gate_is_open(&g, T0));
    TEST_ASSERT_EQUAL_UINT8(3, pair_gate_runs_left(&g, T0));
    TEST_ASSERT_TRUE(pair_gate_is_open(&g, T0 + PAIR_GATE_WINDOW_MS - 1));
    TEST_ASSERT_FALSE(pair_gate_is_open(&g, T0 + PAIR_GATE_WINDOW_MS));
    TEST_ASSERT_EQUAL_UINT8(0, pair_gate_runs_left(&g, T0 + PAIR_GATE_WINDOW_MS));
    TEST_ASSERT_EQUAL(PAIR_GATE_CLOSED, pair_gate_begin(&g, 1, true, T0 + PAIR_GATE_WINDOW_MS));
}

TEST_CASE("pair gate: 3 runs per window, the 4th is refused, one at a time", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, true, T0, 0, 0);
    int64_t t = T0;
    for (uint16_t i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, (uint16_t)(10 + i), true, t));
        TEST_ASSERT_TRUE(pair_gate_run_valid(&g, (uint16_t)(10 + i), t));
        TEST_ASSERT_FALSE(pair_gate_run_valid(&g, 99, t));
        /* busy while this run is active */
        TEST_ASSERT_EQUAL(PAIR_GATE_BUSY, pair_gate_begin(&g, 99, true, t + 1));
        pair_gate_end(&g, 99); /* other connection: ignored */
        TEST_ASSERT_TRUE(pair_gate_run_valid(&g, (uint16_t)(10 + i), t + 1));
        pair_gate_end(&g, (uint16_t)(10 + i));
        TEST_ASSERT_FALSE(pair_gate_run_valid(&g, (uint16_t)(10 + i), t + 1));
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(2 - i), pair_gate_runs_left(&g, t + 1));
        t += 1000;
    }
    TEST_ASSERT_EQUAL(PAIR_GATE_NO_RUNS, pair_gate_begin(&g, 20, true, t));
    TEST_ASSERT_TRUE(pair_gate_is_open(&g, t));
}

TEST_CASE("pair gate: a run times out after 120 s, the next may start", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, true, T0, 0, 0);
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 5, true, T0));
    TEST_ASSERT_TRUE(pair_gate_run_valid(&g, 5, T0 + PAIR_GATE_RUN_TIMEOUT_MS - 1));
    TEST_ASSERT_EQUAL(PAIR_GATE_BUSY, pair_gate_begin(&g, 6, true, T0 + PAIR_GATE_RUN_TIMEOUT_MS - 1));
    TEST_ASSERT_FALSE(pair_gate_run_valid(&g, 5, T0 + PAIR_GATE_RUN_TIMEOUT_MS));
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 6, true, T0 + PAIR_GATE_RUN_TIMEOUT_MS));
    TEST_ASSERT_EQUAL_UINT8(1, pair_gate_runs_left(&g, T0 + PAIR_GATE_RUN_TIMEOUT_MS));
    /* the old owner ending late does not end the new run */
    pair_gate_end(&g, 5);
    TEST_ASSERT_TRUE(pair_gate_run_valid(&g, 6, T0 + PAIR_GATE_RUN_TIMEOUT_MS + 1));
    /* a run started inside the window may finish after the window closed */
    pair_gate_t h;
    pair_gate_init(&h, true, T0, 0, 0);
    const int64_t late = T0 + PAIR_GATE_WINDOW_MS - 10;
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&h, 7, true, late));
    TEST_ASSERT_TRUE(pair_gate_run_valid(&h, 7, late + 60000));
    TEST_ASSERT_FALSE(pair_gate_is_open(&h, late + 60000));
}

TEST_CASE("pair gate: admin open resets the runs and opens a closed gate", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, false, T0, 0, 0);
    pair_gate_open_admin(&g, T0);
    TEST_ASSERT_TRUE(pair_gate_is_open(&g, T0));
    TEST_ASSERT_EQUAL_UINT8(3, pair_gate_runs_left(&g, T0));
    for (uint16_t i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, i, true, T0));
        pair_gate_end(&g, i);
    }
    TEST_ASSERT_EQUAL(PAIR_GATE_NO_RUNS, pair_gate_begin(&g, 9, true, T0));
    const int64_t t = T0 + 4 * 60 * 1000;
    pair_gate_open_admin(&g, t);
    TEST_ASSERT_EQUAL_UINT8(3, pair_gate_runs_left(&g, t));
    TEST_ASSERT_TRUE(pair_gate_is_open(&g, t + PAIR_GATE_WINDOW_MS - 1)); /* a new full window */
    /* with an active run: it continues and keeps its slot */
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 4, true, t));
    pair_gate_open_admin(&g, t + 1);
    TEST_ASSERT_TRUE(pair_gate_run_valid(&g, 4, t + 1));
    TEST_ASSERT_EQUAL_UINT8(2, pair_gate_runs_left(&g, t + 1));
    TEST_ASSERT_EQUAL(PAIR_GATE_BUSY, pair_gate_begin(&g, 5, true, t + 1));
}

TEST_CASE("pair gate: too far does not use up a run, rssi decision, role", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, true, T0, 0, 0);
    for (int i = 0; i < 10; i++) {
        TEST_ASSERT_EQUAL(PAIR_GATE_TOO_FAR, pair_gate_begin(&g, 1, false, T0 + i));
    }
    TEST_ASSERT_EQUAL_UINT8(3, pair_gate_runs_left(&g, T0 + 10));
    TEST_ASSERT_FALSE(pair_gate_run_valid(&g, 1, T0 + 10));
    /* closed, busy and no runs are reported before too far */
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 1, true, T0 + 20));
    TEST_ASSERT_EQUAL(PAIR_GATE_BUSY, pair_gate_begin(&g, 2, false, T0 + 21));
    pair_gate_t c;
    pair_gate_init(&c, false, T0, 0, 0);
    TEST_ASSERT_EQUAL(PAIR_GATE_CLOSED, pair_gate_begin(&c, 1, false, T0));

    /* configured window and runs */
    pair_gate_t k;
    pair_gate_init(&k, true, T0, 60000, 1);
    TEST_ASSERT_EQUAL_UINT8(1, pair_gate_runs_left(&k, T0));
    TEST_ASSERT_FALSE(pair_gate_is_open(&k, T0 + 60000));
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&k, 1, true, T0));
    pair_gate_end(&k, 1);
    TEST_ASSERT_EQUAL(PAIR_GATE_NO_RUNS, pair_gate_begin(&k, 1, false, T0 + 1));

    /* rssi >= threshold; -100 turns the check off; unknown rssi is too far */
    TEST_ASSERT_TRUE(pair_rssi_near(true, -65, -65));
    TEST_ASSERT_TRUE(pair_rssi_near(true, -40, -65));
    TEST_ASSERT_FALSE(pair_rssi_near(true, -66, -65));
    TEST_ASSERT_FALSE(pair_rssi_near(false, -40, -65));
    TEST_ASSERT_FALSE(pair_rssi_near(true, PAIR_RSSI_UNAVAILABLE, -65));
    TEST_ASSERT_TRUE(pair_rssi_near(false, 0, -100));
    TEST_ASSERT_TRUE(pair_rssi_near(true, -127, PAIR_RSSI_OFF));

    /* admin only without admin password and without admin phone */
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_ADMIN, pair_role_for(false, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, pair_role_for(true, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, pair_role_for(false, true));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, pair_role_for(true, true));
}

TEST_CASE("pair gate: too far never takes the last run; admin open after a timed-out run gives all runs", "[ble]")
{
    pair_gate_t g;
    pair_gate_init(&g, true, T0, 0, 0);
    for (uint16_t i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, i, true, T0 + i));
        pair_gate_end(&g, i);
    }
    TEST_ASSERT_EQUAL_UINT8(1, pair_gate_runs_left(&g, T0 + 10));
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL(PAIR_GATE_TOO_FAR, pair_gate_begin(&g, 7, false, T0 + 20 + i));
    }
    TEST_ASSERT_EQUAL_UINT8(1, pair_gate_runs_left(&g, T0 + 30));
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 7, true, T0 + 40));
    TEST_ASSERT_EQUAL_UINT8(0, pair_gate_runs_left(&g, T0 + 41));

    /* the run was never ended but timed out: an admin open must not keep its slot */
    const int64_t t = T0 + 40 + PAIR_GATE_RUN_TIMEOUT_MS;
    TEST_ASSERT_FALSE(pair_gate_run_valid(&g, 7, t));
    pair_gate_open_admin(&g, t);
    TEST_ASSERT_EQUAL_UINT8(3, pair_gate_runs_left(&g, t));
    TEST_ASSERT_EQUAL(PAIR_GATE_OK, pair_gate_begin(&g, 8, true, t));
}

/* ---------------------------------------------------------------- phones */

static phone_rec_t make_phone(uint8_t n, uint8_t role)
{
    phone_rec_t r;
    memset(r.id, n, sizeof(r.id));
    memset(r.key, (uint8_t)(0xa0u + n), sizeof(r.key));
    r.role = role;
    return r;
}

TEST_CASE("phones: sign out as admin, refused for the last admin phone without an admin password", "[ble]")
{
    phone_table_t t;
    phone_table_clear(&t);
    phone_rec_t a = make_phone(1, PHONE_ROLE_ADMIN);
    phone_rec_t u = make_phone(2, PHONE_ROLE_USER);
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &a));
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &u));

    /* last admin phone, no admin password: nobody could become admin again */
    TEST_ASSERT_EQUAL(PHONE_ERR_LAST_ADMIN, phone_table_drop_admin(&t, a.id, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_ADMIN, t.rec[0].role);
    /* with an admin password: allowed */
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_drop_admin(&t, a.id, true));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, t.rec[0].role);
    TEST_ASSERT_FALSE(phone_table_has_admin(&t));
    /* a user phone stays a user phone, also without a password */
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_drop_admin(&t, u.id, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, t.rec[1].role);

    /* another admin phone: allowed without a password, then that one is the last */
    phone_rec_t b = make_phone(3, PHONE_ROLE_ADMIN);
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &b));
    t.rec[0].role = PHONE_ROLE_ADMIN;
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_drop_admin(&t, a.id, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_USER, t.rec[0].role);
    TEST_ASSERT_EQUAL(PHONE_ERR_LAST_ADMIN, phone_table_drop_admin(&t, b.id, false));
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_ADMIN, t.rec[2].role);
    TEST_ASSERT_EQUAL_MEMORY(b.key, t.rec[2].key, PHONE_KEY_LEN); /* only the role changes */

    phone_rec_t x = make_phone(9, PHONE_ROLE_ADMIN);
    TEST_ASSERT_EQUAL(PHONE_ERR_NOT_FOUND, phone_table_drop_admin(&t, x.id, true));
    TEST_ASSERT_EQUAL(PHONE_ERR_INVALID, phone_table_drop_admin(NULL, a.id, true));
    TEST_ASSERT_EQUAL(PHONE_ERR_INVALID, phone_table_drop_admin(&t, NULL, true));
}

TEST_CASE("phones: add, find, full at 8, duplicates, has_admin, clear", "[ble]")
{
    phone_table_t t;
    phone_table_clear(&t);
    TEST_ASSERT_FALSE(phone_table_has_admin(&t));
    phone_rec_t r = make_phone(1, PHONE_ROLE_USER);
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &r));
    TEST_ASSERT_FALSE(phone_table_has_admin(&t));
    TEST_ASSERT_EQUAL(PHONE_ERR_EXISTS, phone_table_add(&t, &r));
    r = make_phone(2, 0);
    TEST_ASSERT_EQUAL(PHONE_ERR_INVALID, phone_table_add(&t, &r));
    r.role = 3;
    TEST_ASSERT_EQUAL(PHONE_ERR_INVALID, phone_table_add(&t, &r));
    r = make_phone(2, PHONE_ROLE_ADMIN);
    TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &r));
    TEST_ASSERT_TRUE(phone_table_has_admin(&t));
    for (uint8_t i = 3; i <= PHONE_MAX; i++) {
        r = make_phone(i, PHONE_ROLE_USER);
        TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &r));
    }
    TEST_ASSERT_EQUAL_UINT8(PHONE_MAX, t.count);
    r = make_phone(9, PHONE_ROLE_USER);
    TEST_ASSERT_EQUAL(PHONE_ERR_FULL, phone_table_add(&t, &r));

    const phone_rec_t p5 = make_phone(5, PHONE_ROLE_USER);
    TEST_ASSERT_EQUAL_INT(4, phone_table_find(&t, p5.id));
    TEST_ASSERT_EQUAL_MEMORY(p5.key, t.rec[4].key, PHONE_KEY_LEN);
    TEST_ASSERT_EQUAL_INT(-1, phone_table_find(&t, r.id));
    TEST_ASSERT_EQUAL_INT(-1, phone_table_find(&t, NULL));

    phone_table_clear(&t);
    TEST_ASSERT_EQUAL_UINT8(0, t.count);
    TEST_ASSERT_EQUAL_INT(-1, phone_table_find(&t, p5.id));
    TEST_ASSERT_FALSE(phone_table_has_admin(&t));
    const uint8_t zero[PHONE_KEY_LEN] = { 0 };
    TEST_ASSERT_EQUAL_MEMORY(zero, t.rec[4].key, PHONE_KEY_LEN); /* keys are wiped */
}

TEST_CASE("phones: blob round trip, unknown version and broken blobs rejected", "[ble]")
{
    static phone_table_t t;
    static phone_table_t back;
    static uint8_t blob[PHONE_BLOB_MAX + 8];
    phone_table_clear(&t);
    size_t len = phone_table_encode(&t, blob, sizeof(blob));
    TEST_ASSERT_EQUAL_UINT32(2, len);
    TEST_ASSERT_TRUE(phone_table_decode(&back, blob, len));
    TEST_ASSERT_EQUAL_UINT8(0, back.count);

    for (uint8_t i = 1; i <= PHONE_MAX; i++) {
        phone_rec_t r = make_phone(i, i == 3 ? PHONE_ROLE_ADMIN : PHONE_ROLE_USER);
        TEST_ASSERT_EQUAL(PHONE_OK, phone_table_add(&t, &r));
    }
    len = phone_table_encode(&t, blob, sizeof(blob));
    TEST_ASSERT_EQUAL_UINT32(PHONE_BLOB_MAX, len);
    TEST_ASSERT_EQUAL_UINT8(PHONE_TABLE_VERSION, blob[0]);
    TEST_ASSERT_EQUAL_UINT8(PHONE_MAX, blob[1]);
    TEST_ASSERT_EQUAL_UINT8(PHONE_ROLE_ADMIN, blob[2 + 2 * PHONE_REC_LEN + PHONE_REC_LEN - 1]);
    TEST_ASSERT_EQUAL_UINT32(0, phone_table_encode(&t, blob, PHONE_BLOB_MAX - 1)); /* too small */
    TEST_ASSERT_TRUE(phone_table_decode(&back, blob, len));
    TEST_ASSERT_EQUAL_UINT8(PHONE_MAX, back.count);
    TEST_ASSERT_EQUAL_MEMORY(&t.rec[0], &back.rec[0], sizeof(t.rec));
    TEST_ASSERT_TRUE(phone_table_has_admin(&back));

    /* unknown version */
    blob[0] = PHONE_TABLE_VERSION + 1;
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, len));
    TEST_ASSERT_EQUAL_UINT8(0, back.count);
    blob[0] = PHONE_TABLE_VERSION;
    /* wrong length, count above 8, unknown role, duplicate id */
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, len - 1));
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, 1));
    blob[1] = PHONE_MAX + 1;
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, 2 + (PHONE_MAX + 1) * PHONE_REC_LEN));
    blob[1] = PHONE_MAX;
    blob[2 + PHONE_REC_LEN - 1] = 7;
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, len));
    blob[2 + PHONE_REC_LEN - 1] = PHONE_ROLE_USER;
    memcpy(blob + 2 + PHONE_REC_LEN, blob + 2, PHONE_ID_LEN); /* record 1 gets the id of record 0 */
    TEST_ASSERT_FALSE(phone_table_decode(&back, blob, len));
    TEST_ASSERT_EQUAL_UINT8(0, back.count);
    TEST_ASSERT_FALSE(phone_table_decode(&back, NULL, 2));
}

/* ---------------------------------------------------------------- ops and counter */

TEST_CASE("ops: plain, sealed, roles, unknown", "[ble]")
{
    const cmd_op_t *op = NULL;
    const char *plain[] = { "hello", "session.start", "pair.start", "pair.nonce", "pair.confirm", "pair.cancel" };
    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        TEST_ASSERT_EQUAL(CMD_OP_OK, cmd_op_check(plain[i], false, CMD_ROLE_NONE, &op));
        TEST_ASSERT_NOT_NULL(op);
        TEST_ASSERT_FALSE(op->sealed);
        TEST_ASSERT_EQUAL(CMD_OP_OK, cmd_op_check(plain[i], true, CMD_ROLE_USER, NULL));
    }
    const char *user[] = { "schema.get", "state.get", "state.set", "auth.elevate", "settings.schema" };
    for (size_t i = 0; i < sizeof(user) / sizeof(user[0]); i++) {
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(user[i], false, CMD_ROLE_NONE, &op));
        TEST_ASSERT_NULL(op);
        /* a plain message never carries a role */
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(user[i], false, CMD_ROLE_ADMIN, NULL));
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(user[i], true, CMD_ROLE_NONE, NULL));
        TEST_ASSERT_EQUAL(CMD_OP_OK, cmd_op_check(user[i], true, CMD_ROLE_USER, &op));
        TEST_ASSERT_TRUE(op->sealed);
        TEST_ASSERT_EQUAL(CMD_OP_OK, cmd_op_check(user[i], true, CMD_ROLE_ADMIN, NULL));
    }
    const char *admin[] = { "pair.open",      "wifi.get",          "wifi.scan",     "wifi.set",
                            "wifi.forget",    "auth.set_admin",    "device.get",    "name.set",
                            "auth.user_get",  "auth.set_user",     "auth.clear_user", "phones.get",
                            "phones.forget_all", "matrix.test",    "diag.get",      "diag.log",
                            "reset.accounts", "auth.drop" };
    for (size_t i = 0; i < sizeof(admin) / sizeof(admin[0]); i++) {
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(admin[i], false, CMD_ROLE_NONE, NULL));
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(admin[i], false, CMD_ROLE_ADMIN, NULL));
        TEST_ASSERT_EQUAL(CMD_OP_AUTH_REQUIRED, cmd_op_check(admin[i], true, CMD_ROLE_NONE, NULL));
        op = (const cmd_op_t *)1;
        TEST_ASSERT_EQUAL(CMD_OP_FORBIDDEN, cmd_op_check(admin[i], true, CMD_ROLE_USER, &op));
        TEST_ASSERT_NULL(op);
        TEST_ASSERT_EQUAL(CMD_OP_OK, cmd_op_check(admin[i], true, CMD_ROLE_ADMIN, &op));
        TEST_ASSERT_NOT_NULL(op);
        TEST_ASSERT_TRUE(op->sealed);
        TEST_ASSERT_EQUAL(CMD_ROLE_ADMIN, op->role);
    }

    TEST_ASSERT_EQUAL(CMD_OP_UNKNOWN, cmd_op_check("state.delete", true, CMD_ROLE_ADMIN, NULL));
    TEST_ASSERT_EQUAL(CMD_OP_UNKNOWN, cmd_op_check("Hello", false, CMD_ROLE_NONE, NULL));
    TEST_ASSERT_EQUAL(CMD_OP_UNKNOWN, cmd_op_check("", false, CMD_ROLE_NONE, NULL));
    TEST_ASSERT_EQUAL(CMD_OP_UNKNOWN, cmd_op_check(NULL, false, CMD_ROLE_NONE, NULL));

    TEST_ASSERT_EQUAL_STRING("unknown_op", cmd_op_error(CMD_OP_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("auth_required", cmd_op_error(CMD_OP_AUTH_REQUIRED));
    TEST_ASSERT_EQUAL_STRING("forbidden", cmd_op_error(CMD_OP_FORBIDDEN));
    TEST_ASSERT_NULL(cmd_op_error(CMD_OP_OK));

    TEST_ASSERT_EQUAL_UINT32(29, cmd_op_count());
    /* every op of the table is in exactly one of the lists above */
    TEST_ASSERT_EQUAL_UINT32(sizeof(plain) / sizeof(plain[0]) + sizeof(user) / sizeof(user[0]) +
                                 sizeof(admin) / sizeof(admin[0]),
                             cmd_op_count());
    TEST_ASSERT_EQUAL_STRING("hello", cmd_op_at(0)->name);
    TEST_ASSERT_NULL(cmd_op_at(cmd_op_count()));
}

TEST_CASE("counter: strictly increasing, equal or lower rejected, commit only when ok", "[ble]")
{
    cmd_counter_t c;
    cmd_counter_reset(&c);
    TEST_ASSERT_TRUE(cmd_counter_ok(&c, 0));
    TEST_ASSERT_TRUE(cmd_counter_commit(&c, 5));
    TEST_ASSERT_FALSE(cmd_counter_ok(&c, 5));
    TEST_ASSERT_FALSE(cmd_counter_ok(&c, 4));
    TEST_ASSERT_FALSE(cmd_counter_commit(&c, 5));
    TEST_ASSERT_EQUAL_UINT32(5, (uint32_t)c.last);
    TEST_ASSERT_TRUE(cmd_counter_ok(&c, 6));
    /* ok alone does not move the counter */
    TEST_ASSERT_TRUE(cmd_counter_ok(&c, 100));
    TEST_ASSERT_TRUE(cmd_counter_commit(&c, 6));
    TEST_ASSERT_TRUE(cmd_counter_commit(&c, UINT64_MAX));
    TEST_ASSERT_FALSE(cmd_counter_ok(&c, UINT64_MAX));
    TEST_ASSERT_FALSE(cmd_counter_ok(NULL, 1));
}

TEST_CASE("json depth: nesting counted outside strings only", "[ble]")
{
    const char *flat = "{\"id\":1,\"op\":\"state.set\",\"args\":{\"values\":{\"on\":true}}}";
    TEST_ASSERT_TRUE(cmd_json_depth_ok(flat, strlen(flat), 3));
    TEST_ASSERT_FALSE(cmd_json_depth_ok(flat, strlen(flat), 2));
    const char *quoted = "{\"a\":\"[[[[{{{{\\\"[[[[\"}";
    TEST_ASSERT_TRUE(cmd_json_depth_ok(quoted, strlen(quoted), 1));
    const char *deep = "[[[[[[[[[1]]]]]]]]]";
    TEST_ASSERT_TRUE(cmd_json_depth_ok(deep, strlen(deep), 9));
    TEST_ASSERT_FALSE(cmd_json_depth_ok(deep, strlen(deep), 8));
    /* stray closers do not make room for deeper nesting */
    const char *stray = "]]]]{{{";
    TEST_ASSERT_TRUE(cmd_json_depth_ok(stray, strlen(stray), 3));
    TEST_ASSERT_FALSE(cmd_json_depth_ok(stray, strlen(stray), 2));
    /* length bounds the scan */
    TEST_ASSERT_TRUE(cmd_json_depth_ok(deep, 2, 2));
    TEST_ASSERT_FALSE(cmd_json_depth_ok(NULL, 0, 8));
    TEST_ASSERT_TRUE(cmd_json_depth_ok("", 0, 0));
}
