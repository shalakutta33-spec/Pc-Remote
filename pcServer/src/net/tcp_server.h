#pragma once
#include "../common.h"
#include "../capture/dda.h"
#include "../capture/cursor_shape.h"
#include "protocol.h"

#include <chrono>
#include <condition_variable>
#include <deque>

namespace pc {

class TcpServer {
public:
    using InputCb = std::function<void(uint8_t type, const uint8_t* payload, uint32_t size)>;

    ~TcpServer();

    bool start(uint16_t port);
    void stop();

    void setToken(const std::string& t) { token_ = t; }
    bool authRequired() const { return !token_.empty(); }

    void setOnInput(InputCb cb) { onInput_ = std::move(cb); }
    bool connected() const { return client_.load() != (SOCKET)INVALID_SOCKET; }

    bool sendFrame(uint32_t seq, uint64_t ptsUs, const uint8_t* data, uint32_t size);
    bool sendConfig(uint32_t w, uint32_t h, int codec, const uint8_t* csd, uint32_t csdSize);
    bool sendCursor(float x, float y, uint32_t flags);
    bool sendCursorShape(const CursorShape& shape);
    bool sendMonitors(const std::vector<MonitorInfo>& monitors);
    bool sendAudioConfig(uint32_t sampleRate, uint8_t channels, uint8_t bits);
    bool sendAudioFrame(uint32_t seq, uint64_t ptsUs, const uint8_t* data, uint32_t size);
    bool sendRaw(std::vector<uint8_t>&& packet);

private:
    void acceptLoop();
    void recvLoop(SOCKET s);
    void sendLoop();
    void enqueue(std::vector<uint8_t>&& pkt);
    void setClient(SOCKET s);

    SOCKET              listen_ = INVALID_SOCKET;
    std::atomic<SOCKET> client_{ (SOCKET)INVALID_SOCKET };
    std::thread         acceptThread_, recvThread_, sendThread_;

    std::mutex                        qMtx_;
    std::condition_variable           qCv_;
    std::deque<std::vector<uint8_t>>  queue_;
    size_t                            queuedBytes_ = 0;
    size_t                            maxQueuedBytes_ = 4 * 1024 * 1024;

    std::atomic<bool> quit_{false};
    InputCb           onInput_;
    std::string       token_;
};

} // namespace pc