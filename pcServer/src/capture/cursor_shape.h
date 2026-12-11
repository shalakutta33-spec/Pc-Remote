#pragma once
#include "../common.h"

#include <vector>

namespace pc {

// One cursor bitmap, RGBA byte order, ready to hand to the client.
//
// Windows hands a cursor over as an icon: a colour bitmap plus a 1-bit mask,
// or, when there is no colour bitmap, a single mask holding the AND mask above
// the XOR mask. Both forms are flattened into straight-alpha RGBA here so the
// client only ever sees one format.
struct CursorShape {
    uint16_t w = 0;
    uint16_t h = 0;
    uint16_t hotX = 0;
    uint16_t hotY = 0;
    std::vector<uint8_t> rgba;   // w * h * 4

    bool valid() const { return w > 0 && h > 0 && rgba.size() == (size_t)w * h * 4; }
};

// Snapshot the pointer Windows is showing right now. False means there is
// nothing drawable (pointer hidden, icon unreadable) and the client should
// keep whatever shape it already holds.
bool captureCursorShape(CursorShape& out);

} // namespace pc
