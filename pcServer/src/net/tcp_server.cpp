#include "tcp_server.h"
#include "frame_codec.h"
#include "../util/log.h"

namespace pc {

TcpServer::~TcpServer() { stop(); }

void TcpServer::setClient(SOCKET s) {
    SOCKET prev = client_.exchange(s);
    if (prev != (SOCKET)INVALID_SOCKET && prev != s) closesocket(prev);
}

bool TcpServer::start(uint16_t port) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { logf("tcp: WSAStartup failed"); return false; }

    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_ == INVALID_SOCKET) { logf("tcp: socket() failed %d", WSAGetLastError()); return false; }

    int yes = 1;
    setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(listen_, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        logf("tcp: bind(%u) failed %d", port, WSAGetLastError());
        return false;
    }
    if (listen(listen_, 4) == SOCKET_ERROR) return false;

    quit_.store(false);
    acceptThread_ = std::thread(&TcpServer::acceptLoop, this);
    sendThread_ = std::thread(&TcpServer::sendLoop, this);
    logf("tcp: listening on 0.0.0.0:%u", port);
    return true;
}

void TcpServer::stop() {
    if (quit_.exchange(true)) return;
    qCv_.notify_all();

    if (listen_ != INVALID_SOCKET) { closesocket(listen_); listen_ = INVALID_SOCKET; }
    SOCKET c = client_.exchange((SOCKET)INVALID_SOCKET);
    if (c != (SOCKET)INVALID_SOCKET) closesocket(c);

    if (acceptThread_.joinable()) acceptThread_.join();
    if (recvThread_.joinable()) recvThread_.join();
    if (sendThread_.joinable()) sendThread_.join();
    WSACleanup();
}

void TcpServer::acceptLoop() {
    while (!quit_.load()) {
        sockaddr_in ca{};
        int cl = sizeof(ca);
        SOCKET s = accept(listen_, (sockaddr*)&ca, &cl);
        if (s == INVALID_SOCKET) {
            if (quit_.load()) return;
            continue;
        }

        int yes = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&yes, sizeof(yes));
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char*)&(yes = 512 * 1024), sizeof(yes));

        char ip[64] = "?";
        inet_ntop(AF_INET, &ca.sin_addr, ip, sizeof(ip));
        logf("tcp: client %s:%u connected", ip, ntohs(ca.sin_port));

        // Do not block the accept loop on the previous client: detach the
        // old receive thread and let it exit on its own when its socket
        // closes. Joining here could stall the whole server if the previous
        // client never sent anything.
        if (recvThread_.joinable()) recvThread_.detach();
        recvThread_ = std::thread(&TcpServer::recvLoop, this, s);
    }
}

void TcpServer::recvLoop(SOCKET s) {
    std::vector<uint8_t> payload;
    bool promoted = false;
    bool authed = token_.empty();

    auto readExact = [&](void* dst, size_t n) -> bool {
        uint8_t* p = (uint8_t*)dst;
        size_t got = 0;
        while (got < n) {
            int r = recv(s, (char*)p + got, (int)(n - got), 0);
            if (r <= 0) return false;
            got += (size_t)r;
        }
        return true;
    };

    while (!quit_.load()) {
        uint8_t hdr[4];
        if (!readExact(hdr, 4)) break;

        uint32_t len = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) |
                       ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];
        if (len == 0 || len > (1u << 24)) { logf("tcp: bad packet length %u", len); break; }

        // The body is `len` bytes: the type byte plus the payload. Reading
        // len-1 left one byte behind and desynced the whole stream.
        payload.resize(len);
        if (!payload.empty() && !readExact(payload.data(), payload.size())) break;

        const uint8_t type = payload[0];
        if (!token_.empty() && !authed) {
            if (type != pc::proto::AUTH) {
                logf("auth: expected AUTH, got 0x%02x, closing", type);
                break;
            }
            std::string tok(reinterpret_cast<const char*>(payload.data() + 1), payload.size() - 1);
            const bool ok = (tok == token_);
            // Reply in the same frame format: u32 len | u8 type | payload.
            uint8_t reply[] = { 0, 0, 0, 2, pc::proto::AUTH, ok ? (uint8_t)0 : (uint8_t)1 };
            send(s, reinterpret_cast<const char*>(reply), sizeof(reply), 0);
            if (!ok) { logf("auth: bad token"); break; }
            logf("auth: accepted");
            authed = true;
            continue;
        }
        if (!promoted && type == pc::proto::SESSION) {
            promoted = true;
            setClient(s);
        }
        if (onInput_) {
            logf("tcp: recv type=0x%02x len=%u", type, len);
            onInput_(type, payload.data() + 1, (uint32_t)payload.size() - 1);
        }
    }

    logf("tcp: client disconnected");
    SOCKET expected = s;
    client_.compare_exchange_strong(expected, (SOCKET)INVALID_SOCKET);
    closesocket(s);
}

void TcpServer::enqueue(std::vector<uint8_t>&& pkt) {
    std::lock_guard<std::mutex> lk(qMtx_);
    queuedBytes_ += pkt.size();
    queue_.push_back(std::move(pkt));

    // Keep the queue shallow: drop the oldest entries instead of growing
    // latency without bound when the link stalls.
    while (queuedBytes_ > maxQueuedBytes_ && queue_.size() > 1) {
        queuedBytes_ -= queue_.front().size();
        queue_.pop_front();
    }
    qCv_.notify_one();
}

void TcpServer::sendLoop() {
    while (!quit_.load()) {
        std::vector<uint8_t> pkt;
        {
            std::unique_lock<std::mutex> lk(qMtx_);
            qCv_.wait_for(lk, std::chrono::milliseconds(200), [&] {
                return quit_.load() || !queue_.empty();
            });
            if (quit_.load()) return;
            if (queue_.empty()) continue;
            pkt = std::move(queue_.front());
            queue_.pop_front();
            queuedBytes_ -= pkt.size();
        }

        SOCKET c = client_.load();
        if (c == (SOCKET)INVALID_SOCKET) continue;

        size_t sent = 0;
        while (sent < pkt.size()) {
            int r = send(c, (const char*)pkt.data() + sent, (int)(pkt.size() - sent), 0);
            if (r <= 0) { setClient((SOCKET)INVALID_SOCKET); closesocket(c); break; }
            sent += (size_t)r;
        }
    }
}

bool TcpServer::sendRaw(std::vector<uint8_t>&& packet) {
    if (!connected()) return false;
    if (packet.size() >= 5) {
        logf("tcp: send type=0x%02x bytes=%u", packet[4], (uint32_t)packet.size() - 5);
    }
    enqueue(std::move(packet));
    return true;
}

bool TcpServer::sendFrame(uint32_t seq, uint64_t ptsUs, const uint8_t* data, uint32_t size) {
    (void)seq; (void)ptsUs;
    if (!connected() || !data || size == 0) return false;
    return sendRaw(pc::encodeFrame(proto::VIDEO_FRAME, data, size));
}

bool TcpServer::sendConfig(uint32_t w, uint32_t h, int codec, const uint8_t* csd, uint32_t csdSize) {
    (void)csd; (void)csdSize;
    uint8_t body[5];
    body[0] = (uint8_t)codec;
    proto::putU16BE(body, 1, (uint16_t)w);
    proto::putU16BE(body, 3, (uint16_t)h);
    return sendRaw(pc::encodeFrame(proto::STREAM_INFO, body, sizeof(body)));
}

bool TcpServer::sendCursor(float x, float y, uint32_t flags) {
    uint8_t body[12];
    proto::putF32BE(body, 0, x);
    proto::putF32BE(body, 4, y);
    proto::putU32BE(body, 8, flags);
    return sendRaw(pc::encodeFrameSub(proto::DEVICE_STATUS, proto::DS_CURSOR_POS, body, sizeof(body)));
}

bool TcpServer::sendCursorShape(const CursorShape& shape) {
    if (!shape.valid()) return false;
    proto::Packet p(proto::DEVICE_STATUS);
    p.u8(proto::DS_CURSOR_SHAPE);
    p.u16(shape.w);
    p.u16(shape.h);
    p.u16(shape.hotX);
    p.u16(shape.hotY);
    p.bytes(shape.rgba.data(), shape.rgba.size());
    return sendRaw(std::move(p.finish()));
}

bool TcpServer::sendMonitors(const std::vector<MonitorInfo>& monitors) {
    proto::Packet p(proto::DEVICE_STATUS);
    p.u8(proto::DS_MONITORS);
    p.u32((uint32_t)monitors.size());
    for (const auto& m : monitors) {
        p.u32((uint32_t)m.index);
        p.u32(m.primary ? 1u : 0u);
        p.i32(m.rect.l); p.i32(m.rect.t); p.i32(m.rect.r); p.i32(m.rect.b);
    }
    return sendRaw(std::move(p.finish()));
}

bool TcpServer::sendAudioConfig(uint32_t sampleRate, uint8_t channels, uint8_t bits) {
    uint8_t body[6];
    proto::putU32BE(body, 0, sampleRate);
    body[4] = channels;
    body[5] = bits;
    return sendRaw(pc::encodeFrameSub(proto::AUDIO_STATUS, proto::AS_SPEAKER_FORMAT, body, sizeof(body)));
}

bool TcpServer::sendAudioFrame(uint32_t seq, uint64_t ptsUs, const uint8_t* data, uint32_t size) {
    if (!connected() || !data || size == 0) return false;
    proto::Packet p(proto::AUDIO_FRAME);
    p.u32(seq);
    p.u64(ptsUs);
    p.bytes(data, size);
    return sendRaw(std::move(p.finish()));
}

} // namespace pc
