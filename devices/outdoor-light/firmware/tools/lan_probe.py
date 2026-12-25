"""Check the light's gateway link (LAN, TCP port 4280) from a PC on the same network (standard library only).

    python tools/lan_probe.py <host> [--port 4280]

<host> is the light's IP, outdoor-light-xxxx or outdoor-light-xxxx.local. Checks (README "Gateway link (LAN)"):

  1. hello answers proto 1 and has no mtu;
  2. pair.start answers ble_only (pairing only over Bluetooth);
  3. a message length of 0 closes the connection;
  4. a third connection is not served while 2 are open (and is served once one of them closes);
  5. a link without an authenticated session closes after about 10 s.

Needs no other gateway link to be open (e.g. a real gateway in use). Sends only plain hello and pair.start, never a
key or password. Exit code 0 = all passed, 1 = a check failed, 2 = the light was not reachable.
"""
import argparse
import base64
import json
import os
import socket
import struct
import sys
import time

KIND_PLAIN = 0x01
MSG_MAX = 4096
IDLE_S = 10.0          # the light closes a link without an authenticated session after 10 s
IDLE_SLACK_S = (-1.0, 3.0)
NOT_SERVED_WAIT_S = 2.5


class Closed(Exception):
    """The light closed the connection."""


def b64url(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def connect(host, port, timeout):
    s = socket.create_connection((host, port), timeout=timeout)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return s


def send_frame(sock, payload):
    sock.sendall(struct.pack(">H", len(payload)) + payload)


def send_plain(sock, obj):
    # the app's plain message: [0x01][JSON {"id","op","args"}] (app/lib/proto.js encodePlain, client.js request)
    send_frame(sock, bytes([KIND_PLAIN]) + json.dumps(obj, separators=(",", ":")).encode("utf-8"))


def recv_exact(sock, n, timeout):
    sock.settimeout(timeout)
    buf = b""
    while len(buf) < n:
        try:
            chunk = sock.recv(n - len(buf))
        except ConnectionResetError:
            raise Closed()
        if not chunk:
            raise Closed()
        buf += chunk
    return buf


def recv_frame(sock, timeout):
    (length,) = struct.unpack(">H", recv_exact(sock, 2, timeout))
    if length == 0 or length > MSG_MAX:
        raise ValueError("invalid frame length %d from the light" % length)
    return recv_exact(sock, length, timeout)


def request(sock, req_id, op, args, timeout):
    """Plain request, answer object. Plain messages without an id (busy) are returned as well."""
    send_plain(sock, {"id": req_id, "op": op, "args": args})
    while True:
        msg = recv_frame(sock, timeout)
        if not msg or msg[0] != KIND_PLAIN:
            raise ValueError("unexpected message kind 0x%02x" % (msg[0] if msg else 0))
        obj = json.loads(msg[1:].decode("utf-8"))
        if obj.get("id") in (req_id, None):
            return obj


def closed_within(sock, timeout):
    """True if the light closes the connection within timeout seconds (nothing else may arrive)."""
    sock.settimeout(timeout)
    try:
        data = sock.recv(1)
    except ConnectionResetError:
        return True
    except socket.timeout:
        return False
    return data == b""


def close_quietly(sock):
    if sock is None:
        return
    try:
        sock.close()
    except OSError:
        pass


class Probe:
    def __init__(self, host, port, timeout):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.failed = 0

    def result(self, ok, name, detail=""):
        print("%s  %s%s" % ("PASS" if ok else "FAIL", name, (": " + detail) if detail else ""))
        if not ok:
            self.failed += 1

    def open(self):
        return connect(self.host, self.port, self.timeout)

    def check_hello_and_pair(self):
        s = self.open()
        try:
            r = request(s, 1, "hello", {}, self.timeout)
            data = r.get("data") or {}
            dev = data.get("dev") or {}
            ok = r.get("ok") is True and data.get("proto") == 1 and "mtu" not in data
            self.result(ok, "hello: proto 1, no mtu",
                        "light %r (id %s, fw %s)" % (dev.get("name"), dev.get("id"), dev.get("fw")) if ok
                        else json.dumps(r)[:200])
            # a well-formed public key (0x04 + 64 random bytes): the light must refuse before looking at it
            pk_p = b64url(b"\x04" + os.urandom(64))
            r = request(s, 2, "pair.start", {"pk_p": pk_p}, self.timeout)
            code = (r.get("error") or {}).get("code")
            self.result(r.get("ok") is False and code == "ble_only", "pair.start: ble_only",
                        "" if code == "ble_only" else json.dumps(r)[:200])
        finally:
            close_quietly(s)

    def check_len0(self):
        s = self.open()
        try:
            s.sendall(b"\x00\x00")
            self.result(closed_within(s, self.timeout), "length 0 closes the connection")
        finally:
            close_quietly(s)

    def check_third_link(self):
        a = b = c = None
        try:
            a = self.open()
            b = self.open()
            ra = request(a, 1, "hello", {}, self.timeout)
            rb = request(b, 1, "hello", {}, self.timeout)
            if ra.get("ok") is not True or rb.get("ok") is not True:
                self.result(False, "third connection: two links served first", "hello failed")
                return
            served = False
            try:
                c = self.open()  # may complete in the backlog or time out
                send_plain(c, {"id": 1, "op": "hello", "args": {}})
                recv_frame(c, NOT_SERVED_WAIT_S)
                served = True
            except (socket.timeout, TimeoutError):
                served = False
            except Closed:
                served = False
            except OSError:
                served = False
            self.result(not served, "third connection is not served while 2 are open")
            if c is None or served:
                return
            close_quietly(a)  # frees a link: the waiting connection is accepted and its hello answered
            a = None
            try:
                rc = recv_frame(c, self.timeout + 1.0)
                obj = json.loads(rc[1:].decode("utf-8"))
                self.result(obj.get("ok") is True, "third connection is served once a link closes")
            except (socket.timeout, TimeoutError, Closed, ValueError) as e:
                self.result(False, "third connection is served once a link closes", type(e).__name__)
        finally:
            for s in (a, b, c):
                close_quietly(s)

    def check_idle(self):
        time.sleep(1.0)  # let the light close the links of the last check
        start = time.monotonic()
        s = self.open()
        try:
            r = request(s, 1, "hello", {}, self.timeout)  # plain traffic does not keep a link without a session
            if r.get("ok") is not True:
                self.result(False, "idle link closes after about 10 s", "hello failed")
                return
            limit = IDLE_S + IDLE_SLACK_S[1] - (time.monotonic() - start)
            closed = closed_within(s, max(limit, 0.1))
            took = time.monotonic() - start
            ok = closed and took >= IDLE_S + IDLE_SLACK_S[0]
            self.result(ok, "idle link closes after about 10 s",
                        ("closed after %.1f s" % took) if closed else ("still open after %.1f s" % took))
        finally:
            close_quietly(s)


def main():
    ap = argparse.ArgumentParser(description="Check the light's gateway link (LAN).")
    ap.add_argument("host", help="IP, outdoor-light-xxxx or outdoor-light-xxxx.local")
    ap.add_argument("--port", type=int, default=4280)
    ap.add_argument("--timeout", type=float, default=3.0, help="seconds per answer (default 3)")
    args = ap.parse_args()

    probe = Probe(args.host, args.port, args.timeout)
    try:
        probe.open().close()
    except OSError as e:
        print("cannot connect to %s:%d: %s" % (args.host, args.port, e))
        return 2
    time.sleep(0.5)
    for check in (probe.check_hello_and_pair, probe.check_len0, probe.check_third_link, probe.check_idle):
        try:
            check()
        except (OSError, ValueError, Closed) as e:
            probe.result(False, check.__name__, "%s: %s" % (type(e).__name__, e))
        time.sleep(0.5)
    print("all passed" if probe.failed == 0 else "%d check(s) failed" % probe.failed)
    return 0 if probe.failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
