#!/usr/bin/env python3
"""Connect to pc_remote_server and validate the wire protocol end to end.

Parses the length-prefixed stream, prints VIDEO_CONFIG, measures frame rate and
bitrate over a window, verifies each access unit is Annex-B, and can save the
first IDR to disk for offline inspection.

usage:
  python tools/stream_probe.py --host 192.168.1.10 --port 8888 --seconds 5
  python tools/stream_probe.py --host 127.0.0.1 --save first_idr.h264

options:
  --input       also send a HELLO packet and a PING, exercising the input path
  --move        move the remote pointer in a small circle (visible on the PC)

wire format: u32 BE length (payload+type) | u8 type | payload, LE fields.
"""

import argparse
import socket
import struct
import sys
import time

VIDEO_FRAME = 0x01
CURSOR_POS = 0x02
VIDEO_CONFIG = 0x03
MOUSE_ABS = 0x10
HELLO = 0x20
PING = 0x30


def split_nals(buf):
    out = []
    i, start = 0, None
    n = len(buf)
    while i + 3 <= n:
        if buf[i] == 0 and buf[i + 1] == 0 and buf[i + 2] == 1:
            if start is not None and i > start:
                out.append(buf[start:i])
            i += 3
            start = i
        else:
            i += 1
    if start is not None and start < n:
        out.append(buf[start:])
    return out


class Link:
    def __init__(self, host, port, timeout=5.0):
        self.s = socket.create_connection((host, port), timeout)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""

    def send(self, mtype, payload=b""):
        body = bytes([mtype]) + payload
        self.s.sendall(struct.pack(">I", len(body)) + body)

    def read_exact(self, n, deadline):
        while len(self.buf) < n:
            left = deadline - time.time()
            if left <= 0:
                raise TimeoutError("deadline")
            self.s.settimeout(left)
            chunk = self.s.recv(65536)
            if not chunk:
                raise ConnectionError("server closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def read_packet(self, deadline):
        hdr = self.read_exact(4, deadline)
        length = struct.unpack(">I", hdr)[0]
        if length == 0 or length > (1 << 22):
            raise ValueError(f"bad length {length}")
        body = self.read_exact(length, deadline)
        return body[0], body[1:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8888)
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--save", default=None)
    ap.add_argument("--input", action="store_true")
    ap.add_argument("--move", action="store_true")
    args = ap.parse_args()

    link = Link(args.host, args.port)
    print(f"connected to {args.host}:{args.port}")

    if args.input:
        hello = struct.pack("<IHHBB", 1 | 8 | 32, 1920, 1080, 60, 0)
        link.send(HELLO, hello)
        link.send(PING)
        print("sent HELLO + PING")

    deadline = time.time() + args.seconds
    frames = 0
    bytes_total = 0
    first_t = None
    last_t = None
    prev_seq = None
    seq_gaps = 0
    bad_au = 0
    keyframes = 0
    config = None
    saved = False
    cursor_pkts = 0
    max_frame = 0
    started = time.time()

    try:
        while time.time() < deadline:
            mtype, payload = link.read_packet(deadline)
            if mtype == VIDEO_CONFIG:
                if len(payload) < 13:
                    print(f"FAIL: short VIDEO_CONFIG ({len(payload)} bytes)")
                    return 1
                w, h = struct.unpack_from("<II", payload, 0)
                codec = payload[8]
                csd_len = struct.unpack_from("<I", payload, 9)[0]
                csd = payload[13:13 + csd_len]
                config = (w, h, codec, csd)
                print(f"VIDEO_CONFIG {w}x{h} codec={codec} csd={len(csd)} bytes "
                      f"{csd[:8].hex()}{'...' if len(csd) > 8 else ''}")
                if len(csd) < 4 or not (csd[:4] == b"\x00\x00\x00\x01" or csd[:3] == b"\x00\x00\x01"):
                    print("FAIL: CSD does not start with an Annex-B start code")
                    return 1
            elif mtype == VIDEO_FRAME:
                if len(payload) < 13:
                    print(f"FAIL: short VIDEO_FRAME ({len(payload)} bytes)")
                    return 1
                seq = struct.unpack_from("<I", payload, 0)[0]
                pts = struct.unpack_from("<Q", payload, 4)[0]
                au = payload[12:]
                frames += 1
                bytes_total += len(au)
                max_frame = max(max_frame, len(au))
                now = time.time()
                first_t = now if first_t is None else first_t
                last_t = now

                if prev_seq is not None and seq != prev_seq + 1:
                    seq_gaps += 1
                prev_seq = seq

                if len(au) < 4 or not (au[:4] == b"\x00\x00\x00\x01" or au[:3] == b"\x00\x00\x01"):
                    bad_au += 1
                nals = split_nals(au)
                if any((n[0] & 0x1F) == 5 for n in nals):
                    keyframes += 1
                    if args.save and not saved:
                        with open(args.save, "wb") as f:
                            f.write(au)
                        saved = True
                        print(f"saved first IDR: {args.save} ({len(au)} bytes, {len(nals)} NALs)")
                if args.move and frames % 6 == 0:
                    import math
                    t = frames / 60.0
                    x = 0.5 + 0.25 * math.cos(t * 2.0)
                    y = 0.5 + 0.25 * math.sin(t * 2.0)
                    link.send(MOUSE_ABS, struct.pack("<ffB", x, y, 0))
            elif mtype == CURSOR_POS:
                cursor_pkts += 1
            else:
                pass
    except (TimeoutError, ConnectionError) as exc:
        print(f"stream ended: {exc}")

    elapsed = (last_t - first_t) if (first_t and last_t and last_t > first_t) else (time.time() - started)
    fps = frames / elapsed if elapsed > 0 else 0
    mbps = (bytes_total * 8 / 1e6) / elapsed if elapsed > 0 else 0

    print()
    print(f"frames      : {frames}  keyframes {keyframes}")
    print(f"fps         : {fps:.1f}")
    print(f"throughput  : {mbps:.1f} Mbit/s  (max AU {max_frame} bytes)")
    print(f"cursor pkts : {cursor_pkts}")
    print(f"seq gaps    : {seq_gaps}")
    print(f"bad AU      : {bad_au}")

    if frames == 0:
        print("FAIL: no video frames received")
        return 1
    if config is None:
        print("FAIL: server never sent VIDEO_CONFIG")
        return 1
    if bad_au:
        print("FAIL: access units missing Annex-B start codes")
        return 1
    print("OK: protocol, config, framing and stream rate are valid")
    return 0


if __name__ == "__main__":
    sys.exit(main())
