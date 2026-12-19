import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync, statSync } from "node:fs";
import vm from "node:vm";

const SRC = readFileSync(new URL("../ui.js", import.meta.url), "utf8");
const FW = new URL("../../devices/outdoor-light/firmware/", import.meta.url);
const SETTINGS_URL = new URL("main/settings_schema.json", FW);
const SETTINGS = JSON.parse(readFileSync(SETTINGS_URL, "utf8"));
// op table of the light: name and least role
const OPS = Object.fromEntries(
  [...readFileSync(new URL("components/lamp_core/cmd_ops.c", FW), "utf8").matchAll(/\{ "([a-z._]+)", CMD_ROLE_([A-Z]+), (true|false) \}/g)]
    .map((m) => [m[1], m[2].toLowerCase()]),
);

/* ---- minimal DOM stub: what renderSettings uses */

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
  // text from the light (SSIDs, messages) must never be parsed as HTML
  set innerHTML(v) { throw new Error("innerHTML used"); }
  set outerHTML(v) { throw new Error("outerHTML used"); }
  insertAdjacentHTML() { throw new Error("insertAdjacentHTML used"); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  addEventListener(t, fn) { (this.listeners[t] ||= []).push(fn); }
  removeEventListener(t, fn) { const l = this.listeners[t] || []; const i = l.indexOf(fn); if (i >= 0) l.splice(i, 1); }
  click() { for (const fn of [...(this.listeners.click || [])]) fn({}); }
  all() { const out = []; for (const c of this.children) if (c instanceof Element) out.push(c, ...c.all()); return out; }
  q(fn) { return this.all().find(fn) || null; }
  control(id) { return this.q((e) => e.dataset.control === id); }
  input(name) { return this.q((e) => e.dataset.input === name); }
  group(id) { return this.q((e) => e.dataset.group === id); }
}
function makeDoc(confirmAnswer = true) {
  const win = { asked: [], confirm(t) { this.asked.push(t); return confirmAnswer; } };
  const doc = { defaultView: win, createElement: (t) => new Element(doc, t) };
  return doc;
}

function load() {
  const ctx = { console, setTimeout, clearTimeout };
  vm.createContext(ctx);
  vm.runInContext(SRC, ctx, { filename: "ui.js" });
  return ctx.OLUI;
}

const settle = async () => { for (let i = 0; i < 20; i++) await Promise.resolve(); };

// Fake light: answers per op, records every request.
function fakeLight(answers) {
  const calls = [];
  const request = async (op, args) => {
    calls.push({ op, args: { ...args } });
    const a = answers[op];
    if (a instanceof Error) throw a;
    return typeof a === "function" ? a(args, calls) : a;
  };
  return { calls, request };
}

function mount(role, answers, extra = {}, confirmAnswer = true) {
  const OLUI = load();
  const doc = makeDoc(confirmAnswer);
  const box = doc.createElement("div");
  const light = fakeLight(answers);
  const events = { roles: [], restarts: 0 };
  const ui = OLUI.renderSettings(box, SETTINGS, {
    role,
    request: light.request,
    onRole: (r) => events.roles.push(r),
    onRestart: () => { events.restarts++; },
    ...extra,
  });
  return { OLUI, doc, box, ui, light, events };
}

/* ---- the description */

test("settings_schema.json is valid, under 3 KB, and every op exists with a fitting role", () => {
  const OLUI = load();
  assert.ok(statSync(SETTINGS_URL).size < 3072, "settings_schema.json must stay under 3 KB (BLE replies: 4 KB)");
  const groups = OLUI.validateSettings(SETTINGS);
  assert.deepEqual(groups.map((g) => g.id + ":" + g.role), ["wifi:admin", "phones:admin", "admin:admin", "elevate:user"]);
  assert.deepEqual(groups.flatMap((g) => g.items.map((i) => i.type + ":" + i.id)), [
    "info:wifi", "form:wifi_set", "action:wifi_forget", "action:pair_open", "form:admin_pw", "form:elevate",
  ]);
  assert.equal(OPS["settings.schema"], "user");
  for (const g of groups) {
    for (const it of g.items) {
      const ops = [it.op, ...(it.inputs || []).map((f) => f.scan).filter(Boolean)];
      for (const op of ops) {
        assert.ok(op in OPS, op + " is not in the light's op table");
        if (g.role === "user") assert.equal(OPS[op], "user", op + " must be open to user phones");
      }
    }
  }
});

test("settings checks reject malformed items and skip unknown types", () => {
  const OLUI = load();
  const one = (items, g = {}) => ({ settings: 1, groups: [{ id: "g", label: "G", role: "admin", items, ...g }] });
  assert.throws(() => OLUI.validateSettings(null));
  assert.throws(() => OLUI.validateSettings({ settings: 2, groups: [] }), /version/);
  assert.throws(() => OLUI.validateSettings({ settings: 1 }), /groups/);
  assert.throws(() => OLUI.validateSettings(one([], { role: "guest" })), /role/);
  assert.throws(() => OLUI.validateSettings(one([], { label: 3 })), /label/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "info", id: "a", op: "x" }, { type: "info", id: "a", op: "x" }])), /duplicate/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "info", id: "a", op: "Bad Op" }])), /op/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "action", id: "a", op: "x" }])), /label/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "form", id: "f", op: "x", submit: "Go", inputs: [] }])), /inputs/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "form", id: "f", op: "x", submit: "Go", inputs: [{ name: "a", label: "A", kind: "file" }] }])), /kind/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "form", id: "f", op: "x", submit: "Go", inputs: [{ name: "a", label: "A", kind: "network" }] }])), /scan/);
  assert.throws(() => OLUI.validateSettings(one([{ type: "form", id: "f", op: "x", submit: "Go", inputs: [{ name: "a", label: "A", kind: "text", repeat: "yes" }] }])), /repeat/);
  const g = OLUI.validateSettings(one([{ type: "slider", id: "s" }, { type: "info", id: "i", op: "x.get" }]));
  assert.deepEqual([...g[0].items.map((i) => i.id)], ["i"]);
});

/* ---- rendering */

test("role filter: admin phones see Wi-Fi, Phones and Admin password, user phones only Become admin", async () => {
  const admin = mount("admin", { "wifi.get": { text: "Connected to Home (192.168.1.5)." } });
  assert.deepEqual([...admin.ui.groups()], ["wifi", "phones", "admin"]);
  assert.equal(admin.box.group("elevate"), null);
  await settle();
  assert.equal(admin.box.control("wifi").textContent, "Connected to Home (192.168.1.5).");
  const user = mount("user", {});
  assert.deepEqual([...user.ui.groups()], ["elevate"]);
  assert.equal(user.box.control("wifi"), null);
  assert.equal(user.light.calls.length, 0, "a user phone does not call admin ops");
  assert.equal(mount("none", {}).box.children.length, 0);
  admin.ui.destroy();
  assert.equal(admin.box.children.length, 0);
});

test("form: sends its args, checks the repeat field (never sent) and clears passwords", async () => {
  const { box, light } = mount("admin", { "wifi.get": { text: "" }, "auth.set_admin": { message: "Admin password set." } });
  const form = box.control("admin_pw");
  const submit = form.q((e) => e.dataset.submit === "admin_pw");
  const msg = form.q((e) => e.className.startsWith("msg"));
  submit.click();
  await settle();
  assert.match(msg.textContent, /Please fill in/);
  form.input("password").value = "secret1";
  form.input("password_again").value = "secret2";
  submit.click();
  await settle();
  assert.equal(msg.textContent, "The two entries do not match.");
  assert.equal(msg.className, "msg err");
  assert.equal(light.calls.filter((c) => c.op === "auth.set_admin").length, 0);
  form.input("password_again").value = "secret1";
  submit.click();
  await settle();
  assert.deepEqual(light.calls.at(-1), { op: "auth.set_admin", args: { password: "secret1" } });
  assert.equal(msg.textContent, "Admin password set.");
  assert.equal(form.input("password").value, "");
  assert.equal(form.input("password_again").value, "");
});

test("form: an error shows the error text and still clears passwords; optional empty fields are sent", async () => {
  const err = Object.assign(new Error("raw"), { code: "busy" });
  const { box, light } = mount("admin", { "wifi.get": { text: "" }, "wifi.set": err }, { errText: (e) => "E:" + e.code });
  box.input("ssid").value = "Home";
  box.control("wifi_set").q((e) => e.dataset.submit === "wifi_set").click();
  await settle();
  assert.deepEqual(light.calls.at(-1), { op: "wifi.set", args: { ssid: "Home", password: "" } });
  assert.equal(box.control("wifi_set").q((e) => e.className.startsWith("msg")).textContent, "E:busy");
  assert.equal(box.input("ssid").value, "Home", "the network name stays");
});

test("network: Search lists the networks (strongest first, once) and a tap fills the field", async () => {
  const { box, light } = mount("admin", {
    "wifi.get": { text: "" },
    "wifi.scan": { networks: [{ ssid: "Weak", rssi: -80, secure: true }, { ssid: "Home", rssi: -40, secure: true }, { ssid: "Home", rssi: -70, secure: true }, { ssid: "Cafe", rssi: -60, secure: false }, { ssid: "", rssi: -10 }] },
  });
  box.q((e) => e.dataset.search === "ssid").click();
  await settle();
  assert.equal(light.calls.at(-1).op, "wifi.scan");
  const list = box.q((e) => e.dataset.networks === "ssid");
  assert.deepEqual(list.children.map((c) => c.textContent), ["Home", "Cafe (open)", "Weak"]);
  list.children[1].click();
  assert.equal(box.input("ssid").value, "Cafe");
  assert.equal(list.children.length, 0);
});

test("network and info: SSIDs and texts with markup stay plain text", async () => {
  const evil = "<img src=x onerror=alert(1)>";
  const { box } = mount("admin", {
    "wifi.get": { text: "Connected to " + evil },
    "wifi.scan": { networks: [{ ssid: evil, rssi: -50, secure: false }] },
    "wifi.set": { message: "Testing " + evil },
  });
  await settle();
  assert.equal(box.control("wifi").textContent, "Connected to " + evil);
  box.q((e) => e.dataset.search === "ssid").click();
  await settle();
  const list = box.q((e) => e.dataset.networks === "ssid");
  assert.equal(list.children.length, 1);
  assert.equal(list.children[0].textContent, evil + " (open)");
  assert.equal(list.children[0].dataset.ssid, evil);
  list.children[0].click();
  assert.equal(box.input("ssid").value, evil);
  box.control("wifi_set").q((e) => e.dataset.submit === "wifi_set").click();
  await settle();
  assert.equal(box.control("wifi_set").q((e) => e.className.startsWith("msg")).textContent, "Testing " + evil);
});

test("network: a failed or malformed scan reply shows an error or an empty list, never throws", async () => {
  const failed = mount("admin", { "wifi.get": { text: "" }, "wifi.scan": new Error("busy") }, { errText: (e) => "E:" + e.message });
  failed.box.q((e) => e.dataset.search === "ssid").click();
  await settle();
  assert.equal(failed.box.control("wifi_set").q((e) => e.className.startsWith("msg")).textContent, "E:busy");
  assert.equal(failed.box.q((e) => e.dataset.search === "ssid").disabled, false, "Search usable again");
  const odd = mount("admin", { "wifi.get": { text: "" }, "wifi.scan": { networks: [null, 5, { ssid: 7 }, { rssi: -1 }] } });
  odd.box.q((e) => e.dataset.search === "ssid").click();
  await settle();
  assert.equal(odd.box.q((e) => e.dataset.networks === "ssid").children.length, 0);
});

test("info: refreshes on a settings event naming its id, ignores others", async () => {
  let n = 0;
  const { box, ui, light } = mount("admin", { "wifi.get": () => ({ text: "state " + ++n }) });
  await settle();
  assert.equal(box.control("wifi").textContent, "state 1");
  ui.refresh(["name"]);
  await settle();
  assert.equal(light.calls.length, 1);
  ui.refresh(["wifi"]);
  await settle();
  assert.equal(box.control("wifi").textContent, "state 2");
  ui.destroy();
  ui.refresh(["wifi"]);
  await settle();
  assert.equal(light.calls.length, 2, "nothing after destroy");
});

test("action: asks first, shows the message; role and restart replies reach the app", async () => {
  const no = mount("admin", { "wifi.get": { text: "" }, "wifi.forget": { message: "Forgotten." } }, {}, false);
  no.box.control("wifi_forget").click();
  await settle();
  assert.equal(no.doc.defaultView.asked.length, 1);
  assert.equal(no.light.calls.some((c) => c.op === "wifi.forget"), false, "cancelled");
  const yes = mount("admin", { "wifi.get": { text: "" }, "wifi.forget": { message: "Forgotten." }, "pair.open": { message: "Open.", restart: true } });
  yes.box.control("wifi_forget").click();
  await settle();
  assert.equal(yes.box.control("wifi_forget").parentNode.children.find((c) => c.className === "msg").textContent, "Forgotten.");
  yes.box.control("pair_open").click();
  await settle();
  assert.equal(yes.events.restarts, 1);
  const user = mount("user", { "auth.elevate": { role: "admin" } });
  user.box.input("password").value = "pw";
  user.box.control("elevate").q((e) => e.dataset.submit === "elevate").click();
  await settle();
  assert.deepEqual(user.light.calls, [{ op: "auth.elevate", args: { password: "pw" } }]);
  assert.deepEqual(user.events.roles, ["admin"]);
});
