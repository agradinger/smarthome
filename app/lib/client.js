// Request/response client over any packet transport. Knows nothing about Web Bluetooth:
// the transport only has to offer write(packet) -> Promise and call client.receivePacket(packet)
// and client.close(reason) itself (see ble.js).

import { b64url, field, hex, randomBytes } from "./bytes.js";
import { DEFAULT_PACKET, Reassembler, fragment, packetSizeForMtu } from "./frame.js";
import { KIND_PLAIN, KIND_SEALED, ProtoError, SealedChannel, decodePlain, encodePlain } from "./proto.js";
import { NONCE_LEN } from "./pairing.js";

export const REQUEST_TIMEOUT_MS = 15000;

export class LightError extends Error {
  constructor(code, message) {
    super(message || code);
    this.code = code;
  }
}

export class Client {
  constructor(transport, opts = {}) {
    this.transport = transport;
    this.timeoutMs = opts.timeoutMs || REQUEST_TIMEOUT_MS;
    this.packetSize = DEFAULT_PACKET;
    this.nextId = 1;
    this.pending = new Map(); // id -> {resolve, reject, timer, plain}
    this.channel = null;
    this.closed = null;
    this.onEvent = null; // (event object) => void; only sealed events are delivered
    this.onClose = null; // (reason) => void
    this.onWarning = null; // (text) => void; dropped or rejected messages
    this.reasm = new Reassembler((why) => this.warn("dropped message: " + why));
    this.txQueue = Promise.resolve();
    this.rxQueue = Promise.resolve();
  }

  warn(text) {
    if (this.onWarning) this.onWarning(text);
  }

  // Sends a request; sealed once a session is running (except hello). Resolves with data.
  request(op, args) {
    if (this.closed) return Promise.reject(new LightError("disconnected", this.closed));
    const id = this.nextId++;
    const sealed = this.channel !== null && op !== "hello";
    const msg = { id, op, args: args || {} };
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new LightError("timeout", "The light did not answer in time"));
      }, this.timeoutMs);
      this.pending.set(id, { resolve, reject, timer, plain: !sealed });
      // seal inside the queue: counters must go out in order
      this.txQueue = this.txQueue
        .then(async () => {
          const bytes = sealed ? await this.channel.seal(msg) : encodePlain(msg);
          for (const p of fragment(bytes, this.packetSize)) await this.transport.write(p);
        })
        .catch((e) => this.settle(id, null, new LightError("send_failed", "Sending to the light failed: " + (e && e.message))));
    });
  }

  async hello() {
    const h = await this.request("hello", {});
    if (!h || h.proto !== 1) throw new LightError("unsupported", "This light speaks an unsupported protocol version");
    this.packetSize = packetSizeForMtu(h.mtu);
    return h;
  }

  // session.start with the stored K_phone (HKDF CryptoKey). Afterwards every request is sealed.
  async startSession(phoneIdHex, kPhone, nonce) {
    const nP = nonce || randomBytes(NONCE_LEN);
    const r = await this.request("session.start", { phone_id: phoneIdHex, n_p: b64url(nP) });
    const nD = field(r, "n_d", NONCE_LEN);
    this.channel = await SealedChannel.fromSession(kPhone, nP, nD);
  }

  receivePacket(packet) {
    const msg = this.reasm.push(packet);
    if (!msg) return;
    this.rxQueue = this.rxQueue.then(() => this.handle(msg)).catch((e) => this.warn("rejected message: " + e.message));
  }

  async handle(msg) {
    let obj;
    let sealed = false;
    if (msg[0] === KIND_PLAIN) {
      obj = decodePlain(msg);
    } else if (msg[0] === KIND_SEALED) {
      if (!this.channel) throw new ProtoError("no_session", "sealed message without session");
      obj = await this.channel.open(msg);
      sealed = true;
    } else {
      throw new ProtoError("bad_message", "unknown message kind 0x" + hex(msg.subarray(0, 1)));
    }
    if (typeof obj.ev === "string") {
      if (sealed && this.onEvent) this.onEvent(obj);
      return;
    }
    if (obj.id === undefined && obj.ok === false) {
      // The light dropped a message without reading it (e.g. "busy": its queue was full), so it cannot name the
      // request. Replies do not come in request order, so no pending request can be failed here: the dropped one
      // runs into its timeout.
      const e = obj.error || {};
      this.warn("light dropped a message: " + String(e.code || "error"));
      return;
    }
    const p = this.pending.get(obj.id);
    if (!p) throw new ProtoError("bad_message", "response to unknown id " + obj.id);
    if (p.plain === sealed) throw new ProtoError("bad_message", "response sealing does not match the request");
    if (obj.ok === true) {
      this.settle(obj.id, obj.data === undefined ? null : obj.data, null);
    } else {
      const e = obj.error || {};
      this.settle(obj.id, null, new LightError(String(e.code || "error"), String(e.message || e.code || "error")));
    }
  }

  settle(id, data, err) {
    const p = this.pending.get(id);
    if (!p) return;
    this.pending.delete(id);
    clearTimeout(p.timer);
    if (err) p.reject(err);
    else p.resolve(data);
  }

  // Called by the transport on disconnect (or by the app). Rejects everything pending.
  close(reason) {
    if (this.closed) return;
    this.closed = reason || "Connection to the light lost";
    this.channel = null;
    for (const id of [...this.pending.keys()]) this.settle(id, null, new LightError("disconnected", this.closed));
    if (this.onClose) this.onClose(this.closed);
  }
}
