// Direct or via a gateway (lib/route.js) against injected fake connectors: the order of the tries, the 6 s
// advertisement rule, errors moving on to the next gateway, and the page-session memory.

import test from "node:test";
import assert from "node:assert/strict";
import { LightError } from "../lib/client.js";
import { ADVERT_WAIT_MS, Router, SHORT_CONNECT_MS, routeThrough } from "../lib/route.js";

const LIGHT = { dev_id: "3c84279a1f60", name: "Balcony", ble_id: "light-ble" };
const B1 = { ble_id: "gateway-1", name: "Athena Gateway 0A1B" };
const B2 = { ble_id: "gateway-2", name: "Athena Gateway 2C3D" };

// devices: ble_id -> { cached, seen (true/false/null), fail (connect error), route (gateway.route error code) }
function world(devices) {
  const log = [];
  const clients = [];
  const find = async (bleId) => {
    const d = devices[bleId];
    return d ? { device: { id: bleId }, cached: d.cached !== false } : null;
  };
  const waitForAdvertisement = async (device, ms) => {
    log.push(["wait", device.id, ms]);
    const d = devices[device.id];
    return d.seen === undefined ? true : d.seen;
  };
  const connect = async (device, opts) => {
    log.push(["connect", device.id, opts]);
    const d = devices[device.id];
    if (d.fail) throw d.fail;
    const c = {
      id: device.id,
      profile: opts && opts.profile === "gateway" ? "gateway" : "light",
      disconnected: false,
      requests: [],
      disconnect() { this.disconnected = true; },
      async gatewayHello() {
        this.requests.push(["gateway.hello"]);
        return { proto: 1, mtu: 247, name: device.id, fw: "0.1", wifi: "connected" };
      },
      async gatewayRequest(op, args) {
        this.requests.push([op, args]);
        if (d.route) throw new LightError(d.route, d.route);
        return { dev: args.dev, name: LIGHT.name };
      },
    };
    clients.push(c);
    return c;
  };
  return { router: new Router({ find, waitForAdvertisement, connect }), log, clients };
}

const connects = (log) => log.filter((e) => e[0] === "connect").map((e) => e[1]);

test("route: without gateways exactly the direct flow (no chooser change, today's timeouts)", async () => {
  const w = world({ "light-ble": { seen: true } });
  const r = await w.router.open(LIGHT, []);
  assert.equal(r.client.id, "light-ble");
  assert.equal(r.via, null);
  assert.deepEqual(w.log, [["wait", "light-ble", ADVERT_WAIT_MS], ["connect", "light-ble", undefined]]);

  // a silent device from this session is still tried, briefly
  const s = world({ "light-ble": { seen: false } });
  const q = await s.router.open(LIGHT, []);
  assert.equal(q.client.id, "light-ble");
  assert.deepEqual(s.log.at(-1), ["connect", "light-ble", { connectTimeoutMs: SHORT_CONNECT_MS }]);

  // nothing found: no route, no error, the app shows the chooser prompt
  const n = world({});
  assert.deepEqual(await n.router.open(LIGHT, []), { client: null, error: null });
});

test("route: direct works first, the gateways stay untouched", async () => {
  const w = world({ "light-ble": { seen: true }, "gateway-1": {} });
  const r = await w.router.open(LIGHT, [B1]);
  assert.equal(r.client.id, "light-ble");
  assert.equal(r.via, null);
  assert.deepEqual(connects(w.log), ["light-ble"]);
});

test("route: direct fails, then the gateway (gateway.hello, gateway.route with the light's id)", async () => {
  const w = world({ "light-ble": { seen: true, fail: new Error("The light did not answer.") }, "gateway-1": {} });
  const r = await w.router.open(LIGHT, [B1]);
  assert.equal(r.client.id, "gateway-1");
  assert.equal(r.via, B1);
  assert.deepEqual(connects(w.log), ["light-ble", "gateway-1"]);
  assert.deepEqual(w.log.at(-1), ["connect", "gateway-1", { profile: "gateway", connectTimeoutMs: SHORT_CONNECT_MS }]);
  assert.deepEqual(r.client.requests, [["gateway.hello"], ["gateway.route", { dev: LIGHT.dev_id }]]);
  assert.equal(r.client.disconnected, false);
});

test("route: with gateways a light not seen within 6 s is skipped; unknown (null) is tried briefly", async () => {
  const w = world({ "light-ble": { seen: false }, "gateway-1": {} });
  const r = await w.router.open(LIGHT, [B1]);
  assert.equal(r.via, B1);
  assert.deepEqual(connects(w.log), ["gateway-1"], "no direct connect");
  assert.deepEqual(w.log[0], ["wait", "light-ble", ADVERT_WAIT_MS]);

  const u = world({ "light-ble": { seen: null }, "gateway-1": {} });
  const q = await u.router.open(LIGHT, [B1]);
  assert.equal(q.via, null);
  assert.deepEqual(u.log.at(-1), ["connect", "light-ble", { connectTimeoutMs: SHORT_CONNECT_MS }]);
});

test("route: not_found on the first gateway disconnects it and tries the next", async () => {
  const w = world({ "light-ble": { seen: false }, "gateway-1": { route: "not_found" }, "gateway-2": {} });
  const r = await w.router.open(LIGHT, [B1, B2]);
  assert.equal(r.via, B2);
  assert.deepEqual(connects(w.log), ["gateway-1", "gateway-2"]);
  assert.equal(w.clients[0].disconnected, true, "failed gateway disconnected");
  assert.equal(r.client.disconnected, false);
});

test("route: a gateway from getDevices() waits briefly for an advertisement first; a missing one is skipped", async () => {
  const w = world({ "light-ble": { seen: false }, "gateway-2": { cached: false } });
  const r = await w.router.open(LIGHT, [B1, B2]); // gateway-1 is not known to the browser
  assert.equal(r.via, B2);
  assert.ok(w.log.some((e) => e[0] === "wait" && e[1] === "gateway-2"));
});

test("route: everything fails, the last gateway error comes back for the chooser prompt", async () => {
  const w = world({
    "light-ble": { seen: true, fail: new Error("gone") },
    "gateway-1": { route: "no_wifi" },
    "gateway-2": { route: "unreachable" },
  });
  const r = await w.router.open(LIGHT, [B1, B2]);
  assert.equal(r.client, null);
  assert.equal(r.error.code, "unreachable");
  assert.ok(w.clients.every((c) => c.disconnected), "every client disconnected");

  const c = world({ "light-ble": { seen: false }, "gateway-1": { fail: new Error("The gateway did not answer.") } });
  const q = await c.router.open(LIGHT, [B1]);
  assert.equal(q.client, null);
  assert.match(q.error.message, /gateway did not answer/);
});

test("route: page-session memory tries the gateway that worked first, until direct works again", async () => {
  const devices = { "light-ble": { seen: true, fail: new Error("gone") }, "gateway-1": { route: "not_found" }, "gateway-2": {} };
  const w = world(devices);
  assert.equal((await w.router.open(LIGHT, [B1, B2])).via, B2);
  w.log.length = 0;
  assert.equal((await w.router.open(LIGHT, [B1, B2])).via, B2);
  assert.deepEqual(connects(w.log), ["gateway-2"], "gateway-2 first, nothing else");

  // gateway-2 fails now: direct, then the other gateways
  devices["gateway-2"].route = "unreachable";
  devices["light-ble"].fail = null;
  w.log.length = 0;
  const r = await w.router.open(LIGHT, [B1, B2]);
  assert.equal(r.via, null);
  assert.deepEqual(connects(w.log), ["gateway-2", "light-ble"]);
  w.log.length = 0;
  await w.router.open(LIGHT, [B1, B2]);
  assert.deepEqual(connects(w.log), ["light-ble"], "direct worked: no gateway first any more");

  // a forgotten gateway is not tried first any more
  w.router.remember(LIGHT.dev_id, "gateway-1");
  w.router.forgetGateway("gateway-1");
  assert.equal(w.router.memory.size, 0);
});

test("route: leaving the flow disconnects a fresh client and stops", async () => {
  let current = true;
  const w = world({ "light-ble": { seen: false }, "gateway-1": {}, "gateway-2": {} });
  const realConnect = w.router.connect;
  w.router.connect = async (device, opts) => {
    const c = await realConnect(device, opts);
    current = false; // the user tapped back while connecting
    return c;
  };
  const r = await w.router.open(LIGHT, [B1, B2], () => current);
  assert.deepEqual(r, { client: null, cancelled: true });
  assert.deepEqual(connects(w.log), ["gateway-1"], "no further tries");
  assert.equal(w.clients[0].disconnected, true);

  const x = world({ "light-ble": { seen: true, fail: Object.assign(new Error("cancelled"), { code: "cancelled" }) }, "gateway-1": {} });
  assert.deepEqual(await x.router.open(LIGHT, [B1]), { client: null, cancelled: true });
});

test("routeThrough: hello first, then route; an error is thrown as is", async () => {
  const calls = [];
  const client = {
    gatewayHello: async () => { calls.push("hello"); return { proto: 1, mtu: 247 }; },
    gatewayRequest: async (op, args) => { calls.push(op); throw new LightError("light_old", "old"); },
  };
  await assert.rejects(routeThrough(client, "abc"), { code: "light_old" });
  assert.deepEqual(calls, ["hello", "gateway.route"]);
});

test("route: without gateways the connect options match the old direct flow for every cached/seen case", async () => {
  // the formula before the gateways: found.cached && seen === false ? { connectTimeoutMs: 8000 } : undefined
  for (const cached of [true, false]) {
    for (const seen of [true, false, null]) {
      const w = world({ "light-ble": { cached, seen } });
      const r = await w.router.open(LIGHT, []);
      assert.equal(r.client.id, "light-ble", `cached ${cached}, seen ${seen}`);
      const want = cached && seen === false ? { connectTimeoutMs: SHORT_CONNECT_MS } : undefined;
      assert.deepEqual(w.log, [["wait", "light-ble", ADVERT_WAIT_MS], ["connect", "light-ble", want]], `cached ${cached}, seen ${seen}`);
    }
  }
  assert.equal(SHORT_CONNECT_MS, 8000);
  assert.equal(ADVERT_WAIT_MS, 6000);
});

test("route: a failed direct connect without gateways gives no error, so the old chooser prompt shows", async () => {
  const w = world({ "light-ble": { seen: true, fail: new Error("The light did not answer.") } });
  assert.deepEqual(await w.router.open(LIGHT, []), { client: null, error: null });
});

test("route: leaving the flow while gateway.route runs disconnects the routed gateway client", async () => {
  let current = true;
  const w = world({ "light-ble": { seen: false }, "gateway-1": {}, "gateway-2": {} });
  const realConnect = w.router.connect;
  w.router.connect = async (device, opts) => {
    const c = await realConnect(device, opts);
    const route = c.gatewayRequest.bind(c);
    c.gatewayRequest = async (op, args) => { const r = await route(op, args); current = false; return r; };
    return c;
  };
  assert.deepEqual(await w.router.open(LIGHT, [B1, B2], () => current), { client: null, cancelled: true });
  assert.deepEqual(connects(w.log), ["gateway-1"]);
  assert.equal(w.clients[0].disconnected, true);
  assert.equal(w.router.memory.size, 0, "a cancelled route is not remembered");
});

test("route: leaving between gateway.hello and gateway.route asks for no route", async () => {
  let current = true;
  const w = world({ "light-ble": { seen: false }, "gateway-1": {} });
  const realConnect = w.router.connect;
  w.router.connect = async (device, opts) => {
    const c = await realConnect(device, opts);
    const hello = c.gatewayHello.bind(c);
    c.gatewayHello = async () => { const h = await hello(); current = false; return h; };
    return c;
  };
  const r = await w.router.open(LIGHT, [B1], () => current);
  assert.deepEqual(r, { client: null, cancelled: true });
  assert.deepEqual(w.clients[0].requests, [["gateway.hello"]], "no gateway.route");
  assert.equal(w.clients[0].disconnected, true);
});

test("routeThrough: a flow left after gateway.hello asks for no route and ends as cancelled", async () => {
  let current = true;
  const calls = [];
  const client = {
    gatewayHello: async () => { calls.push("hello"); current = false; return { proto: 1, mtu: 247 }; },
    gatewayRequest: async (op) => { calls.push(op); return {}; },
  };
  await assert.rejects(routeThrough(client, "abc", () => current), { code: "cancelled" });
  assert.deepEqual(calls, ["hello"], "no gateway.route for a flow that is gone");
});
