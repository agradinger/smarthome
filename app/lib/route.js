// Direct or via a gateway: how the app reaches a stored light.
//
// Without gateways the light is connected directly, as always. With gateways the light is tried directly unless its
// advertisement stayed away for ADVERT_WAIT_MS, then each gateway in turn (gateway.hello, gateway.route); a gateway that
// fails is disconnected and the next one is tried. A gateway that worked is tried first for that light for the rest
// of the page session. The Bluetooth calls are injected (find, waitForAdvertisement, connect), so this file runs
// without Web Bluetooth (test/route.test.mjs).

export const ADVERT_WAIT_MS = 6000;
export const SHORT_CONNECT_MS = 8000;
export const GATEWAY_ADVERT_WAIT_MS = 3000;

const cancelled = () => Object.assign(new Error("cancelled"), { code: "cancelled" });
const isCancel = (e) => !!e && e.code === "cancelled";

// gateway.hello (sets the packet size), then gateway.route to the light with id devId. Throws the gateway's error
// (no_wifi, not_found, light_old, unreachable, busy, bad_request) as a LightError, and "cancelled" when
// isCurrent() turns false between the two (the user left: no route is asked for).
export async function routeThrough(client, devId, isCurrent = () => true) {
  const hello = await client.gatewayHello();
  if (!isCurrent()) throw cancelled();
  const route = await client.gatewayRequest("gateway.route", { dev: devId });
  return { hello, route };
}

export class Router {
  // find(bleId) -> {device, cached} | null; waitForAdvertisement(device, ms) -> true | false | null;
  // connect(device, opts) -> client (opts.profile "gateway" for a gateway, opts.connectTimeoutMs).
  constructor({ find, waitForAdvertisement, connect }) {
    this.find = find;
    this.waitForAdvertisement = waitForAdvertisement;
    this.connect = connect;
    this.memory = new Map(); // dev_id -> ble_id of the gateway that worked last (page session only)
  }

  remember(devId, gatewayBleId) {
    this.memory.set(devId, gatewayBleId);
  }

  // A forgotten gateway is no longer tried first.
  forgetGateway(gatewayBleId) {
    for (const [dev, ble] of [...this.memory]) if (ble === gatewayBleId) this.memory.delete(dev);
  }

  // Returns { client, via } (via: null for direct, else the gateway), or { client: null, error } when nothing
  // worked (error: the last gateway's error, if any), or { client: null, cancelled: true } once isCurrent() is false.
  async open(light, gateways = [], isCurrent = () => true) {
    const first = gateways.find((b) => b.ble_id === this.memory.get(light.dev_id)) || null;
    let error = null;
    if (first) {
      const r = await this.tryGateway(first, light, isCurrent);
      if (r.client || r.cancelled) return r;
      error = r.error || error;
    }
    const d = await this.tryDirect(light, gateways.length > 0, isCurrent);
    if (d.client || d.cancelled) return d;
    for (const b of gateways) {
      if (b === first) continue;
      const r = await this.tryGateway(b, light, isCurrent);
      if (r.client || r.cancelled) return r;
      error = r.error || error;
    }
    return { client: null, error };
  }

  async tryDirect(light, haveGateways, isCurrent) {
    const found = await this.find(light.ble_id);
    if (!isCurrent()) return { client: null, cancelled: true };
    if (!found) return { client: null };
    // wait to see the light first where the browser can watch advertisements. Without gateways a device from this
    // session that stayed silent is still tried, but only briefly: watching may deliver nothing (Android, scan
    // permission), and an out-of-range light should not hold the user for the full timeout. With gateways a silent
    // light is skipped (a gateway reaches it); when nothing is known (null) it is tried briefly.
    const seen = await this.waitForAdvertisement(found.device, ADVERT_WAIT_MS);
    if (!isCurrent()) return { client: null, cancelled: true };
    let opts;
    if (haveGateways) {
      if (seen === false) return { client: null };
      opts = seen === null ? { connectTimeoutMs: SHORT_CONNECT_MS } : undefined;
    } else {
      opts = found.cached && seen === false ? { connectTimeoutMs: SHORT_CONNECT_MS } : undefined;
    }
    let c;
    try {
      c = await this.connect(found.device, opts);
    } catch (e) {
      return isCancel(e) ? { client: null, cancelled: true } : { client: null };
    }
    if (!isCurrent()) {
      c.disconnect();
      return { client: null, cancelled: true };
    }
    this.memory.delete(light.dev_id); // direct works again: no gateway first next time
    return { client: c, via: null };
  }

  async tryGateway(gateway, light, isCurrent) {
    const found = await this.find(gateway.ble_id);
    if (!isCurrent()) return { client: null, cancelled: true };
    if (!found) return { client: null, error: null };
    // Chrome connects more reliably to a remembered device after it has seen an advertisement
    if (!found.cached) await this.waitForAdvertisement(found.device, GATEWAY_ADVERT_WAIT_MS);
    if (!isCurrent()) return { client: null, cancelled: true };
    let c;
    try {
      c = await this.connect(found.device, { profile: "gateway", connectTimeoutMs: SHORT_CONNECT_MS });
    } catch (e) {
      return isCancel(e) ? { client: null, cancelled: true } : { client: null, error: e };
    }
    try {
      await routeThrough(c, light.dev_id, isCurrent);
    } catch (e) {
      c.disconnect();
      return isCurrent() ? { client: null, error: e } : { client: null, cancelled: true };
    }
    if (!isCurrent()) {
      c.disconnect();
      return { client: null, cancelled: true };
    }
    this.remember(light.dev_id, gateway.ble_id);
    return { client: c, via: gateway };
  }
}
