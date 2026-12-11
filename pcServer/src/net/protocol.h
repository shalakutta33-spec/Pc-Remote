#pragma once
#include "../common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace pc {

namespace proto {

// server -> client
constexpr uint8_t STREAM_INFO   = 0x01;  // u8 codec | u16 w | u16 h
constexpr uint8_t AUDIO_STATUS  = 0x02;  // u8 sub | ...
constexpr uint8_t DEVICE_STATUS = 0x04;  // u8 sub | ...
constexpr uint8_t VIDEO_FRAME   = 0x05;  // the access unit
constexpr uint8_t AUDIO_FRAME   = 0x07;  // u32 seq | u64 pts | PCM
constexpr uint8_t CAPS          = 0x0A;  // utf8 json

// client -> server
constexpr uint8_t SESSION = 0x20;  // the session report, 50 bytes
constexpr uint8_t INPUT   = 0x21;  // u8 kind | data
constexpr uint8_t CONTROL = 0x22;  // u8 sub | data
constexpr uint8_t REQUEST = 0x23;  // u8 sub | data

// server -> client replies
constexpr uint8_t RESPONSE = 0x24;  // u8 sub | data

// auth
constexpr uint8_t AUTH = 0x25;  // u32 tokenLen | utf8 token (client -> server)
                                 // u8 result | ... (server -> client)

// device status sub codes
constexpr uint8_t DS_CURSOR_POS = 0x07;  // f32 x | f32 y | u32 flags
constexpr uint8_t DS_MONITORS   = 0x0B;  // u32 count | { u32 id, u32 flags, i32 l,t,r,b }
constexpr uint8_t DS_CURSOR_SHAPE = 0x0C; // u16 w | u16 h | u16 hotX | u16 hotY | w*h*4 RGBA

// audio status sub codes
constexpr uint8_t AS_SPEAKER_FORMAT = 0x00;  // u32 sampleRate | u8 channels | u8 bits

// input kinds
constexpr uint8_t IN_TOUCHPAD  = 1;  // u8 count | 16 bytes per pointer
constexpr uint8_t IN_CURSOR    = 2;  // the cursor packet
constexpr uint8_t IN_KEY       = 3;  // u32 vk | u8 down
constexpr uint8_t IN_MOUSE_ABS = 4;  // f32 x | f32 y | u8 buttons
constexpr uint8_t IN_MOUSE_REL = 5;  // i32 dx | i32 dy
constexpr uint8_t IN_SCROLL    = 6;  // i32 delta
constexpr uint8_t IN_CLIPBOARD = 7;  // utf16le text
constexpr uint8_t IN_GAMEPAD   = 8;  // 15 byte controller report

// control sub codes
constexpr uint8_t CTL_KEYFRAME_REQUEST = 1;
constexpr uint8_t CTL_CODEC_SWITCH     = 2;  // u8 codec
constexpr uint8_t CTL_MONITOR_SWITCH   = 3;  // u8 index
constexpr uint8_t CTL_VOLUME           = 4;  // f32 level
constexpr uint8_t CTL_MEDIA_KEY        = 5;  // u8 key
constexpr uint8_t CTL_POWER            = 6;  // u8 action
constexpr uint8_t CTL_CURSOR_SHAPE_REQUEST = 7;  // no payload: resend the pointer bitmap

// request sub codes
constexpr uint8_t REQ_LIST_DIR = 1;  // utf8 path
constexpr uint8_t REQ_GET_FILE = 2;  // utf8 path
constexpr uint8_t REQ_PUT_FILE = 3;  // utf8 path | bytes
constexpr uint8_t REQ_TASK_LIST = 4;
constexpr uint8_t REQ_TASK_END  = 5;  // u32 pid

// response sub codes
constexpr uint8_t RSP_DIR_LIST   = 1;  // u32 count | { u8 type, u64 size, u16 nameLen, utf8 name }
constexpr uint8_t RSP_FILE_DATA  = 2;  // u32 pathLen | utf8 path | u64 size | bytes
constexpr uint8_t RSP_PUT_ACK    = 3;  // u8 ok
constexpr uint8_t RSP_TASK_DATA  = 4;  // u32 count | { u32 pid, u8 nameLen, utf8 name, u32 cpuPercent, u64 memoryBytes, u8 pathLen, utf8 path, u8 responsive }
constexpr uint8_t RSP_TASK_END   = 5;  // u32 pid | u8 ok

// codec indexes
constexpr int CODEC_H264 = 0;
constexpr int CODEC_HEVC = 1;
constexpr int CODEC_AV1  = 2;

// inline helpers
inline void putU16BE(uint8_t* p, uint32_t offset, uint16_t v) {
    p[offset + 0] = static_cast<uint8_t>(v >> 8);
    p[offset + 1] = static_cast<uint8_t>(v & 0xFF);
}
inline void putU32BE(uint8_t* p, uint32_t offset, uint32_t v) {
    p[offset + 0] = static_cast<uint8_t>(v >> 24);
    p[offset + 1] = static_cast<uint8_t>(v >> 16);
    p[offset + 2] = static_cast<uint8_t>(v >> 8);
    p[offset + 3] = static_cast<uint8_t>(v & 0xFF);
}
inline void putF32BE(uint8_t* p, uint32_t offset, float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof(bits));
    putU32BE(p, offset, bits);
}
inline uint32_t getU32BE(const uint8_t* p, uint32_t offset) {
    return (static_cast<uint32_t>(p[offset + 0]) << 24) |
           (static_cast<uint32_t>(p[offset + 1]) << 16) |
           (static_cast<uint32_t>(p[offset + 2]) << 8) |
           static_cast<uint32_t>(p[offset + 3]);
}
inline float getF32BE(const uint8_t* p, uint32_t offset) {
    uint32_t bits = getU32BE(p, offset);
    float v;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

// Builds one message.
class Packet {
public:
    explicit Packet(uint8_t type) : type_(type) { buf_.reserve(64); buf_.resize(1); buf_[0] = type; }
    void u8(uint8_t v)  { buf_.push_back(v); }
    void u16(uint16_t v) { uint8_t t[2]; putU16BE(t, 0, v); bytes(t, 2); }
    void u32(uint32_t v) { uint8_t t[4]; putU32BE(t, 0, v); bytes(t, 4); }
    void i32(int32_t v)  { u32((uint32_t)v); }
    void u64(uint64_t v) { for (int i = 0; i < 8; i++) buf_.push_back(static_cast<uint8_t>(v >> (i * 8))); }
    void f32(float v) { uint32_t bits; memcpy(&bits, &v, sizeof(bits)); u32(bits); }
    void bytes(const void* p, size_t n) { const uint8_t* s = (const uint8_t*)p; buf_.insert(buf_.end(), s, s + n); }
    std::vector<uint8_t>& finish() {
        const uint32_t len = static_cast<uint32_t>(buf_.size());
        std::vector<uint8_t> out;
        out.reserve(buf_.size() + 4);
        out.push_back(static_cast<uint8_t>(len >> 24));
        out.push_back(static_cast<uint8_t>(len >> 16));
        out.push_back(static_cast<uint8_t>(len >> 8));
        out.push_back(static_cast<uint8_t>(len));
        out.insert(out.end(), buf_.begin(), buf_.end());
        buf_.swap(out);
        return buf_;
    }
private:
    std::vector<uint8_t> buf_;
    uint8_t type_;
};

} // namespace proto
} // namespace pc
