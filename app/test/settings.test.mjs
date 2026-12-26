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
  const events = { roles: [], restarts: 0, restartData: [], forgets: [] };
  const ui = OLUI.renderSettings(box, SETTINGS, {
    role,
    request: light.request,
    onRole: (r) => events.roles.push(r),
    onRestart: (data) => { events.restarts++; events.restartData.push(data); },
    onForget: (data) => events.forgets.push(data),
    ...extra,
  });
  return { OLUI, doc, box, ui, light, events };
}

/* ---- the description */

// 3.5 KB: the settings.schema reply carries the file (as compact JSON, a little shorter) inside one sealed message
// of at most 4096 bytes, together with {"id":..,"ok":true,"data":..}, the 9-byte header and the 16-byte tag.
const SETTINGS_MAX = 3584;

test("settings_schema.json is valid, under 3.5 KB, and every op exists with a fitting role", () => {
  const OLUI = load();
  assert.ok(statSync(SETTINGS_URL).size < SETTINGS_MAX, "settings_schema.json must stay under 3.5 KB (BLE messages: 4 KB)");
  const groups = OLUI.validateSettings(SETTINGS);
  assert.deepEqual(groups.map((g) => g.id + ":" + g.role), [
    "wifi:admin", "name:admin", "phones:admin", "admin:admin", "user_pw:admin", "matrix:admin", "diag:admin",
    "reset:admin", "elevate:user",
  ]);
  assert.deepEqual(groups.flatMap((g) => g.items.map((i) => i.type + ":" + i.id)), [
    "info:wifi", "form:wifi_set", "action:wifi_forget",
    "info:device", "form:name_set",
    "info:phones", "action:pair_open", "action:phones_forget", "action:admin_drop",
    "form:admin_pw",
    "info:user_pw", "form:user_pw_set", "action:user_pw_clear",
    "action:matrix",
    "action:diag", "action:log",
    "action:reset_accounts",
    "form:elevate",
  ]);
  // what changes the name, forgets phones or erases accounts asks first
  const items = Object.fromEntries(groups.flatMap((g) => g.items.map((i) => [i.id, i])));
  for (const id of ["wifi_forget", "name_set", "phones_forget", "admin_drop", "user_pw_clear", "reset_accounts"]) {
    assert.equal(typeof items[id].confirm, "string", id + " needs a confirm");
  }
  assert.match(items.phones_forget.confirm, /this phone too/);
  assert.match(items.phones_forget.confirm, /no admin until the next pairing/);
  assert.match(items.reset_accounts.confirm, /unplug it and plug it in again, then pair/);
  assert.equal(items.admin_drop.label, "Sign out as admin");
  assert.equal(items.admin_drop.confirm, "Sign out as admin on this phone? You can become admin again with the admin password.");
  // info ids are the settings event ids of the light (ops.h): wifi, phones, user_pw (device: no event, rename restarts)
  assert.deepEqual(groups.flatMap((g) => g.items.filter((i) => i.type === "info").map((i) => i.id)), ["wifi", "device", "phones", "user_pw"]);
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

test("role filter: admin phones see every admin group, user phones only Become admin", async () => {
  const admin = mount("admin", { "wifi.get": { text: "Connected to Home (192.168.1.5)." } });
  assert.deepEqual([...admin.ui.groups()], ["wifi", "name", "phones", "admin", "user_pw", "matrix", "diag", "reset"]);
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
  const wifiCalls = () => light.calls.filter((c) => c.op === "wifi.get").length;
  await settle();
  assert.equal(box.control("wifi").textContent, "state 1");
  assert.deepEqual(light.calls.map((c) => c.op), ["wifi.get", "device.get", "phones.get", "auth.user_get"], "each info reads once");
  ui.refresh(["name"]);
  await settle();
  assert.equal(light.calls.length, 4);
  ui.refresh(["wifi"]);
  await settle();
  assert.equal(box.control("wifi").textContent, "state 2");
  assert.equal(light.calls.length, 5);
  ui.refresh(["phones", "user_pw"]);
  await settle();
  assert.deepEqual(light.calls.slice(5).map((c) => c.op), ["phones.get", "auth.user_get"]);
  ui.destroy();
  ui.refresh(["wifi"]);
  await settle();
  assert.equal(wifiCalls(), 2, "nothing after destroy");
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

/* ---- stage B2a: confirm on forms, text replies, restart and forget */

// the pre.log of an item: inside a form, or right after an action's button and message
const pre = (box, id) => {
  const c = box.control(id);
  if (c.tagName !== "BUTTON") return c.children.find((e) => e.tagName === "PRE" && e.className === "log") || null;
  const sib = c.parentNode.children;
  const p = sib[sib.indexOf(c) + 2];
  return p && p.tagName === "PRE" && p.className === "log" ? p : null;
};

test("form with confirm: asks first, sends nothing when cancelled, then sends", async () => {
  const no = mount("admin", { "name.set": { message: "Saved.", restart: true } }, {}, false);
  no.box.input("name").value = "Front Door";
  no.box.control("name_set").q((e) => e.dataset.submit === "name_set").click();
  await settle();
  assert.equal(no.doc.defaultView.asked.length, 1);
  assert.match(no.doc.defaultView.asked[0], /restarts/);
  assert.equal(no.light.calls.some((c) => c.op === "name.set"), false, "cancelled");
  assert.equal(no.events.restarts, 0);
  // an empty field is refused before asking
  const empty = mount("admin", {}, {}, true);
  empty.box.control("name_set").q((e) => e.dataset.submit === "name_set").click();
  await settle();
  assert.equal(empty.doc.defaultView.asked.length, 0);
  const yes = mount("admin", { "name.set": { message: "Saved.", restart: true, host: "front-door", host_local: "front-door.local" } });
  yes.box.input("name").value = "Front Door";
  yes.box.control("name_set").q((e) => e.dataset.submit === "name_set").click();
  await settle();
  assert.deepEqual(yes.light.calls.at(-1), { op: "name.set", args: { name: "Front Door" } });
  assert.equal(yes.events.restarts, 1);
  assert.equal(yes.events.restartData[0].host, "front-door", "onRestart receives the reply");
});

test("form with confirm: a cancelled password form clears its password fields", async () => {
  const OLUI = load();
  const settings = { settings: 1, groups: [{ id: "g", label: "G", role: "admin", items: [
    { type: "form", id: "f", op: "auth.set_user", submit: "Save", confirm: "Sure?", inputs: [{ name: "password", label: "P", kind: "password", repeat: true }] },
  ] }] };
  const doc = makeDoc(false);
  const box = doc.createElement("div");
  const light = fakeLight({});
  OLUI.renderSettings(box, settings, { role: "admin", request: light.request });
  box.input("password").value = "pw1";
  box.input("password_again").value = "pw1";
  box.control("f").q((e) => e.dataset.submit === "f").click();
  await settle();
  assert.equal(light.calls.length, 0);
  assert.equal(box.input("password").value, "");
  assert.equal(box.input("password_again").value, "");
  assert.throws(() => OLUI.validateSettings({ settings: 1, groups: [{ id: "g", label: "G", role: "admin", items: [
    { type: "form", id: "f", op: "x", submit: "Go", confirm: 5, inputs: [{ name: "a", label: "A", kind: "text" }] },
  ] }] }), /confirm/);
});

test("text reply: shows in a pre.log as plain text, hidden before and cleared on the next click", async () => {
  const evil = "line 1\n<img src=x onerror=alert(1)>\n<script>alert(2)</script>";
  let n = 0;
  const { box } = mount("admin", { "diag.get": () => ({ text: n++ ? "second" : evil }), "diag.log": { text: "" } });
  const p = pre(box, "diag");
  assert.ok(p, "a pre.log belongs to the action");
  assert.equal(p.hidden, true);
  box.control("diag").click();
  await settle();
  assert.equal(p.hidden, false);
  assert.equal(p.textContent, evil, "markup stays text");
  assert.equal(p.children.length, 1, "one text node, no elements");
  assert.equal(p.children[0].constructor.name, "Text");
  const msg = box.control("diag").parentNode.children.find((c) => c.className === "msg");
  assert.equal(msg.textContent, "", "no \"Done.\" above a text");
  box.control("diag").click();
  await settle();
  assert.equal(p.textContent, "second");
  // an empty text keeps the box hidden
  box.control("log").click();
  await settle();
  assert.equal(pre(box, "log").hidden, true);
});

test("text reply of a form, and a failed text request shows the error without text", async () => {
  const err = Object.assign(new Error("raw"), { code: "busy" });
  const OLUI = load();
  const settings = { settings: 1, groups: [{ id: "g", label: "G", role: "admin", items: [
    { type: "form", id: "f", op: "x.run", submit: "Go", inputs: [{ name: "a", label: "A", kind: "text" }] },
    { type: "action", id: "b", op: "x.fail", label: "B" },
  ] }] };
  const doc = makeDoc();
  const box = doc.createElement("div");
  OLUI.renderSettings(box, settings, { role: "admin", request: fakeLight({ "x.run": { message: "Ok.", text: "<b>x</b>" }, "x.fail": err }).request, errText: (e) => "E:" + e.code });
  box.input("a").value = "1";
  box.control("f").q((e) => e.dataset.submit === "f").click();
  await settle();
  assert.equal(pre(box, "f").textContent, "<b>x</b>");
  assert.equal(box.control("f").q((e) => e.className === "msg").textContent, "Ok.");
  box.control("b").click();
  await settle();
  assert.equal(pre(box, "b").hidden, true);
  assert.equal(box.control("b").parentNode.children.find((c) => c.className === "msg err").textContent, "E:busy");
});

test("forget reply: onForget gets the reply and wins over restart", async () => {
  const fa = mount("admin", { "phones.forget_all": { message: "All forgotten.", forget: true } });
  fa.box.control("phones_forget").click();
  await settle();
  assert.match(fa.doc.defaultView.asked[0], /this phone too/);
  assert.deepEqual(fa.events.forgets, [{ message: "All forgotten.", forget: true }]);
  assert.equal(fa.events.restarts, 0);
  const reset = mount("admin", { "reset.accounts": { message: "Erased.", restart: true, forget: true } });
  reset.box.control("reset_accounts").click();
  await settle();
  assert.equal(reset.events.forgets.length, 1);
  assert.equal(reset.events.restarts, 0, "a forgotten phone cannot reconnect: no restart wait");
  const cancelled = mount("admin", { "reset.accounts": { message: "Erased.", restart: true, forget: true } }, {}, false);
  cancelled.box.control("reset_accounts").click();
  await settle();
  assert.equal(cancelled.light.calls.some((c) => c.op === "reset.accounts"), false);
  // without onForget nothing breaks and restart is not called instead
  const bare = mount("admin", { "phones.forget_all": { message: "x", forget: true, restart: true } }, { onForget: undefined });
  bare.box.control("phones_forget").click();
  await settle();
  assert.equal(bare.events.restarts, 0);
});

test("every new op of the settings is admin only in the light's op table", () => {
  for (const op of ["device.get", "name.set", "auth.user_get", "auth.set_user", "auth.clear_user", "phones.get",
    "phones.forget_all", "matrix.test", "diag.get", "diag.log", "reset.accounts", "auth.drop"]) {
    assert.equal(OPS[op], "admin", op);
  }
  assert.equal(Object.keys(OPS).length, 29);
});

test("Sign out as admin: admin phones only, asks first, the user role reaches the app, last_admin is shown", async () => {
  const user = mount("user", {});
  assert.equal(user.box.control("admin_drop"), null, "a user phone has nothing to sign out of");
  assert.ok(user.box.control("elevate"));

  const answers = { "phones.get": { text: "" }, "auth.drop": { role: "user", message: "This phone is a user phone now." } };
  const no = mount("admin", answers, {}, false);
  no.box.control("admin_drop").click();
  await settle();
  assert.deepEqual(no.doc.defaultView.asked, ["Sign out as admin on this phone? You can become admin again with the admin password."]);
  assert.equal(no.light.calls.some((c) => c.op === "auth.drop"), false, "cancelled");
  assert.deepEqual(no.events.roles, []);

  const yes = mount("admin", answers);
  yes.box.control("admin_drop").click();
  await settle();
  assert.deepEqual(yes.light.calls.filter((c) => c.op === "auth.drop"), [{ op: "auth.drop", args: {} }]);
  assert.deepEqual(yes.events.roles, ["user"]);

  const msg = "Set an admin password first, so you can become admin again.";
  const last = mount("admin", { "phones.get": { text: "" }, "auth.drop": Object.assign(new Error(msg), { code: "last_admin" }) });
  last.box.control("admin_drop").click();
  await settle();
  const btn = last.box.control("admin_drop");
  const m = btn.parentNode.children[btn.parentNode.children.indexOf(btn) + 1]; // the action's own message
  assert.equal(m.className, "msg err");
  assert.equal(m.textContent, msg);
  assert.deepEqual(last.events.roles, []);
});
