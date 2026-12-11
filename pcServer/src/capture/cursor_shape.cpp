#include "cursor_shape.h"

namespace pc {
namespace {

// A bitmap converted to 32-bit top-down BGRA. Asking GetDIBits for 32bpp also
// converts the 1-bit mask, which saves decoding a palette by hand: a set mask
// bit arrives as white, a clear one as black.
struct Dib {
    std::vector<uint8_t> px;
    int w = 0;
    int h = 0;

    bool read(HDC dc, HBITMAP bmp, int width, int height) {
        if (!bmp || width <= 0 || height <= 0) return false;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = width;
        bi.bmiHeader.biHeight      = -height;   // top-down
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        px.assign((size_t)width * height * 4, 0);
        if (GetDIBits(dc, bmp, 0, (UINT)height, px.data(), &bi, DIB_RGB_COLORS) == 0) {
            px.clear();
            return false;
        }
        w = width;
        h = height;
        return true;
    }

    const uint8_t* at(int x, int y) const { return px.data() + ((size_t)y * w + x) * 4; }

    bool bit(int x, int y) const {
        const uint8_t* p = at(x, y);
        return (p[0] | p[1] | p[2]) != 0;
    }

    bool anyAlpha() const {
        for (size_t i = 3; i < px.size(); i += 4) {
            if (px[i]) return true;
        }
        return false;
    }
};

} // namespace

bool captureCursorShape(CursorShape& out) {
    out = CursorShape{};

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci)) return false;
    if (!(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return false;

    ICONINFO ii{};
    if (!GetIconInfo(ci.hCursor, &ii)) return false;

    BITMAP bm{};
    const bool haveMask = GetObject(ii.hbmMask, sizeof(bm), &bm) != 0;
    const bool mono = (ii.hbmColor == nullptr);

    int w = haveMask ? bm.bmWidth : 0;
    int h = haveMask ? bm.bmHeight : 0;
    if (mono) h /= 2;   // AND mask on top, XOR mask below

    HDC dc = CreateCompatibleDC(nullptr);
    Dib mask, color;
    bool ok = dc != nullptr && w > 0 && h > 0;
    if (ok) ok = mask.read(dc, ii.hbmMask, w, mono ? h * 2 : h);
    if (ok && !mono) ok = color.read(dc, ii.hbmColor, w, h);

    const bool hasAlpha = ok && !mono && color.anyAlpha();

    if (ok) {
        std::vector<uint8_t> rgba((size_t)w * h * 4, 0);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t r = 0, g = 0, b = 0, a = 0;
                const bool andBit = mask.bit(x, y);
                if (mono) {
                    // AND/XOR pairs. XOR on top of AND is the "invert the
                    // screen" case: Windows shows black over a light surface,
                    // so it is painted black here rather than white.
                    const bool xorBit = mask.bit(x, y + h);
                    if (!andBit) {
                        r = g = b = xorBit ? 255 : 0;
                        a = 255;
                    } else if (xorBit) {
                        r = g = b = 0;
                        a = 255;
                    }
                } else {
                    const uint8_t* c = color.at(x, y);
                    b = c[0]; g = c[1]; r = c[2];
                    a = hasAlpha ? c[3] : (andBit ? 0 : 255);
                }
                uint8_t* d = rgba.data() + ((size_t)y * w + x) * 4;
                d[0] = r; d[1] = g; d[2] = b; d[3] = a;
            }
        }

        const int hx = (int)ii.xHotspot;
        const int hy = (int)ii.yHotspot;
        out.w = (uint16_t)w;
        out.h = (uint16_t)h;
        out.hotX = (uint16_t)(hx < 0 ? 0 : (hx > w ? w : hx));
        out.hotY = (uint16_t)(hy < 0 ? 0 : (hy > h ? h : hy));
        out.rgba = std::move(rgba);
    }

    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (dc) DeleteDC(dc);

    return out.valid();
}

} // namespace pc
