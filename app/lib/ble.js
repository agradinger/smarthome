// Thin Web Bluetooth layer: find the light, connect, and hand packets to a Client.
// Everything above this file is plain bytes and can be tested without Bluetooth.

import { Client } from "./client.js";

export const SERVICE = "e42c0001-3a56-4cf2-afc4-d02c9b039f77";
export const RX = "e42c0002-3a56-4cf2-afc4-d02c9b039f77"; // phone -> light (write)
export const TX = "e42c0003-3a56-4cf2-afc4-d02c9b039f77"; // light -> phone (notify)

export function isIOS(nav = globalThis.navigator) {
  const ua = (nav && nav.userAgent) || "";
  return /iPhone|iPad|iPod/.test(ua) || (/Macintosh/.test(ua) && nav.maxTouchPoints > 1);
}

export function bleSupported(nav = globalThis.navigator) {
  return !!(nav && nav.bluetooth) && !isIOS(nav);
}

// Opens the browser's device chooser (needs a user gesture).
export function chooseLight() {
  return navigator.bluetooth.requestDevice({ filters: [{ services: [SERVICE] }] });
}

// Previously permitted device with this id, or null if getDevices() is missing or does not know it.
export async function knownLight(bleId) {
  if (!bleId || !navigator.bluetooth.getDevices) return null;
  try {
    const list = await navigator.bluetooth.getDevices();
    return list.find((d) => d.id === bleId) || null;
  } catch (e) {
    return null;
  }
}

// Chrome connects more reliably to a remembered device after it has seen an advertisement.
// Waits up to ms for one; returns quietly if the browser cannot watch advertisements.
export async function waitForAdvertisement(device, ms) {
  if (!device.watchAdvertisements) return;
  const ctrl = new AbortController();
  try {
    await new Promise((resolve) => {
      const t = setTimeout(resolve, ms);
      device.addEventListener("advertisementreceived", () => { clearTimeout(t); resolve(); }, { once: true });
      device.watchAdvertisements({ signal: ctrl.signal }).catch(() => { clearTimeout(t); resolve(); });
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

// Connects and returns a Client wired to the RX/TX characteristics.
export async function connect(device, opts) {
  let server;
  try {
    server = await withTimeout(device.gatt.connect(), 20000, "The light did not answer. Is it switched on and nearby?");
  } catch (e) {
    if (device.gatt.connected) device.gatt.disconnect();
    throw e;
  }
  let client = null;
  try {
    const svc = await server.getPrimaryService(SERVICE);
    const rx = await svc.getCharacteristic(RX);
    const tx = await svc.getCharacteristic(TX);
    client = new Client(
      {
        write: (p) => (rx.writeValueWithResponse ? rx.writeValueWithResponse(p) : rx.writeValue(p)),
      },
      opts,
    );
    const onValue = (e) => {
      const v = e.target.value;
      client.receivePacket(new Uint8Array(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength)));
    };
    const onGone = () => {
      tx.removeEventListener("characteristicvaluechanged", onValue);
      device.removeEventListener("gattserverdisconnected", onGone);
      client.close("Connection to the light lost");
    };
    tx.addEventListener("characteristicvaluechanged", onValue);
    device.addEventListener("gattserverdisconnected", onGone);
    await tx.startNotifications();
    client.disconnect = () => {
      onGone();
      if (device.gatt.connected) device.gatt.disconnect();
    };
    return client;
  } catch (e) {
    if (client) client.close("Connection failed");
    if (device.gatt.connected) device.gatt.disconnect();
    throw e;
  }
}
