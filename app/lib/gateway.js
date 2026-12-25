// The gateway card: its Wi-Fi state and the Wi-Fi setting over Bluetooth (devices/gateway/README.md, "Wi-Fi from
// the app"). The card is drawn by OLUI.renderSettings from GATEWAY_SETTINGS; gatewayRequester() maps its ops to the
// gateway's control ops and seals the password in the box.

import { b64url, concat, fromB64url, utf8, wipe } from "./bytes.js";
import { generateKeyPair, hkdf, sharedSecret } from "./pairing.js";

export const BOX_INFO = "athena-gw-wifi-v1";
export const POLL_MS = 2000; // gateway.hello again after a Wi-Fi change
export const POLL_LIMIT_MS = 30000;

const subtle = () => globalThis.crypto.subtle;

// The card in the settings format of ui.js (renderSettings, role "admin"). gateway.status and gateway.forget_here
// are answered by the app (gatewayRequester), the others go to the gateway.
export const GATEWAY_SETTINGS = {
  settings: 1,
  groups: [
    {
      id: "gw_wifi",
      label: "Wi-Fi",
      role: "admin",
      items: [
        { type: "info", id: "gw_status", op: "gateway.status" },
        {
          type: "form",
          id: "gw_wifi_set",
          op: "gateway.wifi.set",
          submit: "Save",
          inputs: [
            { name: "ssid", label: "Network", kind: "network", scan: "gateway.wifi.scan" },
            { name: "password", label: "Wi-Fi password (leave empty if the network has none)", kind: "password", optional: true },
          ],
        },
        {
          type: "action",
          id: "gw_wifi_forget",
          op: "gateway.wifi.forget",
          label: "Forget network",
          confirm: "Forget the Wi-Fi on the gateway? It can then no longer reach your lights.",
        },
      ],
    },
    {
      id: "gw_this",
      label: "This gateway",
      role: "admin",
      items: [
        {
          type: "action",
          id: "gw_forget",
          op: "gateway.forget_here",
          label: "Forget gateway",
          confirm: "Forget this gateway on this phone? Its Wi-Fi stays as it is.",
        },
      ],
    },
  ],
};

const WIFI_ERRORS = {
  auth: "the password seems wrong",
  no_ap: "the network was not found",
  failed: "the last try failed",
};

// The status lines of a gateway.hello reply.
export function statusText(h) {
  const lines = [];
  const ssid = h && typeof h.ssid === "string" ? h.ssid : "";
  if (h && h.wifi === "connected") {
    lines.push("Wi-Fi: connected to " + ssid + (typeof h.ip === "string" ? " (" + h.ip + ")" : ""));
  } else if (h && h.wifi === "connecting") {
    const why = h.wifi_error && WIFI_ERRORS[h.wifi_error];
    lines.push("Wi-Fi: connecting to " + ssid + (why ? " — " + why : "…"));
  } else {
    lines.push("Wi-Fi: none set");
  }
  const left = h && Number.isInteger(h.setup_min_left) ? h.setup_min_left : 0;
  if (h && h.setup_open === true) {
    lines.push(h.wifi === "none" || !ssid ? "Wi-Fi changes: open (no Wi-Fi saved)" : "Wi-Fi changes: open for " + left + (left === 1 ? " more minute" : " more minutes"));
  } else {
    lines.push("Wi-Fi changes: locked. Unplug the gateway and plug it in again to change the Wi-Fi within 10 minutes.");
  }
  if (h && typeof h.fw === "string") lines.push("Software: " + h.fw);
  return lines.join("\n");
}

/* Seals {ssid, pass} for the gateway's public key pk (base64url, from gateway.hello). opts.keyPair ({privateKey,
 * pk}) and opts.iv replace the random ones (test vectors only). Returns the box {pk_app, iv, ct}. */
export async function sealWifi(pk, ssid, pass, opts = {}) {
  const pkGw = fromB64url(pk);
  const app = opts.keyPair || (await generateKeyPair());
  const Z = await sharedSecret(app.privateKey, pkGw);
  const k = await hkdf(Z, concat(pkGw, app.pk), BOX_INFO);
  wipe(Z);
  const key = await subtle().importKey("raw", k, "AES-GCM", false, ["encrypt"]);
  wipe(k);
  const iv = opts.iv || globalThis.crypto.getRandomValues(new Uint8Array(12));
  const pt = utf8(JSON.stringify({ ssid, pass }));
  const ct = new Uint8Array(await subtle().encrypt({ name: "AES-GCM", iv, additionalData: utf8(ssid), tagLength: 128 }, key, pt));
  wipe(pt);
  return { pk_app: b64url(app.pk), iv: b64url(iv), ct: b64url(ct) };
}

const sleepMs = (ms) => new Promise((r) => setTimeout(r, ms));

/* request(op, args) for renderSettings on a client connected to the gateway (profile "gateway").
 *   opts.hello            the gateway.hello already read on this connection
 *   opts.onStatus(hello)  after a gateway.hello of a set or forget: the card refreshes its status line, which then
 *                         shows this hello without reading it again
 *   opts.sleep, opts.now  replace the timers (tests)
 *   opts.seal             replaces sealWifi (tests) */
export function gatewayRequester(client, opts = {}) {
  const sleep = opts.sleep || sleepMs;
  const now = opts.now || (() => Date.now());
  const seal = opts.seal || sealWifi;
  let last = opts.hello || null; // the last gateway.hello: its pk belongs to this connection
  let fresh = !!last; // gateway.status shows last once without reading it again

  async function hello() {
    last = await client.gatewayHello();
    return last;
  }

  async function helloAndTell() {
    const h = await hello();
    fresh = true;
    if (opts.onStatus) opts.onStatus(h);
    return h;
  }

  // After a set: gateway.hello every POLL_MS until the gateway is on ssid, a try failed, or POLL_LIMIT_MS passed.
  async function follow(ssid) {
    const end = now() + POLL_LIMIT_MS;
    for (;;) {
      await sleep(POLL_MS);
      const h = await helloAndTell();
      if (h.wifi === "connected" && h.ssid === ssid) return { message: "Connected to " + ssid + (h.ip ? " (" + h.ip + ")." : ".") };
      if (h.wifi === "connecting" && h.ssid === ssid && h.wifi_error) {
        return { message: "Saved, but the gateway cannot connect: " + WIFI_ERRORS[h.wifi_error] + ". It keeps trying; check the network and the password." };
      }
      if (now() >= end) return { message: "Saved. The gateway is still connecting to " + ssid + "." };
    }
  }

  return async function request(op, args) {
    if (op === "gateway.status") {
      if (fresh && last) {
        fresh = false;
        return { text: statusText(last) };
      }
      return { text: statusText(await hello()) };
    }
    if (op === "gateway.forget_here") return { forget: true };
    if (op === "gateway.wifi.scan") return client.gatewayRequest("gateway.wifi.scan", {});
    if (op === "gateway.wifi.forget") {
      const d = await client.gatewayRequest("gateway.wifi.forget", {});
      await helloAndTell();
      return d;
    }
    if (op === "gateway.wifi.set") {
      const ssid = args && typeof args.ssid === "string" ? args.ssid : "";
      const pass = args && typeof args.password === "string" ? args.password : "";
      const h = last && typeof last.pk === "string" ? last : await hello();
      if (typeof h.pk !== "string") throw Object.assign(new Error("The gateway cannot take a Wi-Fi password. Update the gateway."), { code: "unsupported", source: "gateway" });
      const box = await seal(h.pk, ssid, pass);
      await client.gatewayRequest("gateway.wifi.set", { ssid, box });
      return follow(ssid);
    }
    throw Object.assign(new Error("Unknown op " + op), { code: "bad_request" });
  };
}
