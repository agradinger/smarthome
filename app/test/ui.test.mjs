import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync, statSync } from "node:fs";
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

test("schema.json is valid, under 2 KB and uses the API field names", () => {
  const { OLUI } = load();
  assert.ok(statSync(SCHEMA_URL).size < 2048, "schema.json must stay under 2 KB");
  const cs = OLUI.validate(SCHEMA);
  assert.deepEqual([...cs.map((c) => c.type + ":" + c.id)], [
    "switch:power", "presets:mode", "color:wheel", "color:wheel2", "presets:chips", "slider:brightness", "slider:white",
    "slider:speed", "readout:current",
  ]);
  const fields = new Set();
  for (const c of cs) {
    if (c.field) fields.add(c.field);
    if (c.fields) c.fields.forEach((f) => fields.add(f));
    if (c.badge) fields.add(c.badge.field);
    for (const p of c.items || []) Object.keys(p.v).forEach((f) => fields.add(f));
  }
  // cmd_state_add() in cmd.c (lamp_json(), state.get) and the POST body of /api/lamps/state (state.set)
  const api = ["on", "brightness", "r", "g", "b", "w", "mode", "r2", "g2", "b2", "speed", "current_ma", "limited"];
  for (const f of fields) assert.ok(api.includes(f), f);
  const modes = cs.find((c) => c.id === "mode").items;
  assert.deepEqual([...modes.map((p) => p.key)], ["color", "gradient", "rainbow", "christmas"]);
  assert.deepEqual([...modes.map((p) => p.v.mode)], [0, 1, 2, 3]);
  const chipItems = cs.find((c) => c.id === "chips").items;
  assert.deepEqual([...chipItems.map((p) => p.key)], ["warm", "cozy", "red", "yellow", "green", "blue", "purple", "off"]);
  for (const p of chipItems) assert.equal(p.v.mode, 0, p.key + " sets mode colour");
  assert.deepEqual({ ...chipItems.find((p) => p.key === "yellow").v }, { on: true, r: 255, g: 170, b: 0, w: 0, mode: 0 });
  for (const c of cs.filter((x) => x.type === "slider" || x.type === "color")) assert.deepEqual({ ...c.sets }, { on: true });
  const show = (id) => { const c = cs.find((x) => x.id === id); return c.show ? [...c.show.mode] : null; };
  assert.deepEqual(show("wheel"), [0, 1]);
  assert.deepEqual(show("wheel2"), [1]);
  assert.deepEqual(show("white"), [0, 1]);
  assert.deepEqual(show("speed"), [3]);
  assert.equal(show("brightness"), null);
  assert.equal(show("chips"), null);
  const speed = cs.find((x) => x.id === "speed");
  assert.deepEqual([speed.field, speed.min, speed.max], ["speed", 1, 255]);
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
    { mode: [0, Infinity] }, { mode: [true] }, { mode: [0], speed: [1] }, { "Mode!": [0] }]) {
    assert.throws(() => OLUI.validate(sl(bad)), /show/, JSON.stringify(bad));
  }
  assert.equal(OLUI.validate(sl({ mode: [0, 2.5, -1] })).length, 1);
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
  assert.equal(OLUI.presetActive({ key: "x", name: "X", v: { on: true } }, { on: true }), false, "on alone never marks a chip");
  assert.equal(OLUI.visible(color, { mode: 2 }), false);
  assert.equal(OLUI.visible(color, { mode: 1 }), true);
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
  for (const id of ["power", "mode", "wheel", "wheel2", "chips", "brightness", "white", "speed", "current"]) assert.ok(box.control(id), id);
  for (const k of ["color", "gradient", "rainbow", "christmas", "warm", "cozy", "red", "yellow", "green", "blue", "purple", "off"]) {
    assert.equal(box.preset(k).className, "chip", k);
  }
  const chipKeys = box.control("chips").children.map((b) => b.dataset.preset);
  assert.deepEqual(chipKeys.slice(2, 5), ["red", "yellow", "green"], "Yellow sits between Red and Green");
  assert.equal(box.preset("yellow").children[0].style.background, "#ffd21f");
  assert.equal(box.control("power").className, "switch");
  assert.equal(box.control("power").parentNode.className, "power-row");
  assert.equal(box.control("wheel").className, "wheel-wrap");
  assert.equal(box.control("brightness").type, "range");
  assert.equal(box.control("brightness").parentNode.className, "slider");
  assert.equal(box.control("white").style.props["--track"], "linear-gradient(90deg, #222 0%, #fff4dc 100%)");
  assert.equal(box.control("current").className, "stat");
  assert.equal(box.preset("warm").children[0].style.background, "#ffe6b8");
  assert.equal(box.preset("off").textContent, "White only");
  assert.equal(box.preset("off").children.length, 1, "White only has no colour dot");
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

test("show hides and shows controls by mode", () => {
  const { box, ui, changes } = mount(() => ({}));
  const state = () => ["wheel", "wheel2", "white", "speed", "brightness", "chips", "mode", "current"].filter((id) => !hidden(box, id)).join(",");
  ui.update({ ...VALUES, mode: 0 });
  assert.equal(state(), "wheel,white,brightness,chips,mode,current");
  ui.update({ mode: 1 });
  assert.equal(state(), "wheel,wheel2,white,brightness,chips,mode,current");
  ui.update({ mode: 2 });
  assert.equal(state(), "brightness,chips,mode,current");
  ui.update({ mode: 3 });
  assert.equal(state(), "speed,brightness,chips,mode,current");
  assert.equal(box.control("power").parentNode.hidden, false);
  // a mode chip switches at once, locally
  box.preset("gradient").click();
  assert.deepEqual(changes, [{ on: true, mode: 1 }]);
  assert.equal(state(), "wheel,wheel2,white,brightness,chips,mode,current");
  box.preset("christmas").click();
  const sp = box.control("speed");
  sp.value = "200";
  sp.dispatch("input");
  assert.deepEqual(changes[2], { on: true, speed: 200 });
  // a colour chip goes back to mode colour
  box.preset("yellow").click();
  assert.deepEqual(changes[3], { on: true, r: 255, g: 170, b: 0, w: 0, mode: 0 });
  assert.equal(state(), "wheel,white,brightness,chips,mode,current");
});

test("the active chip follows mode and colour", async () => {
  const { box, ui, tick } = mount(() => ({}));
  const on = () => [...box.find((e) => e.dataset.preset && e.className === "chip on").map((e) => e.dataset.preset)].join(",");
  ui.update({ ...VALUES, mode: 3 });
  assert.equal(on(), "christmas");
  assert.equal(box.preset("christmas").getAttribute("aria-pressed"), "true");
  assert.equal(box.preset("rainbow").getAttribute("aria-pressed"), "false");
  box.preset("color").click();
  assert.equal(on(), "color", "red 255,0,0 w 51 is no chip");
  ui.update({ mode: 0, r: 255, g: 170, b: 0, w: 0 }); // live: waits for the hold time after the click
  assert.equal(on(), "color");
  await tick(1600);
  assert.equal(on(), "color,yellow");
  ui.update({ mode: 1 });
  assert.equal(on(), "gradient", "colour chips belong to mode colour");
  ui.update({ mode: 0, r: 0, g: 0, b: 0, w: 255, on: false });
  assert.equal(on(), "color,warm,off", "on does not count");
});

test("an old schema without mode, or values without mode, still render everything", () => {
  const old = JSON.parse(JSON.stringify(SCHEMA));
  old.controls = old.controls.filter((c) => !["mode", "wheel2", "speed"].includes(c.id));
  for (const c of old.controls) {
    delete c.show;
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
  for (const id of ["mode", "wheel", "wheel2", "chips", "brightness", "white", "speed", "current"]) assert.ok(!hidden(m.box, id), id);
  assert.equal(m.box.preset("color").className, "chip");
});

test("a wheel shown again by its mode is drawn again", () => {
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
  ui.update({ mode: 1 });
  assert.equal(wrap.hidden, false);
  assert.ok(draws >= 1, "drawn when shown");
  assert.equal(wrap.dataset.rgb, "0,60,255");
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
  box.preset("off").click();
  const bri = box.control("brightness");
  bri.value = "200";
  bri.dispatch("input");
  box.control("power").click();
  const wheel = box.control("wheel");
  wheel.dispatch("pointerdown", { clientX: 50, clientY: 100, pointerId: 1 }); // straight down: hue 90
  wheel.dispatch("pointerup");
  assert.deepEqual(changes, [
    { on: true, r: 255, g: 90, b: 0, w: 60, mode: 0 },
    { r: 0, g: 0, b: 0, mode: 0 },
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
