import test from "node:test";
import assert from "node:assert/strict";
import { createDecipheriv, createECDH, hkdfSync } from "node:crypto";
import { readFileSync } from "node:fs";
import vm from "node:vm";

import { LightError } from "../lib/client.js";
import { BOX_INFO, GATEWAY_SETTINGS, POLL_LIMIT_MS, POLL_MS, gatewayRequester, sealWifi, statusText } from "../lib/gateway.js";
import { fixedKeyPair } from "./helpers.mjs";

const V = JSON.parse(readFileSync(new URL("./vectors/gw-wifi-v1.json", import.meta.url), "utf8"));
const UI_SRC = readFileSync(new URL("../ui.js", import.meta.url), "utf8");
const H = (s) => Buffer.from(s, "hex");
const settle = async () => { for (let i = 0; i < 20; i++) await new Promise((r) => setImmediate(r)); };
// Web Crypto finishes in node's thread pool, outside the event loop turns: wait for a condition (at most 2 s)
async function until(fn) {
  for (const end = Date.now() + 2000; !fn(); ) {
    if (Date.now() > end) throw new Error("timed out waiting");
    await new Promise((r) => setTimeout(r, 2));
  }
}

/* ---- the gateway's side, with node:crypto only: opens a box as the firmware does (main/setup.c) */

function gatewayKey(dHex) {
  const ec = createECDH("prime256v1");
  ec.setPrivateKey(H(dHex));
  const pk = ec.getPublicKey(null, "uncompressed");
  return {
    pk: pk.toString("base64url"),
    open(ssid, box) {
      const pkApp = Buffer.from(box.pk_app, "base64url");
      const Z = ec.computeSecret(pkApp);
      const K = Buffer.from(hkdfSync("sha256", Z, Buffer.concat([pk, pkApp]), Buffer.from(BOX_INFO), 32));
      const ct = Buffer.from(box.ct, "base64url");
      const d = createDecipheriv("aes-256-gcm", K, Buffer.from(box.iv, "base64url"));
      d.setAAD(Buffer.from(ssid, "utf8"));
      d.setAuthTag(ct.subarray(ct.length - 16));
      return JSON.parse(Buffer.concat([d.update(ct.subarray(0, ct.length - 16)), d.final()]).toString("utf8"));
    },
  };
}

/* ---- the box */

test("sealWifi reproduces the vector box with the fixed app key and iv", async () => {
  const app = await fixedKeyPair(V.in.d_app);
  const box = await sealWifi(V.pk, V.in.ssid, V.in.pass, { keyPair: app, iv: H(V.in.iv) });
  assert.deepEqual(box, V.box);
  assert.equal(V.pk_app, box.pk_app);
});

test("a random box opens on the gateway's side, and only with the right SSID as AAD", async () => {
  const gw = gatewayKey(V.in.d_gw);
  assert.equal(gw.pk, V.pk);
  const box = await sealWifi(gw.pk, "Office", "pa55 word ü");
  assert.equal(Buffer.from(box.iv, "base64url").length, 12);
  assert.equal(Buffer.from(box.pk_app, "base64url").length, 65);
  assert.notEqual(box.pk_app, V.pk_app); // a fresh app key every time
  assert.deepEqual(gw.open("Office", box), { ssid: "Office", pass: "pa55 word ü" });
  assert.throws(() => gw.open("Office2", box)); // the AAD binds the box to the SSID
  const bad = { ...box, ct: Buffer.from(box.ct, "base64url").map((b, i) => (i === 0 ? b ^ 1 : b)).toString("base64url") };
  assert.throws(() => gw.open("Office", bad));
});

test("sealWifi rejects a gateway key that is not a P-256 point", async () => {
  await assert.rejects(() => sealWifi(Buffer.alloc(65).toString("base64url"), "a", "b"));
  await assert.rejects(() => sealWifi("not base64!", "a", "b"));
  await assert.rejects(() => sealWifi(V.pk.slice(0, 40), "a", "b"));
});

/* ---- status text */

test("statusText: connected, connecting with a reason, none; setup window open or locked", () => {
  const t1 = statusText({ wifi: "connected", ssid: "Home", ip: "192.168.1.20", setup_open: true, setup_min_left: 1, fw: "1.0" });
  assert.equal(t1, "Wi-Fi: connected to Home (192.168.1.20)\nWi-Fi changes: open for 1 more minute\nSoftware: 1.0");
  const t2 = statusText({ wifi: "connecting", ssid: "Home", wifi_error: "auth", setup_open: false, setup_min_left: 0 });
  assert.match(t2, /connecting to Home — the password seems wrong/);
  assert.match(t2, /locked\. Unplug the gateway/);
  const t3 = statusText({ wifi: "none", setup_open: true, setup_min_left: 7 });
  assert.match(t3, /^Wi-Fi: none set\nWi-Fi changes: open \(no Wi-Fi saved\)$/);
  assert.match(statusText({ wifi: "connected", ssid: "Home", setup_open: true, setup_min_left: 7 }), /open for 7 more minutes/);
  assert.match(statusText(null), /none set/);
});

/* ---- requester with a fake gateway */

// Fake gateway client: a list of hello replies (the last repeats), a handler per op, every call recorded.
function fakeGateway({ hellos, ops = {}, key = gatewayKey(V.in.d_gw) }) {
  const calls = [];
  let n = 0;
  return {
    calls,
    key,
    async gatewayHello() {
      calls.push({ op: "gateway.hello" });
      const h = hellos[Math.min(n++, hellos.length - 1)];
      return { proto: 1, mtu: 247, name: "Athena Gateway 1A2B", fw: "1.0", pk: key.pk, ...h };
    },
    async gatewayRequest(op, args) {
      calls.push({ op, args });
      const a = ops[op];
      if (a instanceof Error) throw a;
      return typeof a === "function" ? a(args) : a;
    },
  };
}

// Fake time: sleep() moves the clock on.
function fakeTime() {
  let t = 0;
  return { now: () => t, sleep: async (ms) => { t += ms; } };
}

test("set: seals the password for this connection's key, then polls hello until connected", async () => {
  let seen = null;
  const gw = fakeGateway({
    hellos: [{ wifi: "none" }, { wifi: "connecting", ssid: "Home" }, { wifi: "connected", ssid: "Home", ip: "10.0.0.7" }],
    ops: { "gateway.wifi.set": (args) => { seen = gw.key.open(args.ssid, args.box); return { message: "Saved." }; } },
  });
  const statuses = [];
  const request = gatewayRequester(gw, { ...fakeTime(), onStatus: (h) => statuses.push(h.wifi) });
  const d = await request("gateway.wifi.set", { ssid: "Home", password: "secret pass" });
  assert.deepEqual(seen, { ssid: "Home", pass: "secret pass" });
  assert.equal(d.message, "Connected to Home (10.0.0.7).");
  assert.deepEqual(statuses, ["connecting", "connected"]);
  assert.deepEqual(gw.calls.map((c) => c.op), ["gateway.hello", "gateway.wifi.set", "gateway.hello", "gateway.hello"]);
  assert.deepEqual(Object.keys(gw.calls[1].args), ["ssid", "box"]); // the password only inside the box
  assert.ok(!JSON.stringify(gw.calls[1].args).includes("secret"));
});

test("set: a failed try is reported; after 30 s it stops polling", async () => {
  const failing = fakeGateway({ hellos: [{ wifi: "none" }, { wifi: "connecting", ssid: "Home", wifi_error: "auth" }], ops: { "gateway.wifi.set": { message: "Saved." } } });
  const d1 = await gatewayRequester(failing, fakeTime())("gateway.wifi.set", { ssid: "Home", password: "12345678" });
  assert.match(d1.message, /cannot connect: the password seems wrong/);

  const slow = fakeGateway({ hellos: [{ wifi: "none" }, { wifi: "connecting", ssid: "Home" }], ops: { "gateway.wifi.set": { message: "Saved." } } });
  const d2 = await gatewayRequester(slow, fakeTime())("gateway.wifi.set", { ssid: "Home", password: "" });
  assert.equal(d2.message, "Saved. The gateway is still connecting to Home.");
  assert.equal(slow.calls.filter((c) => c.op === "gateway.hello").length, 1 + POLL_LIMIT_MS / POLL_MS);
});

test("set and forget: the gateway's locked and too_far errors reach the caller unchanged", async () => {
  const locked = new LightError("locked", "Unplug the gateway, plug it in again, then change Wi-Fi within 10 minutes", "gateway");
  const far = new LightError("too_far", "Hold the phone closer to the gateway", "gateway");
  const gw = fakeGateway({ hellos: [{ wifi: "connected", ssid: "Home" }], ops: { "gateway.wifi.set": locked, "gateway.wifi.forget": far } });
  const request = gatewayRequester(gw, fakeTime());
  await assert.rejects(() => request("gateway.wifi.set", { ssid: "Home", password: "12345678" }), (e) => e.code === "locked" && e.source === "gateway");
  await assert.rejects(() => request("gateway.wifi.forget", {}), (e) => e.code === "too_far" && e.source === "gateway");
  assert.equal(gw.calls.filter((c) => c.op === "gateway.hello").length, 1); // no polling after an error
});

test("set: a gateway without pk is unsupported; the first hello passed in is reused", async () => {
  const old = fakeGateway({ hellos: [{ wifi: "none", pk: undefined }] });
  await assert.rejects(() => gatewayRequester(old, fakeTime())("gateway.wifi.set", { ssid: "a", password: "" }), (e) => e.code === "unsupported");
  const gw = fakeGateway({ hellos: [{ wifi: "connected", ssid: "a" }], ops: { "gateway.wifi.set": {} } });
  const first = await gw.gatewayHello();
  gw.calls.length = 0;
  const request = gatewayRequester(gw, { ...fakeTime(), hello: first });
  assert.match((await request("gateway.status")).text, /connected to a/); // the passed hello, not read again
  assert.match((await request("gateway.status")).text, /connected to a/);
  assert.deepEqual(gw.calls.map((c) => c.op), ["gateway.hello"]); // the second status reads again
  await request("gateway.wifi.set", { ssid: "a", password: "" });
  assert.equal(gw.calls[1].op, "gateway.wifi.set"); // pk of the last hello: no hello in between
  assert.deepEqual(await request("gateway.forget_here"), { forget: true });
  await assert.rejects(() => request("nope"), (e) => e.code === "bad_request");
});

/* ---- the card in the settings renderer (ui.js), minimal DOM as in settings.test.mjs */

class Node {
  constructor(doc) { this.ownerDocument = doc; this.parentNode = null; }
  remove() { if (this.parentNode) { const c = this.parentNode.children; c.splice(c.indexOf(this), 1); this.parentNode = null; } }
}
class Text extends Node {
  constructor(doc, t) { super(doc); this.data = String(t); }
  get textContent() { return this.data; }
}
class Element extends Node {
  constructor(doc, tag) {
    super(doc);
    this.tagName = tag.toUpperCase();
    this.children = [];
    this.attrs = {};
    this.dataset = {};
    this.className = "";
    this.listeners = {};
    this.value = "";
  }
  append(...ns) {
    for (const n of ns) {
      const node = typeof n === "string" ? new Text(this.ownerDocument, n) : n;
      node.remove();
      node.parentNode = this;
      this.children.push(node);
    }
  }
  get textContent() { return this.children.map((c) => c.textContent).join(""); }
  set textContent(t) { for (const c of [...this.children]) c.remove(); if (t !== "") this.append(String(t)); }
  set innerHTML(v) { throw new Error("innerHTML used"); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  addEventListener(t, fn) { (this.listeners[t] ||= []).push(fn); }
  removeEventListener(t, fn) { const l = this.listeners[t] || []; const i = l.indexOf(fn); if (i >= 0) l.splice(i, 1); }
  click() { for (const fn of [...(this.listeners.click || [])]) fn({}); }
  all() { const out = []; for (const c of this.children) if (c instanceof Element) out.push(c, ...c.all()); return out; }
  q(fn) { return this.all().find(fn) || null; }
  control(id) { return this.q((e) => e.dataset.control === id); }
  input(name) { return this.q((e) => e.dataset.input === name); }
}

function mountCard(gw, extra = {}) {
  const ctx = { console, setTimeout, clearTimeout };
  vm.createContext(ctx);
  vm.runInContext(UI_SRC, ctx, { filename: "ui.js" });
  const win = { asked: [], confirm(t) { this.asked.push(t); return true; } };
  const doc = { defaultView: win, createElement: (t) => new Element(doc, t) };
  const box = doc.createElement("div");
  const forgets = [];
  let card = null;
  const request = gatewayRequester(gw, { ...fakeTime(), onStatus: () => card.refresh(["gw_status"]), ...extra });
  card = ctx.OLUI.renderSettings(box, GATEWAY_SETTINGS, {
    role: "admin",
    request,
    errText: (e) => (e && e.code === "locked" ? "LOCKED" : e && e.code === "too_far" ? "TOO FAR" : (e && e.message) || String(e)),
    onForget: (d) => forgets.push(d),
  });
  return { box, win, forgets };
}

test("card: status, scan, pick, password, Save over a box, then connected", async () => {
  let seen = null;
  const gw = fakeGateway({
    hellos: [{ wifi: "none", setup_open: true, setup_min_left: 10 }, { wifi: "connected", ssid: "Cafe <b>", ip: "10.0.0.9", setup_open: true, setup_min_left: 9 }],
    ops: {
      "gateway.wifi.scan": { networks: [{ ssid: "Home", rssi: -70, secure: true }, { ssid: "Cafe <b>", rssi: -50, secure: true }] },
      "gateway.wifi.set": (args) => { seen = gw.key.open(args.ssid, args.box); return { message: "Saved." }; },
    },
  });
  const { box } = mountCard(gw);
  await settle();
  assert.match(box.control("gw_status").textContent, /^Wi-Fi: none set\nWi-Fi changes: open \(no Wi-Fi saved\)/);
  box.q((e) => e.dataset.search === "ssid").click();
  await settle();
  const list = box.q((e) => e.dataset.networks === "ssid");
  assert.deepEqual(list.children.map((c) => c.textContent), ["Cafe <b>", "Home"]);
  list.children[0].click();
  box.input("password").value = "hunter22";
  box.control("gw_wifi_set").q((e) => e.dataset.submit === "gw_wifi_set").click();
  const form = box.control("gw_wifi_set");
  await until(() => form.q((e) => e.className === "msg").textContent.startsWith("Connected"));
  assert.deepEqual(seen, { ssid: "Cafe <b>", pass: "hunter22" });
  assert.equal(form.q((e) => e.className === "msg").textContent, "Connected to Cafe <b> (10.0.0.9).");
  assert.equal(box.input("password").value, ""); // cleared after the submit
  assert.match(box.control("gw_status").textContent, /^Wi-Fi: connected to Cafe <b> \(10\.0\.0\.9\)/);
});

test("card: locked and too_far show their messages; Forget gateway reaches the app", async () => {
  const gw = fakeGateway({
    hellos: [{ wifi: "connected", ssid: "Home", setup_open: false, setup_min_left: 0 }],
    ops: {
      "gateway.wifi.set": new LightError("locked", "x", "gateway"),
      "gateway.wifi.forget": new LightError("too_far", "y", "gateway"),
    },
  });
  const { box, win, forgets } = mountCard(gw);
  await settle();
  box.input("ssid").value = "Home";
  const form = box.control("gw_wifi_set");
  form.q((e) => e.dataset.submit === "gw_wifi_set").click();
  await until(() => form.q((e) => e.className === "msg err"));
  assert.equal(form.q((e) => e.className === "msg err").textContent, "LOCKED");
  const forget = box.control("gw_wifi_forget");
  forget.click();
  await settle();
  const msg = forget.parentNode.children[forget.parentNode.children.indexOf(forget) + 1]; // the action's message
  assert.equal(msg.className, "msg err");
  assert.equal(msg.textContent, "TOO FAR");
  box.control("gw_forget").click();
  await settle();
  assert.deepEqual(forgets, [{ forget: true }]);
  assert.equal(win.asked.length, 2); // Forget network and Forget gateway ask first
});
