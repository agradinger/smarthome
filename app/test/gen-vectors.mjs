// Generates app/test/vectors/pair-v1.json from fixed inputs.
// Deliberately independent of app/lib: it uses node:crypto only, so the tests cross-check
// the Web Crypto implementation against a second one.
//
//   node app/test/gen-vectors.mjs           print the vectors
//   node app/test/gen-vectors.mjs --write   (re)write the vector file
//
// Not a *.test.mjs file, so `node --test "app/test/*.test.mjs"` does not run it.

import { createCipheriv, createECDH, createHash, createHmac, hkdfSync } from "node:crypto";
import { writeFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

const H = (s) => Buffer.from(s, "hex");
const A = (s) => Buffer.from(s, "ascii");
const sha = (...p) => createHash("sha256").update(Buffer.concat(p)).digest();
const mac = (k, ...p) => createHmac("sha256", k).update(Buffer.concat(p)).digest();
const hk = (ikm, salt, info) => Buffer.from(hkdfSync("sha256", ikm, salt, A(info), 32));
const b64u = (b) => b.toString("base64url");

// ---- fixed inputs
const IN = {
  d_p: "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721", // phone ephemeral scalar
  d_d: "7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534", // light ephemeral scalar
  n_p: "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf",
  n_d: "b0b1b2b3b4b5b6b7b8b9babbbcbdbebf",
  dev_id: "3c84279a1f60",
  phone_id: "0011223344556677",
  role: "admin",
};
const SESSION_IN = { n_p: "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", n_d: "d0d1d2d3d4d5d6d7d8d9dadbdcdddedf" };
const SEALED_IN = [
  { dir: "p2d", key: "k_p2d", ctr: 1, plaintext: '{"id":7,"op":"state.get","args":{}}', packet_size: 20 },
  { dir: "d2p", key: "k_d2p", ctr: 1, plaintext: '{"ev":"state","values":{"on":true,"brightness":128}}', packet_size: 20 },
];

// ---- pairing
const ecP = createECDH("prime256v1");
ecP.setPrivateKey(H(IN.d_p));
const ecD = createECDH("prime256v1");
ecD.setPrivateKey(H(IN.d_d));
const pk_p = ecP.getPublicKey(); // uncompressed, 65 bytes
const pk_d = ecD.getPublicKey();
const n_p = H(IN.n_p);
const n_d = H(IN.n_d);
const devId = A(IN.dev_id);

const c = sha(A("OLP1 commit"), pk_d, pk_p, n_d);
const sas = sha(A("OLP1 sas"), pk_p, pk_d, n_p, n_d);
const u64 = sas.readBigUInt64BE(0);
const v = Number(u64 % 1225n);
const sasA = Math.floor(v / 35);
const sasB = v % 35;
const Z = ecP.computeSecret(pk_d);
if (!Z.equals(ecD.computeSecret(pk_p))) throw new Error("ECDH sides differ");
const T = sha(A("OLP1 transcript"), Buffer.of(devId.length), devId, pk_p, pk_d, c, n_p, n_d);
const K_phone = hk(Z, T, "OLP1 phone key");
const k_cp = hk(Z, T, "OLP1 confirm phone");
const k_cl = hk(Z, T, "OLP1 confirm light");
const mac_p = mac(k_cp, A("phone"), T);
const roleByte = IN.role === "admin" ? 1 : 2;
const mac_l = mac(k_cl, A("light"), T, H(IN.phone_id), Buffer.of(roleByte));

// ---- session
const salt = Buffer.concat([H(SESSION_IN.n_p), H(SESSION_IN.n_d)]);
const k_p2d = hk(K_phone, salt, "OLP1 p2d");
const k_d2p = hk(K_phone, salt, "OLP1 d2p");
const KEYS = { k_p2d, k_d2p };

// ---- sealed frames and their GATT packets
function fragment(msg, size) {
  const out = [];
  for (let off = 0, i = 0; off < msg.length; i++) {
    const first = i === 0;
    const take = Math.min(size - 1 - (first ? 2 : 0), msg.length - off);
    const last = off + take === msg.length;
    const head = Buffer.of((first ? 0x80 : 0) | (last ? 0x40 : 0) | (i & 0x3f));
    const len = first ? Buffer.of(msg.length >> 8, msg.length & 0xff) : Buffer.alloc(0);
    out.push(Buffer.concat([head, len, msg.subarray(off, off + take)]));
    off += take;
  }
  return out;
}

const sealed = SEALED_IN.map((s) => {
  const ctr = Buffer.alloc(8);
  ctr.writeBigUInt64BE(BigInt(s.ctr));
  const aad = Buffer.concat([Buffer.of(0x02), ctr]);
  const nonce = Buffer.concat([Buffer.alloc(4), ctr]);
  const ci = createCipheriv("aes-256-gcm", KEYS[s.key], nonce);
  ci.setAAD(aad);
  const ct = Buffer.concat([ci.update(A(s.plaintext)), ci.final()]);
  const message = Buffer.concat([aad, ct, ci.getAuthTag()]);
  return {
    ...s,
    nonce: nonce.toString("hex"),
    aad: aad.toString("hex"),
    message: message.toString("hex"),
    packets: fragment(message, s.packet_size).map((p) => p.toString("hex")),
  };
});

const vectors = {
  name: "OLP1 pairing and session test vectors",
  version: 1,
  generator: "app/test/gen-vectors.mjs (node:crypto, independent of app/lib)",
  encoding: "all byte strings are lowercase hex unless the key ends in _b64url; labels are ASCII without terminator",
  fixed: [
    "inputs.d_p", "inputs.d_d", "inputs.n_p", "inputs.n_d", "inputs.dev_id", "inputs.phone_id", "inputs.role",
    "session.n_p", "session.n_d", "sealed[].ctr", "sealed[].plaintext", "sealed[].packet_size",
  ],
  inputs: { ...IN, role_byte: roleByte, d_note: "d_p and d_d are raw 32-byte big-endian P-256 private scalars (psa_import_key format)" },
  pairing: {
    pk_p: pk_p.toString("hex"),
    pk_d: pk_d.toString("hex"),
    c: c.toString("hex"),
    sas_digest: sas.toString("hex"),
    sas_u64: u64.toString(),
    sas_v: v,
    A: sasA,
    B: sasB,
    Z: Z.toString("hex"),
    T: T.toString("hex"),
    K_phone: K_phone.toString("hex"),
    k_cp: k_cp.toString("hex"),
    k_cl: k_cl.toString("hex"),
    mac_p: mac_p.toString("hex"),
    mac_l: mac_l.toString("hex"),
  },
  wire_b64url: { pk_p: b64u(pk_p), pk_d: b64u(pk_d), c: b64u(c), n_p: b64u(n_p), n_d: b64u(n_d), mac_p: b64u(mac_p), mac_l: b64u(mac_l) },
  session: { ...SESSION_IN, salt: salt.toString("hex"), k_p2d: k_p2d.toString("hex"), k_d2p: k_d2p.toString("hex") },
  sealed,
  nist_ecdh_p256: {
    note: "NIST CAVS ECDH P-256 known answer: Z = ECDH(d_iut, Q_cavs)",
    d_iut: "7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534",
    q_cavs: "04700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac",
    z: "46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b",
  },
};

const nist = createECDH("prime256v1");
nist.setPrivateKey(H(vectors.nist_ecdh_p256.d_iut));
if (nist.computeSecret(H(vectors.nist_ecdh_p256.q_cavs)).toString("hex") !== vectors.nist_ecdh_p256.z) {
  throw new Error("NIST known answer failed");
}

const text = JSON.stringify(vectors, null, 2) + "\n";
if (process.argv.includes("--write")) {
  const out = fileURLToPath(new URL("./vectors/pair-v1.json", import.meta.url));
  writeFileSync(out, text);
  console.log("wrote " + out);
} else {
  process.stdout.write(text);
}
