#pragma once
#include "../common.h"
#include "../capture/dda.h"
#include "frame_codec.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace pc {

// ---------------------------------------------------------------------------
// HostLink — the host side of the host link.
//
// Three sockets:
//   UDP 28451  discovery: answers the announce packet sent by a client
//   UDP 28454  connect handshake: answers the probe, replies 126 (ready)
//   TCP 28460  the bulk stream, in host frame format
//
// The bulk stream carries host frames:
//   type 0x01  session start   (codec index, cursor capability)
//   type 0x05  video frame     (the access unit, no header)
//   type 0x04  device status   (sub 0x0B monitor list, sub 0x07 cursor)
// ---------------------------------------------------------------------------

class HostLink {
public:
    using InputCb = std::function<void(uint8_t type, const uint8_t* payload, uint32_t size)>;

    ~HostLink();

    bool start(uint16_t tcpPort = msg::PORT_LINK_TCP,
               uint16_t handshakePort = msg::PORT_HANDSHAKE,
               uint16_t discoveryPort = msg::PORT_LINK_UDP);
    void stop();

    void setOnInput(InputCb cb) { onInput_ = std::move(cb); }

    bool connected() const { return client_.load() != (SOCKET)INVALID_SOCKET; }

    // Outbound messages.
    bool sendSessionStart(int codecIndex, uint8_t cursorCapability);
    bool sendVideoFrame(const uint8_t* data, uint32_t size);
    bool sendMonitors(const std::vector<MonitorInfo>& monitors);
    bool sendCursor(float x, float y, uint32_t flags);
    bool sendRaw(std::vector<uint8_t>&& frame);

    // Host identity used by the discovery reply.
    void setHostName(const std::string& name) { hostName_ = name; }
    void setHardwareId(const uint8_t id[8]) { std::memcpy(hardwareId_, id, 8); }

private:
    void acceptLoop();
    void recvLoop(SOCKET s);
    void sendLoop();
    void udpLoop(SOCKET s, bool handshake);
    void enqueue(std::vector<uint8_t>&& pkt);
    void setClient(SOCKET s);
    std::vector<uint8_t> buildIdentity() const;

    SOCKET              listen_ = INVALID_SOCKET;
    SOCKET              handshakeSock_ = INVALID_SOCKET;
    SOCKET              discoverySock_ = INVALID_SOCKET;
    std::atomic<SOCKET> client_{ (SOCKET)INVALID_SOCKET };

    std::thread acceptThread_, recvThread_, sendThread_, handshakeThread_, discoveryThread_;

    std::mutex                        qMtx_;
    std::condition_variable           qCv_;
    std::deque<std::vector<uint8_t>>  queue_;
    size_t                            queuedBytes_ = 0;
    size_t                            maxQueuedBytes_ = 4 * 1024 * 1024;

    std::atomic<bool> quit_{false};
    InputCb           onInput_;

    std::string hostName_ = "PC";
    uint8_t     hardwareId_[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

} // namespace pc
