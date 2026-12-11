#pragma once
#include "../common.h"

#include <cstdint>
#include <vector>

namespace pc {

// ---------------------------------------------------------------------------
// Host link framing.
//
// One message on the wire:
//
//     u16 BE length | u8 type | payload
//
// `length` counts the type byte plus the payload, so a message occupies
// 2 + length bytes. The receiver skips the two length bytes and then treats
// the next byte as the message type.
//
// A message whose type is 28 is a fragment: the length field carries a
// sequence number and the message body starts with a flags byte
// (bit7 = first, bit6 = last, low 5 bits = the real type) followed by the
// chunk payload.
// ---------------------------------------------------------------------------

namespace msg {

constexpr uint8_t FRAGMENT = 28;

// host -> client
constexpr uint8_t SESSION_START = 0x01;
constexpr uint8_t AUDIO_STATUS = 0x02;
constexpr uint8_t DEVICE_STATUS = 0x04;
constexpr uint8_t VIDEO_FRAME = 0x05;
constexpr uint8_t AUDIO_FRAME = 0x07;
constexpr uint8_t AUTH = 0x09;
constexpr uint8_t CAPS = 0x14;

// client -> host
constexpr uint8_t CTL_SESSION = 0x01;
constexpr uint8_t CTL_AUDIO = 0x02;
constexpr uint8_t CTL_DEVICE = 0x04;
constexpr uint8_t CTL_CLIPBOARD = 0x06;
constexpr uint8_t CTL_TOUCHPAD = 0x07;
constexpr uint8_t CTL_FILE_OPEN = 0x08;
constexpr uint8_t CTL_CURSOR = 0x0B;
constexpr uint8_t CTL_LAYOUT = 0x31;

// DEVICE_STATUS sub-codes
constexpr uint8_t DS_VIBRATION = 0x01;
constexpr uint8_t DS_MONITORS_INFO = 0x05;
constexpr uint8_t DS_CURSOR = 0x06;
constexpr uint8_t DS_CURSOR_POS = 0x07;
constexpr uint8_t DS_CODEC_CHANGED = 0x08;
constexpr uint8_t DS_MONITORS = 0x0B;
constexpr uint8_t DS_CURSOR_SHAPE = 0x0C;   // u16 w | u16 h | u16 hotX | u16 hotY | RGBA

// CTL_SESSION sub-codes
constexpr uint8_t SUB_MONITOR_SWITCH = 0x05;
constexpr uint8_t SUB_KEYFRAME_REQUEST = 0x06;

// CTL_AUDIO sub-codes
constexpr uint8_t SUB_MIC_STARTED = 0x02;
constexpr uint8_t SUB_VOLUME = 0x04;
constexpr uint8_t SUB_MIC_FORMAT = 0x07;
constexpr uint8_t SUB_SPEAKER = 0x09;

// CTL_DEVICE sub-codes
constexpr uint8_t SUB_DEVICE_NAME = 0x02;

// CTL_CLIPBOARD sub-codes
constexpr uint8_t SUB_CLIPBOARD_PASTE = 0x03;
constexpr uint8_t SUB_PROJECTOR = 0x08;

// CTL_TOUCHPAD sub-codes
constexpr uint8_t SUB_DIR_LIST = 0x01;

// codec indexes
constexpr int CODEC_H264 = 0;
constexpr int CODEC_HEVC = 1;
constexpr int CODEC_AV1 = 2;

// well known ports
constexpr uint16_t PORT_LINK_UDP = 28451;   // discovery + signalling
constexpr uint16_t PORT_HANDSHAKE = 28454;  // connect handshake
constexpr uint16_t PORT_LINK_TCP = 28460;   // bulk stream

} // namespace msg

// Build one message: u16 length | u8 type | payload.
std::vector<uint8_t> encodeFrame(uint8_t type, const uint8_t* payload, uint32_t size);

// Build one message whose payload starts with a sub-code.
std::vector<uint8_t> encodeFrameSub(uint8_t type, uint8_t sub, const uint8_t* payload, uint32_t size);

// Big-endian writers, matching the order used on the wire.
void putU16BE(uint8_t* p, uint32_t offset, uint16_t v);
void putU32BE(uint8_t* p, uint32_t offset, uint32_t v);
void putF32BE(uint8_t* p, uint32_t offset, float v);
uint32_t getU32BE(const uint8_t* p, uint32_t offset);
float getF32BE(const uint8_t* p, uint32_t offset);

} // namespace pc
