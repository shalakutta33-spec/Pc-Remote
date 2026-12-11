## What this changes

<!-- One paragraph. What behaviour is different after this PR. -->

## Why

<!-- The bug, the measurement, or the roadmap item. Link the issue: Closes #123 -->

## How it was tested

<!--
  Host: command line used, dumped frames checked with nal_check.py, verify.ps1 result.
  Client: device + Android version, adb logcat excerpt.
  "It compiles" is not a test.
-->

## Protocol impact

- [ ] No wire change
- [ ] Wire change — both `protocol.h` and `Packet.kt` updated in this PR
- [ ] Wire change — old clients are rejected cleanly

## Checklist

- [ ] Builds with zero warnings (GCC `-Wall -Wextra` / MSVC `/W3`)
- [ ] Tested on real hardware, not just compiled
- [ ] `README.md` updated if a flag, packet or setting changed
- [ ] No build output, logs, captures or binaries in the diff
