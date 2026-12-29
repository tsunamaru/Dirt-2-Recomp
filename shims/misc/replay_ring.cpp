// The instant replay, and the flashback that starts from it, go back up to 10 s before
// the moment the player stops, or 10 s before a crash that ends the race.
//
// The game keeps those seconds in memory as a ring of snapshots, one per frame of 5 to
// 9 KB, and drops the oldest when the ring is full. The ring has 3.5 MB: about 10 s at
// 60 frames per second, 5 at 120, 2.5 at 240. (The replay after the race is a separate
// recording, in a file of up to 2 GB.)
//
// The ring takes its memory when a race loads, in 00D170E0, which is called through a
// vtable. The wrapper raises the size just before, so the time limits decide again.
#include "replay_ring.h"

#include <SDL3/SDL_platform_defines.h>

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kReset = 0x00D170E0, kResetSlot = 0x01361560;  // thiscall (ring, empty it, take memory)
constexpr uint32_t kBuffer = 0x08, kSize = 0x0C;                  // ring fields
constexpr uint32_t kGameSize = 0x380000;

// Room for 15 s of 7 KB frames: the 10 s before a crash, and the crash being shown.
#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_ANDROID) || defined(__SWITCH__)
constexpr uint32_t kNewSize = 16u << 20;  // up to 150 frames per second: displays there stop at 120
#else
constexpr uint32_t kNewSize = 64u << 20;  // up to 600 frames per second
#endif

void RECOMP_FN ring_reset(X86* c) {
    const uint32_t ring = c->ecx;
    if (!rd32(ring + kBuffer) && rd32(ring + kSize) == kGameSize) wr32(ring + kSize, kNewSize);
    rt::lookup(kReset)(c);
}

}  // namespace

void install_replay_ring() {
    if (rd32(kResetSlot) != kReset) {
        rt::log("replay: ring size unchanged, vtable slot 0x%08X holds 0x%08X", kResetSlot, rd32(kResetSlot));
        return;
    }
    wr32(kResetSlot, rt::alloc_thunk(ring_reset));
}

}  // namespace shim
