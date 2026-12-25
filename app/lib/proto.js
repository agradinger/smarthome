// Message layer: plain and sealed messages, session keys and counters.
//
// Plain:  [0x01][JSON]
// Sealed: [0x02][ctr u64 BE][AES-256-GCM ciphertext || tag(16)]
//         nonce = 4 zero bytes || ctr (8 bytes), AAD = the first 9 bytes, plaintext = JSON.
// Gateway: [0x10][JSON], control messages answered by a BLE gateway itself, never forwarded to the light.

import { concat, fromUtf8, readU64be, u64be, utf8, wipe } from "./bytes.js";
import { hkdfKey } from "./pairing.js";

export const KIND_PLAIN = 0x01;
export const KIND_SEALED = 0x02;
export const KIND_GATEWAY = 0x10;
export const HEADER_LEN = 9;
export const TAG_LEN = 16;
export const L_P2D = "OLP1 p2d";
export const L_D2P = "OLP1 d2p";
const CTR_MAX = 0xffffffffffffffffn;

const subtle = () => globalThis.crypto.subtle;

export class ProtoError extends Error {
  constructor(code, message) {
    super(message);
    this.code = code;
  }
}

export const encodePlain = (obj) => concat(Uint8Array.of(KIND_PLAIN), utf8(JSON.stringify(obj)));
export const encodeGateway = (obj) => concat(Uint8Array.of(KIND_GATEWAY), utf8(JSON.stringify(obj)));

// Parses a plain message; throws ProtoError on anything that is not [0x01][JSON object].
export function decodePlain(msg) {
  if (!msg || msg.length < 2 || msg[0] !== KIND_PLAIN) throw new ProtoError("bad_message", "not a plain message");
  return parseJson(msg.subarray(1));
}

// Parses a gateway control message; throws ProtoError on anything that is not [0x10][JSON object].
export function decodeGateway(msg) {
  if (!msg || msg.length < 2 || msg[0] !== KIND_GATEWAY) throw new ProtoError("bad_message", "not a gateway message");
  return parseJson(msg.subarray(1));
}

function parseJson(bytes) {
  let obj;
  try {
    obj = JSON.parse(fromUtf8(bytes));
  } catch (e) {
    throw new ProtoError("bad_message", "invalid JSON");
  }
  if (obj === null || typeof obj !== "object" || Array.isArray(obj)) throw new ProtoError("bad_message", "JSON object expected");
  return obj;
}

export function nonceFor(ctr) {
  return concat(new Uint8Array(4), u64be(ctr));
}

export function importAesKey(raw) {
  return subtle().importKey("raw", raw, { name: "AES-GCM" }, false, ["encrypt", "decrypt"]);
}

export async function sealBytes(key, ctr, plaintext) {
  const head = concat(Uint8Array.of(KIND_SEALED), u64be(ctr));
  const ct = await subtle().encrypt({ name: "AES-GCM", iv: nonceFor(ctr), additionalData: head, tagLength: 128 }, key, plaintext);
  return concat(head, new Uint8Array(ct));
}

// Returns {ctr (BigInt), plaintext}; throws ProtoError if the message is malformed or fails authentication.
export async function openBytes(key, msg) {
  if (!msg || msg.length < HEADER_LEN + TAG_LEN || msg[0] !== KIND_SEALED) throw new ProtoError("bad_message", "not a sealed message");
  const head = msg.subarray(0, HEADER_LEN);
  const ctr = readU64be(msg, 1);
  let pt;
  try {
    pt = await subtle().decrypt({ name: "AES-GCM", iv: nonceFor(ctr), additionalData: head, tagLength: 128 }, key, msg.subarray(HEADER_LEN));
  } catch (e) {
    throw new ProtoError("bad_tag", "sealed message failed authentication");
  }
  return { ctr, plaintext: new Uint8Array(pt) };
}

// k_p2d / k_d2p = HKDF-SHA256(salt = n_p || n_d, IKM = K_phone, info "OLP1 p2d" / "OLP1 d2p"); raw 32 bytes each.
export async function deriveSessionKeys(kPhone, nP, nD) {
  const salt = concat(nP, nD);
  return { p2d: await hkdfKey(kPhone, salt, L_P2D), d2p: await hkdfKey(kPhone, salt, L_D2P) };
}

// Sealing in one direction and opening in the other, with per-session counters.
// Send counter starts at 1; received counters must strictly increase (gaps are allowed).
export class SealedChannel {
  constructor(sendKey, recvKey) {
    this.sendKey = sendKey;
    this.recvKey = recvKey;
    this.sendCtr = 1n;
    this.recvLast = 0n;
  }

  static async fromSession(kPhone, nP, nD) {
    const raw = await deriveSessionKeys(kPhone, nP, nD);
    const ch = new SealedChannel(await importAesKey(raw.p2d), await importAesKey(raw.d2p));
    wipe(raw.p2d);
    wipe(raw.d2p);
    return ch;
  }

  // Call in send order: the counter is taken synchronously.
  seal(obj) {
    if (this.sendCtr > CTR_MAX) throw new ProtoError("ctr_exhausted", "counter exhausted");
    const ctr = this.sendCtr++;
    return sealBytes(this.sendKey, ctr, utf8(JSON.stringify(obj)));
  }

  // Call in receive order. Throws ProtoError on replay, bad tag or bad JSON.
  async open(msg) {
    if (msg && msg.length >= HEADER_LEN && msg[0] === KIND_SEALED && readU64be(msg, 1) <= this.recvLast) {
      throw new ProtoError("replay", "counter did not increase");
    }
    const { ctr, plaintext } = await openBytes(this.recvKey, msg);
    if (ctr <= this.recvLast) throw new ProtoError("replay", "counter did not increase");
    this.recvLast = ctr;
    return parseJson(plaintext);
  }
}
