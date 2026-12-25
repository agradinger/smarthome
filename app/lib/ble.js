// Thin Web Bluetooth layer: find the light (or a BLE gateway), connect, and hand packets to a Client.
// Everything above this file is plain bytes and can be tested without Bluetooth.

import { Client } from "./client.js";

export const SERVICE = "e42c0001-3a56-4cf2-afc4-d02c9b039f77";
export const RX = "e42c0002-3a56-4cf2-afc4-d02c9b039f77"; // phone -> light (write)
export const TX = "e42c0003-3a56-4cf2-afc4-d02c9b039f77"; // light -> phone (notify)
export const GATEWAY_SERVICE = "e42c0011-3a56-4cf2-afc4-d02c9b039f77";
export const GATEWAY_RX = "e42c0012-3a56-4cf2-afc4-d02c9b039f77"; // phone -> gateway (write)
export const GATEWAY_TX = "e42c0013-3a56-4cf2-afc4-d02c9b039f77"; // gateway -> phone (notify)

// GATT layout per device kind; both use the same packet framing.
export const PROFILES = {
  light: { service: SERVICE, rx: RX, tx: TX, noAnswer: "The light did not answer. Is it switched on and nearby?" },
  gateway: { service: GATEWAY_SERVICE, rx: GATEWAY_RX, tx: GATEWAY_TX, noAnswer: "The gateway did not answer. Is it plugged in and nearby?" },
};

export function isIOS(nav = globalThis.navigator) {
  const ua = (nav && nav.userAgent) || "";
  return /iPhone|iPad|iPod/.test(ua) || (/Macintosh/.test(ua) && nav.maxTouchPoints > 1);
}

export function bleSupported(nav = globalThis.navigator) {
  return !!(nav && nav.bluetooth) && !isIOS(nav);
}

// Devices (lights and gateways) handed out by the chooser or getDevices() during this page session, by device id.
// Such an object reconnects with gatt.connect() without a new chooser, while getDevices() is often
// missing or empty (Android Chrome). Memory only: the browser does not let the object outlive the page.
const devices = new Map();

export function rememberLight(device) {
  if (device && device.id) devices.set(device.id, device);
  return device;
}

export function forgetLight(bleId) {
  devices.delete(bleId);
}

export function cachedLight(bleId) {
  return (bleId && devices.get(bleId)) || null;
}

// Opens the browser's device chooser (needs a user gesture).
export async function chooseLight(nav = globalThis.navigator) {
  return rememberLight(await nav.bluetooth.requestDevice({ filters: [{ services: [SERVICE] }] }));
}

// The chooser for gateways only.
export async function chooseGateway(nav = globalThis.navigator) {
  return rememberLight(await nav.bluetooth.requestDevice({ filters: [{ services: [GATEWAY_SERVICE] }] }));
}

// The chooser offering lights and gateways. Which kind was picked shows on connect(device, { profile: "auto" })
// as client.profile ("light" or "gateway"): the browser does not tell which filter matched.
export async function chooseLightOrGateway(nav = globalThis.navigator) {
  return rememberLight(await nav.bluetooth.requestDevice({
    filters: [{ services: [SERVICE] }, { services: [GATEWAY_SERVICE] }],
    optionalServices: [SERVICE, GATEWAY_SERVICE],
  }));
}

// Previously permitted device with this id, or null if getDevices() is missing or does not know it.
export async function knownLight(bleId, nav = globalThis.navigator) {
  if (!bleId || !nav.bluetooth.getDevices) return null;
  try {
    const list = await nav.bluetooth.getDevices();
    return rememberLight(list.find((d) => d.id === bleId) || null);
  } catch (e) {
    return null;
  }
}

// The device for a stored light without the chooser: first the one kept from this session, else getDevices().
// cached tells whether it came from this session (then it can connect at once, no advertisement needed).
export async function findLight(bleId, nav = globalThis.navigator) {
  const kept = cachedLight(bleId);
  if (kept) return { device: kept, cached: true };
  const device = await knownLight(bleId, nav);
  return device ? { device, cached: false } : null;
}

// Chrome connects more reliably to a remembered device after it has seen an advertisement.
// Waits up to ms for one. Returns true when one came, false when none came in time,
// null when the browser cannot watch advertisements (then nothing is known).
export async function waitForAdvertisement(device, ms) {
  if (!device.watchAdvertisements) return null;
  const ctrl = new AbortController();
  try {
    return await new Promise((resolve) => {
      const t = setTimeout(() => resolve(false), ms);
      device.addEventListener("advertisementreceived", () => { clearTimeout(t); resolve(true); }, { once: true });
      device.watchAdvertisements({ signal: ctrl.signal }).catch(() => { clearTimeout(t); resolve(null); });
    });
  } finally {
    ctrl.abort();
  }
}

function withTimeout(promise, ms, text) {
  let t;
  return Promise.race([promise, new Promise((_, reject) => { t = setTimeout(() => reject(new Error(text)), ms); })])
    .finally(() => clearTimeout(t));
}

// The newest connect() per device. All connects on one BluetoothDevice share its single gatt link, so only
// the newest may call gatt.disconnect(): a stale one (user left and came back) would end the fresh one's link.
const newestConnect = new WeakMap();
// The live client per device: a gateway connect ends it first (see connect()).
const liveClient = new WeakMap();

export const CONNECT_TIMEOUT_MS = 20000;

// The primary service of the profile; "auto" takes the light's service, else the gateway's.
async function serviceFor(server, profile) {
  if (profile !== "auto") return { name: profile, svc: await server.getPrimaryService(PROFILES[profile].service) };
  try {
    return { name: "light", svc: await server.getPrimaryService(SERVICE) };
  } catch (e) {
    return { name: "gateway", svc: await server.getPrimaryService(GATEWAY_SERVICE) };
  }
}

// Connects and returns a Client wired to the RX/TX characteristics; client.profile tells the kind.
// opts.profile: "light" (default), "gateway" or "auto" (after chooseLightOrGateway()).
// opts.connectTimeoutMs limits gatt.connect() (default CONNECT_TIMEOUT_MS); opts also goes to the Client.
export async function connect(device, opts = {}) {
  const profile = opts.profile || "light";
  if (profile !== "auto" && !PROFILES[profile]) throw new TypeError("unknown profile " + profile);
  const token = {};
  newestConnect.set(device, token);
  const newest = () => newestConnect.get(device) === token;
  if (profile === "gateway" || profile === "auto") {
    // A gateway keeps its route per Bluetooth connection, and gatt.connect() on a connected device hands out the same
    // link: a stale flow's route and replies would land in this one. So a gateway always starts on a fresh link: the
    // old client closes, the old link ends (this connect is the newest now, so it may end it).
    const old = liveClient.get(device);
    if (old) old.disconnect();
    if (device.gatt.connected) device.gatt.disconnect();
  }
  let server;
  try {
    const noAnswer = profile === "gateway" ? PROFILES.gateway.noAnswer : PROFILES.light.noAnswer;
    server = await withTimeout(device.gatt.connect(), opts.connectTimeoutMs || CONNECT_TIMEOUT_MS, noAnswer);
  } catch (e) {
    // also when not connected: per the Web Bluetooth spec, disconnect() aborts a connect() still pending,
    // which could otherwise connect later in the background (not verified in Chrome)
    if (newest()) device.gatt.disconnect();
    throw e;
  }
  let client = null;
  let tx = null;
  let onValue = null;
  let onDisconnected = null;
  // removes this connection's listeners, so reconnects on the same device object do not pile them up
  const unwire = () => {
    if (tx && onValue) tx.removeEventListener("characteristicvaluechanged", onValue);
    if (onDisconnected) device.removeEventListener("gattserverdisconnected", onDisconnected);
  };
  try {
    const { name, svc } = await serviceFor(server, profile);
    const rx = await svc.getCharacteristic(PROFILES[name].rx);
    tx = await svc.getCharacteristic(PROFILES[name].tx);
    const c = new Client(
      {
        write: (p) => (rx.writeValueWithResponse ? rx.writeValueWithResponse(p) : rx.writeValue(p)),
      },
      opts,
    );
    client = c;
    c.profile = name;
    onValue = (e) => {
      const v = e.target.value;
      c.receivePacket(new Uint8Array(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength)));
    };
    const onGone = () => {
      unwire();
      c.close("Connection to the light lost");
    };
    // a late event from an earlier connection must not end this one
    onDisconnected = () => {
      if (!device.gatt.connected) onGone();
    };
    tx.addEventListener("characteristicvaluechanged", onValue);
    device.addEventListener("gattserverdisconnected", onDisconnected);
    await tx.startNotifications();
    liveClient.set(device, c);
    c.disconnect = () => {
      if (liveClient.get(device) === c) liveClient.delete(device);
      onGone();
      if (newest() && device.gatt.connected) device.gatt.disconnect();
    };
    return c;
  } catch (e) {
    unwire();
    if (client) client.close("Connection failed");
    if (newest() && device.gatt.connected) device.gatt.disconnect();
    throw e;
  }
}
