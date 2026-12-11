// pc_remote_server — Monect-style PC screen streamer.
//
// Pipeline: DXGI Desktop Duplication -> ID3D11VideoProcessor (BGRA8 -> NV12)
//           -> Media Foundation H.264/HEVC encoder -> length-prefixed TCP.
//
// Build:  cmake -S . -B build -G "MinGW Makefiles" && cmake --build build
//         cmake -S . -B build -G "Visual Studio 17 2022" -A x64
//
// Test:   pc_remote_server --dump test.h264 --frames 120
#define INITGUID
#include "common.h"
#include "guids.h"
#include "util/log.h"
#include "capture/dda.h"
#include "capture/cursor_shape.h"
#include "convert/nv12.h"
#include "encode/mft_encoder.h"
#include "net/tcp_server.h"
#include "net/host_link.h"
#include "input/injector.h"
#include "sys/task_list.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <powrprof.h>

#include <csignal>
#include <cstdio>
#include <cstring>

using namespace pc;

namespace {

volatile bool g_stop = false;

// Set when the client asks for the pointer bitmap again, e.g. when it reopens
// the remote desktop screen. Consumed by the cursor thread.
std::atomic<bool> g_wantShape{ true };

void onSignal(int) { g_stop = true; }

void usage() {
    printf(
        "pc_remote_server [options]\n"
        "  --port N          TCP port (default 8888)\n"
        "  --token S         session token (default: none, open LAN mode)\n"
        "  --link-port N     host-link TCP port (default 28460)\n"
        "  --no-link         do not open the host-link sockets\n"
        "  --monitor N       capture output index (default 0)\n"
        "  --fps N           target frame rate (default 60)\n"
        "  --keyint N        keyframe interval seconds (default 2)\n"
        "  --bitrate N       bits/sec, 0 = 60*w*h like Monect (default 0)\n"
        "  --codec 0|1       0 = H.264 (default), 1 = HEVC\n"
        "  --software        skip hardware encoder MFTs\n"
        "  --list-monitors   print outputs and exit\n"
        "  --dump FILE       write Annex-B to FILE instead of streaming\n"
        "  --frames N        stop after N encoded frames (with --dump)\n"
        "  --seconds N       stop after N seconds\n");
}

struct Options {
    uint16_t port = 8888;
    uint16_t linkPort = pc::msg::PORT_LINK_TCP;
    bool noLink = false;
    const char* token = nullptr;
    bool openMode = false;
    int monitor = 0;
    uint32_t fps = 60;
    uint32_t keyint = 2;
    uint32_t bitrate = 0;
    int codec = 0;
    bool software = false;
    bool listMonitors = false;
    const char* dump = nullptr;
    int frames = 0;
    int seconds = 0;
};

bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        auto next = [&](const char*& out) { if (i + 1 < argc) { out = argv[++i]; return true; } return false; };
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(); return false; }
        else if (!strcmp(a, "--port")) { const char* v; if (next(v)) o.port = (uint16_t)atoi(v); }
        else if (!strcmp(a, "--link-port")) { const char* v; if (next(v)) o.linkPort = (uint16_t)atoi(v); }
        else if (!strcmp(a, "--token")) { const char* v; if (next(v)) o.token = v; }
        else if (!strcmp(a, "--open")) o.openMode = true;
        else if (!strcmp(a, "--token")) { const char* v; if (next(v)) o.token = v; }
        else if (!strcmp(a, "--no-link")) o.noLink = true;
        else if (!strcmp(a, "--monitor")) { const char* v; if (next(v)) o.monitor = atoi(v); }
        else if (!strcmp(a, "--fps")) { const char* v; if (next(v)) o.fps = (uint32_t)atoi(v); }
        else if (!strcmp(a, "--keyint")) { const char* v; if (next(v)) o.keyint = (uint32_t)atoi(v); }
        else if (!strcmp(a, "--bitrate")) { const char* v; if (next(v)) o.bitrate = (uint32_t)strtoul(v, nullptr, 10); }
        else if (!strcmp(a, "--codec")) { const char* v; if (next(v)) o.codec = atoi(v); }
        else if (!strcmp(a, "--software")) o.software = true;
        else if (!strcmp(a, "--list-monitors")) o.listMonitors = true;
        else if (!strcmp(a, "--dump")) { const char* v; if (next(v)) o.dump = v; }
        else if (!strcmp(a, "--frames")) { const char* v; if (next(v)) o.frames = atoi(v); }
        else if (!strcmp(a, "--seconds")) { const char* v; if (next(v)) o.seconds = atoi(v); }
        else { printf("unknown option %s\n", a); return false; }
    }
    return true;
}

FILE* g_dump = nullptr;

// Live encoder handle, so a keyframe request can reach it while the pipeline
// is running.
std::atomic<MftEncoder*> g_encoder{nullptr};

// Codec the client asked for, or -1 when it did not ask.
std::atomic<int> g_requestedCodec{-1};

// Session token. If empty, the server accepts any client (LAN/dev mode).
// If set, the client must send it within 5 seconds or the connection closes.
static std::string g_token;

// What the client said its decoder can handle, from the session report.
std::atomic<uint32_t> g_clientW{0};
std::atomic<uint32_t> g_clientH{0};
std::atomic<int> g_requestedSize{0};

} // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parseArgs(argc, argv, opt)) return 1;
    logInit("pc_remote.log");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    timeBeginPeriod(1);
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);

    if (opt.listMonitors) {
        auto monitors = pc::enumerateMonitors();
        for (const auto& m : monitors) {
            printf("monitor %d  %dx%d @ (%d,%d)  %s%s\n", m.index,
                   m.rect.r - m.rect.l, m.rect.b - m.rect.t, m.rect.l, m.rect.t,
                   m.name, m.primary ? "  [primary]" : "");
        }
        if (monitors.empty()) printf("no outputs\n");
        return 0;
    }

    if (opt.dump) {
        g_dump = fopen(opt.dump, "wb");
        if (!g_dump) { printf("cannot open %s\n", opt.dump); return 1; }
        printf("dumping Annex-B to %s\n", opt.dump);
    }

    // ---- network (persists across capture rebuilds) ----
    pc::TcpServer net;
    pc::Injector injector;

    // Dead-man's switch: last input time.
    std::atomic<uint64_t> g_lastInputTime{0};

    // Rate limiting: track input bytes per second.
    std::atomic<uint64_t> g_inputBytes{0};
    std::atomic<uint64_t> g_inputWindowStart{0};

    if (opt.openMode || !opt.token) {
        if (opt.openMode) logf("WARNING: running in OPEN mode, no authentication required");
        else logf("no token provided - running in OPEN mode (use --token for production)");
    } else {
        g_token = opt.token;
        net.setToken(g_token);
        logf("session token set");
    }
    pc::HostLink host;
    bool hostWasConnected = false;
    bool netWasConnected = false;
    if (!opt.noLink) {
        host.setHostName("PC");
        host.start(opt.linkPort);
    }
    net.setOnInput([&](uint8_t type, const uint8_t* p, uint32_t n) {
        // ---- input channel: the kind byte selects the device ----
        if (type == pc::proto::INPUT && n >= 1) {
            // Dead-man's switch: record the last input time.
            g_lastInputTime.store(pc::nowUs());
            // Rate limit: max 10 MB/s of input
            const uint64_t now = (uint64_t)pc::nowUs();
            const uint64_t start = g_inputWindowStart.load();
            if (now - start > 1000000ull) {
                g_inputWindowStart.store(now);
                g_inputBytes.store(0);
            }
            if (g_inputBytes.fetch_add(n) > 10 * 1024 * 1024) {
                logf("input: rate limited");
                return;
            }
            const uint8_t kind = p[0];
            const uint8_t* d = p + 1;
            const uint32_t dn = n - 1;
            logf("input: kind=%u bytes=%u", kind, dn);
            switch (kind) {
                case pc::proto::IN_MOUSE_ABS: injector.handle(0x10, d, dn); return;
                case pc::proto::IN_MOUSE_REL: injector.handle(0x11, d, dn); return;
                case pc::proto::IN_KEY:       injector.handle(0x12, d, dn); return;
                case pc::proto::IN_CLIPBOARD: injector.handle(0x13, d, dn); return;
                case pc::proto::IN_SCROLL:    injector.handle(0x14, d, dn); return;
                case pc::proto::IN_TOUCHPAD: {
                    // u8 count | per pointer: u32 id, u32 action, f32 x, f32 y
                    if (dn < 1) return;
                    const uint32_t count = d[0];
                    const uint8_t* ptr = d + 1;
                    float bx = 0.5f, by = 0.5f;
                    int buttons = 0;
                    bool have = false;
                    for (uint32_t i = 0; i < count; i++) {
                        const uint8_t* rec = ptr + i * 16;
                        if ((uint32_t)(rec - d) + 16 > dn) break;
                        const uint32_t action = pc::proto::getU32BE(rec + 4, 0);
                        const float x = pc::proto::getF32BE(rec + 8, 0);
                        const float y = pc::proto::getF32BE(rec + 12, 0);
                        if (!have) { bx = x; by = y; have = true; }
                        if (action == 0x00010006u) buttons = 1;        // down
                        else if (action == 0x00040000u) buttons = 0;   // up
                    }
                    if (have) {
                        uint8_t payload[9];
                        pc::proto::putF32BE(payload, 0, bx);
                        pc::proto::putF32BE(payload, 4, by);
                        payload[8] = (uint8_t)buttons;
                        injector.handle(0x10, payload, sizeof(payload));
                    }
                    return;
                }
                case pc::proto::IN_CURSOR: {
                    // 38 byte cursor packet: u32 buttons, f32 x, f32 y, ...
                    if (dn < 14) return;
                    uint8_t payload[9];
                    pc::proto::putF32BE(payload, 0, pc::proto::getF32BE(d + 6, 0));
                    pc::proto::putF32BE(payload, 4, pc::proto::getF32BE(d + 10, 0));
                    const uint32_t st = pc::proto::getU32BE(d + 2, 0);
                    payload[8] = (uint8_t)((st & 1u) ? 1 : 0);
                    injector.handle(0x10, payload, sizeof(payload));
                    return;
                }
                case pc::proto::IN_GAMEPAD: {
                    if (dn < 15) return;
                    // 15 byte controller report:
                    //   [0] id, [1] player, [2] reserved, [3] buttons low,
                    //   [4] buttons high, [5] LT, [6] RT, [7..14] sticks.
                    // Without a virtual pad driver the buttons are mapped onto
                    // keys so the pad still drives the machine.
                    static uint16_t held = 0;
                    const uint16_t buttons = (uint16_t)(d[3] | (d[4] << 8));
                    struct { uint16_t bit; UINT vk; } map[] = {
                        { 0x0001, VK_SPACE },  // A
                        { 0x0002, VK_ESCAPE }, // B
                        { 0x0004, 'E' },       // X
                        { 0x0008, 'R' },       // Y
                        { 0x0010, '1' },       // LB
                        { 0x0020, '2' },       // RB
                        { 0x0040, 'W' },       // dpad up
                        { 0x0080, 'S' },       // dpad down
                        { 0x0100, 'A' },       // dpad left
                        { 0x0200, 'D' },       // dpad right
                        { 0x0400, '5' },       // back
                        { 0x0800, '6' },       // start
                    };
                    const uint16_t changed = (uint16_t)(buttons ^ held);
                    for (auto& m : map) {
                        if (!(changed & m.bit)) continue;
                        INPUT in{}; in.type = INPUT_KEYBOARD;
                        in.ki.wVk = (WORD)m.vk;
                        if (!(buttons & m.bit)) in.ki.dwFlags = KEYEVENTF_KEYUP;
                        SendInput(1, &in, sizeof(in));
                    }
                    held = buttons;
                    return;
                }
            }
            return;
        }

        // ---- control channel ----
        if (type == pc::proto::CONTROL && n >= 1) {
            const uint8_t sub = p[0];
            const uint8_t* d = p + 1;
            const uint32_t dn = n - 1;
            switch (sub) {
                case pc::proto::CTL_KEYFRAME_REQUEST: {
                    MftEncoder* e = g_encoder.load();
                    if (e) e->forceKeyframe();
                    logf("video: keyframe requested");
                    return;
                }
                case pc::proto::CTL_CURSOR_SHAPE_REQUEST: {
                    g_wantShape.store(true);
                    logf("cursor: shape requested");
                    return;
                }
                case pc::proto::CTL_CODEC_SWITCH: {
                    if (dn < 1) return;
                    const int want = d[0] & 0xFF;
                    if (want <= 2) {
                        g_requestedCodec.store(want);
                        MftEncoder* e = g_encoder.load();
                        if (e) e->stop();   // end the run so the pipeline comes back up
                        logf("video: codec switch requested -> %d", want);
                    }
                    return;
                }
                case pc::proto::CTL_MONITOR_SWITCH: {
                    if (dn < 1) return;
                    logf("input: monitor switch to %u", d[0] & 0xFF);
                    return;
                }
                case pc::proto::CTL_VOLUME: {
                    if (dn < 4) return;
                    const float level = pc::proto::getF32BE(d, 0);
                    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                    bool ci = SUCCEEDED(hr);
                    IMMDeviceEnumerator* en = nullptr;
                    IMMDevice* dev = nullptr;
                    IAudioEndpointVolume* vol = nullptr;
                    if (SUCCEEDED(CoCreateInstance(pc::g::clsid_mmdevice_enumerator, nullptr, CLSCTX_ALL,
                                                   pc::g::iid_mmdevice_enumerator, (void**)&en)) && en &&
                        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev &&
                        SUCCEEDED(dev->Activate(pc::g::iid_audio_endpoint_vol, CLSCTX_ALL, nullptr, (void**)&vol)) && vol) {
                        float nv = level;
                        if (nv < 0) nv = 0; if (nv > 1) nv = 1;
                        vol->SetMasterVolumeLevelScalar(nv, nullptr);
                        logf("input: volume %.0f%%", nv * 100);
                    }
                    if (vol) vol->Release();
                    if (dev) dev->Release();
                    if (en) en->Release();
                    if (ci) CoUninitialize();
                    return;
                }
                case pc::proto::CTL_MEDIA_KEY: {
                    if (dn < 1) return;
                    static const UINT vks[] = { VK_MEDIA_PLAY_PAUSE, VK_MEDIA_NEXT_TRACK, VK_MEDIA_PREV_TRACK,
                                                VK_MEDIA_STOP, VK_VOLUME_UP, VK_VOLUME_DOWN };
                    if (d[0] < 6) {
                        INPUT in{}; in.type = INPUT_KEYBOARD;
                        in.ki.wVk = (WORD)vks[d[0]];
                        SendInput(1, &in, sizeof(in));
                        in.ki.dwFlags = KEYEVENTF_KEYUP;
                        SendInput(1, &in, sizeof(in));
                    }
                    return;
                }
                case pc::proto::CTL_POWER: {
                    if (dn < 1) return;
                    switch (d[0]) {
                        case 0: SetSuspendState(FALSE, FALSE, FALSE); logf("input: power sleep"); break;
                        case 1: ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCE, 0); logf("input: power shutdown"); break;
                        case 2: ExitWindowsEx(EWX_REBOOT | EWX_FORCE, 0); logf("input: power reboot"); break;
                    }
                    return;
                }
            }
            return;
        }

        // ---- request channel ----
        if (type == pc::proto::REQUEST && n >= 1) {
            const uint8_t sub = p[0];
            const uint8_t* d = p + 1;
            const uint32_t dn = n - 1;
            if (sub == pc::proto::REQ_TASK_LIST) {
                auto tasks = pc::snapshotTasks();
                proto::Packet pkt(proto::RESPONSE);
                pkt.u8(pc::proto::RSP_TASK_DATA);
                pkt.u32((uint32_t)tasks.size());
                for (const auto& t : tasks) {
                    pkt.u32(t.pid);
                    pkt.u8((uint8_t)t.name.size());
                    pkt.bytes(t.name.data(), (uint32_t)t.name.size());
                    pkt.u32(t.cpuPercent);
                    pkt.u64(t.memoryBytes);
                    pkt.u8((uint8_t)t.path.size());
                    pkt.bytes(t.path.data(), (uint32_t)t.path.size());
                    pkt.u8(t.responsive ? 1 : 0);
                }
                net.sendRaw(std::move(pkt.finish()));
                logf("task: sent %u processes", (uint32_t)tasks.size());
                return;
            }
            if (sub == pc::proto::REQ_TASK_END && dn >= 4) {
                const uint32_t pid = pc::proto::getU32BE(d, 0);
                const bool ok = pc::endTask(pid);
                proto::Packet r(proto::RESPONSE);
                r.u8(pc::proto::RSP_TASK_END);
                r.u32(pid);
                r.u8(ok ? 1 : 0);
                net.sendRaw(std::move(r.finish()));
                logf("task: end pid %u -> %s", pid, ok ? "ok" : "denied");
                return;
            }
            if (sub == pc::proto::REQ_LIST_DIR) {
                std::string path((const char*)d, dn);
                if (path.find("..") != std::string::npos) {
                    logf("input: rejected path traversal attempt");
                    return;
                }
                if (path.empty()) {
                    char buf[MAX_PATH]; GetEnvironmentVariableA("USERPROFILE", buf, MAX_PATH); path = buf;
                }
                std::vector<std::pair<int, std::pair<uint64_t, std::string>>> entries;
                WIN32_FIND_DATAA fd;
                std::string glob = path;
                if (!glob.empty() && glob.back() != '\\' && glob.back() != '/') glob += "\\";
                glob += "*";
                HANDLE h = FindFirstFileA(glob.c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        std::string name = fd.cFileName;
                        if (name == "." || name == "..") continue;
                        int t = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
                        uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                        entries.push_back({ t, { sz, name } });
                    } while (FindNextFileA(h, &fd));
                    FindClose(h);
                }
                proto::Packet pkt(proto::RESPONSE);
                pkt.u8(pc::proto::RSP_DIR_LIST);
                pkt.u32((uint32_t)entries.size());
                for (auto& e : entries) {
                    pkt.u8((uint8_t)e.first);
                    pkt.u64(e.second.first);
                    pkt.u16((uint16_t)e.second.second.size());
                    pkt.bytes(e.second.second.data(), e.second.second.size());
                }
                net.sendRaw(std::move(pkt.finish()));
                return;
            }
            if (sub == pc::proto::REQ_GET_FILE) {
                std::string path((const char*)d, dn);
                FILE* f = fopen(path.c_str(), "rb");
                proto::Packet pkt(proto::RESPONSE);
                pkt.u8(pc::proto::RSP_FILE_DATA);
                if (!f) {
                    pkt.u32(0); pkt.u64(0);
                    net.sendRaw(std::move(pkt.finish()));
                    return;
                }
                fseek(f, 0, SEEK_END);
                long sz = ftell(f);
                fseek(f, 0, SEEK_SET);
                std::vector<uint8_t> data(sz > 0 ? (size_t)sz : 0);
                if (sz > 0) fread(data.data(), 1, data.size(), f);
                fclose(f);
                pkt.u32((uint32_t)path.size());
                pkt.bytes(path.data(), path.size());
                pkt.u64((uint64_t)sz);
                pkt.bytes(data.data(), data.size());
                net.sendRaw(std::move(pkt.finish()));
                return;
            }
            if (sub == pc::proto::REQ_PUT_FILE && dn >= 8) {
                const uint32_t plen = pc::proto::getU32BE(d, 0);
                if (plen == 0 || plen + 12 > dn) {
                    proto::Packet x(proto::RESPONSE); x.u8(pc::proto::RSP_PUT_ACK); x.u8(0);
                    net.sendRaw(std::move(x.finish()));
                    return;
                }
                std::string path((const char*)(d + 4), plen);
                uint64_t sz = 0;
                memcpy(&sz, d + 4 + plen, 8);
                const uint8_t* filedata = d + 4 + plen + 8;
                const uint32_t avail = dn - (4 + plen + 8);
                const uint32_t toWrite = (uint32_t)(sz < avail ? sz : avail);
                FILE* f = fopen(path.c_str(), "wb");
                uint8_t ok = 0;
                if (f) {
                    fwrite(filedata, 1, toWrite, f);
                    fclose(f);
                    ok = 1;
                }
                proto::Packet pkt(proto::RESPONSE);
                pkt.u8(pc::proto::RSP_PUT_ACK);
                pkt.u8(ok);
                net.sendRaw(std::move(pkt.finish()));
                return;
            }
            return;
        }

        // ---- session report: the client states what its decoder can do ----
        if (type == pc::proto::SESSION && n >= 50) {
            const uint8_t* d = p;
            const uint32_t reqW = pc::proto::getU32BE(d + 40, 0);
            const uint32_t reqH = pc::proto::getU32BE(d + 44, 0);
            const uint8_t cursorCap = d[37];
            logf("session: client wants %ux%u, cursor capability %u", reqW, reqH, cursorCap);
            if (reqW > 0 && reqH > 0 && (reqW != g_clientW || reqH != g_clientH)) {
                g_clientW = reqW;
                g_clientH = reqH;
                g_requestedSize.store(1);
                MftEncoder* e = g_encoder.load();
                if (e) e->stop();
            }
            return;
        }
    });

    if (!opt.dump) {
        if (!net.start(opt.port)) { logf("fatal: cannot listen on %u", opt.port); return 1; }
    }

    // ---- UDP discovery beacon, 2 Hz ----
    std::thread beacon;
    if (!opt.dump) {
        beacon = std::thread([&] {
            SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (s == INVALID_SOCKET) return;
            int yes = 1;
            setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes));
            char host[128] = "pc";
            gethostname(host, sizeof(host));
            while (!g_stop) {
                char msg[192];
                int n = snprintf(msg, sizeof(msg), "PCREMOTE %u %s", (unsigned)opt.port, host);
                sockaddr_in b{};
                b.sin_family = AF_INET;
                b.sin_port = htons(8889);
                b.sin_addr.s_addr = INADDR_BROADCAST;
                sendto(s, msg, n, 0, (sockaddr*)&b, sizeof(b));
                Sleep(2000);
            }
            closesocket(s);
        });
    }

    // ---- cursor channel, 30 Hz ---- delivers positions in 0..1 of the
    // captured monitor so the client can draw its own pointer overlay.
    std::atomic<int>      curOriginX{ 0 }, curOriginY{ 0 };
    std::atomic<uint32_t> curW{ 1920 }, curH{ 1080 };
    // Dead-man's switch disabled: the session persists until the client
    // explicitly disconnects (user clicks "Disconnect from PC"). This matches
    // the requirement that the PC screen stays live for as long as the user
    // wants, regardless of input activity.

    std::thread cursorThread;
    if (!opt.dump) {
        cursorThread = std::thread([&] {
            int lastX = -1, lastY = -1;
            uint32_t lastFlags = 0xFFFFFFFF;
            HCURSOR lastShape = nullptr;
            while (!g_stop) {
                // A fresh connection — or a client that just reopened the remote
                // screen — has seen nothing yet. Forget what was already sent so
                // the position and the bitmap are pushed once more: the pointer
                // is stationary most of the time, and a change-only channel
                // would otherwise stay silent until it happened to move.
                if (!net.connected() || g_wantShape.exchange(false)) {
                    lastX = lastY = -1;
                    lastFlags = 0xFFFFFFFF;
                    lastShape = nullptr;
                }
                CURSORINFO ci{}; ci.cbSize = sizeof(ci);
                if (GetCursorInfo(&ci)) {
                    if (ci.ptScreenPos.x != lastX || ci.ptScreenPos.y != lastY || ci.flags != lastFlags) {
                        lastX = ci.ptScreenPos.x; lastY = ci.ptScreenPos.y; lastFlags = ci.flags;
                        float nx = (float)(ci.ptScreenPos.x - curOriginX.load()) / (float)curW.load();
                        float ny = (float)(ci.ptScreenPos.y - curOriginY.load()) / (float)curH.load();
                        net.sendCursor(nx, ny, ci.flags);
                        if (host.connected()) host.sendCursor(nx, ny, ci.flags);
                    }

                    // The pointer changes shape without moving: a link turning
                    // into a hand, a window edge, a busy spinner. The HANDLE is
                    // the identity Windows uses, so watch it rather than pixels.
                    if (ci.hCursor != lastShape) {
                        CursorShape shape;
                        if (captureCursorShape(shape)) {
                            lastShape = ci.hCursor;
                            net.sendCursorShape(shape);
                        }
                    }
                }
                Sleep(33);
            }
        });
    }

    // ---- audio channel: WASAPI loopback -> PCM over TCP ----
    std::thread audioThread;
    uint32_t audioSeq = 0;
    if (!opt.dump) {
        audioThread = std::thread([&] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            bool coInited = SUCCEEDED(hr);

            IMMDeviceEnumerator* en = nullptr;
            IMMDevice* dev = nullptr;
            IAudioClient* client = nullptr;
            IAudioCaptureClient* capture = nullptr;
            WAVEFORMATEX* pwfx = nullptr;

            auto cleanup = [&] {
                if (capture) capture->Release();
                if (client) { client->Stop(); client->Release(); }
                if (dev) dev->Release();
                if (en) en->Release();
                if (pwfx) CoTaskMemFree(pwfx);
                if (coInited) CoUninitialize();
            };

            hr = CoCreateInstance(pc::g::clsid_mmdevice_enumerator, nullptr, CLSCTX_ALL,
                                 pc::g::iid_mmdevice_enumerator, (void**)&en);
            if (FAILED(hr) || !en) { logf("audio: enumerator hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
            if (FAILED(hr) || !dev) { logf("audio: no render endpoint hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            hr = dev->Activate(pc::g::iid_audio_client, CLSCTX_ALL, nullptr, (void**)&client);
            if (FAILED(hr) || !client) { logf("audio: activate hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            hr = client->GetMixFormat(&pwfx);
            if (FAILED(hr) || !pwfx) { logf("audio: GetMixFormat hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            // Shared mode, loopback capture.
            REFERENCE_TIME bufferDuration = 100000; // 10 ms
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_LOOPBACK,
                                    bufferDuration * 10, 0, pwfx, nullptr);
            if (FAILED(hr)) { logf("audio: Initialize hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            UINT32 bufferFrames = 0;
            client->GetBufferSize(&bufferFrames);

            hr = client->GetService(__uuidof(IAudioCaptureClient), (void**)&capture);
            if (FAILED(hr) || !capture) { logf("audio: GetService hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            // Describe the stream to the client as 16-bit PCM.
            uint32_t sampleRate = pwfx->nSamplesPerSec;
            uint8_t channels = (uint8_t)pwfx->nChannels;
            net.sendAudioConfig(sampleRate, channels, 16);

            hr = client->Start();
            if (FAILED(hr)) { logf("audio: Start hr=0x%08lx", (unsigned long)hr); cleanup(); return; }

            logf("audio: loopback %u Hz %u ch -> PCM16", sampleRate, channels);

            const bool isFloat = (pwfx->wBitsPerSample == 32);
            while (!g_stop) {
                UINT32 packetFrames = 0;
                hr = capture->GetNextPacketSize(&packetFrames);
                if (FAILED(hr)) break;
                if (packetFrames == 0) { Sleep(5); continue; }

                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;

                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                    // Convert to int16 PCM.
                    size_t nSamples = (size_t)frames * channels;
                    std::vector<int16_t> pcm(nSamples);
                    if (isFloat) {
                        const float* f = (const float*)data;
                        for (size_t i = 0; i < nSamples; i++) {
                            float v = f[i];
                            if (v > 1.0f) v = 1.0f; if (v < -1.0f) v = -1.0f;
                            pcm[i] = (int16_t)(v * 32767.0f);
                        }
                    } else if (pwfx->wBitsPerSample == 16) {
                        memcpy(pcm.data(), data, nSamples * sizeof(int16_t));
                    } else {
                        // Fallback: zero-fill.
                        memset(pcm.data(), 0, nSamples * sizeof(int16_t));
                    }
                    net.sendAudioFrame(audioSeq++, (uint64_t)pc::nowUs(),
                                       (const uint8_t*)pcm.data(), (uint32_t)(nSamples * sizeof(int16_t)));
                }
                capture->ReleaseBuffer(frames);
            }

            client->Stop();
            cleanup();
        });
    }

    const int64_t startUs = (int64_t)pc::nowUs();
    uint32_t seq = 0;
    uint32_t encFrames = 0;
    uint32_t consecutiveDead = 0;
    bool resendConfig = false;
    uint32_t cfgW = 0, cfgH = 0;
    int cfgCodec = 0;
    std::vector<uint8_t> cfgCsd;

    while (!g_stop) {
        pc::DdaCapture cap;
        if (!cap.init(opt.monitor)) { logf("fatal: capture init failed"); break; }

        pc::MftEncoder::Config ecfg;
        ecfg.w = cap.width();
        ecfg.h = cap.height();
        ecfg.fps = opt.fps;
        ecfg.keyintSec = opt.keyint;
        ecfg.bitrate = opt.bitrate;
        // The client can ask for a different codec while the pipeline runs.
        int wantCodec = opt.codec;
        int reqCodec = g_requestedCodec.exchange(-1);
        if (reqCodec >= 0) wantCodec = reqCodec;
        ecfg.codec = wantCodec;
        ecfg.allowHardware = !opt.software;

        pc::MftEncoder enc;
        if (!enc.init(cap.device(), cap.context(), ecfg)) { logf("fatal: encoder init failed"); break; }
        g_encoder.store(&enc);

        injector.setMonitorOrigin(cap.rect().l, cap.rect().t, (int)cap.width(), (int)cap.height());
        curOriginX.store(cap.rect().l);
        curOriginY.store(cap.rect().t);
        curW.store(cap.width());
        curH.store(cap.height());
        uint32_t keepW = cap.width(), keepH = cap.height();
        auto monitors = pc::enumerateMonitors();

        logf("pipeline up: capture %ux%u at (%ld,%ld)", ecfg.w, ecfg.h,
             (long)cap.rect().l, (long)cap.rect().t);

        auto capture = [&](ID3D11Texture2D** tex, int64_t* pts, uint32_t* w, uint32_t* h) -> bool {
            // Keep the frame loop at the target rate even when the desktop is
            // static: acquire with a short timeout, reuse the last copy.
            DXGI_OUTDUPL_FRAME_INFO info{};
            ID3D11Texture2D* t = nullptr;
            HRESULT hr = cap.acquire(&t, &info, 16);
            *w = keepW; *h = keepH;
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) return false;
            if (hr == DXGI_ERROR_ACCESS_LOST) { logf("capture: access lost"); g_stop = true; enc.stop(); return false; }
            if (FAILED(hr)) return false;

            cap.releaseFrame();
            *tex = t;
            *pts = (int64_t)pc::nowUs();
            return true;
        };

        auto onCsd = [&](const uint8_t* csd, uint32_t n, int codec) {
            cfgW = keepW; cfgH = keepH; cfgCodec = codec;
            cfgCsd.assign(csd, csd + n);
            resendConfig = true;
            logf("csd: %u bytes (codec %d)", n, codec);
        };

        auto onOutput = [&](const uint8_t* data, uint32_t size) {
            encFrames++;
            if (g_dump) {
                fwrite(data, 1, size, g_dump);
                fflush(g_dump);
            } else {
                if (resendConfig) {
                    resendConfig = false;
                    net.sendConfig(cfgW, cfgH, cfgCodec, cfgCsd.data(), (uint32_t)cfgCsd.size());
                }
                net.sendFrame(seq++, (uint64_t)pc::nowUs(), data, size);

                // Tell a newly connected client what the displays are.
                bool netLinked = net.connected();
                if (netLinked != netWasConnected) {
                    netWasConnected = netLinked;
                    if (netLinked) {
                        net.sendConfig(cfgW, cfgH, cfgCodec, cfgCsd.data(), (uint32_t)cfgCsd.size());
                        net.sendMonitors(monitors);
                        logf("net: stream info and %u monitor(s) sent", (uint32_t)monitors.size());
                    }
                }

                // Host link: announce the session when a client arrives, then
                // stream the access units in host frame format.
                bool linked = host.connected();
                if (linked != hostWasConnected) {
                    hostWasConnected = linked;
                    if (linked) {
                        host.sendSessionStart(cfgCodec, 0);
                        host.sendMonitors(monitors);
                        logf("hostlink: session start sent (codec %d)", cfgCodec);
                    }
                }
                if (linked) host.sendVideoFrame(data, size);
            }
            if (opt.frames > 0 && (int)encFrames >= opt.frames) g_stop = true;
            if (opt.seconds > 0 && (pc::nowUs() - (uint64_t)startUs) > (uint64_t)opt.seconds * 1000000ull)
                g_stop = true;
            if (g_stop) enc.stop();
        };

        const uint32_t framesBefore = encFrames;
        enc.run(capture, onOutput, onCsd);
        g_encoder.store(nullptr);

        bool rebuild = false;
        enc.shutdown();
        cap.shutdown();

        // A pipeline that dies before emitting a single frame is not going to
        // recover by itself: count it, back off, and give up instead of
        // respawning every 500 ms into the same wall.
        if (encFrames == framesBefore) {
            if (++consecutiveDead >= 5) {
                logf("fatal: pipeline failed %u times without producing a frame, giving up",
                     consecutiveDead);
                break;
            }
        } else {
            consecutiveDead = 0;
        }

        if (!g_stop && opt.seconds == 0 && opt.frames == 0) rebuild = true;
        if (!rebuild) break;
        Sleep(consecutiveDead ? (DWORD)(500 * consecutiveDead) : 500);
    }

    g_stop = true;
    // watchdogThread removed; nothing to join.
    if (beacon.joinable()) beacon.join();
    if (cursorThread.joinable()) cursorThread.join();
    if (audioThread.joinable()) audioThread.join();
    host.stop();
    net.stop();

    if (g_dump) { fclose(g_dump); g_dump = nullptr; }

    timeEndPeriod(1);
    CoUninitialize();
    logf("shutdown complete");
    return 0;
}
