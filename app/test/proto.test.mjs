import test from "node:test";
import assert from "node:assert/strict";
import { fromHex, fromUtf8, hex } from "../lib/bytes.js";
import { importPhoneKey } from "../lib/pairing.js";
import {
  SealedChannel, decodePlain, deriveSessionKeys, encodePlain, importAesKey, nonceFor, openBytes, sealBytes,
} from "../lib/proto.js";
import { vectors } from "./helpers.mjs";

const S = vectors.session;
const X = (s) => fromHex(s);

test("session keys from K_phone and the session nonces", async () => {
  const kPhone = await importPhoneKey(X(vectors.pairing.K_phone));
  const k = await deriveSessionKeys(kPhone, X(S.n_p), X(S.n_d));
  assert.equal(hex(k.p2d), S.k_p2d);
  assert.equal(hex(k.d2p), S.k_d2p);
});

test("sealed frames match the vectors and open again", async () => {
  for (const s of vectors.sealed) {
    const key = await importAesKey(X(S[s.key]));
    assert.equal(hex(nonceFor(s.ctr)), s.nonce);
    const msg = await sealBytes(key, s.ctr, new TextEncoder().encode(s.plaintext));
    assert.equal(hex(msg), s.message);
    assert.equal(hex(msg.subarray(0, 9)), s.aad);
    const o = await openBytes(key, X(s.message));
    assert.equal(o.ctr, BigInt(s.ctr));
    assert.equal(fromUtf8(o.plaintext), s.plaintext);
  }
});

test("tampering with header, ciphertext or tag fails", async () => {
  const s = vectors.sealed[0];
  const key = await importAesKey(X(S.k_p2d));
  for (const i of [1, 8, 9, X(s.message).length - 1]) {
    const m = X(s.message);
    m[i] ^= 1;
    await assert.rejects(() => openBytes(key, m), { code: "bad_tag" });
  }
  await assert.rejects(() => openBytes(key, X(s.message).subarray(0, 20)), { code: "bad_message" });
  const wrongKey = await importAesKey(X(S.k_d2p));
  await assert.rejects(() => openBytes(wrongKey, X(s.message)), { code: "bad_tag" });
});

async function pair() {
  const kPhone = await importPhoneKey(X(vectors.pairing.K_phone));
  const phone = await SealedChannel.fromSession(kPhone, X(S.n_p), X(S.n_d));
  // the light's side: sends with k_d2p, receives with k_p2d
  const light = new SealedChannel(await importAesKey(X(S.k_d2p)), await importAesKey(X(S.k_p2d)));
  return { phone, light };
}

test("SealedChannel: counters start at 1 and strictly increase per direction", async () => {
  const { phone, light } = await pair();
  const m1 = await phone.seal({ id: 7, op: "state.get", args: {} });
  assert.equal(hex(m1), vectors.sealed[0].message);
  const m2 = await phone.seal({ id: 8, op: "schema.get", args: {} });
  assert.deepEqual(await light.open(m1), { id: 7, op: "state.get", args: {} });
  assert.deepEqual(await light.open(m2), { id: 8, op: "schema.get", args: {} });
  await assert.rejects(() => light.open(m1), { code: "replay" });
  await assert.rejects(() => light.open(m2), { code: "replay" });
  const ev = await light.seal(JSON.parse(vectors.sealed[1].plaintext));
  assert.equal(hex(ev), vectors.sealed[1].message);
  assert.deepEqual(await phone.open(ev), { ev: "state", values: { on: true, brightness: 128 } });
});

test("SealedChannel: gaps are allowed, going back is not, a bad tag does not move the counter", async () => {
  const { phone, light } = await pair();
  const key = await importAesKey(X(S.k_p2d));
  const enc = (o) => new TextEncoder().encode(JSON.stringify(o));
  const m5 = await sealBytes(key, 5, enc({ id: 1 }));
  const m3 = await sealBytes(key, 3, enc({ id: 2 }));
  const m6 = await sealBytes(key, 6, enc({ id: 3 }));
  const bad = m6.slice();
  bad[20] ^= 1;
  assert.deepEqual(await light.open(m5), { id: 1 });
  await assert.rejects(() => light.open(m3), { code: "replay" });
  await assert.rejects(() => light.open(bad), { code: "bad_tag" });
  assert.deepEqual(await light.open(m6), { id: 3 });
  assert.equal(phone.sendCtr, 1n);
});

test("sealed plaintext must be a JSON object", async () => {
  const { light } = await pair();
  const key = await importAesKey(X(S.k_p2d));
  await assert.rejects(async () => light.open(await sealBytes(key, 1, new TextEncoder().encode("[1]"))), { code: "bad_message" });
  await assert.rejects(async () => light.open(await sealBytes(key, 2, new TextEncoder().encode("{bad"))), { code: "bad_message" });
});

test("plain messages", () => {
  const m = encodePlain({ id: 1, op: "hello", args: {} });
  assert.equal(m[0], 1);
  assert.deepEqual(decodePlain(m), { id: 1, op: "hello", args: {} });
  assert.throws(() => decodePlain(Uint8Array.of(2, 0x7b, 0x7d)));
  assert.throws(() => decodePlain(Uint8Array.of(1, 0x5b, 0x5d)));
  assert.throws(() => decodePlain(Uint8Array.of(1, 0xff)));
});
