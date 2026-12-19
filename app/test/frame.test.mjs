import test from "node:test";
import assert from "node:assert/strict";
import { FIRST, LAST, MAX_MESSAGE, Reassembler, fragment, packetSizeForMtu } from "../lib/frame.js";
import { fromHex, hex } from "../lib/bytes.js";
import { vectors } from "./helpers.mjs";

const msgOf = (n) => Uint8Array.from({ length: n }, (_, i) => (i * 7 + 3) & 0xff);

function feed(packets) {
  const drops = [];
  const r = new Reassembler((why) => drops.push(why));
  const out = [];
  for (const p of packets) {
    const m = r.push(p);
    if (m) out.push(m);
  }
  return { out, drops };
}

test("packet size from hello.mtu", () => {
  assert.equal(packetSizeForMtu(undefined), 20);
  assert.equal(packetSizeForMtu(23), 20);
  assert.equal(packetSizeForMtu(10), 20);
  assert.equal(packetSizeForMtu(247), 244);
  assert.equal(packetSizeForMtu(517), 512);
  assert.equal(packetSizeForMtu("247"), 20);
});

test("single packet message has FIRST|LAST, index 0 and the length", () => {
  const p = fragment(Uint8Array.of(1, 2, 3), 20);
  assert.equal(p.length, 1);
  assert.equal(hex(p[0]), "c00003010203");
});

test("payload sizes: packet-1, and 2 less on the first packet", () => {
  const p = fragment(msgOf(17 + 19 + 5), 20);
  assert.deepEqual(p.map((x) => x.length), [20, 20, 6]);
  assert.equal(p[0][0], FIRST | 0);
  assert.equal(p[1][0], 1);
  assert.equal(p[2][0], LAST | 2);
  const exact = fragment(msgOf(17), 20);
  assert.equal(exact.length, 1);
  assert.equal(exact[0].length, 20);
});

test("round trip for many sizes and packet sizes, index wraps mod 64", () => {
  for (const ps of [4, 20, 23, 244, 512]) {
    for (const n of [1, 2, 16, 17, 18, 100, 1000, 4095, MAX_MESSAGE]) {
      const m = msgOf(n);
      const { out, drops } = feed(fragment(m, ps));
      assert.deepEqual(drops, []);
      assert.equal(out.length, 1);
      assert.deepEqual(out[0], m);
    }
  }
  const many = fragment(msgOf(4096), 20);
  assert.ok(many.length > 64);
  assert.equal(many[64][0] & 0x3f, 0);
});

test("fragment rejects empty, oversized messages and bad packet sizes", () => {
  assert.throws(() => fragment(new Uint8Array(0)));
  assert.throws(() => fragment(msgOf(MAX_MESSAGE + 1)));
  assert.throws(() => fragment(msgOf(10), 3));
  assert.throws(() => fragment(msgOf(10), 513));
});

test("matches the packets in the vector file", () => {
  for (const s of vectors.sealed) {
    const packets = fragment(fromHex(s.message), s.packet_size);
    assert.deepEqual(packets.map(hex), s.packets);
    const { out } = feed(s.packets.map(fromHex));
    assert.equal(hex(out[0]), s.message);
  }
});

test("errors drop the whole message", () => {
  const good = fragment(msgOf(60), 20); // 4 packets
  // bad index
  const badIdx = good.map((p) => p.slice());
  badIdx[2][0] = (badIdx[2][0] & 0xc0) | 5;
  let r = feed(badIdx);
  assert.equal(r.out.length, 0);
  assert.ok(r.drops.length >= 1);
  // missing FIRST
  r = feed(good.slice(1));
  assert.equal(r.out.length, 0);
  // LAST too early: total says 60, LAST arrives after 3 packets
  const early = good.slice(0, 3).map((p) => p.slice());
  early[2][0] |= LAST;
  r = feed(early);
  assert.equal(r.out.length, 0);
  assert.deepEqual(r.drops, ["LAST too early"]);
  // LAST missing when the total is reached
  const late = good.map((p) => p.slice());
  late[3][0] &= ~LAST;
  r = feed(late);
  assert.equal(r.out.length, 0);
  assert.deepEqual(r.drops, ["LAST missing"]);
  // over 4096 and zero length
  assert.equal(feed([Uint8Array.of(FIRST, 0x10, 0x01, 0)]).out.length, 0);
  assert.equal(feed([Uint8Array.of(FIRST | LAST, 0, 0)]).out.length, 0);
  // longer than announced
  assert.deepEqual(feed([Uint8Array.of(FIRST | LAST, 0, 1, 9, 9)]).drops, ["message longer than announced"]);
  // first packet with a non-zero index
  assert.equal(feed([Uint8Array.of(FIRST | LAST | 1, 0, 1, 9)]).out.length, 0);
  // empty packet
  assert.equal(feed([new Uint8Array(0)]).out.length, 0);
});

test("recovers after a drop and a new FIRST replaces an unfinished message", () => {
  const a = fragment(msgOf(50), 20);
  const b = fragment(Uint8Array.of(9, 8, 7), 20);
  const { out, drops } = feed([a[0], a[1], ...b, Uint8Array.of(5), ...a]);
  assert.equal(drops.length, 2);
  assert.deepEqual(out, [Uint8Array.of(9, 8, 7), msgOf(50)]);
});
