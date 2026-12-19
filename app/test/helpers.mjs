// Test helpers (not a test file itself).

import { readFileSync } from "node:fs";
import { fromHex } from "../lib/bytes.js";

export const vectors = JSON.parse(readFileSync(new URL("./vectors/pair-v1.json", import.meta.url), "utf8"));

// PKCS#8 prefix for a P-256 key with only the private scalar (no optional public key).
const PKCS8_P256 = "3041020100301306072a8648ce3d020106082a8648ce3d030107042730250201010420";

// Imports a raw 32-byte P-256 scalar into Web Crypto, as a keygen() replacement for PairingRun.
export async function fixedKeyPair(dHex) {
  const privateKey = await crypto.subtle.importKey("pkcs8", fromHex(PKCS8_P256 + dHex), { name: "ECDH", namedCurve: "P-256" }, true, ["deriveBits"]);
  const jwk = await crypto.subtle.exportKey("jwk", privateKey);
  const b = (s) => Buffer.from(s, "base64url");
  const pk = new Uint8Array(Buffer.concat([Buffer.of(4), b(jwk.x), b(jwk.y)]));
  return { privateKey, pk };
}
