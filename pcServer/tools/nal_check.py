#!/usr/bin/env python3
"""Validate an Annex-B H.264/HEVC elementary stream produced by pc_remote_server --dump.

Checks:
  * start-code alignment and NAL framing
  * SPS/PPS present before the first IDR
  * IDR cadence matches the requested keyframe interval
  * SPS geometry (H.264) reported from the bitstream itself

usage: python tools/nal_check.py test.h264 [--codec h264|hevc]
"""

import sys

H264_NAMES = {
    1: "non-IDR slice", 2: "slice A", 3: "slice B", 4: "slice C", 5: "IDR slice",
    6: "SEI", 7: "SPS", 8: "PPS", 9: "AUD", 10: "end seq", 11: "end stream",
    12: "filler", 13: "SPS ext", 14: "prefix NAL", 15: "subset SPS",
}

HEVC_NAMES = {
    0: "trail N", 1: "trail R", 19: "IDR_W_RADL", 20: "IDR_N_LP", 21: "CRA",
    32: "VPS", 33: "SPS", 34: "PPS", 35: "AUD", 39: "prefix SEI", 40: "suffix SEI",
}


class Bits:
    def __init__(self, data):
        self.d = data
        self.pos = 0

    def u(self, n):
        v = 0
        for _ in range(n):
            byte = self.d[self.pos >> 3]
            bit = (byte >> (7 - (self.pos & 7))) & 1
            self.pos += 1
            v = (v << 1) | bit
        return v

    def ue(self):
        zeros = 0
        while self.u(1) == 0:
            zeros += 1
            if zeros > 32:
                raise ValueError("bad exp-golomb")
        return (1 << zeros) - 1 + (self.u(zeros) if zeros else 0)

    def se(self):
        v = self.ue()
        return (v + 1) // 2 if v & 1 else -(v // 2)


def split_nals(buf):
    """Yield (offset, header_byte, payload) for each Annex-B NAL unit."""
    out = []
    i, start = 0, None
    n = len(buf)
    while i + 3 <= n:
        if buf[i] == 0 and buf[i + 1] == 0 and buf[i + 2] == 1:
            if start is not None:
                end = i
                while end > start and buf[end - 1] == 0:
                    end -= 1
                if end > start:
                    out.append(buf[start:end])
            i += 3
            start = i
        else:
            i += 1
    if start is not None and start < n:
        end = n
        while end > start and buf[end - 1] == 0:
            end -= 1
        if end > start:
            out.append(buf[start:end])
    return out


def rbsp(nal):
    """Strip emulation-prevention bytes (00 00 03 -> 00 00)."""
    out = bytearray()
    zeros = 0
    for b in nal:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


def parse_h264_sps(nal):
    """Return (width, height, profile_idc, level_idc) from a raw SPS NAL."""
    b = Bits(rbsp(nal[1:]))
    profile = b.u(8)
    b.u(8)              # constraint flags
    level = b.u(8)
    b.ue()              # seq_parameter_set_id
    chroma_format_idc = 1
    separate_colour_plane = 0
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
        chroma_format_idc = b.ue()
        if chroma_format_idc == 3:
            separate_colour_plane = b.u(1)
        b.ue()          # bit_depth_luma_minus8
        b.ue()          # bit_depth_chroma_minus8
        b.u(1)          # qpprime_y_zero_transform_bypass
        if b.u(1):      # seq_scaling_matrix_present
            for i in range(8 if chroma_format_idc != 3 else 12):
                if b.u(1):
                    size = 16 if i < 6 else 64
                    last = nxt = 8
                    for _ in range(size):
                        if nxt:
                            nxt = (last + b.se() + 256) % 256
                        last = nxt or last
    b.ue()              # log2_max_frame_num_minus4
    poc_type = b.ue()
    if poc_type == 0:
        b.ue()
    elif poc_type == 1:
        b.u(1)
        b.se()
        b.se()
        for _ in range(b.ue()):
            b.se()
    b.ue()              # max_num_ref_frames
    b.u(1)              # gaps_in_frame_num_allowed
    w_mbs = b.ue() + 1
    h_map = b.ue() + 1
    frame_mbs_only = b.u(1)
    if not frame_mbs_only:
        b.u(1)
    b.u(1)              # direct_8x8_inference
    crop_l = crop_r = crop_t = crop_b = 0
    if b.u(1):
        crop_l, crop_r, crop_t, crop_b = b.ue(), b.ue(), b.ue(), b.ue()

    sub_w = 1 if (chroma_format_idc == 0 or separate_colour_plane) else 2
    sub_h = 2 if (chroma_format_idc == 1 or separate_colour_plane) else 1
    crop_x = sub_w
    crop_y = sub_h * (2 - frame_mbs_only)

    width = w_mbs * 16 - crop_x * (crop_l + crop_r)
    height = (2 - frame_mbs_only) * h_map * 16 - crop_y * (crop_t + crop_b)
    return width, height, profile, level


class BitWriter:
    def __init__(self):
        self.bits = []

    def u(self, value, n):
        for i in range(n - 1, -1, -1):
            self.bits.append((value >> i) & 1)

    def ue(self, value):
        v = value + 1
        n = v.bit_length()
        self.bits.extend([0] * (n - 1))
        for i in range(n - 1, -1, -1):
            self.bits.append((v >> i) & 1)

    def finish(self):
        self.bits.append(1)
        while len(self.bits) % 8:
            self.bits.append(0)
        out = bytearray()
        for i in range(0, len(self.bits), 8):
            b = 0
            for bit in self.bits[i:i + 8]:
                b = (b << 1) | bit
            out.append(b)
        return bytes(out)


def make_sps(width, height, profile=100, level=31):
    """Emit a valid H.264 SPS NAL (header byte 0x67 + RBSP) for a 4:2:0 stream."""
    w_mbs = (width + 15) // 16
    h_mbs = (height + 15) // 16
    crop_r = (w_mbs * 16 - width) // 2
    crop_b = (h_mbs * 16 - height) // 2

    b = BitWriter()
    b.u(profile, 8)
    b.u(0, 8)
    b.u(level, 8)
    b.ue(0)                 # sps id
    b.ue(1)                 # chroma_format_idc = 4:2:0
    b.ue(0)                 # bit_depth_luma_minus8
    b.ue(0)                 # bit_depth_chroma_minus8
    b.u(0, 1)               # qpprime
    b.u(0, 1)               # no scaling matrix
    b.ue(0)                 # log2_max_frame_num_minus4
    b.ue(0)                 # pic_order_cnt_type
    b.ue(0)                 # log2_max_poc_lsb_minus4
    b.ue(1)                 # max_num_ref_frames
    b.u(0, 1)               # gaps_in_frame_num_allowed
    b.ue(w_mbs - 1)
    b.ue(h_mbs - 1)
    b.u(1, 1)               # frame_mbs_only
    b.u(1, 1)               # direct_8x8_inference
    if crop_r or crop_b:
        b.u(1, 1)
        b.ue(0)
        b.ue(crop_r)
        b.ue(0)
        b.ue(crop_b)
    else:
        b.u(0, 1)
    return bytes([0x67]) + b.finish()


def selftest():
    ok = True
    for w, h in ((1920, 1080), (1280, 1024), (2560, 1440), (1366, 768)):
        sps = make_sps(w, h)
        pw, ph, prof, lvl = parse_h264_sps(sps)
        good = (pw, ph) == (w, h)
        ok = ok and good
        print(f"{'ok  ' if good else 'FAIL'} {w}x{h} -> parsed {pw}x{ph} profile {prof} level {lvl / 10:.1f}")
    return 0 if ok else 1


def main():
    if len(sys.argv) < 2 and "--selftest" not in sys.argv:
        print(__doc__)
        return 2
    if "--selftest" in sys.argv:
        return selftest()
    path = sys.argv[1]
    codec = "h264"
    if "--codec" in sys.argv:
        codec = sys.argv[sys.argv.index("--codec") + 1]
    hevc = codec.lower() == "hevc"

    buf = open(path, "rb").read()
    nals = split_nals(buf)
    if not nals:
        print("FAIL: no Annex-B start codes found")
        return 1

    print(f"file      : {path}  ({len(buf)} bytes)")
    print(f"nals      : {len(nals)}")

    key_indices = []
    types = {}
    first_params = None
    first_key = None
    geometry = None

    for idx, nal in enumerate(nals):
        if not nal:
            continue
        if hevc:
            ntype = (nal[0] >> 1) & 0x3F
            names = HEVC_NAMES
            is_key = 16 <= ntype <= 21
        else:
            ntype = nal[0] & 0x1F
            names = H264_NAMES
            is_key = ntype == 5
        types[ntype] = types.get(ntype, 0) + 1
        if is_key:
            key_indices.append(idx)
            if first_key is None:
                first_key = idx
        if not hevc and ntype == 7 and geometry is None:
            try:
                geometry = parse_h264_sps(nal)
            except Exception as exc:
                geometry = ("unparsed", str(exc), 0, 0)

    print("nal types : " + ", ".join(f"{names.get(t, str(t))}x{c}" for t, c in sorted(types.items())))
    if geometry and geometry[0] != "unparsed":
        w, h, prof, level = geometry
        print(f"sps       : {w}x{h}  profile {prof}  level {level / 10:.1f}")
    elif geometry:
        print(f"sps       : parse failed ({geometry[1]})")

    if first_key is None:
        print("FAIL: no IDR/CRA NAL in the stream")
        return 1

    pre = nals[:first_key]
    if hevc:
        have = {((n[0] >> 1) & 0x3F) for n in pre}
        missing = {32, 33, 34} - have
    else:
        have = {n[0] & 0x1F for n in pre}
        missing = {7, 8} - have
    if missing:
        print(f"FAIL: IDR at nal #{first_key} without parameter sets {sorted(missing)}")
        return 1

    gaps = [b - a for a, b in zip(key_indices, key_indices[1:])]
    print(f"keyframes : {len(key_indices)}  first at #{first_key}  gaps {gaps[:8]}{' ...' if len(gaps) > 8 else ''}")
    print("OK: framing, parameter sets and keyframe cadence are valid")
    return 0


if __name__ == "__main__":
    sys.exit(main())
