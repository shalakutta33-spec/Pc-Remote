# Contributing

Two artifacts live here: an Android client (`androidApp/`, Kotlin) and a Windows host
(`pcServer/`, C++17). They speak one wire protocol, defined in `pcServer/src/net/protocol.h`
and mirrored in `androidApp/src/main/kotlin/com/pcremote/protocol/Packet.kt`. **Any change to
one side of the protocol must land in both, in the same pull request.**

## Prerequisites

| | version | notes |
|---|---|---|
| JDK | 17 | Android build |
| Android SDK | platform 34, build-tools 34.0.0 | `ANDROID_HOME` or `local.properties` |
| CMake | 3.16+ | ships with Visual Studio |
| MSVC | VS 2022, "Desktop development with C++" | or mingw-w64 GCC 12+ |
| Python | 3.9+ | optional, for the tools in `pcServer/tools/` |

Create `local.properties` in the repo root (git-ignored):

```properties
sdk.dir=C\:\\path\\to\\android-sdk
```

## Build

Android client:

```bash
./gradlew :androidApp:assembleDebug
# androidApp/build/outputs/apk/debug/androidApp-debug.apk
```

Windows host, MSVC (from a Developer Command Prompt):

```
cmake -S pcServer -B pcServer/build -G "Visual Studio 17 2022" -A x64
cmake --build pcServer/build --config Release
```

Windows host, mingw-w64:

```
cmake -S pcServer -B pcServer/build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build pcServer/build -j 8
```

The build must finish with **zero warnings** under `-Wall -Wextra` (GCC) or `/W3` (MSVC).
A warning is a bug report you have not read yet.

## Test

```
pcServer/build/Release/pc_remote_server.exe --dump test.h264 --frames 120
python pcServer/tools/nal_check.py test.h264

powershell -ExecutionPolicy Bypass -File pcServer/tools/verify.ps1 -Seconds 6
```

CI runs the MSVC build, the Android debug build and a Python syntax pass on every push and
pull request. A red workflow blocks merge.

## Code style

- Kotlin and C++ both: 4 spaces, no tabs, braces on the same line, `snake_case` for
  functions and variables, `PascalCase` for types. `.editorconfig` enforces the rest.
- C++17, RAII over manual lifetime, no raw `new`/`delete` in new code.
- Kotlin: framework APIs only on the client — no AndroidX, no coroutines. It keeps the
  APK small and the build offline-capable. Discuss before adding a dependency.
- Comments explain *why*, never *what*. If the code needs a paragraph to be understood,
  the code is the thing to fix.

## Commits and pull requests

- Conventional prefixes: `feat:`, `fix:`, `perf:`, `refactor:`, `docs:`, `build:`, `test:`.
  `feat: bounded send queue on the host` reads better than `stuff`.
- One logical change per commit. Protocol changes say so in the subject.
- Branch from `main`, open a PR against `main`, keep the diff focused. Describe what the
  change does, how it was tested, and what remains unsolved.
- New behaviour needs a line in `README.md` if it is user-visible (a flag, a packet type,
  a setting). Undocumented features are half-finished.

## Never commit

Build output, `local.properties`, logs (`*.log`), captured bitstreams (`*.h264`, `*.mp4`),
APKs or EXEs, keystores. `.gitignore` covers all of it — if something else sneaks in,
add the pattern rather than deleting the file by hand.

Binaries are published as GitHub Releases, never as files in the tree.

## Where the work is

`MONECT_BUILD_SPEC.md` is the roadmap: Phase 0 carrier abstraction → Phase 4 operability.
Pick something from the phase that is still open, say which one in the issue, and take it.
Phase 0 (WebRTC DataChannel transport) is the largest single piece and the one that changes
the project the most.
