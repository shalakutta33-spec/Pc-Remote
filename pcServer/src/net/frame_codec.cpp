#include "frame_codec.h"

#include <cstring>

namespace pc {

std::vector<uint8_t> encodeFrame(uint8_t type, const uint8_t* payload, uint32_t size) {
    // The length is 32 bit: an access unit can be larger than 64 KB.
    std::vector<uint8_t> out;
    out.reserve(4 + 1 + size);
    out.resize(4);
    out.push_back(type);
    if (size && payload) out.insert(out.end(), payload, payload + size);
    putU32BE(out.data(), 0, 1 + size);
    return out;
}

std::vector<uint8_t> encodeFrameSub(uint8_t type, uint8_t sub, const uint8_t* payload, uint32_t size) {
    std::vector<uint8_t> body;
    body.reserve(1 + size);
    body.push_back(sub);
    if (size && payload) body.insert(body.end(), payload, payload + size);
    return encodeFrame(type, body.data(), static_cast<uint32_t>(body.size()));
}

void putU16BE(uint8_t* p, uint32_t offset, uint16_t v) {
    p[offset + 0] = static_cast<uint8_t>(v >> 8);
    p[offset + 1] = static_cast<uint8_t>(v & 0xFF);
}

void putU32BE(uint8_t* p, uint32_t offset, uint32_t v) {
    p[offset + 0] = static_cast<uint8_t>(v >> 24);
    p[offset + 1] = static_cast<uint8_t>(v >> 16);
    p[offset + 2] = static_cast<uint8_t>(v >> 8);
    p[offset + 3] = static_cast<uint8_t>(v & 0xFF);
}

void putF32BE(uint8_t* p, uint32_t offset, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    putU32BE(p, offset, bits);
}

uint32_t getU32BE(const uint8_t* p, uint32_t offset) {
    return (static_cast<uint32_t>(p[offset + 0]) << 24) |
           (static_cast<uint32_t>(p[offset + 1]) << 16) |
           (static_cast<uint32_t>(p[offset + 2]) << 8) |
           static_cast<uint32_t>(p[offset + 3]);
}

float getF32BE(const uint8_t* p, uint32_t offset) {
    uint32_t bits = getU32BE(p, offset);
    float v;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

} // namespace pc
