// End-to-end: Client + PairingRun + SealedChannel against a fake light written with node:crypto,
// i.e. a second, independent implementation of the light side of the protocol.

import test from "node:test";
import assert from "node:assert/strict";
import { createCipheriv, createDecipheriv, createECDH, createHash, createHmac, hkdfSync, randomBytes } from "node:crypto";
import { Reassembler, fragment } from "../lib/frame.js";
import { Client } from "../lib/client.js";
import { PairingRun } from "../lib/pairing.js";

const A = (s) => Buffer.from(s, "ascii");
const sha = (...p) => createHash("sha256").update(Buffer.concat(p)).digest();
const mac = (k, ...p) => createHmac("sha256", k).update(Buffer.concat(p)).digest();
const hk = (ikm, salt, info) => Buffer.from(hkdfSync("sha256", ikm, salt, A(info), 32));
const u = (s) => Buffer.from(s, "base64url");
const b = (buf) => Buffer.from(buf).toString("base64url");

class FakeLight {
  constructor({ mtu = 23, role = "admin" } = {}) {
    this.devId = "3c84279a1f60";
    this.mtu = mtu;
    this.role = role;
    this.reasm = new Reassembler();
    this.phones = new Map(); // phone_id hex -> K_phone
    this.values = { on: false, brightness: 128, r: 0, g: 0, b: 0, w: 255, current_ma: 0, limited: false };
    this.session = null;
    this.run = null;
    this.client = null;
    this.packetsIn = [];
    this.tamperNext = false;
  }

  transport() {
    return { write: async (p) => this.onPacket(p) };
  }

  onPacket(p) {
    this.packetsIn.push(p.length);
    const msg = this.reasm.push(p);
    if (msg) queueMicrotask(() => this.onMessage(Buffer.from(msg)));
  }

  send(obj) {
    let msg;
    if (this.session && !(obj.plainReply)) {
      const ctr = Buffer.alloc(8);
      ctr.writeBigUInt64BE(this.session.txCtr++);
      const aad = Buffer.concat([Buffer.of(2), ctr]);
      const c = createCipheriv("aes-256-gcm", this.session.d2p, Buffer.concat([Buffer.alloc(4), ctr]));
      c.setAAD(aad);
      const ct = Buffer.concat([c.update(A(JSON.stringify(obj.body))), c.final(), c.getAuthTag()]);
      msg = Buffer.concat([aad, ct]);
      if (this.tamperNext) {
        this.tamperNext = false;
        msg[msg.length - 1] ^= 1;
      }
    } else {
      msg = Buffer.concat([Buffer.of(1), A(JSON.stringify(obj.body))]);
    }
    for (const p of fragment(new Uint8Array(msg), this.mtu - 3)) this.client.receivePacket(p);
  }

  reply(id, data, plain) {
    this.send({ body: { id, ok: true, data }, plainReply: plain });
  }

  fail(id, code, plain) {
    this.send({ body: { id, ok: false, error: { code, message: code } }, plainReply: plain });
  }

  onMessage(msg) {
    if (msg[0] === 1) return this.onPlain(JSON.parse(msg.subarray(1).toString()));
    if (msg[0] !== 2 || !this.session) return;
    const ctr = msg.readBigUInt64BE(1);
    if (ctr <= this.session.rxLast) return;
    const d = createDecipheriv("aes-256-gcm", this.session.p2d, Buffer.concat([Buffer.alloc(4), msg.subarray(1, 9)]));
    d.setAAD(msg.subarray(0, 9));
    d.setAuthTag(msg.subarray(msg.length - 16));
    const pt = Buffer.concat([d.update(msg.subarray(9, msg.length - 16)), d.final()]);
    this.session.rxLast = ctr;
    this.onSealed(JSON.parse(pt.toString()));
  }

  onPlain(req) {
    const { id, op, args } = req;
    const r = this.run;
    switch (op) {
      case "hello":
        return this.reply(id, { proto: 1, mtu: this.mtu, dev: { id: this.devId, name: "Balcony", model: "outdoor-light", fw: "1.0" }, pairing: { open: true, runs_left: 3 }, ops: [] }, true);
      case "pair.start": {
        const ec = createECDH("prime256v1");
        ec.generateKeys();
        const pkP = u(args.pk_p);
        const pkD = ec.getPublicKey();
        const nD = randomBytes(16);
        const c = sha(A("OLP1 commit"), pkD, pkP, nD);
        this.run = { ec, pkP, pkD, nD, c };
        return this.reply(id, { pk_d: b(pkD), c: b(c) }, true);
      }
      case "pair.nonce":
        r.nP = u(args.n_p);
        return this.reply(id, { n_d: b(r.nD) }, true);
      case "pair.confirm": {
        const Z = r.ec.computeSecret(r.pkP);
        const dev = A(this.devId);
        const T = sha(A("OLP1 transcript"), Buffer.of(dev.length), dev, r.pkP, r.pkD, r.c, r.nP, r.nD);
        const kCp = hk(Z, T, "OLP1 confirm phone");
        if (!mac(kCp, A("phone"), T).equals(u(args.mac_p))) return this.fail(id, "bad_request", true);
        const phoneId = randomBytes(8);
        this.phones.set(phoneId.toString("hex"), hk(Z, T, "OLP1 phone key"));
        const roleByte = this.role === "admin" ? 1 : 2;
        const macL = mac(hk(Z, T, "OLP1 confirm light"), A("light"), T, phoneId, Buffer.of(roleByte));
        this.run = null;
        return this.reply(id, { phone_id: phoneId.toString("hex"), role: this.role, mac_l: b(macL) }, true);
      }
      case "pair.cancel":
        this.run = null;
        return this.reply(id, null, true);
      case "session.start": {
        const k = this.phones.get(args.phone_id);
        if (!k) return this.fail(id, "auth_required", true);
        const nD = randomBytes(16);
        const salt = Buffer.concat([u(args.n_p), nD]);
        this.reply(id, { n_d: b(nD) }, true);
        this.session = { p2d: hk(k, salt, "OLP1 p2d"), d2p: hk(k, salt, "OLP1 d2p"), txCtr: 1n, rxLast: 0n };
        return undefined;
      }
      default:
        return this.fail(id, "auth_required", true);
    }
  }

  onSealed({ id, op, args }) {
    switch (op) {
      case "state.get":
        return this.reply(id, this.values);
      case "state.set":
        Object.assign(this.values, args.values);
        this.reply(id, this.values);
        return this.send({ body: { ev: "state", values: this.values } });
      case "schema.get":
        return this.reply(id, { schema: 1, kind: "light", controls: [] });
      case "pair.open":
        return this.role === "admin" ? this.reply(id, null) : this.fail(id, "forbidden");
      default:
        return this.fail(id, "unknown_op");
    }
  }
}

function setup(opts) {
  const light = new FakeLight(opts);
  const client = new Client(light.transport(), { timeoutMs: 500 });
  light.client = client;
  return { light, client };
}

test("hello with the default 20-byte packets, then the light's MTU", async () => {
  const { light, client } = setup({ mtu: 185 });
  const h = await client.hello();
  assert.equal(h.dev.id, "3c84279a1f60");
  assert.ok(light.packetsIn.every((n) => n <= 20));
  assert.equal(client.packetSize, 182);
});

test("pair, start a session, sealed requests and live state events", async () => {
  const { light, client } = setup();
  const h = await client.hello();
  const run = new PairingRun(client, h.dev.id);
  const sas = await run.start();
  assert.ok(sas.a >= 0 && sas.a < 35 && sas.b >= 0 && sas.b < 35);
  const paired = await run.confirm();
  assert.equal(paired.role, "admin");
  assert.equal(paired.key.extractable, false);
  assert.ok(light.phones.has(paired.phoneId));

  await client.startSession(paired.phoneId, paired.key);
  const events = [];
  client.onEvent = (ev) => events.push(ev);
  assert.deepEqual(await client.request("schema.get"), { schema: 1, kind: "light", controls: [] });
  assert.equal((await client.request("state.get")).w, 255);
  const after = await client.request("state.set", { values: { on: true, r: 255 } });
  assert.equal(after.on, true);
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(events.length, 1);
  assert.equal(events[0].values.r, 255);
  await assert.rejects(() => client.request("nope"), { code: "unknown_op" });
  // hello stays plain after session.start
  assert.equal((await client.hello()).proto, 1);
});

test("many requests in parallel keep counter order", async () => {
  const { client } = setup();
  const h = await client.hello();
  const run = new PairingRun(client, h.dev.id);
  await run.start();
  const p = await run.confirm();
  await client.startSession(p.phoneId, p.key);
  const res = await Promise.all(Array.from({ length: 10 }, (_, i) => client.request("state.set", { values: { brightness: i } })));
  assert.equal(res.at(-1).brightness, 9);
});

test("a tampered sealed response is dropped and the request times out", async () => {
  const { light, client } = setup();
  const warnings = [];
  client.onWarning = (w) => warnings.push(w);
  const h = await client.hello();
  const run = new PairingRun(client, h.dev.id);
  await run.start();
  const p = await run.confirm();
  await client.startSession(p.phoneId, p.key);
  light.tamperNext = true;
  await assert.rejects(() => client.request("state.get"), { code: "timeout" });
  assert.ok(warnings.some((w) => w.includes("authentication")));
  assert.equal((await client.request("state.get")).w, 255);
});

test("unknown phone gets auth_required on session.start", async () => {
  const { client } = setup();
  const { importPhoneKey } = await import("../lib/pairing.js");
  const key = await importPhoneKey(new Uint8Array(32));
  await assert.rejects(() => client.startSession("0011223344556677", key), { code: "auth_required" });
});

test("close rejects pending requests and further requests", async () => {
  const transport = { write: async () => {} };
  const client = new Client(transport, { timeoutMs: 1000 });
  let closed = null;
  client.onClose = (r) => { closed = r; };
  const pending = client.request("hello");
  client.close("gone");
  await assert.rejects(pending, { code: "disconnected" });
  await assert.rejects(() => client.request("hello"), { code: "disconnected" });
  assert.equal(closed, "gone");
});

test("plain events and unsolicited responses are ignored", async () => {
  const transport = { write: async () => {} };
  const client = new Client(transport, { timeoutMs: 1000 });
  const events = [];
  const warnings = [];
  client.onEvent = (e) => events.push(e);
  client.onWarning = (w) => warnings.push(w);
  const send = (o) => { for (const p of fragment(new Uint8Array(Buffer.concat([Buffer.of(1), A(JSON.stringify(o))])))) client.receivePacket(p); };
  send({ ev: "state", values: { on: true } });
  send({ id: 99, ok: true, data: 1 });
  await new Promise((r) => setTimeout(r, 10));
  assert.deepEqual(events, []);
  assert.equal(warnings.length, 1);
});

test("an error without id (light busy) fails no pending request, only warns", async () => {
  const transport = { write: async () => {} };
  const client = new Client(transport, { timeoutMs: 60000 });
  const warnings = [];
  client.onWarning = (w) => warnings.push(w);
  const send = (o) => { for (const p of fragment(new Uint8Array(Buffer.concat([Buffer.of(1), A(JSON.stringify(o))])))) client.receivePacket(p); };
  const first = client.request("hello");
  const second = client.request("hello");
  send({ ok: false, error: { code: "busy", message: "The light is busy, please try again" } });
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(warnings.length, 1);
  assert.equal(client.pending.size, 2, "both requests still wait: the dropped one cannot be told apart");
  send({ id: 2, ok: true, data: { proto: 1, mtu: 23 } });
  send({ id: 1, ok: true, data: { proto: 1, mtu: 23 } });
  assert.equal((await first).proto, 1);
  assert.equal((await second).proto, 1);
});
