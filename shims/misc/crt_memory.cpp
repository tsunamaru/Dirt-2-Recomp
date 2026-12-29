// The game's C runtime memcpy (which is also its memmove) and memset, called
// thousands of times per frame. The host's are several times faster than the
// lifted copies, whose jump tables and rep movs have no direct equivalent.
#include <cstring>

#include "../shim.h"

namespace {

// N bytes from each end, which together cover all of size (N to 2N bytes). Both
// are read before anything is written, so the ranges may overlap.
template <size_t N>
void copy_ends(uint8_t* dst, const uint8_t* src, size_t size) {
    struct Block {
        uint8_t b[N];
    } first, last;
    std::memcpy(&first, src, N);
    std::memcpy(&last, src + size - N, N);
    std::memcpy(dst, &first, N);
    std::memcpy(dst + size - N, &last, N);
}

}  // namespace

// Most copies are a few shader constants: not worth a library call.
extern "C" uint32_t h_011D5F30(uint32_t dst, uint32_t src, uint32_t size) {
    uint8_t* d = rt::host_ptr(dst);
    const uint8_t* s = rt::host_ptr(src);
    if (size > 64) std::memmove(d, s, size);
    else if (size >= 32) copy_ends<32>(d, s, size);
    else if (size >= 16) copy_ends<16>(d, s, size);
    else if (size >= 8) copy_ends<8>(d, s, size);
    else if (size >= 4) copy_ends<4>(d, s, size);
    else if (size >= 2) copy_ends<2>(d, s, size);
    else if (size) *d = *s;
    return dst;
}

extern "C" uint32_t h_011D5EB0(uint32_t dst, uint32_t value, uint32_t size) {
    if (size) std::memset(rt::host_ptr(dst), int(value & 0xFF), size);
    return dst;
}
