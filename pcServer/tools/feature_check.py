#!/usr/bin/env python3
"""
Round trip against a running server, over the link protocol.

  u32 BE length | u8 type | payload

server -> client
  0x01 STREAM_INFO   u8 codec | u16 w | u16 h
  0x04 DEVICE_STATUS u8 sub (0x07 cursor, 0x0B monitors)
  0x05 VIDEO_FRAME   the access unit
  0x24 RESPONSE      u8 sub

client -> server
  0x20 SESSION  the 50 byte report
  0x21 INPUT    u8 kind | data
  0x22 CONTROL  u8 sub | data
  0x23 REQUEST  u8 sub | data

Run:  python pcServer/tools/feature_check.py [--host 127.0.0.1] [--port 8888]
"""
import argparse
import socket
import struct
import subprocess
import sys
import time

STREAM_INFO = 0x01
AUDIO_STATUS = 0x02
DEVICE_STATUS = 0x04
VIDEO_FRAME = 0x05
AUDIO_FRAME = 0x07
SESSION = 0x20
INPUT = 0x21
CONTROL = 0x22
REQUEST = 0x23
RESPONSE = 0x24
AUTH = 0x25

DS_CURSOR_POS = 0x07
DS_MONITORS = 0x0B
AS_SPEAKER_FORMAT = 0x00

IN_TOUCHPAD = 1
IN_CURSOR = 2
IN_KEY = 3
IN_MOUSE_ABS = 4
IN_MOUSE_REL = 5
IN_SCROLL = 6
IN_CLIPBOARD = 7
IN_GAMEPAD = 8

CTL_KEYFRAME_REQUEST = 1
CTL_CODEC_SWITCH = 2
CTL_MONITOR_SWITCH = 3
CTL_VOLUME = 4
CTL_MEDIA_KEY = 5
CTL_POWER = 6

REQ_LIST_DIR = 1
REQ_GET_FILE = 2
REQ_PUT_FILE = 3
REQ_TASK_LIST = 4
REQ_TASK_END = 5

RSP_DIR_LIST = 1
RSP_FILE_DATA = 2
RSP_PUT_ACK = 3
RSP_TASK_DATA = 4
RSP_TASK_END = 5

failures = []


def check(name, ok, detail=""):
    print(f"[{'ok  ' if ok else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""))
    if not ok:
        failures.append(name)


def pack(msg_type, payload=b""):
    body = bytes([msg_type]) + payload
    return struct.pack(">I", len(body)) + body


def pack_sub(msg_type, sub, payload=b""):
    return pack(msg_type, bytes([sub]) + payload)


def read_exactly(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("closed")
        buf += chunk
    return buf


def read_msg(sock):
    (length,) = struct.unpack(">I", read_exactly(sock, 4))
    body = read_exactly(sock, length)
    return body[0], body[1:]


def session_report(req_w=1920, req_h=1080, cursor_cap=16):
    b = bytearray(50)
    b[2] = 4                      # screen diagonal
    b[3] = 0                      # adjust screen
    struct.pack_into(">I", b, 4, req_w)
    struct.pack_into(">I", b, 8, req_h)
    b[13] = 1                     # show cursor
    b[15] = 1
    b[17] = 1
    b[19] = 60                    # fps
    b[20] = 2
    struct.pack_into(">I", b, 21, 0)
    struct.pack_into(">I", b, 25, 4096)
    struct.pack_into(">I", b, 29, 0)
    struct.pack_into(">I", b, 33, 4096)
    b[37] = cursor_cap
    b[39] = 1
    struct.pack_into(">I", b, 40, req_w)
    struct.pack_into(">I", b, 44, req_h)
    b[49] = 0
    return bytes(b)


def parse_task_data(p):
    count = struct.unpack_from(">I", p, 0)[0]
    off = 4
    tasks = []
    for _ in range(count):
        pid = struct.unpack_from(">I", p, off)[0]; off += 4
        nlen = p[off]; off += 1
        name = p[off:off + nlen].decode("utf-8", "replace"); off += nlen
        cpu = struct.unpack_from(">I", p, off)[0]; off += 4
        mem = struct.unpack_from(">Q", p, off)[0]; off += 8
        plen = p[off]; off += 1
        path = p[off:off + plen].decode("utf-8", "replace"); off += plen
        responsive = p[off] != 0; off += 1
        tasks.append((pid, name, cpu, mem, path, responsive))
    return tasks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8888)
    ap.add_argument("--victim", default="")
    ap.add_argument("--token", default="")
    args = ap.parse_args()

    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(6.0)
    s.connect((args.host, args.port))

    # ---- session ----
    if args.token:
        s.sendall(pack(AUTH, args.token.encode("utf-8")))
        # read auth result
        t, p = read_msg(s)
        check("auth result", t == AUTH and len(p) >= 1 and p[0] == 0, f"type=0x{t:02x} result={p[0] if p else None}")
    s.sendall(pack(SESSION, session_report()))

    info = None
    video = None
    cursor = None
    monitors = None
    deadline = time.time() + 6
    while time.time() < deadline:
        try:
            t, p = read_msg(s)
        except Exception:
            break
        if t == STREAM_INFO and info is None:
            codec, w, h = struct.unpack_from(">BHH", p, 0)
            info = (codec, w, h)
        elif t == VIDEO_FRAME and video is None:
            video = p
        elif t == DEVICE_STATUS and len(p) >= 1:
            sub = p[0]
            if sub == DS_CURSOR_POS and len(p) >= 13:
                x, y = struct.unpack_from(">ff", p, 1)
                flags = struct.unpack_from(">I", p, 9)[0]
                cursor = (x, y, flags)
            elif sub == DS_MONITORS and len(p) >= 5:
                count = struct.unpack_from(">I", p, 1)[0]
                monitors = count
        if info and video and cursor and monitors is not None:
            break

    check("stream info", info is not None, f"codec={info[0]} {info[1]}x{info[2]}" if info else "")
    check("video frame", video is not None, f"{len(video)} bytes" if video else "")
    check("cursor", cursor is not None, f"{cursor}" if cursor else "")
    check("monitors", monitors is not None, f"{monitors} outputs" if monitors is not None else "")

    # ---- input: a touchpad move and a key press ----
    ptr = struct.pack(">IIff", 3, 0x00020006, 0.25, 0.75)
    s.sendall(pack_sub(INPUT, IN_TOUCHPAD, bytes([1]) + ptr))
    s.sendall(pack_sub(INPUT, IN_KEY, struct.pack(">IB", 0x41, 1)))
    s.sendall(pack_sub(INPUT, IN_KEY, struct.pack(">IB", 0x41, 0)))
    check("input sent", True, "touchpad move + key down/up")

    # ---- gamepad report ----
    report = bytearray(15)
    report[0] = 0x30
    report[3] = 0x01          # A pressed
    s.sendall(pack_sub(INPUT, IN_GAMEPAD, bytes(report)))
    check("gamepad report sent", True, "A pressed")

    # ---- keyframe request ----
    s.sendall(pack_sub(CONTROL, CTL_KEYFRAME_REQUEST))
    check("keyframe request sent", True)

    # ---- task table ----
    s.sendall(pack_sub(REQUEST, REQ_TASK_LIST))
    tasks = []
    deadline = time.time() + 6
    while time.time() < deadline:
        t, p = read_msg(s)
        if t == RESPONSE and p and p[0] == RSP_TASK_DATA:
            tasks = parse_task_data(p[1:])
            break
    check("task table", len(tasks) > 0, f"{len(tasks)} processes")
    if tasks:
        pid, name, cpu, mem, path, resp = tasks[0]
        check("task fields", name != "" and mem > 0,
              f"pid={pid} name={name!r} cpu={cpu}% mem={mem}")

    # ---- end task ----
    victim = None
    for tsk in tasks:
        if args.victim.lower() in tsk[1].lower():
            victim = tsk[0]
            break
    if victim is None:
        print(f"[skip] no process named {args.victim}")
    else:
        s.sendall(pack_sub(REQUEST, REQ_TASK_END, struct.pack(">I", victim)))
        deadline = time.time() + 6
        while time.time() < deadline:
            t, p = read_msg(s)
            if t == RESPONSE and p and p[0] == RSP_TASK_END:
                pid, good = struct.unpack_from(">IB", p, 1)
                check("end task", pid == victim, f"pid={victim} accepted={bool(good)}")
                break

    s.close()
    print()
    if failures:
        print(f"{len(failures)} check(s) failed: {', '.join(failures)}")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
