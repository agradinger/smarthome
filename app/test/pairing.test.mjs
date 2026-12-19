import test from "node:test";
import assert from "node:assert/strict";
import { b64url, fromB64url, fromHex, hex, utf8 } from "../lib/bytes.js";
import {
  PAIR_TIMEOUT_MS, PairingRun, commitment, deriveKeys, hkdfKey, importPhoneKey, macLight, macPhone, parsePhoneId, sasDigest, sharedSecret, transcript,
} from "../lib/pairing.js";
import { sasFromDigest } from "../lib/patterns.js";
import { fixedKeyPair, vectors } from "./helpers.mjs";

const I = vectors.inputs;
const P = vectors.pairing;
const X = (s) => fromHex(s);

test("fixed private scalars give the vector public keys", async () => {
  assert.equal(hex((await fixedKeyPair(I.d_p)).pk), P.pk_p);
  assert.equal(hex((await fixedKeyPair(I.d_d)).pk), P.pk_d);
});

test("NIST ECDH P-256 known answer", async () => {
  const n = vectors.nist_ecdh_p256;
  const { privateKey } = await fixedKeyPair(n.d_iut);
  assert.equal(hex(await sharedSecret(privateKey, X(n.q_cavs))), n.z);
});

test("full OLP1 derivation reproduces the vectors", async () => {
  const pkP = X(P.pk_p);
  const pkD = X(P.pk_d);
  const nP = X(I.n_p);
  const nD = X(I.n_d);
  const c = await commitment(pkD, pkP, nD);
  assert.equal(hex(c), P.c);
  const digest = await sasDigest(pkP, pkD, nP, nD);
  assert.equal(hex(digest), P.sas_digest);
  assert.deepEqual(sasFromDigest(digest), { a: P.A, b: P.B });
  const phone = await fixedKeyPair(I.d_p);
  const light = await fixedKeyPair(I.d_d);
  const Z = await sharedSecret(phone.privateKey, pkD);
  assert.equal(hex(Z), P.Z);
  assert.equal(hex(await sharedSecret(light.privateKey, pkP)), P.Z);
  const T = await transcript(I.dev_id, pkP, pkD, c, nP, nD);
  assert.equal(hex(T), P.T);
  const k = await deriveKeys(Z, T);
  assert.equal(hex(k.K_phone), P.K_phone);
  assert.equal(hex(k.k_cp), P.k_cp);
  assert.equal(hex(k.k_cl), P.k_cl);
  assert.equal(hex(await macPhone(k.k_cp, T)), P.mac_p);
  assert.equal(hex(await macLight(k.k_cl, T, X(I.phone_id), I.role)), P.mac_l);
  for (const [name, h] of Object.entries(vectors.wire_b64url)) {
    const src = name === "n_p" || name === "n_d" ? I[name] : P[name];
    assert.equal(b64url(X(src)), h, name);
    assert.equal(hex(fromB64url(h)), src, name);
  }
});

test("user role uses role byte 0x02", async () => {
  const k = X(P.k_cl);
  const T = X(P.T);
  const admin = await macLight(k, T, X(I.phone_id), "admin");
  const user = await macLight(k, T, X(I.phone_id), "user");
  assert.notEqual(hex(admin), hex(user));
  await assert.rejects(() => macLight(k, T, X(I.phone_id), "root"));
});

test("stored K_phone is a non-extractable HKDF key and still derives the session keys", async () => {
  const key = await importPhoneKey(X(P.K_phone));
  assert.equal(key.extractable, false);
  await assert.rejects(() => crypto.subtle.exportKey("raw", key));
  const S = vectors.session;
  const salt = X(S.salt);
  assert.equal(hex(await hkdfKey(key, salt, "OLP1 p2d")), S.k_p2d);
  assert.equal(hex(await hkdfKey(key, salt, "OLP1 d2p")), S.k_d2p);
});

test("sharedSecret rejects malformed and off-curve points", async () => {
  const { privateKey } = await fixedKeyPair(I.d_p);
  await assert.rejects(() => sharedSecret(privateKey, new Uint8Array(65)));
  const bad = X(P.pk_d);
  bad[64] ^= 1;
  await assert.rejects(() => sharedSecret(privateKey, bad));
  await assert.rejects(() => sharedSecret(privateKey, X(P.pk_d).subarray(0, 33)));
});

test("phone_id accepts hex and base64url", () => {
  assert.equal(hex(parsePhoneId("0011223344556677")), "0011223344556677");
  assert.equal(hex(parsePhoneId(b64url(X("0011223344556677")))), "0011223344556677");
  assert.throws(() => parsePhoneId("0011"));
  assert.throws(() => parsePhoneId(42));
});

// A scripted light that answers with the vector values.
function vectorLight(overrides = {}) {
  const calls = [];
  const answers = {
    "pair.start": () => ({ pk_d: vectors.wire_b64url.pk_d, c: vectors.wire_b64url.c }),
    "pair.nonce": () => ({ n_d: vectors.wire_b64url.n_d }),
    "pair.confirm": (args) => {
      assert.equal(args.mac_p, vectors.wire_b64url.mac_p);
      return { phone_id: I.phone_id, role: I.role, mac_l: vectors.wire_b64url.mac_l };
    },
    "pair.cancel": () => null,
    ...overrides,
  };
  return {
    calls,
    async request(op, args) {
      calls.push({ op, args });
      return answers[op](args);
    },
  };
}

const runFor = (client, opts = {}) =>
  new PairingRun(client, I.dev_id, { keygen: () => fixedKeyPair(I.d_p), nonce: () => X(I.n_p), ...opts });

test("PairingRun: start shows the vector SAS, confirm verifies mac_l and returns a non-extractable key", async () => {
  const light = vectorLight();
  const run = runFor(light);
  assert.deepEqual(await run.start(), { a: P.A, b: P.B });
  assert.equal(light.calls[0].args.pk_p, vectors.wire_b64url.pk_p);
  assert.equal(light.calls[1].args.n_p, vectors.wire_b64url.n_p);
  const r = await run.confirm();
  assert.equal(r.phoneId, I.phone_id);
  assert.equal(r.role, "admin");
  assert.equal(r.key.extractable, false);
  assert.deepEqual(light.calls.map((c) => c.op), ["pair.start", "pair.nonce", "pair.confirm"]);
});

test("PairingRun: commitment mismatch aborts and cancels", async () => {
  const wrongC = utf8("x".repeat(32));
  const light = vectorLight({ "pair.start": () => ({ pk_d: vectors.wire_b64url.pk_d, c: b64url(wrongC) }) });
  const run = runFor(light);
  await assert.rejects(() => run.start(), { code: "mismatch" });
  assert.equal(light.calls.at(-1).op, "pair.cancel");
  await assert.rejects(() => run.confirm());
});

test("PairingRun: wrong mac_l is rejected", async () => {
  const bad = X(P.mac_l);
  bad[0] ^= 1;
  const light = vectorLight({ "pair.confirm": () => ({ phone_id: I.phone_id, role: "admin", mac_l: b64url(bad) }) });
  const run = runFor(light);
  await run.start();
  await assert.rejects(() => run.confirm(), { code: "bad_mac" });
  assert.equal(light.calls.at(-1).op, "pair.cancel");
});

test("PairingRun: a role that does not match mac_l is rejected", async () => {
  const light = vectorLight({ "pair.confirm": () => ({ phone_id: I.phone_id, role: "user", mac_l: vectors.wire_b64url.mac_l }) });
  const run = runFor(light);
  await run.start();
  await assert.rejects(() => run.confirm(), { code: "bad_mac" });
});

test("PairingRun: Does not match sends pair.cancel; confirm afterwards fails", async () => {
  const light = vectorLight();
  const run = runFor(light);
  await run.start();
  await run.cancel();
  assert.equal(light.calls.at(-1).op, "pair.cancel");
  await assert.rejects(() => run.confirm(), { code: "cancelled" });
});

test("PairingRun: the 120 s timeout aborts the run", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const light = vectorLight();
  const run = runFor(light);
  await run.start();
  t.mock.timers.tick(PAIR_TIMEOUT_MS - 1);
  assert.equal(run.state, "compare");
  t.mock.timers.tick(1);
  assert.equal(run.state, "aborted");
  await new Promise((r) => setImmediate(r));
  assert.equal(light.calls.at(-1).op, "pair.cancel");
  await assert.rejects(() => run.confirm(), { code: "timeout" });
});

test("PairingRun: errors of the light propagate", async () => {
  const err = Object.assign(new Error("closed"), { code: "pairing_closed" });
  const light = vectorLight({ "pair.start": () => { throw err; } });
  await assert.rejects(() => runFor(light).start(), { code: "pairing_closed" });
});
