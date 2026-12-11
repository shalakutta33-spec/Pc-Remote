#!/usr/bin/env python3
"""Send SCROLL packets to pc_remote_server and report what the host logged.

usage: python tools/scroll_test.py --host 127.0.0.1 --port 8888 --values 1,-1,2
"""
import argparse
import socket
import struct
import time

SCROLL = 0x14
HELLO = 0x20


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8888)
    ap.add_argument("--values", default="1,-1")
    ap.add_argument("--delay", type=float, default=0.4)
    args = ap.parse_args()

    s = socket.create_connection((args.host, args.port), 5)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def send(mtype, payload=b""):
        body = bytes([mtype]) + payload
        s.sendall(struct.pack(">I", len(body)) + body)

    send(HELLO, struct.pack("<IHHBB", 1 | 8 | 32, 1280, 1024, 60, 0))
    time.sleep(0.5)

    for raw in args.values.split(","):
        v = int(raw)
        send(SCROLL, struct.pack("<i", v))
        print(f"sent SCROLL delta={v}")
        time.sleep(args.delay)

    time.sleep(0.5)
    s.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
