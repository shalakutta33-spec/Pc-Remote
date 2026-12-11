// PC Remote clone — shared Windows/D3D11/MediaFoundation includes.
// Builds with MSVC (cl) and mingw-w64 (g++). Link libs are in CMakeLists.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <mmsystem.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pc {

struct Rect { int32_t l, t, r, b; };

struct Size { uint32_t w, h; };

inline uint64_t nowUs() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

// Monect-style single-slot publish buffer: 5-byte header + payload.
//   flag != 0 -> slot free (consumer granted credit)
//   flag == 0 -> slot full, producer drops the new frame instead of queueing
struct PublishBuf {
    std::atomic<uint8_t>* flag = nullptr;
    uint32_t*             size = nullptr;
    uint8_t*              data = nullptr;
    size_t                cap  = 0;
};

// COM helper: release and null.
template <typename T>
inline void safeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

} // namespace pc
