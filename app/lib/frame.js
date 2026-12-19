// GATT framing: splits a message into packets and reassembles them.
//
// Packet: [header][payload]. Header bit7 FIRST, bit6 LAST, bits0-5 fragment index mod 64.
// The FIRST packet carries a 2-byte big-endian total message length right after the header.
// Packet size = ATT_MTU - 3; payload per packet = packet size - 1 (and - 2 more on the first packet).

export const FIRST = 0x80;
export const LAST = 0x40;
export const INDEX_MASK = 0x3f;
export const MAX_MESSAGE = 4096;
export const DEFAULT_PACKET = 20; // ATT_MTU 23 - 3: always safe, Web Bluetooth does not expose the MTU
export const MAX_PACKET = 512; // largest ATT attribute value

// Packet size for the ATT MTU the light reports in hello.mtu; falls back to the safe default.
export function packetSizeForMtu(mtu) {
  if (!Number.isInteger(mtu) || mtu - 3 < DEFAULT_PACKET) return DEFAULT_PACKET;
  return Math.min(mtu - 3, MAX_PACKET);
}

export function fragment(msg, packetSize = DEFAULT_PACKET) {
  if (!(msg instanceof Uint8Array) || msg.length < 1 || msg.length > MAX_MESSAGE) {
    throw new RangeError("message must be 1.." + MAX_MESSAGE + " bytes");
  }
  if (!Number.isInteger(packetSize) || packetSize < 4 || packetSize > MAX_PACKET) {
    throw new RangeError("invalid packet size");
  }
  const packets = [];
  let off = 0;
  let index = 0;
  while (off < msg.length) {
    const first = index === 0;
    const room = packetSize - 1 - (first ? 2 : 0);
    const take = Math.min(room, msg.length - off);
    const last = off + take === msg.length;
    const head = (first ? FIRST : 0) | (last ? LAST : 0) | (index & INDEX_MASK);
    const p = new Uint8Array(1 + (first ? 2 : 0) + take);
    p[0] = head;
    if (first) {
      p[1] = msg.length >> 8;
      p[2] = msg.length & 0xff;
    }
    p.set(msg.subarray(off, off + take), first ? 3 : 1);
    packets.push(p);
    off += take;
    index++;
  }
  return packets;
}

// Rebuilds messages from packets. Any error drops the whole message in progress:
// bad index, continuation without FIRST, length 0 or over 4096, overrun, LAST too early,
// or the total reached without LAST. A FIRST packet while a message is in progress
// drops the old message and starts the new one.
export class Reassembler {
  constructor(onDrop) {
    this.onDrop = onDrop || null;
    this.reset();
  }

  reset() {
    this.buf = null;
    this.total = 0;
    this.got = 0;
    this.next = 0;
  }

  drop(reason) {
    this.reset();
    if (this.onDrop) this.onDrop(reason);
    return null;
  }

  // Returns the complete message, or null if more packets are needed or the message was dropped.
  push(packet) {
    if (!(packet instanceof Uint8Array) || packet.length < 1) return this.drop("empty packet");
    const head = packet[0];
    const first = (head & FIRST) !== 0;
    const last = (head & LAST) !== 0;
    const index = head & INDEX_MASK;
    let payload;
    if (first) {
      if (this.buf) this.drop("new message before the last one ended");
      if (packet.length < 3) return this.drop("first packet too short");
      if (index !== 0) return this.drop("first packet index not 0");
      const total = (packet[1] << 8) | packet[2];
      if (total < 1 || total > MAX_MESSAGE) return this.drop("bad total length");
      this.buf = new Uint8Array(total);
      this.total = total;
      this.got = 0;
      this.next = 0;
      payload = packet.subarray(3);
    } else {
      if (!this.buf) return this.drop("continuation without first packet");
      if (index !== this.next) return this.drop("bad fragment index");
      payload = packet.subarray(1);
    }
    if (this.got + payload.length > this.total) return this.drop("message longer than announced");
    this.buf.set(payload, this.got);
    this.got += payload.length;
    this.next = (this.next + 1) & INDEX_MASK;
    if (last) {
      if (this.got !== this.total) return this.drop("LAST too early");
      const msg = this.buf;
      this.reset();
      return msg;
    }
    if (this.got === this.total) return this.drop("LAST missing");
    return null;
  }
}
