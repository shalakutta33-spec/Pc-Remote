## 5. Production plan (Phase 0 -> 4)

Full spec in the maintainer's analysis notes, section 8 (available on request).

### Phase 0 - foundations (the project)

- **0.1 Carrier abstraction.** One `Transport` interface, two implementations: the TCP one we
  have and the WebRTC one we will build. Every layer above it (capabilities, session report,
  input kinds, gamepad report, keyframe request, codec switch) is already carrier-agnostic, so
  this is a small refactor that unlocks everything below.
- **0.2 Our own signalling.** Reuse the discovery/handshake already on 28451/28454: SDP + ICE
  over that channel, no third-party server, no account.
- **0.3 WebRTC carrier, DataChannel only.** `"mbus"` ordered for frames, `"input"` unordered for
  control. Android uses the official `org.webrtc` AAR; PC uses libdatachannel + libjuice +
  usrsctp, all open source, all CMake-buildable on Windows.
- **0.4 Security baseline.** DTLS gives transport encryption and peer identity for free; add a
  pre-shared session token so an unauthenticated peer can never drive `SendInput` on the PC.

### Phase 1 - the media path, made smooth

- **1.1 Real PTS.** Queue every frame with a real timestamp, a bounded jitter buffer, and
  drop-on-late instead of blocking.
- **1.2 Decoder resilience.** Recreate the decoder on error, request a keyframe, survive a
  resolution change, handle `crop-*` properly, never let a bad frame wedge the queue.
- **1.3 Back-pressure both ways.** Drop-oldest on the client (done), 4 MB bounded queue on the
  server (done); add latency-aware dropping.
- **1.4 Real bandwidth adaptation.** Measure RTT and throughput, pick a bitrate; run a codec
  ladder H.264 -> HEVC -> AV1 as the link degrades and back up when it improves.
- **1.5 Keyframe discipline.** Request one on join, on a decoder error, on a resolution change.
- **1.6 DDA access-lost recovery.** Verify the capture rebuild path under a real display change.

### Phase 2 - the app, made survivable

- **2.1 Foreground service for the session** (Android 14+ needs the right service type + a
  notification channel).
- **2.2 Wi-Fi lock while streaming** (`WifiLock` named `monect:session`), screen-on during a
  session.
- **2.3 Battery discipline.** Stop the decoder when the view isn't visible, low frame rate when
  backgrounded, release the codec on tab switch.
- **2.4 Reconnection with backoff** - reconnect on loss, reconnect on app resume.
- **2.5 Never block the UI thread.** ANR is a bug, not a warning.
- **2.6 Real error surfaces.** States: connecting / live / reconnecting / failed-with-reason,
  plus a Connection Details screen.
- **2.7 Crash and ANR reporting** (Crashlytics or Sentry).
- **2.8 Input model done properly** - real pointer packets, double-tap and long-press, keyboard
  encoding (HID boot report / scan codes), 16 layouts, physical button mapping.

### Phase 3 - the PC side, made production-safe

- **3.1 Virtual gamepad** via ViGEmBus (signed driver - the one genuinely painful item).
- **3.2 Live monitor switching** - re-target capture without restarting the session, plus
  virtual monitor support.
- **3.3 The server as a service** - auto-start, watchdog, clean shutdown.
- **3.4 Remote-host access** - a relay or TURN, with real auth.

### Phase 4 - operability

- **4.1 Versioned protocol** - a version byte, so an old client is rejected cleanly.
- **4.2 Structured logging** with levels and rotation, plus a diagnostics dump.
- **4.3 Conformance test in CI** - `feature_check.py` already exists; make it a build gate.
- **4.4 Soak test** - 8-hour session, dropouts, display sleep/wake, CPU spikes.

### Acceptance criteria - what "production" means

| | target |
|---|---|
| session stability | 8 h with no decoder or capture restart |
| reconnect | under 2 s after a link drop, no manual action |
| latency | p95 under 120 ms on LAN, under 300 ms over the internet |
| frame delivery | no more than 1 % dropped on a healthy link |
| security | zero plaintext on the wire; an unauthenticated peer gets nothing |
| quality | bitrate and codec adapt to the measured link, not a fixed formula |
| battery | under 8 % per hour streaming, decoder stopped when not visible |
| operability | one diagnostics dump explains any failure; the conformance test gates the build |

### Honest ordering

Phase 0 is the project - the carrier is worth more than everything else combined, and it is
the only thing standing between "works on my LAN" and "works like the reference app".
Phase 1 is where "smooth" is actually won, and it is all plumbing, no new architecture.
Phase 2 is what stops it dying in someone's pocket. Phases 3 and 4 are the long tail.

The one thing to do differently from the reference app: skip the legacy carrier entirely,
skip the account system entirely, and ship one clean path - WebRTC with our own signalling
and our own token.

---
