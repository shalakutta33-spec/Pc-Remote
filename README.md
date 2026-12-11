# PC Remote — Monect-style screen streaming clone

Kotlin Android client + native C++17 Windows server.

> **Provenance note (2026-11-13).** The rows below marked *unverifiable* are claims about
> the Monect Windows host, which is **not present in the APK** — they cannot be confirmed
> from the Android artifact. Everything marked *observed* was read out of
> `PC Remote v9.1.4 (Premium).apk` (`com.monect.portable`, versionCode 154).
> The byte-exact reimplementation spec — primitive codecs, two message layers, frame types,
> capability JSON, transport (both carriers + port map), input protocol, gamepad XInput
> report, video decode path, audio path, host-version gating, connection state machine —
> plus the gap matrix and ordered build plan live in the maintainer's analysis notes and
> can be shared on request.

| stage | original | this clone |
|---|---|---|
| capture | DXGI Desktop Duplication — *unverifiable from the APK* | same (`capture/dda.cpp`) |
| convert | `ID3D11VideoProcessor` Blt, BGRA8→NV12 — *unverifiable from the APK* | same (`convert/nv12.cpp`) |
| encode | MF async hardware MFT, CBR, no B-frames, GOP = keyint·fps — *unverifiable from the APK* | same, with three feed paths (`encode/mft_encoder.cpp`) |
| handoff | 16 MB credit-flagged shared section, drop-newest — *unverifiable from the APK* | length-prefixed TCP with a 4 MB bounded send queue |
| decode | **observed:** `MediaCodec` → `Surface` → `SurfaceTexture` → `TextureView`, async callback API, `low-latency=1` on API 30+ | same (`RemoteRenderer.kt`) |
| input | **observed (client side):** two WebRTC DataChannels — `"mbus"` (ordered) and `"input"`; 256 per-device input slots; XInput reports built in pure Java | same (`input/injector.cpp`) |

## Transport — how the original really carries the screen (observed)

Monect calls its frame/control bus the **"blackboard"**. The frame protocol is
transport-agnostic and has **two carriers**:

| carrier | detail |
|---|---|
| **RTC (modern)** | WebRTC `PeerConnection`, SCTP DataChannel named **`"mbus"`** (`init.a = true`, ordered). A second DataChannel **`"input"`** carries keyboard/mouse/gamepad back to the PC. ICE servers come from the account server (`SharedPreferences "ice_server_list"`). Signalling is either JSON over WebSocket or a custom binary protocol over UDP. |
| **Legacy blackboard (fallback)** | UDP **`28454`** handshake — send `{0x18,0x01}`, expect reply `126` (ready) or `127` (second step) — then TCP **`28460`** for the bulk stream. UDP datagrams are capped at **1464 bytes** (no server-side reassembly). |

**There is no RTP video track.** `onAddTrack`/`onAddStream` only log; there is no
`addTrack`, `createVideoTrack` or `addSink` anywhere in the app, and
`org.webrtc.VideoTrack` is never imported. The video is **binary payload on the
blackboard** — inside the `"mbus"` DataChannel on the RTC carrier, or over the TCP
socket on the legacy carrier — and it is decoded locally by `MediaCodec`.
`libnative-lib.so` contains **only** libopus + ADPCM, no video decoder.

Which carrier is used is chosen by the **host PC-client version**
(`7.3.3`, `7.4.4`, `7.5.0`, `7.5.2`, `7.5.8`, `7.5.12`, `7.5.16`, `7.8.1` gates).

> ⚠️ **The clone speaks neither.** `net/Connection.kt` uses its own length-prefixed TCP
> framing on port `8888`, and there is no `PCREMOTE`/UDP-8889 beacon in the original —
> that was invented here. The clone therefore **cannot talk to a real Monect PC client**.
> To interoperate, implement the legacy blackboard (UDP 28454 → TCP 28460 → Monect's
> framing) or the RTC `"mbus"` DataChannel.

## Layout

```
pc-remote/
├── androidApp/        Android client (Kotlin, framework APIs only)
│   └── src/main/kotlin/com/pcremote/
│       ├── MainActivity.kt        connection UI, touch → mouse, aspect fit
│       ├── net/Connection.kt      TCP client, packet codec
│       ├── net/DeviceDiscovery.kt UDP beacon listener
│       ├── protocol/Packet.kt     wire format, shared constants
│       └── render/               MediaCodec surface renderer + cursor overlay
├── pcServer/          Windows server (C++17, CMake, MSVC or mingw-w64)
│   ├── src/           capture → convert → encode → net → input
│   └── tools/         nal_check.py, stream_probe.py, verify.ps1
└── README.md
```

## Build — PC server

MSVC (from a Developer Command Prompt):

```
cd pcServer
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

mingw-w64 (verified here with GCC 16.2.0 + CMake 3.22):

```
cd pcServer
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 8
```

Output: `pcServer/build/pc_remote_server.exe`, statically linked (~800 KB, no
runtime DLLs). Zero warnings under `-Wall -Wextra`.

> **Smart App Control**: on a machine where SAC is enforcing
> (`HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy\VerifiedAndReputablePolicyState = 1`)
> every locally compiled unsigned binary is blocked at launch — including a
> hello-world. Turn SAC off (Settings → Privacy & security → Windows Security →
> App & browser control) before running your own build.

## Build — Android app

```
./gradlew :androidApp:assembleDebug
# Windows: gradlew.bat :androidApp:assembleDebug
# output: androidApp/build/outputs/apk/debug/androidApp-debug.apk
```

Needs JDK 17 and an Android SDK with platform 34. Point the build at it with
`ANDROID_HOME`, or create the git-ignored `local.properties`:

```properties
sdk.dir=C\:\\path\\to\\android-sdk
```

Framework APIs only — no AndroidX, no coroutines, so the build stays small and works
offline once AGP 8.9.2 / Kotlin 2.1.0 are cached.

## Run

On the PC (must be an interactive, logged-in session — Desktop Duplication
needs a real desktop):

```
pc_remote_server.exe --port 8888 --monitor 0 --fps 60 --keyint 2
```

Options:

```
--port N          TCP port (default 8888)
--monitor N       DXGI output index (default 0); use --list-monitors to find it
--fps N           target rate (default 60)
--keyint N        keyframe interval in seconds (default 2)
--bitrate N       bits/sec, 0 = 60*w*h capped at 25 Mbps (default 0)
                 [the 60*w*h form and the 25 Mbps cap are the CLONE's own choice —
                  no bitrate formula is observable in the Monect APK; the client
                  only sets MediaFormat "operating-rate" = 60]
--codec 0|1       0 = H.264, 1 = HEVC
                 [Monect indexes 0=avc, 1=hevc, 2=av01 — the clone has no AV1 path]
--software        skip hardware encoder MFTs
--list-monitors   print outputs and exit
--dump FILE       write Annex-B to FILE instead of streaming
--frames N        stop after N encoded frames
--seconds N       stop after N seconds
```

The server broadcasts `PCREMOTE <port> <hostname>` to UDP 8889 every 2 s; the
app listens for it and prefills the address field. Enter the IP manually if the
beacon is filtered.

> This beacon is **clone-invented** — no `PCREMOTE` string and no port 8888/8889 exists
> anywhere in `PC Remote v9.1.4 (Premium).apk`.
>
> Monect instead does **LAN discovery** by sending a 10-byte announce packet
> `{16, 4, p0..p7}` to every interface's **broadcast address** *and* by sweeping the
> whole subnet **unicast** (5 ms apart, 3 retries) on UDP **28451** — then **connects**
> with a UDP handshake `{24, 1}` on **28454** (reply `126` = ready, `127` = second step)
> which opens the TCP bulk stream on **28460**.
> For Monect interop, replace the beacon with that announce + handshake.

On the phone: launch the app, tap **Connect**. The status bar hides on connect;
long-press the video to bring it back.

## Wire protocol

> ⚠️ **The table below is the clone's own protocol, not Monect's.** It is internally
> consistent between `pcServer/src/net/protocol.h`, `tcp_server.cpp`,
> `net/Connection.kt` and `protocol/Packet.kt`, and it works — but it does not match
> the original. Monect's framing is documented in the maintainer's analysis notes §3.3–3.7
> (available on request).

Every packet: `u32 BE length (= 1 + payload) | u8 type | payload`, payload
fields little-endian.

| type | name | payload |
|---|---|---|
| 0x01 | VIDEO_FRAME | u32 seq, u64 ptsUs, Annex-B access unit |
| 0x02 | CURSOR_POS | f32 x, f32 y (0..1 of the monitor), u32 flags (bit0 = CURSOR_SHOWING) |
| 0x03 | VIDEO_CONFIG | u32 w, u32 h, u8 codec, u32 csdLen, csd (Annex-B SPS/PPS) |
| 0x10 | MOUSE_ABS | f32 x, f32 y, u8 buttons (bit0 left, bit1 right, bit2 middle) |
| 0x11 | MOUSE_REL | i32 dx, i32 dy |
| 0x12 | KEY | u32 vk, u8 down |
| 0x13 | CLIPBOARD | u32 chars, UTF-16LE |
| 0x14 | SCROLL | i32 delta (positive = up) |
| 0x20 | HELLO | u32 caps, u16 w, u16 h, u8 fps, u8 codec |
| 0x21 | HELLO_ACK | u32 caps, u32 w, u32 h |
| 0x22 | MONITORS | u32 count, { i32 l,t,r,b, u8 primary, u16 nameLen, utf8 } |
| 0x30 | PING | — |
| 0x31 | PONG | — |

`VIDEO_CONFIG` is sent before the first frame and again ahead of every IDR, so a
client that connects mid-stream is configured before it sees a frame that
depends on those parameter sets.

Capabilities bitmask — **observed** in Monect `ce5.java`:
`videoH264=1, videoHevc=2, videoAv1=4, cursorV1=8, cursorV2=16, monitorsInfo=32,
monitorSwitch=64, audioPcm=128, audioAdpcm=256, audioOpus=512`.
(The earlier `cursor=8` in this README was wrong — there are **two** cursor bits.)

### Monect's actual framing (observed — for interop)

```
u16 BE length
u8  kind      low 5 bits: 28 = fragmented slice (reassemble across messages)
              kind == 0 -> payload starts after the kind byte
              otherwise -> payload starts at the kind byte
u8  type      1  = session start (codec index: 0 H.264, 1 HEVC, 2 AV1)
              2  = audio status          4  = desktop status (monitors, codec switch)
              5  = VIDEO FRAME           7/12/14/15 = audio payloads
```

The frame payload goes straight to `MediaCodec.queueInputBuffer` after the 12-byte
AV1 header is stripped (AV1 only). A bad slice sequence makes the client send
`{0x01,0x06}` — a **keyframe request**.

## Verify

```
cd pcServer

# 1. capture + encode to a file, then check the bitstream
build\pc_remote_server.exe --dump test.h264 --frames 120
python tools\nal_check.py test.h264

# 2. full network path: server + probe in one shot
powershell -ExecutionPolicy Bypass -File tools\verify.ps1 -Seconds 6
```

`nal_check.py` frames the Annex-B stream, checks that SPS/PPS precede the first
IDR, reports keyframe spacing and parses the SPS geometry (width/height/profile/
level) straight from the bitstream.

`stream_probe.py` speaks the wire protocol, prints `VIDEO_CONFIG`, counts frames,
measures fps and bitrate, verifies every access unit starts with a start code,
and can save the first IDR or nudge the remote pointer:

```
python tools\stream_probe.py --host 192.168.1.10 --seconds 5 --save idr.h264
python tools\stream_probe.py --host 192.168.1.10 --input --move
```

## Notes

- The server must run in an interactive session; DDA fails from a service.
- Encoder path is auto-selected: hardware MFT + D3D11 surfaces (zero copy) →
  hardware MFT + system memory → Microsoft software H.264 MFT.
- No B-frames and no reorder buffer; decode latency is one frame.
- A static desktop stops producing frames — the client holds the last one and
  the cursor keeps moving on its own channel.
- Input coordinates are normalised to the captured monitor; the server maps them
  onto that monitor's rect and injects with `SendInput` (virtual-desktop
  absolute flags, so multi-monitor layouts land correctly).
- The transport is plain TCP on the LAN — **that matches Monect's *legacy* carrier
  only** (UDP 28454 handshake → TCP 28460). Monect's modern carrier is a WebRTC
  `"mbus"` DataChannel, and the clone's framing is its own. See §Transport above.
  For anything off-LAN, wrap it in WireGuard or a TLS proxy.

## Contributing

Read `CONTRIBUTING.md` first. Two rules that cover most of it:

- **The protocol has two sides.** `pcServer/src/net/protocol.h` and
  `androidApp/.../protocol/Packet.kt` change in the same pull request, always.
- **Binaries never enter the tree.** Build output, APKs, EXEs and captures are
  git-ignored; releases carry the binaries.

The roadmap lives in the issue tracker. Claim an issue before you start — two people
building the same feature is the one waste this repo cannot afford.

## License

MIT — see `LICENSE`.

