#pragma once
#include <algorithm>
#include <cstdint>

#include "recomp/x86.h"

// Which part of a mapped vertex or index buffer the game writes.
//
// The game maps buffers whole: up to 6 MB, some of them hundreds of times per
// frame for a few bytes each. Its own code knows the range, so Unmap can copy
// just that from the guest shadow. Everything here reads the stack and objects
// of the original executable's functions; a call from elsewhere, or a value
// that does not fit the buffer, gives no range and the caller copies as usual.
namespace shim::d3d11 {

struct BufferRange {
    uint32_t offset = 0, bytes = 0;
    bool known = false;
    static BufferRange within(uint32_t offset, uint32_t bytes, uint32_t size) {
        return offset <= size && bytes <= size - offset ? BufferRange{offset, bytes, true} : BufferRange{};
    }
};

// Call at Map. 00FA0A70(buffer, offset, size) maps for appending (NO_OVERWRITE)
// when the offset is not 0. At offset 0 it discards, and passes no size.
inline BufferRange locked_range(const X86* c, uint32_t size) {
    if (rd32(c->esp) != 0x00FA0AB3) return {};
    // Its arguments, above Map's six, three saved registers and 12 bytes of locals.
    const uint32_t args = c->esp + 4 + 6 * 4 + 3 * 4 + 12 + 4;
    const uint32_t offset = rd32(args + 4), bytes = rd32(args + 8);
    return bytes ? BufferRange::within(offset, bytes, size) : BufferRange{};
}

// Call at Unmap of a discarded buffer. The large ones are filled from the start
// by one function each, which then unlocks through 00FA0AD0 or 00FA0ED0. Both
// save only esi before calling Unmap(context, resource, subresource), and leave
// ebx, edi and ebp alone.
inline BufferRange filled_range(const X86* c, uint32_t shadow, uint32_t size) {
    const uint32_t ret = rd32(c->esp);
    if (ret != 0x00FA0AF8 && ret != 0x00FA0EF4) return {};
    const uint32_t esi = rd32(c->esp + 4 + 3 * 4);
    uint32_t bytes = 0;
    switch (rd32(c->esp + 4 + 4 * 4)) {
        case 0x00CD13CF:  // per-frame vertex pool: its cursor also counts requests that no longer fit
            bytes = std::min(rd32(esi + 0xAC), size);
            break;
        case 0x008E04A1:  // particles: a write pointer in the frame of 008E0000
            bytes = rd32(c->ebp - 0x2C) - shadow;
            break;
        case 0x009058B1:  // quads of four 36 or 40 byte vertices
            bytes = rd32(esi + 0x10) * (rd8(esi + 0x28) ? 0xA0 : 0x90);
            break;
        case 0x00D57CA1:  // instances of one kind: its entry in the array at +0x14 has the count
            bytes = rd32(rd32(esi + 0x14) + c->edi + 0x0C) * rd32(esi + 0x10);
            break;
        case 0x00D62187: {  // quads of four 32 byte vertices, at the end of the buffer
            const uint32_t quads = rd32(esi + 0x44);
            return BufferRange::within((rd32(esi + 0x2C) - quads * 4) * 32, quads * 128, size);
        }
        default: return {};
    }
    return BufferRange::within(0, bytes, size);
}

}  // namespace shim::d3d11
