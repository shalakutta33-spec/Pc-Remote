#include "injector.h"
#include "../util/log.h"

namespace pc {

// The link protocol is big endian throughout.
static float getF32(const uint8_t* p) {
    uint32_t bits = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                    (uint32_t)p[2] << 8 | (uint32_t)p[3];
    float v;
    memcpy(&v, &bits, 4);
    return v;
}
static uint32_t getU32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}
static int32_t getI32(const uint8_t* p) { return (int32_t)getU32(p); }

void Injector::setMonitorOrigin(int x, int y, int w, int h) {
    originX_ = x; originY_ = y; monW_ = w ? w : 1; monH_ = h ? h : 1;
}

void Injector::handle(uint8_t type, const uint8_t* p, uint32_t n) {
    switch (type) {
        case 0x10: mouseAbs(p, n); break;
        case 0x11: mouseRel(p, n); break;
        case 0x12: key(p, n); break;
        case 0x13: clipboard(p, n); break;
        case 0x14: scroll(p, n); break;
        default: break;
    }
}

void Injector::setButtons(uint8_t mask) {
    static const struct { uint8_t bit; DWORD flag; } map[] = {
        { 1, MOUSEEVENTF_LEFTDOWN }, { 2, MOUSEEVENTF_RIGHTDOWN }, { 4, MOUSEEVENTF_MIDDLEDOWN },
    };
    static const struct { uint8_t bit; DWORD flag; } up[] = {
        { 1, MOUSEEVENTF_LEFTUP }, { 2, MOUSEEVENTF_RIGHTUP }, { 4, MOUSEEVENTF_MIDDLEUP },
    };
    INPUT in{};
    in.type = INPUT_MOUSE;
    for (int i = 0; i < 3; i++) {
        bool was = (buttons_ & map[i].bit) != 0;
        bool now = (mask & map[i].bit) != 0;
        if (was == now) continue;
        in.mi.dwFlags = now ? map[i].flag : up[i].flag;
        SendInput(1, &in, sizeof(in));
    }
    buttons_ = mask;
}

void Injector::mouseAbs(const uint8_t* p, uint32_t n) {
    if (n < 9) return;
    float fx = getF32(p), fy = getF32(p + 4);
    fx = fx < 0.0f ? 0.0f : (fx > 1.0f ? 1.0f : fx);
    fy = fy < 0.0f ? 0.0f : (fy > 1.0f ? 1.0f : fy);

    int x = originX_ + (int)(fx * (float)monW_);
    int y = originY_ + (int)(fy * (float)monH_);

    // MOUSEEVENTF_ABSOLUTE expects 0..65535 normalised to the virtual desktop,
    // not raw pixels. Passing pixels lands the pointer in the wrong place.
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dx = (LONG)((x - vx) * 65535LL / (vw - 1 > 0 ? vw - 1 : 1));
    in.mi.dy = (LONG)((y - vy) * 65535LL / (vh - 1 > 0 ? vh - 1 : 1));
    SendInput(1, &in, sizeof(in));

    setButtons(p[8]);
}

void Injector::mouseRel(const uint8_t* p, uint32_t n) {
    if (n < 8) return;
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = getI32(p);
    in.mi.dy = getI32(p + 4);
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(in));
}

void Injector::key(const uint8_t* p, uint32_t n) {
    if (n < 5) return;
    UINT vk = getU32(p);
    bool down = p[4] != 0;

    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = (WORD)vk;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    if (vk == VK_RMENU || vk == VK_RCONTROL) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    SendInput(1, &in, sizeof(in));
}

void Injector::clipboard(const uint8_t* p, uint32_t n) {
    if (n < 4) return;
    uint32_t chars = getU32(p);
    if (chars == 0 || (size_t)chars * 2 + 4 > n) return;

    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (chars + 1) * sizeof(wchar_t));
    if (h) {
        wchar_t* d = (wchar_t*)GlobalLock(h);
        if (d) {
            memcpy(d, p + 4, (size_t)chars * sizeof(wchar_t));
            d[chars] = 0;
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
}

void Injector::scroll(const uint8_t* p, uint32_t n) {
    if (n < 4) { logf("scroll: short %u", n); return; }
    int32_t delta = getI32(p);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.mouseData = (DWORD)(-delta * WHEEL_DELTA);
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    int sent = SendInput(1, &in, sizeof(in));
    logf("scroll: delta=%d wheel=%ld sent=%d", delta, (long)in.mi.mouseData, sent);
}

} // namespace pc
