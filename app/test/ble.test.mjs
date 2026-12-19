// Web Bluetooth layer against fake devices: the per-session device cache (no chooser on reconnect)
// and connect/disconnect/reconnect on the same device object.

import test from "node:test";
import assert from "node:assert/strict";
import { cachedLight, chooseLight, connect, findLight, forgetLight, knownLight, rememberLight, waitForAdvertisement } from "../lib/ble.js";

// Counts its registered listeners per event type, to see whether reconnects pile them up.
class Target extends EventTarget {
  constructor() {
    super();
    this.registered = {};
    this.listeners = {};
  }
  addEventListener(type, fn, opts) {
    (this.registered[type] ||= new Set()).add(fn);
    this.listeners[type] = this.registered[type].size;
    super.addEventListener(type, fn, opts);
  }
  removeEventListener(type, fn, opts) {
    if (this.registered[type]) this.registered[type].delete(fn);
    this.listeners[type] = this.registered[type] ? this.registered[type].size : 0;
    super.removeEventListener(type, fn, opts);
  }
}

class FakeDevice extends Target {
  constructor(id, { failNotify = false, hang = false } = {}) {
    super();
    this.id = id;
    this.connects = 0;
    this.disconnects = 0;
    this.tx = new Target();
    this.tx.startNotifications = async () => {
      if (failNotify) throw new Error("notify failed");
    };
    const rx = { writeValueWithResponse: async () => {} };
    const svc = { getCharacteristic: async (uuid) => (uuid.endsWith("0002-3a56-4cf2-afc4-d02c9b039f77") ? rx : this.tx) };
    const server = { getPrimaryService: async () => svc };
    const dev = this;
    this.gatt = {
      connected: false,
      connect() {
        dev.connects++;
        if (hang) return new Promise(() => {});
        this.connected = true;
        return Promise.resolve(server);
      },
      disconnect() {
        dev.disconnects++;
        const was = this.connected;
        this.connected = false;
        // like Chrome: the event comes later, as a task
        if (was) setTimeout(() => dev.dispatchEvent(new Event("gattserverdisconnected")), 0);
      },
    };
  }
  // the light goes away (out of range, switched off)
  drop() {
    this.gatt.connected = false;
    this.dispatchEvent(new Event("gattserverdisconnected"));
  }
}

const nextTask = () => new Promise((r) => setTimeout(r, 0));

function fakeNav({ chosen = null, known = [], getDevices = true, throws = false } = {}) {
  const calls = { requestDevice: 0, getDevices: 0 };
  const bluetooth = {
    requestDevice: async () => {
      calls.requestDevice++;
      if (!chosen) throw Object.assign(new Error("chooser closed"), { name: "NotFoundError" });
      return chosen;
    },
  };
  if (getDevices) {
    bluetooth.getDevices = async () => {
      calls.getDevices++;
      if (throws) throw new Error("not allowed");
      return known;
    };
  }
  return { nav: { bluetooth }, calls };
}

test("ble: a device from the chooser is kept for the session, findLight needs no getDevices", async () => {
  const dev = new FakeDevice("chosen-1");
  const { nav, calls } = fakeNav({ chosen: dev, getDevices: false }); // Android Chrome: no getDevices()
  assert.equal(await chooseLight(nav), dev);
  assert.equal(cachedLight("chosen-1"), dev);
  const found = await findLight("chosen-1", nav);
  assert.deepEqual(found, { device: dev, cached: true });
  assert.equal(calls.requestDevice, 1, "no second chooser");
});

test("ble: a closed chooser keeps nothing", async () => {
  const { nav } = fakeNav();
  await assert.rejects(chooseLight(nav), { name: "NotFoundError" });
  assert.equal(await findLight("nothing-here", nav), null);
});

test("ble: findLight falls back to getDevices() and keeps that device too", async () => {
  const dev = new FakeDevice("known-1");
  const { nav, calls } = fakeNav({ known: [new FakeDevice("other"), dev] });
  assert.deepEqual(await findLight("known-1", nav), { device: dev, cached: false });
  assert.equal(calls.getDevices, 1);
  assert.deepEqual(await findLight("known-1", nav), { device: dev, cached: true });
  assert.equal(calls.getDevices, 1, "second time from the cache");
  assert.equal(cachedLight("other"), null, "only the asked-for device is kept");
});

test("ble: no device when getDevices() is missing, empty or fails, or the id is empty", async () => {
  assert.equal(await findLight("x-1", fakeNav({ getDevices: false }).nav), null);
  assert.equal(await findLight("x-1", fakeNav({ known: [] }).nav), null);
  assert.equal(await findLight("x-1", fakeNav({ throws: true }).nav), null);
  assert.equal(await knownLight("", fakeNav({ known: [new FakeDevice("")] }).nav), null);
  assert.equal(cachedLight(""), null);
  assert.equal(cachedLight(undefined), null);
});

test("ble: forgetLight drops the kept device (ble_id changed)", async () => {
  const dev = rememberLight(new FakeDevice("old-id"));
  assert.equal(cachedLight("old-id"), dev);
  forgetLight("old-id");
  assert.equal(cachedLight("old-id"), null);
  assert.equal(rememberLight(null), null, "nothing to keep");
});

test("ble: disconnect and reconnect on the same device object, listeners do not pile up", async () => {
  const dev = new FakeDevice("re-1");
  for (let i = 0; i < 3; i++) {
    const c = await connect(dev);
    assert.equal(dev.gatt.connected, true);
    assert.equal(dev.listeners.gattserverdisconnected, 1);
    assert.equal(dev.tx.listeners.characteristicvaluechanged, 1);
    let closed = null;
    c.onClose = (r) => { closed = r; };
    c.disconnect();
    assert.equal(dev.gatt.connected, false);
    assert.equal(dev.listeners.gattserverdisconnected, 0);
    assert.equal(dev.tx.listeners.characteristicvaluechanged, 0);
    assert.ok(closed, "client closed");
    await assert.rejects(c.request("state.get"), { code: "disconnected" });
    c.disconnect(); // twice is harmless
    await nextTask(); // the browser's late disconnect event
  }
  assert.equal(dev.connects, 3);
});

test("ble: the light going away closes the client and removes its listeners", async () => {
  const dev = new FakeDevice("drop-1");
  const c = await connect(dev);
  let closed = null;
  c.onClose = (r) => { closed = r; };
  dev.drop();
  assert.equal(closed, "Connection to the light lost");
  assert.equal(dev.listeners.gattserverdisconnected, 0);
  assert.equal(dev.tx.listeners.characteristicvaluechanged, 0);
  const again = await connect(dev);
  assert.equal(dev.listeners.gattserverdisconnected, 1);
  again.disconnect();
});

test("ble: a late disconnect event from the old connection does not end the new one", async () => {
  const dev = new FakeDevice("late-1");
  const first = await connect(dev);
  first.disconnect(); // its event is still queued ...
  const second = await connect(dev); // ... when the reconnect is already up
  let closed = null;
  second.onClose = (r) => { closed = r; };
  await nextTask();
  assert.equal(closed, null);
  assert.equal(dev.gatt.connected, true);
  assert.equal(dev.listeners.gattserverdisconnected, 1);
  second.disconnect();
  assert.ok(closed);
});

test("ble: a failed setup removes its listeners and disconnects", async () => {
  const dev = new FakeDevice("fail-1", { failNotify: true });
  await assert.rejects(connect(dev), /notify failed/);
  assert.equal(dev.gatt.connected, false);
  assert.equal(dev.listeners.gattserverdisconnected, 0);
  assert.equal(dev.tx.listeners.characteristicvaluechanged, 0);
});

test("ble: a connect timeout cancels the pending connect", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const dev = new FakeDevice("hang-1", { hang: true });
  const p = connect(dev);
  t.mock.timers.tick(20000);
  await assert.rejects(p, /did not answer/);
  assert.equal(dev.disconnects, 1, "disconnect() also when not connected yet");
});

// openLight: user taps the light, taps back while it connects and taps it again. Both flows connect the
// same cached BluetoothDevice (Chrome resolves both connect() calls with the same server); the stale
// flow then hangs up its client (connectTo: flow !== flowId). That must not end the fresh flow's link.
test("ble: hanging up a stale client does not end a newer connection on the same device", async () => {
  const dev = new FakeDevice("race-1");
  const [stale, fresh] = await Promise.all([connect(dev), connect(dev)]);
  let closed = null;
  fresh.onClose = (r) => { closed = r; };
  stale.disconnect();
  await nextTask();
  assert.equal(closed, null, "fresh client was closed");
  assert.equal(dev.gatt.connected, true);
  fresh.disconnect();
  assert.equal(dev.gatt.connected, false);
});

// openLight sends a silent cached device to the chooser prompt (false), but connects when nothing is known (null).
test("ble: waitForAdvertisement tells seen, silent and unknown apart", async () => {
  assert.equal(await waitForAdvertisement(new FakeDevice("adv-none"), 10), null, "no watchAdvertisements");
  const seen = new FakeDevice("adv-seen");
  seen.watchAdvertisements = async () => { setTimeout(() => seen.dispatchEvent(new Event("advertisementreceived")), 0); };
  assert.equal(await waitForAdvertisement(seen, 1000), true);
  const silent = new FakeDevice("adv-silent");
  let aborted = false;
  silent.watchAdvertisements = async ({ signal }) => { signal.addEventListener("abort", () => { aborted = true; }); };
  assert.equal(await waitForAdvertisement(silent, 10), false);
  assert.ok(aborted, "watching stops again");
  const refused = new FakeDevice("adv-refused");
  refused.watchAdvertisements = async () => { throw new Error("not allowed"); };
  assert.equal(await waitForAdvertisement(refused, 1000), null);
});

test("ble: connect takes a shorter connect timeout, the default stays 20 s", async (t) => {
  t.mock.timers.enable({ apis: ["setTimeout"] });
  const short = new FakeDevice("hang-short", { hang: true });
  let settled = false;
  const p = connect(short, { connectTimeoutMs: 8000 }).finally(() => { settled = true; });
  t.mock.timers.tick(7999);
  await new Promise((r) => setImmediate(r)); // all pending promise steps
  assert.equal(settled, false, "not before 8 s");
  t.mock.timers.tick(1);
  await assert.rejects(p, /did not answer/);
  assert.equal(short.disconnects, 1);

  const long = new FakeDevice("hang-default", { hang: true });
  let done = false;
  const q = connect(long).finally(() => { done = true; });
  t.mock.timers.tick(8000);
  await new Promise((r) => setImmediate(r)); // all pending promise steps
  assert.equal(done, false, "default does not end at 8 s");
  t.mock.timers.tick(12000);
  await assert.rejects(q, /did not answer/);
});
