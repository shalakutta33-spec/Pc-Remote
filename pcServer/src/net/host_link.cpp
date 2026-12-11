#include "host_link.h"
#include "../util/log.h"

#include <ws2tcpip.h>
#include <cstring>

namespace pc {

namespace {

// The announce a client sends while sweeping the network.
constexpr uint8_t ANNOUNCE[10] = {0x10, 0x04, 0, 0, 0, 0, 0, 0, 0, 0};

// The probe a client sends before opening the stream.
constexpr uint8_t PROBE[2] = {0x12, 0x01};

// Replies to the probe.
constexpr uint8_t REPLY_READY = 126;
constexpr uint8_t REPLY_SECOND_STEP = 127;

std::string utf16leWithBom(const std::string& s) {
    std::string out;
    out.push_back(static_cast<char>(0xFF));
    out.push_back(static_cast<char>(0xFE));
    for (char c : s) out.push_back(0);
    for (char c : s) out.push_back(c);
    return out;
}

} // namespace

HostLink::~HostLink() { stop(); }

bool HostLink::start(uint16_t tcpPort, uint16_t handshakePort, uint16_t discoveryPort) {
    // Winsock may not be up yet if this link is opened before the other one.
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        logf("hostlink: WSAStartup failed %d", WSAGetLastError());
        return false;
    }

    // ---- TCP listener ----
    listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) { logf("hostlink: socket failed %d", WSAGetLastError()); return false; }
    BOOL yes = TRUE;
    ::setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(tcpPort);
    if (::bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        logf("hostlink: bind tcp %u failed %d", tcpPort, WSAGetLastError());
        return false;
    }
    if (::listen(listen_, 4) == SOCKET_ERROR) { logf("hostlink: listen failed"); return false; }

    // ---- UDP handshake socket ----
    handshakeSock_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in haddr{};
    haddr.sin_family = AF_INET;
    haddr.sin_addr.s_addr = INADDR_ANY;
    haddr.sin_port = htons(handshakePort);
    ::setsockopt(handshakeSock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    if (::bind(handshakeSock_, reinterpret_cast<sockaddr*>(&haddr), sizeof(haddr)) == SOCKET_ERROR) {
        logf("hostlink: bind udp %u failed %d", handshakePort, WSAGetLastError());
    }

    // ---- UDP discovery socket ----
    discoverySock_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in daddr{};
    daddr.sin_family = AF_INET;
    daddr.sin_addr.s_addr = INADDR_ANY;
    daddr.sin_port = htons(discoveryPort);
    ::setsockopt(discoverySock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
    if (::bind(discoverySock_, reinterpret_cast<sockaddr*>(&daddr), sizeof(daddr)) == SOCKET_ERROR) {
        logf("hostlink: bind udp %u failed %d", discoveryPort, WSAGetLastError());
    }

    quit_ = false;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    sendThread_ = std::thread([this] { sendLoop(); });
    if (handshakeSock_ != INVALID_SOCKET)
        handshakeThread_ = std::thread([this] { udpLoop(handshakeSock_, true); });
    if (discoverySock_ != INVALID_SOCKET)
        discoveryThread_ = std::thread([this] { udpLoop(discoverySock_, false); });

    logf("hostlink: listening tcp %u, handshake udp %u, discovery udp %u", tcpPort, handshakePort, discoveryPort);
    return true;
}

void HostLink::stop() {
    if (quit_.exchange(true)) return;
    if (client_.load() != INVALID_SOCKET) { ::closesocket(client_.exchange(INVALID_SOCKET)); }
    if (listen_ != INVALID_SOCKET) { ::closesocket(listen_); listen_ = INVALID_SOCKET; }
    if (handshakeSock_ != INVALID_SOCKET) { ::closesocket(handshakeSock_); handshakeSock_ = INVALID_SOCKET; }
    if (discoverySock_ != INVALID_SOCKET) { ::closesocket(discoverySock_); discoverySock_ = INVALID_SOCKET; }
    qCv_.notify_all();
    if (acceptThread_.joinable()) acceptThread_.join();
    if (recvThread_.joinable()) recvThread_.join();
    if (sendThread_.joinable()) sendThread_.join();
    if (handshakeThread_.joinable()) handshakeThread_.join();
    if (discoveryThread_.joinable()) discoveryThread_.join();
}

void HostLink::acceptLoop() {
    while (!quit_) {
        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        SOCKET s = ::accept(listen_, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        if (s == INVALID_SOCKET) {
            if (quit_) break;
            Sleep(20);
            continue;
        }
        BOOL yes = TRUE;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
        setClient(s);
        char ip[64] = {0};
        ::inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        logf("hostlink: client connected from %s", ip);
        if (recvThread_.joinable()) recvThread_.join();
        recvThread_ = std::thread([this, s] { recvLoop(s); });
    }
}

void HostLink::setClient(SOCKET s) {
    SOCKET old = client_.exchange(s);
    if (old != INVALID_SOCKET && old != s) ::closesocket(old);
}

void HostLink::recvLoop(SOCKET s) {
    std::vector<uint8_t> buf(64 * 1024);
    std::vector<uint8_t> pending;
    while (!quit_ && client_.load() == s) {
        int n = ::recv(s, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0);
        if (n <= 0) break;
        pending.insert(pending.end(), buf.begin(), buf.begin() + n);

        size_t off = 0;
        while (pending.size() - off >= 2) {
            uint16_t len = static_cast<uint16_t>((pending[off] << 8) | pending[off + 1]);
            if (len == 0) { off += 2; continue; }
            size_t total = 2u + len;
            if (pending.size() - off < total) break;
            uint8_t type = pending[off + 2];
            const uint8_t* payload = pending.data() + off + 3;
            uint32_t size = len - 1;
            if (type == msg::FRAGMENT) {
                // Fragments are not reassembled on this side yet; skip them.
            } else if (onInput_) {
                onInput_(type, payload, size);
            }
            off += total;
        }
        if (off > 0) pending.erase(pending.begin(), pending.begin() + off);
    }
    if (client_.load() == s) {
        client_.exchange(INVALID_SOCKET);
        ::closesocket(s);
        logf("hostlink: client disconnected");
    }
}

void HostLink::udpLoop(SOCKET s, bool handshake) {
    uint8_t buf[2048];
    while (!quit_ && s != INVALID_SOCKET) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        int n = ::recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                           reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0) { Sleep(20); continue; }

        if (handshake) {
            if (n >= 2 && buf[0] == PROBE[0] && buf[1] == PROBE[1]) {
                uint8_t reply = REPLY_READY;
                ::sendto(s, reinterpret_cast<const char*>(&reply), 1, 0,
                         reinterpret_cast<sockaddr*>(&from), fromLen);
                char ip[64] = {0};
                ::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                logf("hostlink: handshake probe from %s -> ready", ip);
            }
        } else {
            if (n >= 2 && buf[0] == ANNOUNCE[0] && buf[1] == ANNOUNCE[1]) {
                auto id = buildIdentity();
                ::sendto(s, reinterpret_cast<const char*>(id.data()), static_cast<int>(id.size()), 0,
                         reinterpret_cast<sockaddr*>(&from), fromLen);
            }
        }
    }
}

std::vector<uint8_t> HostLink::buildIdentity() const {
    // 0x12, 0x04, 8 byte hardware id, u8 name length + UTF-16LE name,
    // u8 ascii length + ascii, u8 block length + block.
    std::string name = utf16leWithBom(hostName_);
    std::string ascii = hostName_;
    std::string block;
    block.resize(4);
    putU32BE(reinterpret_cast<uint8_t*>(&block[0]), 0, static_cast<uint32_t>(ascii.size()));
    block += ascii;

    std::vector<uint8_t> out;
    out.push_back(0x12);
    out.push_back(0x04);
    out.insert(out.end(), hardwareId_, hardwareId_ + 8);
    out.push_back(static_cast<uint8_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(static_cast<uint8_t>(ascii.size()));
    out.insert(out.end(), ascii.begin(), ascii.end());
    out.push_back(static_cast<uint8_t>(block.size()));
    out.insert(out.end(), block.begin(), block.end());
    return out;
}

bool HostLink::sendSessionStart(int codecIndex, uint8_t cursorCapability) {
    uint8_t payload[5] = {0x01, 0x00, cursorCapability, 0x00, static_cast<uint8_t>(codecIndex)};
    return sendRaw(encodeFrame(msg::SESSION_START, payload, sizeof(payload)));
}

bool HostLink::sendVideoFrame(const uint8_t* data, uint32_t size) {
    if (!data || size == 0) return false;
    return sendRaw(encodeFrame(msg::VIDEO_FRAME, data, size));
}

bool HostLink::sendMonitors(const std::vector<MonitorInfo>& monitors) {
    std::vector<uint8_t> body;
    body.push_back(msg::DS_MONITORS);
    putU32BE(body.data(), 0, 0); // placeholder for the count
    // The count sits after the sub-code; rebuild with the right layout.
    body.clear();
    body.push_back(msg::DS_MONITORS);
    std::vector<uint8_t> count(4);
    putU32BE(count.data(), 0, static_cast<uint32_t>(monitors.size()));
    body.insert(body.end(), count.begin(), count.end());
    for (const auto& m : monitors) {
        uint8_t rec[24];
        putU32BE(rec, 0, static_cast<uint32_t>(m.index));
        putU32BE(rec, 4, m.primary ? 1u : 0u);
        putU32BE(rec, 8, static_cast<uint32_t>(m.rect.l));
        putU32BE(rec, 12, static_cast<uint32_t>(m.rect.t));
        putU32BE(rec, 16, static_cast<uint32_t>(m.rect.r));
        putU32BE(rec, 20, static_cast<uint32_t>(m.rect.b));
        body.insert(body.end(), rec, rec + sizeof(rec));
    }
    return sendRaw(encodeFrame(msg::DEVICE_STATUS, body.data(), static_cast<uint32_t>(body.size())));
}

bool HostLink::sendCursor(float x, float y, uint32_t flags) {
    uint8_t payload[12];
    putF32BE(payload, 0, x);
    putF32BE(payload, 4, y);
    putU32BE(payload, 8, flags);
    return sendRaw(encodeFrameSub(msg::DEVICE_STATUS, msg::DS_CURSOR_POS, payload, sizeof(payload)));
}

bool HostLink::sendRaw(std::vector<uint8_t>&& frame) {
    enqueue(std::move(frame));
    return true;
}

void HostLink::enqueue(std::vector<uint8_t>&& pkt) {
    {
        std::lock_guard<std::mutex> lk(qMtx_);
        // Drop the oldest when the queue is over the limit, so a stalled
        // client cannot make the encoder back up.
        while (queuedBytes_ + pkt.size() > maxQueuedBytes_ && !queue_.empty()) {
            queuedBytes_ -= queue_.front().size();
            queue_.pop_front();
        }
        queuedBytes_ += pkt.size();
        queue_.push_back(std::move(pkt));
    }
    qCv_.notify_one();
}

void HostLink::sendLoop() {
    while (!quit_) {
        std::vector<uint8_t> pkt;
        {
            std::unique_lock<std::mutex> lk(qMtx_);
            qCv_.wait_for(lk, std::chrono::milliseconds(200), [this] { return quit_ || !queue_.empty(); });
            if (queue_.empty()) continue;
            pkt = std::move(queue_.front());
            queue_.pop_front();
            queuedBytes_ -= pkt.size();
        }
        SOCKET s = client_.load();
        if (s == INVALID_SOCKET) continue;
        uint32_t sent = 0;
        while (sent < pkt.size()) {
            int n = ::send(s, reinterpret_cast<const char*>(pkt.data() + sent),
                           static_cast<int>(pkt.size() - sent), 0);
            if (n <= 0) break;
            sent += static_cast<uint32_t>(n);
        }
    }
}

} // namespace pc
