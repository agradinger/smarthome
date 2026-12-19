// App shell: views, pairing flow and the light screen. Bluetooth details live in lib/ble.js,
// the protocol in lib/client.js, the controls in ui.js (window.OLUI).

import { bleSupported, chooseLight, connect, findLight, forgetLight, waitForAdvertisement } from "./lib/ble.js";
import { PAIR_TIMEOUT_MS, PairingRun } from "./lib/pairing.js";
import { layout } from "./lib/patterns.js";
import { deleteLight, listLights, putLight } from "./lib/store.js";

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
};
const errText = (e) => (e && MESSAGES[e.code]) || (e && e.message) || (e && e.code) || String(e);
const RESTART_WAIT_MS = 20000; // a reply with restart: true, then reconnect
const roleName = (light) => (light.role === "admin" ? "Admin" : "User");

let client = null; // connected Client
let current = null; // the stored light on the light screen
let ui = null;
let settingsUi = null;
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

function busy(text, action) {
  $("busy_text").textContent = text;
  $("busy_action").hidden = !action;
  $("busy_action").onclick = action || null;
  showView("busy");
}

function hangUp() {
  current = null;
  if (ui) { ui.destroy(); ui = null; }
  if (settingsUi) { settingsUi.destroy(); settingsUi = null; }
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
}

// Connects for the flow that is running; if the user left meanwhile, hangs up again.
async function connectTo(device, flow, opts) {
  hangUp();
  const c = await connect(device, opts);
  if (flow !== flowId) {
    c.disconnect();
    throw Object.assign(new Error("cancelled"), { code: "cancelled" });
  }
  client = c;
  c.onClose = (reason) => {
    if (client !== c) return;
    client = null;
    if (pairRun) pairRun.abort("disconnected");
    goHome(reason, true);
  };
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
  let c = null;
  // chooseLight() and getDevices() results are kept for the page session, so going back to the list
  // and tapping the light again reconnects without the chooser
  const found = await findLight(light.ble_id);
  if (flow !== flowId) return;
  if (found) {
    try {
      // wait to see the light first where the browser can watch advertisements. A device from this session
      // that stayed silent is still tried, but only briefly: watching may deliver nothing (Android, scan
      // permission), and an out-of-range light should not hold the user for the full timeout.
      // Without watchAdvertisements (null) it connects directly.
      const seen = await waitForAdvertisement(found.device, 6000);
      if (flow !== flowId) return;
      const opts = found.cached && seen === false ? { connectTimeoutMs: 8000 } : undefined;
      c = await connectTo(found.device, flow, opts);
    } catch (e) {
      c = null;
    }
  }
  if (flow !== flowId) return;
  if (!c) {
    // the chooser needs a fresh tap
    busy("Could not find " + light.name + " yet. Tap the button and pick it from the list.", () => chooseAndOpen(light));
    return;
  }
  await openSession(c, light);
}

async function chooseAndOpen(light) {
  let device;
  try {
    device = await chooseLight();
  } catch (e) {
    if (e.name !== "NotFoundError") toast(errText(e), true);
    return;
  }
  const flow = ++flowId;
  busy("Connecting to " + light.name + "…");
  try {
    const c = await connectTo(device, flow);
    await openSession(c, light, device.id);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// bleId: the device id picked in the chooser; stored for the light only once hello shows it is this light.
async function openSession(c, light, bleId) {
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
    showLight(c, light, hello, schema, valuesOf(st), settings);
    if (renamed) toast("The light is now called " + light.name);
  } catch (e) {
    if (flow === flowId) goHome(errText(e), true);
  }
}

// state.get / state.set answer with the values, or with {values}.
const valuesOf = (d) => (d && d.values && typeof d.values === "object" ? d.values : d);

function showLight(c, light, hello, schema, values, settings) {
  current = light;
  $("light_title").textContent = light.name;
  $("light_sub").textContent = roleName(light) + " · Bluetooth";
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
  showSettings(c, light, settings);
  c.onEvent = (ev) => {
    if (ev.ev === "state" && ev.values && ui) ui.update(ev.values);
    if (ev.ev === "settings" && Array.isArray(ev.ids) && settingsUi) settingsUi.refresh(ev.ids);
  };
}

// Settings from the light (settings_schema.json); only the groups of this phone's role.
function showSettings(c, light, settings) {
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
        $("light_sub").textContent = roleName(light) + " · Bluetooth";
        toast(role === "admin" ? "This phone is an admin phone now." : "This phone is a user phone now.");
        showSettings(c, light, settings);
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
