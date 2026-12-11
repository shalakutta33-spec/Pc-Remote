#!/usr/bin/env python3
"""
Host link conformance check.

Exercises the three host-link sockets against a running server:
  1. UDP 28454  connect probe   -> one byte reply, 126 means ready
  2. UDP 28451  discovery       -> identity reply for the announce packet
  3. TCP 28460  stream          -> the session start frame, framing checked

Run:  python pcServer/tools/host_link_check.py [--host 127.0.0.1]
"""
import argparse
import socket
import struct
import sys
import time

PROBE = bytes([0x12, 0x01])
ANNOUNCE = bytes([0x10, 0x04, 0, 0, 0, 0, 0, 0, 0, 0])

LINK_UDP = 28451
HANDSHAKE = 28454
LINK_TCP = 28460

failures = []


def check(name, ok, detail=""):
    mark = "ok  " if ok else "FAIL"
    print(f"[{mark}] {name}" + (f"  {detail}" if detail else ""))
    if not ok:
        failures.append(name)


def read_exactly(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("stream closed")
        buf += chunk
    return buf


def read_frame(sock):
    """u16 BE length | u8 type | payload. Returns (type, payload)."""
    head = read_exactly(sock, 2)
    (length,) = struct.unpack(">H", head)
    if length < 1:
        raise ValueError("frame length 0")
    body = read_exactly(sock, length)
    return body[0], body[1:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--timeout", type=float, default=3.0)
    args = ap.parse_args()

    # ---- 1. handshake probe ----
    try:
        ds = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ds.settimeout(args.timeout)
        ds.sendto(PROBE, (args.host, HANDSHAKE))
        data, _ = ds.recvfrom(64)
        check("udp handshake reply", len(data) == 1 and data[0] in (126, 127),
              f"reply={data.hex()}")
        ds.close()
    except Exception as e:
        check("udp handshake reply", False, f"{type(e).__name__}: {e}")

    # ---- 2. discovery ----
    try:
        ds = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        ds.settimeout(args.timeout)
        ds.sendto(ANNOUNCE, (args.host, LINK_UDP))
        data, _ = ds.recvfrom(2048)
        ok = len(data) > 12 and data[0] == 0x12 and data[1] == 0x04
        name = ""
        if ok:
            nlen = data[10]
            name = data[11:11 + nlen].decode("utf-16-le", "replace").strip("\ufeff")
        check("udp discovery reply", ok, f"{len(data)} bytes, name={name!r}")
        ds.close()
    except Exception as e:
        check("udp discovery reply", False, f"{type(e).__name__}: {e}")

    # ---- 3. stream ----
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.settimeout(args.timeout)
        s.connect((args.host, LINK_TCP))
        t, payload = read_frame(s)
        check("tcp session start frame", t == 0x01,
              f"type=0x{t:02x} payload={payload.hex()}")
        if len(payload) >= 5:
            check("session start codec index", payload[4] in (0, 1, 2),
                  f"codec={payload[4]}")
        # a video frame should follow once the pipeline is up
        s.settimeout(args.timeout)
        got = None
        try:
            for _ in range(20):
                t, payload = read_frame(s)
                if t == 0x05:
                    got = payload
                    break
        except Exception:
            pass
        check("tcp video frame", got is not None,
              (f"{len(got)} bytes" if got else "none seen"))
        s.close()
    except Exception as e:
        check("tcp session start frame", False, f"{type(e).__name__}: {e}")

    print()
    if failures:
        print(f"{len(failures)} check(s) failed: {', '.join(failures)}")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
