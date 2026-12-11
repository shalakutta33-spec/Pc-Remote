#pragma once
#include "../common.h"

namespace pc {

// Decodes client input packets and injects them with SendInput.
//   0x10 MOUSE_ABS  f32 x, f32 y (0..1 of the captured monitor), u8 buttons
//   0x11 MOUSE_REL  i32 dx, i32 dy
//   0x12 KEY        u32 vk, u8 down
//   0x13 CLIPBOARD  u32 chars, utf16le
//   0x14 SCROLL     i32 delta (positive = up)
class Injector {
public:
    void setMonitorOrigin(int x, int y, int w, int h);
    void handle(uint8_t type, const uint8_t* p, uint32_t n);

private:
    void mouseAbs(const uint8_t* p, uint32_t n);
    void mouseRel(const uint8_t* p, uint32_t n);
    void key(const uint8_t* p, uint32_t n);
    void clipboard(const uint8_t* p, uint32_t n);
    void scroll(const uint8_t* p, uint32_t n);
    void setButtons(uint8_t mask);

    int  originX_ = 0, originY_ = 0, monW_ = 1920, monH_ = 1080;
    uint8_t buttons_ = 0;
};

} // namespace pc
