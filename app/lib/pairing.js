// OLP1 pairing: commitment, SAS, transcript and key derivation with Web Crypto.
// The phone is the initiator; both sides use a fresh P-256 key per run.

import { b64url, concat, equal, field, fromHex, hex, randomBytes, utf8, wipe } from "./bytes.js";
import { sasFromDigest } from "./patterns.js";

const subtle = () => globalThis.crypto.subtle;
const EC = { name: "ECDH", namedCurve: "P-256" };

export const L_COMMIT = "OLP1 commit";
export const L_SAS = "OLP1 sas";
export const L_TRANSCRIPT = "OLP1 transcript";
export const L_PHONE_KEY = "OLP1 phone key";
export const L_CONFIRM_PHONE = "OLP1 confirm phone";
export const L_CONFIRM_LIGHT = "OLP1 confirm light";
export const ROLE_BYTE = { admin: 0x01, user: 0x02 };
export const PAIR_TIMEOUT_MS = 120000;
export const NONCE_LEN = 16;
export const PHONE_ID_LEN = 8;

export async function sha256(...parts) {
  return new Uint8Array(await subtle().digest("SHA-256", concat(...parts)));
}

export async function hmac(key, ...parts) {
  const k = await subtle().importKey("raw", key, { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  return new Uint8Array(await subtle().sign("HMAC", k, concat(...parts)));
}

// HKDF-SHA256 with a raw IKM; returns 32 bytes.
export async function hkdf(ikm, salt, info) {
  const k = await subtle().importKey("raw", ikm, "HKDF", false, ["deriveBits"]);
  return hkdfKey(k, salt, info);
}

// HKDF-SHA256 from an HKDF CryptoKey (e.g. the stored non-extractable K_phone); returns 32 bytes.
export async function hkdfKey(key, salt, info) {
  const bits = await subtle().deriveBits({ name: "HKDF", hash: "SHA-256", salt, info: utf8(info) }, key, 256);
  return new Uint8Array(bits);
}

// Fresh ephemeral key pair; pk is the 65-byte uncompressed SEC1 point.
export async function generateKeyPair() {
  const kp = await subtle().generateKey(EC, false, ["deriveBits"]);
  const pk = new Uint8Array(await subtle().exportKey("raw", kp.publicKey));
  return { privateKey: kp.privateKey, pk };
}

export function checkPublicKey(pk) {
  if (!(pk instanceof Uint8Array) || pk.length !== 65 || pk[0] !== 0x04) {
    throw new TypeError("public key must be a 65-byte uncompressed point");
  }
}

// Z = ECDH shared x-coordinate (32 bytes). Rejects points that are not on the curve.
export async function sharedSecret(privateKey, peerPk) {
  checkPublicKey(peerPk);
  const pub = await subtle().importKey("raw", peerPk, EC, false, []);
  return new Uint8Array(await subtle().deriveBits({ name: "ECDH", public: pub }, privateKey, 256));
}

export const commitment = (pkD, pkP, nD) => sha256(utf8(L_COMMIT), pkD, pkP, nD);

export const sasDigest = (pkP, pkD, nP, nD) => sha256(utf8(L_SAS), pkP, pkD, nP, nD);

export function transcript(devId, pkP, pkD, c, nP, nD) {
  const id = utf8(devId);
  if (id.length < 1 || id.length > 255) throw new RangeError("dev_id must be 1..255 bytes");
  return sha256(utf8(L_TRANSCRIPT), Uint8Array.of(id.length), id, pkP, pkD, c, nP, nD);
}

export async function deriveKeys(Z, T) {
  return {
    K_phone: await hkdf(Z, T, L_PHONE_KEY),
    k_cp: await hkdf(Z, T, L_CONFIRM_PHONE),
    k_cl: await hkdf(Z, T, L_CONFIRM_LIGHT),
  };
}

export const macPhone = (kCp, T) => hmac(kCp, utf8("phone"), T);

export async function macLight(kCl, T, phoneId, role) {
  const rb = ROLE_BYTE[role];
  if (!rb) throw new RangeError("unknown role");
  return hmac(kCl, utf8("light"), T, phoneId, Uint8Array.of(rb));
}

// K_phone as a non-extractable HKDF key, ready for IndexedDB. Wipes the raw bytes.
export async function importPhoneKey(raw) {
  const k = await subtle().importKey("raw", raw, "HKDF", false, ["deriveBits"]);
  wipe(raw);
  return k;
}

// phone_id is 8 bytes; the app writes it as 16 lowercase hex chars. Accepts hex or base64url.
export function parsePhoneId(v) {
  if (typeof v === "string" && /^[0-9a-fA-F]{16}$/.test(v)) return fromHex(v);
  return field({ phone_id: v }, "phone_id", PHONE_ID_LEN);
}

export class PairingError extends Error {
  constructor(code, message) {
    super(message);
    this.code = code;
  }
}

// One pairing run against a client that offers request(op, args) for plain requests.
//   const run = new PairingRun(client, devId); const { a, b } = await run.start();
//   ... show the picture ... await run.confirm() or await run.cancel()
// start() and confirm() reject with PairingError ("mismatch", "timeout", "aborted", "bad_mac", ...)
// or with the light's error.
export class PairingRun {
  constructor(client, devId, opts = {}) {
    this.client = client;
    this.devId = devId;
    this.timeoutMs = opts.timeoutMs || PAIR_TIMEOUT_MS;
    this.keygen = opts.keygen || generateKeyPair;
    this.nonce = opts.nonce || (() => randomBytes(NONCE_LEN));
    this.state = "new";
    this.timer = null;
    this.keys = null;
    this.T = null;
  }

  async start() {
    if (this.state !== "new") throw new PairingError("state", "pairing run already used");
    this.state = "running";
    this.timer = setTimeout(() => this.abort("timeout"), this.timeoutMs);
    try {
      const { privateKey, pk: pkP } = await this.keygen();
      const r1 = await this.client.request("pair.start", { pk_p: b64url(pkP) });
      this.alive();
      const pkD = field(r1, "pk_d", 65);
      const c = field(r1, "c", 32);
      checkPublicKey(pkD);
      const nP = this.nonce();
      const r2 = await this.client.request("pair.nonce", { n_p: b64url(nP) });
      this.alive();
      const nD = field(r2, "n_d", NONCE_LEN);
      if (!equal(await commitment(pkD, pkP, nD), c)) {
        throw new PairingError("mismatch", "The light's commitment does not match. Pairing aborted.");
      }
      const sas = sasFromDigest(await sasDigest(pkP, pkD, nP, nD));
      const Z = await sharedSecret(privateKey, pkD);
      this.T = await transcript(this.devId, pkP, pkD, c, nP, nD);
      this.keys = await deriveKeys(Z, this.T);
      wipe(Z);
      this.alive();
      this.state = "compare";
      return sas;
    } catch (e) {
      await this.fail();
      throw e;
    }
  }

  // The user saw the same picture: send mac_p, verify mac_l. Returns {phoneId (hex), role, key}.
  async confirm() {
    if (this.state !== "compare") throw new PairingError(this.state === "aborted" ? this.reason : "state", "pairing is not waiting for a confirmation");
    this.state = "confirming";
    try {
      const macP = await macPhone(this.keys.k_cp, this.T);
      const r = await this.client.request("pair.confirm", { mac_p: b64url(macP) });
      this.alive();
      const phoneId = parsePhoneId(r && r.phone_id);
      const role = r && r.role;
      if (!ROLE_BYTE[role]) throw new TypeError("field role: expected admin or user");
      const macL = field(r, "mac_l", 32);
      if (!equal(await macLight(this.keys.k_cl, this.T, phoneId, role), macL)) {
        throw new PairingError("bad_mac", "The light could not prove the pairing. Pairing aborted.");
      }
      const key = await importPhoneKey(this.keys.K_phone);
      this.finish("done");
      return { phoneId: hex(phoneId), role, key };
    } catch (e) {
      await this.fail();
      throw e;
    }
  }

  // "Does not match" or leaving the screen.
  async cancel() {
    if (this.state === "done" || this.state === "aborted") return;
    this.abort("cancelled");
    await this.sendCancel();
  }

  alive() {
    if (this.state === "aborted") throw new PairingError(this.reason, "Pairing aborted (" + this.reason + ").");
  }

  abort(reason) {
    if (this.state === "done" || this.state === "aborted") return;
    this.reason = reason;
    this.finish("aborted");
    if (reason === "timeout") this.sendCancel();
  }

  async fail() {
    const wasAborted = this.state === "aborted";
    if (!wasAborted) this.abort("failed");
    if (!wasAborted) await this.sendCancel();
  }

  async sendCancel() {
    try {
      await this.client.request("pair.cancel", {});
    } catch (e) {
      /* the light drops the run on its own (timeout or disconnect) */
    }
  }

  finish(state) {
    this.state = state;
    clearTimeout(this.timer);
    this.timer = null;
    if (this.keys) {
      wipe(this.keys.k_cp);
      wipe(this.keys.k_cl);
      wipe(this.keys.K_phone);
      this.keys = null;
    }
  }
}
