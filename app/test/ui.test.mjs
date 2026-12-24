import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

const SRC = readFileSync(new URL("../ui.js", import.meta.url), "utf8");
const SCHEMA_URL = new URL("../../devices/outdoor-light/firmware/main/schema.json", import.meta.url);
const SCHEMA = JSON.parse(readFileSync(SCHEMA_URL, "utf8"));

/* ---- minimal DOM stub: just what ui.js uses */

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
    const props = {};
    this.style = { props, setProperty: (k, v) => { props[k] = v; } };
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
  set textContent(t) { for (const c of [...this.children]) c.remove(); this.append(String(t)); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  addEventListener(t, fn) { (this.listeners[t] ||= []).push(fn); }
  removeEventListener(t, fn) { const l = this.listeners[t] || []; const i = l.indexOf(fn); if (i >= 0) l.splice(i, 1); }
  dispatch(t, ev = {}) { for (const fn of [...(this.listeners[t] || [])]) fn(ev); }
  click() { this.dispatch("click"); }
  getBoundingClientRect() { return { left: 0, top: 0, width: 100, height: 100 }; }
  setPointerCapture() {}
  get clientWidth() { return 0; }
  all() { const out = []; for (const c of this.children) if (c instanceof Element) out.push(c, ...c.all()); return out; }
  find(fn) { return this.all().filter(fn); }
  control(id) { return this.all().find((e) => e.dataset.control === id) || null; }
  preset(key) { return this.all().find((e) => e.dataset.preset === key) || null; }
}
function makeDoc() {
  const win = { devicePixelRatio: 1, listeners: {}, addEventListener(t, f) { (this.listeners[t] ||= []).push(f); }, removeEventListener(t, f) { const l = this.listeners[t] || []; l.splice(l.indexOf(f), 1); } };
  const doc = { activeElement: null, defaultView: win, createElement: (t) => new Element(doc, t) };
  return doc;
}

// Loads ui.js as a classic script into a fresh context with a controllable clock.
function load(globals = {}) {
  const clock = { t: 1_000_000 };
  const timers = [];
  const ctx = {
    Date: { now: () => clock.t },
    setTimeout: (fn, ms) => { const t = { fn, at: clock.t + ms, done: false }; timers.push(t); return t; },
    clearTimeout: (t) => { if (t) t.done = true; },
    console,
    ...globals,
  };
  vm.createContext(ctx);
  vm.runInContext(SRC, ctx, { filename: "ui.js" });
  // advance the fake clock and run due timers
  const tick = async (ms) => {
    const end = clock.t + ms;
    for (;;) {
      const due = timers.filter((t) => !t.done && t.at <= end).sort((a, b) => a.at - b.at)[0];
      if (!due) break;
      clock.t = Math.max(clock.t, due.at);
      due.done = true;
      due.fn();
      for (let i = 0; i < 5; i++) await Promise.resolve();
    }
    clock.t = end;
  };
  return { OLUI: ctx.OLUI, clock, tick };
}

const settle = async () => { for (let i = 0; i < 10; i++) await Promise.resolve(); };

const VALUES = { on: true, brightness: 128, r: 255, g: 0, b: 0, w: 51, current_ma: 1234, limited: true };

/* ---- schema */

// The binding limit: schema.get sends the schema as compact JSON (cJSON_PrintUnformatted in ble.c) inside one sealed
// message of at most 4096 bytes, with {"id":..,"ok":true,"data":..}, the 9-byte header and the 16-byte tag. The file's
// own whitespace and line ends (LF or CRLF) do not count: /api/schema sends the file as it is, without a limit.
const BLE_MSG_MAX = 4096;
const OLP1_OVERHEAD = 9 + 16;
const WORST_ID = -1.2345678901234567e+308; // r->id is a double; cJSON prints at most 17 significant digits

test("schema.json is valid, its sealed schema.get reply fits one BLE message, it uses the API field names", () => {
  const { OLUI } = load();
  const text = readFileSync(SCHEMA_URL, "utf8");
  const reply = JSON.stringify({ id: WORST_ID, ok: true, data: JSON.parse(text) });
  assert.ok(String(WORST_ID).length >= 24, "worst-case id as cJSON prints it");
  assert.ok(Buffer.byteLength(reply) + OLP1_OVERHEAD <= BLE_MSG_MAX,
    "the sealed schema.get reply (" + (Buffer.byteLength(reply) + OLP1_OVERHEAD) + " B) fits one BLE message");
  const cs = OLUI.validate(SCHEMA);
  assert.deepEqual([...cs.map((c) => c.type + ":" + c.id)], [
    "switch:power", "presets:mode", "presets:spread", "presets:chips", "presets:grads", "color:wheel", "color:wheel2",
    "slider:brightness", "slider:white", "slider:speed", "slider:speed2", "readout:current",
  ]);
  const fields = new Set();
  for (const c of cs) {
    if (c.field) fields.add(c.field);
    if (c.fields) c.fields.forEach((f) => fields.add(f));
    if (c.badge) fields.add(c.badge.field);
    for (const p of c.items || []) Object.keys(p.v || {}).forEach((f) => fields.add(f));
  }
  // cmd_state_add() in cmd.c (lamp_json(), state.get) and the POST body of /api/lamps/state (state.set)
  const api = ["on", "brightness", "r", "g", "b", "w", "mode", "r2", "g2", "b2", "speed", "fade", "current_ma", "limited"];
  for (const f of fields) assert.ok(api.includes(f), f);
  const modes = cs.find((c) => c.id === "mode").items;
  assert.deepEqual([...modes.map((p) => p.key)], ["color", "gradient", "rainbow", "christmas"]);
  assert.deepEqual([...modes.map((p) => p.v.mode)], [0, 1, 2, 3]);
  const chipItems = cs.find((c) => c.id === "chips").items;
  assert.deepEqual([...chipItems.map((p) => p.key)], ["warm", "cozy", "red", "orange", "yellow", "green", "turquoise", "blue",
    "purple", "pink", "custom"]);
  for (const p of chipItems.slice(0, -1)) {
    assert.equal(p.v.mode, 0, p.key + " sets mode colour");
    assert.equal(p.v.on, true, p.key);
    for (const f of ["r", "g", "b", "w"]) assert.equal(typeof p.v[f], "number", p.key + "." + f);
  }
  assert.deepEqual({ ...chipItems.find((p) => p.key === "yellow").v }, { on: true, r: 255, g: 170, b: 0, w: 0, mode: 0 });
  const grads = cs.find((c) => c.id === "grads").items;
  assert.deepEqual([...grads.map((p) => p.key)], ["sunset", "ocean", "forest", "candy", "fire", "gcustom"]);
  for (const p of grads.slice(0, -1)) {
    assert.deepEqual(Object.keys(p.v).sort(), ["b", "b2", "g", "g2", "mode", "on", "r", "r2", "w"], p.key);
    assert.equal(p.v.mode, 1, p.key);
    assert.ok(p.c && p.c2, p.key + " shows both colours");
  }
  for (const p of [chipItems.at(-1), grads.at(-1)]) {
    assert.equal(p.ui, "custom", "the last chip of a row is the Custom view toggle");
    assert.equal(p.v, undefined, "Custom sends nothing");
  }
  for (const c of cs.filter((x) => x.type === "slider" || x.type === "color")) assert.deepEqual({ ...c.sets }, { on: true });
  const show = (id) => { const c = cs.find((x) => x.id === id); return c.show ? JSON.parse(JSON.stringify(c.show)) : null; };
  assert.deepEqual(show("chips"), { mode: [0] });
  assert.deepEqual(show("grads"), { mode: [1] });
  assert.deepEqual(show("wheel"), { mode: [0, 1], custom: [1] });
  assert.deepEqual(show("wheel2"), { mode: [1], custom: [1] });
  assert.deepEqual(show("white"), { mode: [0, 1] });
  assert.deepEqual(show("speed"), { mode: [1, 3] });
  assert.deepEqual(show("speed2"), { mode: [2], fade: [1] }, "rainbow: speed only in fade");
  assert.deepEqual(show("spread"), { mode: [1, 2, 3] });
  const speed2 = cs.find((x) => x.id === "speed2");
  assert.deepEqual([speed2.field, speed2.min, speed2.max, speed2.display], ["speed", 0, 255, "percent"]);
  const spread = cs.find((c) => c.id === "spread").items;
  assert.deepEqual(spread.map((p) => [p.key, p.name, JSON.stringify(p.v)]), [
    ["spread", "Spread", '{"on":true,"fade":0}'], ["fade", "Fade", '{"on":true,"fade":1}'],
  ]);
  assert.equal(show("brightness"), null);
  assert.equal(show("mode"), null);
  const speed = cs.find((x) => x.id === "speed");
  assert.deepEqual([speed.field, speed.min, speed.max], ["speed", 0, 255]);
  assert.deepEqual([...cs.find((x) => x.id === "wheel2").fields], ["r2", "g2", "b2"]);
});

test("schema checks reject malformed controls and skip unknown types", () => {
  const { OLUI } = load();
  const base = (controls) => ({ schema: 1, kind: "light", controls });
  assert.throws(() => OLUI.validate(null));
  assert.throws(() => OLUI.validate({ schema: 2, kind: "light", controls: [] }), /version/);
  assert.throws(() => OLUI.validate({ schema: 1, kind: "light" }), /controls/);
  assert.throws(() => OLUI.validate(base([{ type: "switch", id: "a", field: "on" }, { type: "switch", id: "a", field: "on" }])), /duplicate/);
  assert.throws(() => OLUI.validate(base([{ type: "switch", id: "a", field: "On!" }])), /field/);
  assert.throws(() => OLUI.validate(base([{ type: "slider", id: "s", field: "w", min: 5, max: 5 }])), /min/);
  assert.throws(() => OLUI.validate(base([{ type: "color", id: "c", fields: ["r", "g"] }])), /fields/);
  assert.throws(() => OLUI.validate(base([{ type: "presets", id: "p", items: [{ key: "x", name: "X", c: "red;x", v: {} }] }])), /colour/);
  assert.throws(() => OLUI.validate(base([{ type: "presets", id: "p", items: [{ key: "x", name: "X", v: { r: "1" } }] }])), /number/);
  assert.throws(() => OLUI.validate(base([{ type: "slider", id: "s", field: "w", min: 0, max: 9, track: "url(x)" }])), /track/);
  assert.equal(OLUI.validate(base([{ type: "fancy", id: "f" }, { type: "switch", id: "p", field: "on" }])).length, 1);
});

test("schema checks reject a malformed show", () => {
  const { OLUI } = load();
  const sl = (show) => ({ schema: 1, kind: "light", controls: [{ type: "slider", id: "s", field: "w", min: 0, max: 9, show }] });
  for (const bad of [null, [], "mode", 3, {}, { mode: [] }, { mode: 0 }, { mode: ["0"] }, { mode: [0, NaN] },
    { mode: [0, Infinity] }, { mode: [true] }, { mode: [0], speed: [] }, { mode: [0], speed: 1 }, { "Mode!": [0] },
    { mode: [0], "Ui!": [1] }]) {
    assert.throws(() => OLUI.validate(sl(bad)), /show/, JSON.stringify(bad));
  }
  assert.equal(OLUI.validate(sl({ mode: [0, 2.5, -1] })).length, 1);
  assert.equal(OLUI.validate(sl({ mode: [0], custom: [1] })).length, 1);
});

test("schema checks reject malformed view chips and gradient dots", () => {
  const { OLUI } = load();
  const pr = (item) => ({ schema: 1, kind: "light", controls: [{ type: "presets", id: "p", items: [item] }] });
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X", ui: "Bad!" })), /ui/);
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X", ui: 1 })), /ui/);
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X", ui: "custom", v: { r: 1 } })), /ui/);
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X" })), /object/);
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X", c: "#fff", c2: "url(x)", v: { r: 1 } })), /colour/);
  assert.throws(() => OLUI.validate(pr({ key: "x", name: "X", c2: "#fff", v: { r: 1 } })), /colour/);
  assert.equal(OLUI.validate(pr({ key: "x", name: "X", ui: "custom" })).length, 1);
});

test("multi-key show: every field must match, a missing field matches", () => {
  const { OLUI } = load();
  const c = { type: "slider", id: "s", field: "w", min: 0, max: 9, show: { mode: [0, 1], custom: [1] } };
  assert.equal(OLUI.visible(c, { mode: 0, custom: 1 }), true);
  assert.equal(OLUI.visible(c, { mode: 1, custom: 0 }), false);
  assert.equal(OLUI.visible(c, { mode: 2, custom: 1 }), false);
  assert.equal(OLUI.visible(c, { custom: 1 }), true, "no mode from an older light");
  assert.equal(OLUI.visible(c, { mode: 1 }), true);
  assert.equal(OLUI.visible(c, {}), true);
});

/* ---- values to control state */

test("values to control state", () => {
  const { OLUI } = load();
  const cs0 = OLUI.validate(SCHEMA);
  const [sw, color, bri, white, cur] = ["power", "wheel", "brightness", "white", "current"].map((id) => cs0.find((c) => c.id === id));
  assert.deepEqual({ ...OLUI.controlState(sw, VALUES) }, { on: true });
  assert.deepEqual({ ...OLUI.controlState(sw, { on: 1 }) }, { on: false });
  const cs = OLUI.controlState(color, VALUES);
  assert.equal(cs.show, true);
  assert.equal(cs.h, 0);
  assert.equal(cs.s, 1);
  assert.equal(OLUI.controlState(color, { r: 0, g: 0, b: 0 }).show, false);
  assert.equal(OLUI.controlState(bri, VALUES).text, "50 %");
  assert.equal(OLUI.controlState(white, VALUES).text, "20 %");
  assert.equal(OLUI.controlState(white, { w: 999 }).value, 255);
  assert.equal(OLUI.controlState(bri, {}).value, 0);
  assert.deepEqual({ ...OLUI.controlState(cur, VALUES) }, { text: "Estimated current: 1.2 A", badge: "Current limit active" });
  assert.equal(OLUI.controlState(cur, { current_ma: 0 }).badge, null);
  assert.equal(OLUI.controlState(cur, { current_ma: 0 }).text, "Estimated current: 0.0 A");
  const modes = cs0.find((c) => c.id === "mode");
  const chips = cs0.find((c) => c.id === "chips");
  assert.deepEqual([...OLUI.controlState(modes, { mode: 3 }).active], ["christmas"]);
  assert.deepEqual([...OLUI.controlState(modes, {}).active], []);
  assert.deepEqual([...OLUI.controlState(chips, { on: false, r: 255, g: 170, b: 0, w: 0, mode: 0 }).active], ["yellow"]);
  assert.deepEqual([...OLUI.controlState(chips, { r: 255, g: 170, b: 0, w: 0, mode: 1 }).active], []);
  assert.deepEqual([...OLUI.controlState(chips, { r: 1, mode: 0, custom: 1 }).active], ["custom"], "a view chip is active while its flag is 1");
  assert.equal(OLUI.presetActive({ key: "x", name: "X", v: { on: true } }, { on: true }), false, "on alone never marks a chip");
  assert.equal(OLUI.visible(color, { mode: 2, custom: 1 }), false);
  assert.equal(OLUI.visible(color, { mode: 1, custom: 1 }), true);
  assert.equal(OLUI.visible(color, { mode: 1, custom: 0 }), false);
  assert.equal(OLUI.visible(color, {}), true, "a missing field shows the control");
  assert.equal(OLUI.visible(bri, { mode: 2 }), true);
});

/* ---- hsv / rgb */

test("hsv2rgb and rgb2hs", () => {
  const { OLUI } = load();
  assert.deepEqual([...OLUI.hsv2rgb(0, 1, 1)], [255, 0, 0]);
  assert.deepEqual([...OLUI.hsv2rgb(120, 1, 1)], [0, 255, 0]);
  assert.deepEqual([...OLUI.hsv2rgb(240, 1, 1)], [0, 0, 255]);
  assert.deepEqual([...OLUI.hsv2rgb(60, 0, 1)], [255, 255, 255]);
  assert.deepEqual([...OLUI.rgb2hs(0, 0, 0)], [0, 0]);
  assert.deepEqual([...OLUI.rgb2hs(0, 0, 255)], [240, 1]);
  assert.deepEqual([...OLUI.rgb2hs(255, 0, 255)], [300, 1]);
  for (const [r, g, b] of [[255, 90, 0], [0, 60, 255], [170, 0, 255], [0, 255, 40], [255, 128, 128]]) {
    const [h, s] = OLUI.rgb2hs(r, g, b);
    const back = OLUI.hsv2rgb(h, s, 1);
    const k = Math.max(r, g, b) / 255; // the wheel works at full value
    [r, g, b].forEach((v, i) => assert.ok(Math.abs(back[i] * k - v) <= 1, `${r},${g},${b}`));
  }
});

/* ---- render with the DOM stub */

function mount(opts = {}) {
  const env = load();
  const doc = makeDoc();
  const box = doc.createElement("div");
  const changes = [];
  const ui = env.OLUI.render(box, SCHEMA, { onChange: (p) => changes.push({ ...p }), ...opts(doc) });
  return { ...env, doc, box, ui, changes };
}

test("render emits the page's hooks and classes", () => {
  const { box, ui } = mount(() => ({}));
  for (const id of ["power", "mode", "chips", "grads", "wheel", "wheel2", "brightness", "white", "speed", "current"]) assert.ok(box.control(id), id);
  for (const k of ["color", "gradient", "rainbow", "christmas", "warm", "cozy", "red", "orange", "yellow", "green", "turquoise",
    "blue", "purple", "pink", "custom", "sunset", "ocean", "forest", "candy", "fire", "gcustom"]) {
    assert.equal(box.preset(k).className, "chip", k);
  }
  assert.equal(box.preset("off"), null, "White only is gone");
  const chipKeys = box.control("chips").children.map((b) => b.dataset.preset);
  assert.deepEqual(chipKeys.slice(2, 6), ["red", "orange", "yellow", "green"]);
  assert.equal(chipKeys.at(-1), "custom");
  assert.equal(box.preset("yellow").children[0].style.background, "#ffd21f");
  assert.equal(box.preset("custom").textContent, "Custom");
  assert.equal(box.preset("custom").children.length, 1, "Custom has no colour dot");
  assert.equal(box.preset("sunset").children[0].style.background, "linear-gradient(90deg, #ff3b3b, #ffa41f)");
  assert.equal(box.control("power").className, "switch");
  assert.equal(box.control("power").parentNode.className, "power-row");
  assert.equal(box.control("wheel").className, "wheel-wrap");
  assert.equal(box.control("brightness").type, "range");
  assert.equal(box.control("brightness").parentNode.className, "slider");
  assert.equal(box.control("white").style.props["--track"], "linear-gradient(90deg, #222 0%, #fff4dc 100%)");
  assert.equal(box.control("current").className, "stat");
  assert.equal(box.preset("warm").children[0].style.background, "#ffe6b8");
  ui.update(VALUES);
  assert.equal(box.control("power").className, "switch on");
  assert.equal(box.control("power").getAttribute("aria-checked"), "true");
  assert.equal(box.control("brightness").value, "128");
  assert.equal(box.control("brightness").parentNode.children[0].textContent, "Brightness50 %");
  assert.equal(box.control("wheel").dataset.rgb, "255,0,0");
  assert.equal(box.control("current").textContent, "Estimated current: 1.2 ACurrent limit active");
  ui.destroy();
  assert.equal(box.children.length, 0);
});

const hidden = (box, id) => box.control(id).hidden === true || (box.control(id).parentNode.className === "slider" && box.control(id).parentNode.hidden === true);

const SUNSET = { on: true, r: 255, g: 0, b: 0, r2: 255, g2: 110, b2: 0, w: 0, mode: 1 };
const RED = { on: true, r: 255, g: 0, b: 0, w: 0, mode: 0, fade: 0 };

test("Spread / Fade: the row shows in gradient, rainbow and christmas, rainbow gets speed only in fade", () => {
  const { box, ui, changes } = mount(() => ({}));
  const state = () => ["spread", "speed", "speed2"].filter((id) => !hidden(box, id)).join(",");
  ui.update({ ...VALUES, ...RED });
  assert.equal(state(), "");
  ui.update({ mode: 1 });
  assert.equal(state(), "spread,speed");
  ui.update({ mode: 2 });
  assert.equal(state(), "spread", "rainbow spread is static: no speed");
  ui.update({ mode: 2, fade: 1 });
  assert.equal(state(), "spread,speed2");
  ui.update({ mode: 3, fade: 1 });
  assert.equal(state(), "spread,speed");
  const on = () => ["spread", "fade"].filter((k) => box.preset(k).className === "chip on").join(",");
  assert.equal(on(), "fade");
  box.preset("spread").click();
  assert.deepEqual(changes[0], { on: true, fade: 0 });
  assert.equal(on(), "spread");
  ui.update({ mode: 2 }, { response: true });
  assert.equal(state(), "spread");
  box.preset("fade").click();
  assert.deepEqual(changes[1], { on: true, fade: 1 });
  assert.equal(state(), "spread,speed2", "Fade in rainbow shows its speed at once");
  const sp = box.control("speed2");
  sp.value = "64";
  sp.dispatch("input");
  assert.deepEqual(changes[2], { on: true, speed: 64 });
  assert.equal(box.control("speed").value, "64", "both speed sliders show the same field");
});

test("show hides and shows controls by mode", () => {
  const { box, ui, changes } = mount(() => ({}));
  const state = () => ["mode", "chips", "grads", "wheel", "wheel2", "white", "speed", "brightness", "current"].filter((id) => !hidden(box, id)).join(",");
  ui.update({ ...VALUES, ...RED });
  assert.equal(state(), "mode,chips,white,brightness,current", "a matching pill: no wheel");
  ui.update({ ...SUNSET, speed: 0 });
  assert.equal(state(), "mode,grads,white,speed,brightness,current", "gradient: gradient pills and speed");
  ui.update({ mode: 2 });
  assert.equal(state(), "mode,brightness,current");
  ui.update({ mode: 3 });
  assert.equal(state(), "mode,speed,brightness,current");
  assert.equal(box.control("power").parentNode.hidden, false);
  // a mode chip switches at once, locally
  box.preset("gradient").click();
  assert.deepEqual(changes, [{ on: true, mode: 1 }]);
  assert.equal(state(), "mode,grads,white,speed,brightness,current");
  box.preset("christmas").click();
  const sp = box.control("speed");
  sp.value = "0";
  sp.dispatch("input");
  assert.deepEqual(changes[2], { on: true, speed: 0 }, "speed 0 stands still");
  // a colour pill goes back to mode colour
  box.preset("color").click();
  box.preset("yellow").click();
  assert.deepEqual(changes[4], { on: true, r: 255, g: 170, b: 0, w: 0, mode: 0 });
  assert.equal(state(), "mode,chips,white,brightness,current");
});

test("Custom: opens the wheel, closes on a pill, opens by itself on a colour no pill has", async () => {
  const { box, ui, changes, tick } = mount(() => ({}));
  const wheels = () => ["wheel", "wheel2"].filter((id) => !hidden(box, id)).join(",");
  ui.update({ ...VALUES, ...RED });
  assert.equal(wheels(), "");
  assert.equal(box.preset("custom").className, "chip");
  assert.equal(box.preset("red").className, "chip on");
  // tap Custom: the wheel shows, nothing is sent
  box.preset("custom").click();
  assert.equal(wheels(), "wheel");
  assert.equal(box.preset("custom").className, "chip on");
  assert.equal(box.preset("custom").getAttribute("aria-pressed"), "true");
  assert.deepEqual(changes, []);
  // the device's echo of the same colour keeps it open
  await tick(2000);
  ui.update({ ...RED });
  assert.equal(wheels(), "wheel");
  // tap it again: closed
  box.preset("custom").click();
  assert.equal(wheels(), "");
  // a wheel change (no pill matches): Custom stays open by itself
  box.preset("custom").click();
  const wheel = box.control("wheel");
  wheel.dispatch("pointerdown", { clientX: 50, clientY: 100, pointerId: 1 });
  wheel.dispatch("pointerup");
  assert.equal(box.preset("red").className, "chip");
  assert.equal(box.preset("custom").className, "chip on");
  // a pill closes it, even the one already active
  box.preset("blue").click();
  assert.equal(wheels(), "");
  assert.equal(box.preset("custom").className, "chip");
  box.preset("custom").click();
  box.preset("blue").click();
  assert.equal(wheels(), "", "tapping the active pill closes Custom too");
  assert.equal(changes.filter((c) => c.custom !== undefined).length, 0, "the view flag is never sent");
  // a colour from elsewhere (another phone) that no pill has: opens by itself
  await tick(2000);
  ui.update({ r: 12, g: 34, b: 56, w: 0, mode: 0 });
  assert.equal(wheels(), "wheel");
  // and one that a pill has: closes by itself
  ui.update({ ...RED });
  assert.equal(wheels(), "");
});

test("Custom opens on load when the colour matches no pill", () => {
  const { box, ui } = mount(() => ({}));
  ui.update({ ...VALUES, mode: 0 }); // red with white 51: no pill
  assert.equal(hidden(box, "wheel"), false);
  assert.equal(box.preset("custom").className, "chip on");
  const g = mount(() => ({}));
  g.ui.update({ ...VALUES, mode: 1, r2: 1, g2: 2, b2: 3 });
  assert.equal(hidden(g.box, "wheel"), false);
  assert.equal(hidden(g.box, "wheel2"), false);
  assert.equal(g.box.preset("gcustom").className, "chip on");
});

test("gradient pills: set both colours and mode gradient, Custom shows both wheels", () => {
  const { box, ui, changes } = mount(() => ({}));
  ui.update({ ...VALUES, ...SUNSET });
  assert.equal(box.preset("sunset").className, "chip on");
  assert.equal(hidden(box, "chips"), true, "colour pills hide in gradient mode");
  assert.equal(hidden(box, "wheel"), true);
  assert.equal(hidden(box, "wheel2"), true);
  box.preset("ocean").click();
  assert.deepEqual(changes[0], { on: true, r: 0, g: 30, b: 255, r2: 0, g2: 255, b2: 170, w: 0, mode: 1 });
  assert.equal(box.preset("ocean").className, "chip on");
  assert.equal(box.preset("sunset").className, "chip");
  box.preset("gcustom").click();
  assert.equal(hidden(box, "wheel"), false);
  assert.equal(hidden(box, "wheel2"), false);
  assert.equal(box.preset("gcustom").className, "chip on");
  assert.equal(changes.length, 1, "Custom sends nothing");
  // the end colour wheel changes only r2, g2, b2
  const w2 = box.control("wheel2");
  w2.dispatch("pointerdown", { clientX: 100, clientY: 50, pointerId: 1 });
  w2.dispatch("pointerup");
  assert.deepEqual(changes[1], { on: true, r2: 255, g2: 0, b2: 0 });
  assert.equal(box.preset("gcustom").className, "chip on");
  // back to Colour by a local tap: the colour row shows closed, although ocean's blue start is no colour pill
  box.preset("color").click();
  assert.equal(hidden(box, "chips"), false);
  assert.equal(hidden(box, "grads"), true);
  assert.equal(hidden(box, "wheel"), true);
  assert.equal(hidden(box, "wheel2"), true);
  assert.equal(box.preset("custom").className, "chip");
});

test("switching to Gradient locally does not open Custom, values from another phone do", async () => {
  const { box, ui, tick } = mount(() => ({}));
  ui.update({ ...VALUES, ...RED, r2: 0, g2: 60, b2: 255 }); // the default end colour: no gradient pill
  box.preset("gradient").click();
  assert.equal(hidden(box, "grads"), false);
  assert.equal(hidden(box, "wheel"), true, "no wheels after a local mode switch");
  assert.equal(hidden(box, "wheel2"), true);
  assert.equal(box.preset("gcustom").className, "chip");
  ui.update({ ...RED, mode: 1, r2: 0, g2: 60, b2: 255 }, { response: true }); // the answer: changes nothing
  assert.equal(hidden(box, "wheel2"), true);
  await tick(2000);
  ui.update({ ...SUNSET }); // another phone picks Sunset: still closed, Sunset active
  assert.equal(hidden(box, "wheel2"), true);
  assert.equal(box.preset("sunset").className, "chip on");
  ui.update({ r: 1, g: 2, b: 3, mode: 1 }); // then a gradient no pill has: Custom opens
  assert.equal(hidden(box, "wheel"), false);
  assert.equal(hidden(box, "wheel2"), false);
  assert.equal(box.preset("gcustom").className, "chip on");
});

test("the active chip follows mode and colour", async () => {
  const { box, ui, tick } = mount(() => ({}));
  // active chips of the rows that show (both Custom chips share one view flag)
  const on = () => [...box.find((e) => e.dataset.preset && e.className === "chip on" && !e.parentNode.hidden).map((e) => e.dataset.preset)].join(",");
  ui.update({ ...VALUES, mode: 3 });
  assert.equal(on(), "christmas");
  assert.equal(box.preset("christmas").getAttribute("aria-pressed"), "true");
  assert.equal(box.preset("rainbow").getAttribute("aria-pressed"), "false");
  box.preset("color").click();
  assert.equal(on(), "color", "red 255,0,0 w 51 is no pill, but a local tap does not open Custom");
  ui.update({ mode: 0, r: 255, g: 170, b: 0, w: 0 }); // live: waits for the hold time after the click
  assert.equal(on(), "color");
  await tick(1600);
  assert.equal(on(), "color,yellow");
  ui.update({ mode: 1 });
  assert.equal(on(), "gradient,gcustom", "colour pills belong to mode colour; no gradient pill matches");
  ui.update({ mode: 0, r: 0, g: 0, b: 0, w: 255, on: false });
  assert.equal(on(), "color,warm", "on does not count");
});

test("an old schema without mode, or values without mode, still render everything", () => {
  const old = JSON.parse(JSON.stringify(SCHEMA));
  old.controls = old.controls.filter((c) => !["mode", "spread", "grads", "wheel2", "speed", "speed2"].includes(c.id));
  for (const c of old.controls) {
    delete c.show;
    if (c.items) c.items = c.items.filter((p) => p.ui === undefined);
    for (const p of c.items || []) delete p.v.mode;
  }
  const env = load();
  const doc = makeDoc();
  const box = doc.createElement("div");
  const ui = env.OLUI.render(box, old, {});
  ui.update({ ...VALUES, mode: 2 }); // a newer light with an older schema
  for (const id of ["power", "wheel", "chips", "brightness", "white", "current"]) assert.ok(!hidden(box, id), id);
  assert.equal(box.preset("red").className, "chip");
  // the new schema with an older light's values (no mode): every control shows, no mode chip is active
  const m = mount(() => ({}));
  m.ui.update(VALUES);
  for (const id of ["mode", "spread", "chips", "grads", "wheel", "wheel2", "brightness", "white", "speed", "speed2", "current"]) {
    assert.ok(!hidden(m.box, id), id);
  }
  assert.equal(m.box.preset("color").className, "chip");
});

test("a wheel shown again by its mode or Custom is drawn again", () => {
  class ImageData { constructor(w, h) { this.width = w; this.height = h; this.data = new Uint8ClampedArray(w * h * 4); } }
  const env = load({ ImageData });
  const doc = makeDoc();
  let draws = 0;
  const ctx2d = { clearRect() {}, drawImage() { draws++; }, putImageData() {}, beginPath() {}, arc() {}, fill() {}, stroke() {} };
  const create = doc.createElement;
  doc.createElement = (t) => { const e = create(t); e.getContext = () => ctx2d; return e; };
  const box = doc.createElement("div");
  const ui = env.OLUI.render(box, SCHEMA, {});
  const wrap = box.control("wheel2");
  const canvas = wrap.children[0];
  Object.defineProperty(canvas, "clientWidth", { get: () => (wrap.hidden ? 0 : 8) }); // no width while hidden
  ui.update({ ...VALUES, mode: 0, r2: 0, g2: 60, b2: 255 });
  assert.equal(wrap.hidden, true);
  assert.equal(draws, 0, "nothing to draw while hidden");
  ui.update({ mode: 1 }); // no gradient pill matches: Custom opens, both wheels show
  assert.equal(wrap.hidden, false);
  assert.ok(draws >= 1, "drawn when shown");
  assert.equal(wrap.dataset.rgb, "0,60,255");
  box.preset("gcustom").click();
  assert.equal(wrap.hidden, true);
  const before = draws;
  box.preset("gcustom").click();
  assert.equal(wrap.hidden, false);
  assert.ok(draws > before, "drawn again when Custom opens");
});

test("switchHost takes the power switch", () => {
  let host;
  const { box } = mount((doc) => { host = doc.createElement("header"); return { switchHost: host }; });
  assert.equal(box.control("power"), null);
  assert.equal(host.control("power").className, "switch");
});

test("user input calls onChange with the schema's fields and sets", () => {
  const { box, ui, changes } = mount(() => ({}));
  ui.update({ ...VALUES, on: false });
  box.preset("cozy").click();
  box.preset("pink").click();
  const bri = box.control("brightness");
  bri.value = "200";
  bri.dispatch("input");
  box.control("power").click();
  const wheel = box.control("wheel");
  wheel.dispatch("pointerdown", { clientX: 50, clientY: 100, pointerId: 1 }); // straight down: hue 90
  wheel.dispatch("pointerup");
  assert.deepEqual(changes, [
    { on: true, r: 255, g: 90, b: 0, w: 60, mode: 0 },
    { on: true, r: 255, g: 0, b: 110, w: 0, mode: 0 },
    { on: true, brightness: 200 },
    { on: false },
    { on: true, r: 128, g: 255, b: 0 },
  ]);
  assert.equal(box.control("power").className, "switch on", "the wheel switches the light on locally");
});

test("drag guard: live updates wait while dragging and shortly after input", async () => {
  const { box, ui, tick } = mount(() => ({}));
  ui.update(VALUES);
  const wheel = box.control("wheel");
  wheel.dispatch("pointerdown", { clientX: 100, clientY: 50, pointerId: 1 }); // hue 0, full: red
  assert.equal(wheel.dataset.rgb, "255,0,0");
  ui.update({ r: 0, g: 0, b: 255, on: false });
  assert.equal(wheel.dataset.rgb, "255,0,0", "no jump while dragging");
  assert.equal(box.control("power").className, "switch on", "the whole live update waits");
  await tick(3000);
  assert.equal(wheel.dataset.rgb, "255,0,0", "still dragging");
  wheel.dispatch("pointerup");
  await tick(300);
  assert.equal(wheel.dataset.rgb, "0,0,255", "applied after the drag ended");
  assert.equal(box.control("power").className, "switch");
  // slider: a live update right after input waits for the hold time
  const bri = box.control("brightness");
  bri.value = "10";
  bri.dispatch("input");
  ui.update({ brightness: 250 });
  assert.equal(bri.value, "10");
  await tick(1600);
  assert.equal(bri.value, "250");
});

test("drag guard: a response keeps the focused slider and the dragged wheel", () => {
  const { doc, box, ui } = mount(() => ({}));
  ui.update(VALUES);
  const bri = box.control("brightness");
  doc.activeElement = bri;
  bri.value = "30";
  bri.dispatch("input");
  ui.update({ ...VALUES, brightness: 99, w: 0 }, { response: true });
  assert.equal(bri.value, "30");
  assert.equal(bri.parentNode.children[0].textContent, "Brightness12 %");
  assert.equal(box.control("white").value, "0");
});

test("drag guard: shouldApply rules", () => {
  const { OLUI } = load();
  const st = (o) => ({ response: false, now: 10000, lastInput: 0, dragging: false, sending: false, focused: false, ...o });
  assert.equal(OLUI.shouldApply("color", st({})), true);
  assert.equal(OLUI.shouldApply("color", st({ dragging: true })), false);
  assert.equal(OLUI.shouldApply("switch", st({ sending: true })), false);
  assert.equal(OLUI.shouldApply("slider", st({ lastInput: 9000 })), false);
  assert.equal(OLUI.shouldApply("slider", st({ lastInput: 8500 })), true);
  assert.equal(OLUI.shouldApply("slider", st({ response: true, focused: true })), false);
  assert.equal(OLUI.shouldApply("color", st({ response: true, dragging: true })), false);
  assert.equal(OLUI.shouldApply("color", st({ response: true, lastInput: 9999 })), true);
  assert.equal(OLUI.shouldApply("switch", st({ response: true, dragging: true })), true);
});

/* ---- sender */

test("sender: at most one send per 150 ms, merged, the last value always arrives", async () => {
  const { OLUI, tick } = load();
  const sent = [];
  let release;
  const s = OLUI.sender((v) => { sent.push({ ...v }); return new Promise((r) => { release = r; }); }, 150);
  assert.equal(s.busy(), false);
  s.change({ brightness: 1, on: true });
  s.change({ brightness: 2 });
  s.change({ w: 9 });
  assert.equal(s.busy(), true);
  await tick(149);
  assert.equal(sent.length, 0);
  await tick(1);
  assert.deepEqual(sent, [{ brightness: 2, on: true, w: 9 }]);
  s.change({ brightness: 3 }); // while the first send is still running
  await tick(500);
  assert.equal(sent.length, 1, "waits for the running send");
  release();
  await settle(); // let the finished send's continuation run before the next timer
  await tick(60);
  assert.deepEqual(sent[1], { brightness: 3 });
  release();
  await settle();
  assert.equal(s.busy(), false);
  s.change({ on: false });
  s.cancel();
  await tick(500);
  assert.equal(sent.length, 2);
});

/* ---- review (Zelenka): local input must not open or close Custom under the finger */

test("Custom stays open while the wheel is dragged across a pill colour on the rim", () => {
  const { box, ui } = mount(() => ({}));
  ui.update({ on: true, brightness: 128, r: 12, g: 34, b: 56, w: 0, mode: 0 }); // no pill: Custom open
  assert.equal(hidden(box, "wheel"), false);
  const wheel = box.control("wheel");
  // stub rect 100 x 100: (100, 50) is the rim at hue 0, saturation 1 -> 255,0,0 = the Red pill
  wheel.dispatch("pointerdown", { clientX: 100, clientY: 50, pointerId: 1 });
  assert.equal(wheel.dataset.rgb, "255,0,0");
  assert.equal(hidden(box, "wheel"), false, "the wheel must not vanish under the finger");
  wheel.dispatch("pointerup");
});

test("the white slider on a pill colour does not open the wheel", () => {
  const { box, ui } = mount(() => ({}));
  ui.update({ on: true, brightness: 128, r: 255, g: 0, b: 0, w: 0, mode: 0 }); // the Red pill
  assert.equal(hidden(box, "wheel"), true);
  const white = box.control("white");
  white.value = "100";
  white.dispatch("input");
  assert.equal(hidden(box, "wheel"), true, "a wheel appearing above the slider moves the slider away mid-drag");
});

test("fresh load with a non-pill colour opens Custom", () => {
  const a = mount(() => ({}));
  a.ui.update({ on: true, brightness: 128, r: 12, g: 34, b: 56, w: 0, mode: 0 });
  assert.equal(hidden(a.box, "wheel"), false);
  assert.equal(a.box.preset("custom").className, "chip on");
});
