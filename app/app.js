// App shell: views, pairing flow and the light screen. Bluetooth details live in lib/ble.js,
// the protocol in lib/client.js, the controls in ui.js (window.OLUI).

import { bleSupported, chooseGateway, chooseLight, chooseLightOrGateway, connect, findLight, forgetLight, waitForAdvertisement } from "./lib/ble.js";
import { GATEWAY_SETTINGS, gatewayRequester } from "./lib/gateway.js";
import { PAIR_TIMEOUT_MS, PairingRun } from "./lib/pairing.js";
import { layout } from "./lib/patterns.js";
import { GATEWAY_ADVERT_WAIT_MS, Router, routeThrough } from "./lib/route.js";
import { deleteGateway, deleteLight, listGateways, listLights, putGateway, putLight } from "./lib/store.js";

const OLUI = window.OLUI;
const $ = (id) => document.getElementById(id);

const MESSAGES = {
  // Same wording as the light's own message (main/pair.c): keep the two in step.
  pairing_closed: "Pairing is closed. Unplug the light and plug it back in once (not several times quickly, that resets it), or press \"Open pairing\" in the app on an admin phone (Settings → Phones).",
  phones_full: "This light cannot take any more phones. An admin phone can clear them with \"Forget all phones\" (Settings → Phones).",
  busy: "The light is busy with another phone. Please try again in a moment.",
  auth_required: "This light no longer knows this phone. Forget it here and pair again.",
  forbidden: "Only an admin phone can do that.",
  unknown_op: "The light does not support this. Its software may be older than the app.",
  bad_request: "The light could not use this request. Please try again.",
  timeout: "The light did not answer in time. Please try again.",
  disconnected: "Connection to the light lost.",
  mismatch: "The pairing check failed. Nothing was saved. Please try again.",
  bad_mac: "The pairing check failed. Nothing was saved. Please try again.",
  cancelled: "Pairing cancelled.",
  unsupported: "This light and the app do not fit together. Update the app or the light.",
  too_far: "Hold the phone close to the light and try again.",
  send_failed: "Sending to the light failed. Please try again.",
  internal: "The light had a problem. Please try again.",
  // Same wording as the light's own message (main/olp_link.c)
  ble_only: "Pairing works only over Bluetooth, next to the light.",
};
// Errors of the gateway itself (gateway.hello, gateway.route, its connection): e.source === "gateway"
const GATEWAY_MESSAGES = {
  no_wifi: "The gateway has no Wi-Fi connection. Tap it under Gateways to set its Wi-Fi.",
  not_found: "The gateway could not find the light on the Wi-Fi. Is the light on and connected to the Wi-Fi?",
  light_old: "The light's software is too old for a gateway. Update the light first.",
  unreachable: "The gateway found the light but could not connect to it. Please try again.",
  busy: "The gateway is busy. Please try again in a moment.",
  bad_request: "The gateway could not use this request. Update the app or the gateway.",
  timeout: "The gateway did not answer in time. Please try again.",
  unsupported: "This gateway and the app do not fit together. Update the app or the gateway.",
  send_failed: "Sending to the gateway failed. Please try again.",
  disconnected: "Connection to the gateway lost.",
  // Same wording as the gateway's own messages (devices/gateway/firmware/main/setup.c)
  locked: "Unplug the gateway, plug it in again, then change Wi-Fi within 10 minutes.",
  too_far: "Hold the phone closer to the gateway.",
};
const errText = (e) =>
  (e && e.source === "gateway" && GATEWAY_MESSAGES[e.code]) || (e && MESSAGES[e.code]) || (e && e.message) || (e && e.code) || String(e);
const RESTART_WAIT_MS = 20000; // a reply with restart: true, then reconnect
const roleName = (light) => (light.role === "admin" ? "Admin" : "User");
const subText = (light, via) => roleName(light) + (via ? " · via gateway" : " · Bluetooth");
// direct or via a gateway; remembers for the page session which gateway worked
const router = new Router({ find: findLight, waitForAdvertisement, connect });

let client = null; // connected Client
let current = null; // the stored light on the light screen
let ui = null;
let settingsUi = null;
let gatewayUi = null; // the gateway card
let sender = null;
let pairRun = null;
let pairTick = null;
let flowId = 0; // increases whenever the user leaves a flow; stale async steps check it

/* ---------------------------------------------------------------- helpers */

let toastTimer = null;
function toast(text, isErr) {
  const t = $("toast");
  t.textContent = text;
  t.className = "show" + (isErr ? " err" : "");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.className = ""; }, 3600);
}

function showView(name) {
  for (const s of document.querySelectorAll("section[data-view]")) s.hidden = s.dataset.view !== name;
  window.scrollTo(0, 0);
}

function busy(text, action, label) {
  $("busy_text").textContent = text;
  $("busy_action").textContent = label || "Search for the light";
  $("busy_action").hidden = !action;
  $("busy_action").onclick = action || null;
  showView("busy");
}

function hangUp() {
  current = null;
  if (ui) { ui.destroy(); ui = null; }
  if (settingsUi) { settingsUi.destroy(); settingsUi = null; }
  if (gatewayUi) { gatewayUi.destroy(); gatewayUi = null; }
  if (sender) { sender.cancel(); sender = null; }
  if (client) {
    const c = client;
    client = null;
    c.onClose = null;
    if (c.disconnect) c.disconnect(); else c.close("closed");
  }
}

// Ends whatever runs (pairing, connection) and shows the list.
async function goHome(message, isErr) {
  flowId++;
  stopPairing();
  hangUp();
  if (message) toast(message, isErr);
  const flow = flowId;
  $("home_msg").textContent = "";
  showView("home");
  let lights = [];
  try {
    lights = await listLights();
  } catch (e) {
    $("home_msg").textContent = "Your saved lights could not be loaded: " + errText(e);
  }
  if (flow !== flowId) return;
  const box = $("tiles");
  box.replaceChildren();
  for (const l of lights.sort((a, b) => a.name.localeCompare(b.name))) {
    const t = document.createElement("button");
    t.type = "button";
    t.className = "tile";
    t.dataset.devId = l.dev_id;
    const n = document.createElement("div");
    n.className = "t-name";
    n.textContent = l.name; // names come from the light: never innerHTML
    const s = document.createElement("div");
    s.className = "t-state";
    s.textContent = l.role === "admin" ? "Admin" : "User";
    t.append(n, s);
    t.onclick = () => openLight(l);
    box.append(t);
  }
  $("empty").hidden = lights.length > 0;
  let gateways = [];
  try {
    gateways = await listGateways();
  } catch (e) {
    $("home_msg").textContent = "Your saved gateways could not be loaded: " + errText(e);
  }
  if (flow !== flowId) return;
  const list = $("gateway_list");
  list.replaceChildren();
  for (const b of gateways.sort((x, y) => x.name.localeCompare(y.name))) {
    const row = document.createElement("div");
    row.className = "gateway-row";
    const n = document.createElement("button");
    n.type = "button";
    n.className = "gw-name";
    n.textContent = b.name; // the name comes from the gateway: never innerHTML
    n.onclick = () => openGateway(b);
    const f = document.createElement("button");
    f.type = "button";
    f.className = "chip";
    f.textContent = "Forget";
    f.onclick = () => forgetGateway(b);
    row.append(n, f);
    list.append(row);
  }
  $("gateways").hidden = gateways.length === 0;
}

/* ---------------------------------------------------------------- gateways */

// A gateway is a route, not a light: the app only keeps its Bluetooth id and name (from gateway.hello).
async function addGateway() {
  let device;
  try {
    device = await chooseGateway();
  } catch (e) {
    if (e.name !== "NotFoundError") $("home_msg").textContent = errText(e); // NotFoundError: chooser closed
    return;
  }
  const flow = ++flowId;
  busy("Connecting to the gateway…");
  let c = null;
  try {
    c = await connectTo(device, flow, { profile: "gateway" });
    const h = await c.gatewayHello();
    if (flow !== flowId) return;
    const gw = { ble_id: device.id, name: typeof h.name === "string" && h.name ? h.name : device.name || "Gateway" };
    await putGateway(gw);
    if (flow !== flowId) return;
    if (h.wifi === "connected") {
      goHome("Added " + gw.name);
      return;
    }
    // no Wi-Fi yet: straight on to its card, on the same connection
    showGateway(c, gw, h);
    toast("Added " + gw.name + ". Now set its Wi-Fi.");
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// Tapping a gateway on the home screen: connect to it and show its card.
async function openGateway(gw) {
  const flow = ++flowId;
  busy("Connecting to " + gw.name + "…");
  hangUp();
  const found = await findLight(gw.ble_id);
  if (flow !== flowId) return;
  if (!found) {
    // the chooser needs a fresh tap
    busy("Could not find " + gw.name + " yet. Tap the button and pick it from the list.", () => chooseAndOpenGateway(gw), "Search for the gateway");
    return;
  }
  // Chrome connects more reliably to a remembered device after it has seen an advertisement
  if (!found.cached) await waitForAdvertisement(found.device, GATEWAY_ADVERT_WAIT_MS);
  if (flow !== flowId) return;
  await connectGateway(found.device, gw, flow);
}

async function chooseAndOpenGateway(gw) {
  let device;
  try {
    device = await chooseGateway();
  } catch (e) {
    if (e.name !== "NotFoundError") toast(errText(e), true);
    return;
  }
  const flow = ++flowId;
  busy("Connecting to " + gw.name + "…");
  await connectGateway(device, gw, flow);
}

async function connectGateway(device, gw, flow) {
  try {
    const c = await connectTo(device, flow, { profile: "gateway" });
    const h = await c.gatewayHello();
    if (flow !== flowId) return;
    let shown = gw;
    const name = typeof h.name === "string" && h.name ? h.name : gw.name;
    if (device.id !== gw.ble_id || name !== gw.name) {
      shown = { ble_id: device.id, name }; // picked in the chooser, or renamed
      try {
        await putGateway(shown);
      } catch (e) {
        toast("The gateway could not be saved on this phone: " + errText(e), true);
      }
      if (flow !== flowId) return;
    }
    showGateway(c, shown, h);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// The gateway card (lib/gateway.js) on the connected client c; hello: its first gateway.hello.
function showGateway(c, gw, hello) {
  if (gatewayUi) { gatewayUi.destroy(); gatewayUi = null; }
  $("gateway_title").textContent = gw.name;
  $("gateway_sub").textContent = "Gateway · Bluetooth";
  showView("gateway");
  let card = null;
  const request = gatewayRequester(c, { hello, onStatus: () => { if (card) card.refresh(["gw_status"]); } });
  try {
    card = gatewayUi = OLUI.renderSettings($("gateway_box"), GATEWAY_SETTINGS, {
      role: "admin",
      request,
      // "busy" and "bad_request" carry the gateway's own reason (scan not possible, password rules)
      errText: (e) => (e && (e.code === "busy" || e.code === "bad_request") && e.message && e.message !== e.code ? e.message : errText(e)),
      onForget: () => forgetGatewayHere(gw),
    });
  } catch (e) {
    goHome("The gateway card could not be shown. The app may need an update.", true);
  }
}

// "Forget gateway" on its card (asked there already).
async function forgetGatewayHere(gw) {
  flowId++;
  hangUp();
  try {
    await deleteGateway(gw.ble_id);
    forgetLight(gw.ble_id);
    router.forgetGateway(gw.ble_id);
  } catch (e) {
    goHome(errText(e), true);
    return;
  }
  goHome("Forgot " + gw.name);
}

async function forgetGateway(b) {
  if (!confirm("Forget " + b.name + " on this phone?")) return;
  try {
    await deleteGateway(b.ble_id);
    forgetLight(b.ble_id);
    router.forgetGateway(b.ble_id);
    goHome("Forgot " + b.name);
  } catch (e) {
    toast(errText(e), true);
  }
}

// Makes c the connected client: losing it goes home.
function adopt(c) {
  client = c;
  c.onClose = (reason) => {
    if (client !== c) return;
    client = null;
    if (pairRun) pairRun.abort("disconnected");
    goHome(reason, true);
  };
}

// Connects for the flow that is running; if the user left meanwhile, hangs up again.
async function connectTo(device, flow, opts) {
  hangUp();
  const c = await connect(device, opts);
  if (flow !== flowId) {
    c.disconnect();
    throw Object.assign(new Error("cancelled"), { code: "cancelled" });
  }
  adopt(c);
  return c;
}

/* ---------------------------------------------------------------- add and pair */

async function addLight() {
  let device;
  try {
    device = await chooseLight();
  } catch (e) {
    if (e.name !== "NotFoundError") $("home_msg").textContent = errText(e); // NotFoundError: chooser closed
    return;
  }
  const flow = ++flowId;
  busy("Connecting…");
  try {
    const c = await connectTo(device, flow);
    const hello = await c.hello();
    if (flow !== flowId) return;
    if (!hello.pairing || !hello.pairing.open) throw Object.assign(new Error(MESSAGES.pairing_closed), { code: "pairing_closed" });
    busy("Preparing the picture…");
    pairRun = new PairingRun(c, hello.dev.id);
    const sas = await pairRun.start();
    if (flow !== flowId) return;
    showPairing(hello, sas, device, c);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

function drawPicture(a, b) {
  const pic = $("pair_pic");
  pic.replaceChildren();
  for (const row of layout(32, 8, a, b)) {
    for (const ch of row) {
      const i = document.createElement("i");
      i.className = ch;
      pic.append(i);
    }
  }
}

function showPairing(hello, sas, device, c) {
  const flow = flowId;
  const run = pairRun;
  $("pair_name").textContent = hello.dev.name || "light";
  const left = hello.pairing && Number.isInteger(hello.pairing.runs_left) ? hello.pairing.runs_left : null;
  $("pair_sub").textContent = left === null ? "" : left + (left === 1 ? " attempt left" : " attempts left");
  drawPicture(sas.a, sas.b);
  const end = Date.now() + PAIR_TIMEOUT_MS;
  const tick = () => {
    const s = Math.max(0, Math.round((end - Date.now()) / 1000));
    $("pair_timer").textContent = "Time left: " + s + " s";
    if (s === 0 || run.state === "aborted") {
      goHome(run.reason === "timeout" || s === 0 ? "Time is up. Pairing cancelled. Please try again." : errText({ code: run.reason }), true);
    }
  };
  clearInterval(pairTick);
  pairTick = setInterval(tick, 1000);
  tick();
  $("pair_yes").disabled = false;
  $("pair_no").disabled = false;
  $("pair_no").onclick = async () => {
    await run.cancel();
    goHome("Pairing cancelled. Nothing was stored.");
  };
  $("pair_yes").onclick = async () => {
    $("pair_yes").disabled = true;
    $("pair_no").disabled = true;
    clearInterval(pairTick);
    try {
      const r = await run.confirm();
      if (flow !== flowId) return;
      pairRun = null;
      const light = { dev_id: hello.dev.id, name: hello.dev.name || hello.dev.id, ble_id: device.id, phone_id: r.phoneId, key: r.key, role: r.role };
      await putLight(light);
      toast("Paired with " + light.name);
      await openSession(c, light);
    } catch (e) {
      if (flow === flowId) goHome(errText(e), true);
    }
  };
  showView("pair");
}

function stopPairing() {
  clearInterval(pairTick);
  pairTick = null;
  if (pairRun) {
    const r = pairRun;
    pairRun = null;
    if (r.state !== "done" && r.state !== "aborted") r.cancel();
  }
}

/* ---------------------------------------------------------------- one light */

async function openLight(light) {
  const flow = ++flowId;
  busy("Connecting to " + light.name + "…");
  hangUp();
  let gateways = [];
  try {
    gateways = await listGateways();
  } catch (e) {
    gateways = []; // then only directly, as without gateways
  }
  if (flow !== flowId) return;
  // chooser and getDevices() results are kept for the page session, so going back to the list and tapping the
  // light again reconnects without the chooser (lib/route.js: direct, else via each gateway)
  const r = await router.open(light, gateways, () => flow === flowId);
  if (flow !== flowId) {
    if (r.client) r.client.disconnect();
    return;
  }
  if (!r.client) {
    // the chooser needs a fresh tap; with gateways it offers lights and gateways
    const why = r.error ? " " + errText(r.error) : "";
    const pick = gateways.length ? "pick it or a gateway from the list." : "pick it from the list.";
    busy("Could not find " + light.name + " yet." + why + " Tap the button and " + pick, () => chooseAndOpen(light, gateways.length > 0));
    return;
  }
  adopt(r.client);
  await openSession(r.client, light, undefined, r.via);
}

async function chooseAndOpen(light, withGateways) {
  let device;
  try {
    device = withGateways ? await chooseLightOrGateway() : await chooseLight();
  } catch (e) {
    if (e.name !== "NotFoundError") toast(errText(e), true);
    return;
  }
  const flow = ++flowId;
  busy("Connecting to " + light.name + "…");
  try {
    if (!withGateways) {
      const c = await connectTo(device, flow);
      await openSession(c, light, device.id);
      return;
    }
    hangUp();
    const c = await connect(device, { profile: "auto" });
    if (flow !== flowId) {
      c.disconnect();
      return;
    }
    if (c.profile === "light") {
      adopt(c);
      await openSession(c, light, device.id);
      return;
    }
    let hello;
    try {
      ({ hello } = await routeThrough(c, light.dev_id, () => flow === flowId));
    } catch (e) {
      c.disconnect();
      throw e;
    }
    if (flow !== flowId) {
      c.disconnect();
      return;
    }
    // a gateway picked here is kept like one added with "Add a gateway"
    const gateway = { ble_id: device.id, name: typeof hello.name === "string" && hello.name ? hello.name : device.name || "Gateway" };
    try {
      await putGateway(gateway);
    } catch (e) {
      toast("The gateway could not be saved on this phone: " + errText(e), true);
    }
    router.remember(light.dev_id, gateway.ble_id);
    adopt(c);
    await openSession(c, light, undefined, gateway);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// bleId: the device id picked in the chooser; stored for the light only once hello shows it is this light.
// via: the gateway the client runs through, or undefined/null for a direct connection.
async function openSession(c, light, bleId, via) {
  const flow = flowId;
  try {
    busy("Connecting to " + light.name + "…");
    const hello = await c.hello();
    if (hello.dev.id !== light.dev_id) throw new Error("This is a different light (" + (hello.dev.name || hello.dev.id) + "). Pick the right one from the list.");
    let changed = false;
    if (bleId && bleId !== light.ble_id) {
      forgetLight(light.ble_id);
      light.ble_id = bleId;
      changed = true;
    }
    let renamed = false;
    if (hello.dev.name && hello.dev.name !== light.name) {
      light.name = hello.dev.name; // a rename shows here, after the light's restart
      changed = renamed = true;
    }
    if (changed) await putLight(light);
    await c.startSession(light.phone_id, light.key);
    const sd = await c.request("schema.get");
    const schema = sd && sd.controls ? sd : sd && sd.schema;
    const st = await c.request("state.get");
    let settings = null;
    if (Array.isArray(hello.ops) && hello.ops.includes("settings.schema")) {
      try {
        settings = await c.request("settings.schema");
      } catch (e) {
        if (flow === flowId && client === c) toast("Settings could not be loaded: " + errText(e), true);
      }
    }
    if (flow !== flowId || client !== c) return;
    showLight(c, light, hello, schema, valuesOf(st), settings, via);
    if (renamed) toast("The light is now called " + light.name);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// state.get / state.set answer with the values, or with {values}.
const valuesOf = (d) => (d && d.values && typeof d.values === "object" ? d.values : d);

function showLight(c, light, hello, schema, values, settings, via) {
  current = light;
  $("light_title").textContent = light.name;
  $("light_sub").textContent = subText(light, via);
  showView("light");
  sender = OLUI.sender(async (part) => {
    try {
      const d = await c.request("state.set", { values: part });
      if (ui) ui.update(valuesOf(d), { response: true });
    } catch (e) {
      toast(errText(e), true);
    }
  }, 150);
  ui = OLUI.render($("light_card"), schema, { onChange: sender.change, busy: sender.busy, switchHost: $("light_header") });
  ui.update(values);
  ui.redraw();
  showSettings(c, light, settings, via);
  c.onEvent = (ev) => {
    if (ev.ev === "state" && ev.values && ui) ui.update(ev.values);
    if (ev.ev === "settings" && Array.isArray(ev.ids) && settingsUi) settingsUi.refresh(ev.ids);
  };
}

// Settings from the light (settings_schema.json); only the groups of this phone's role. Over a gateway
// wifi.set and wifi.forget work as well: the reply comes first, then the light leaves the Wi-Fi and the link drops.
function showSettings(c, light, settings, via) {
  if (settingsUi) { settingsUi.destroy(); settingsUi = null; }
  $("settings_box").hidden = !settings;
  if (!settings) return;
  try {
    settingsUi = OLUI.renderSettings($("settings_box"), settings, {
      role: light.role === "admin" ? "admin" : "user",
      request: (op, args) => c.request(op, args),
      // "busy" and "bad_request" of a setting carry the light's own reason (update not confirmed yet, name or
      // password rules)
      errText: (e) => (e && (e.code === "busy" || e.code === "bad_request") && e.message && e.message !== e.code ? e.message : errText(e)),
      onRole: (role) => {
        if (role === light.role || current !== light) return;
        light.role = role;
        putLight(light).catch((e) => toast("The new role could not be saved on this phone: " + errText(e), true));
        $("light_sub").textContent = subText(light, via);
        toast(role === "admin" ? "This phone is an admin phone now." : "This phone is a user phone now.");
        showSettings(c, light, settings, via);
      },
      onRestart: (data) => waitForRestart(light, data),
      onForget: (data) => forgetHere(light, data && typeof data.message === "string" ? data.message : "This light forgot this phone."),
    });
  } catch (e) {
    $("settings_box").hidden = true;
    toast("Settings could not be shown. The app may need an update.", true);
  }
}

// The light restarts: hang up, wait, then connect again (openSession takes the name from hello).
function waitForRestart(light, data) {
  const flow = ++flowId;
  stopPairing();
  hangUp();
  const said = data && typeof data.message === "string" ? data.message + " " : "";
  busy(said + "Connecting again in a moment…");
  setTimeout(() => { if (flow === flowId) openLight(light); }, RESTART_WAIT_MS);
}

// The light no longer knows this phone (all phones forgotten, accounts reset): remove it here as well.
async function forgetHere(light, message) {
  flowId++;
  hangUp();
  try {
    await deleteLight(light.dev_id);
    forgetLight(light.ble_id);
  } catch (e) {
    goHome(message + " Removing it from this phone failed: " + errText(e), true);
    return;
  }
  goHome(message);
}

$("light_back").onclick = () => goHome();
$("gateway_back").onclick = () => goHome();
$("light_forget").onclick = async () => {
  const l = current;
  if (!l || !confirm("Forget " + l.name + " on this phone? To control it again you pair once more.")) return;
  try {
    await deleteLight(l.dev_id);
    forgetLight(l.ble_id);
    goHome("Forgot " + l.name);
  } catch (e) {
    toast(errText(e), true);
  }
};
$("add_btn").onclick = addLight;
$("add_gateway_btn").onclick = addGateway;
$("busy_cancel").onclick = () => goHome();

/* ---------------------------------------------------------------- updates (service worker) */

function registerServiceWorker() {
  if (!("serviceWorker" in navigator)) return;
  let reloadWanted = false;
  const offer = (worker) => {
    $("update_banner").hidden = false;
    $("update_btn").onclick = () => {
      reloadWanted = true;
      worker.postMessage({ type: "skip-waiting" });
    };
  };
  navigator.serviceWorker.addEventListener("controllerchange", () => {
    if (reloadWanted) location.reload();
  });
  navigator.serviceWorker.register("./sw.js").then((reg) => {
    if (reg.waiting && navigator.serviceWorker.controller) offer(reg.waiting);
    reg.addEventListener("updatefound", () => {
      const w = reg.installing;
      if (!w) return;
      w.addEventListener("statechange", () => {
        if (w.state === "installed" && navigator.serviceWorker.controller) offer(w);
      });
    });
  }).catch(() => { /* no offline mode, the app still works online */ });
}

registerServiceWorker();
if (!bleSupported()) showView("unsupported");
else goHome();
