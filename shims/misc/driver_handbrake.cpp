// The driver's hand on the handbrake: seen best in the countdown, when the handbrake is on.
//
// The driver reaches for the lever, holds it, and lets go when it is down again. The game
// takes the lever for down when the time in its animation is 0.01 s or less (00B6D3C0),
// and does not ask which way it moves. The pull starts at 0, so above 100 frames per
// second its first frame counts as down: the driver lets go and starts over, about once
// a second, for as long as the handbrake is on.
//
// The wrapper goes into the vtable of the characters in the cars. While the driver holds
// a lever on its way up, it moves the lever's time just past that limit. That is still
// less than the first frame's 0.017 s at 60 frames per second.
#include "driver_handbrake.h"

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kUpdate = 0x00BAE840, kUpdateSlot = 0x013543B8;  // thiscall (character, dt)
constexpr uint32_t kInterior = 0x20, kState = 0x258;                // character fields
constexpr uint32_t kHolding = 7;                                    // state: hand on the handbrake
constexpr uint32_t kLever = 0x238;                                  // interior field: the lever's animation
constexpr uint32_t kTime = 0x34, kLength = 0x38;                    // animation fields; length < 0: runs backwards
constexpr float kDown = 0.01f, kPastDown = 0.0101f;                 // seconds

void RECOMP_FN character_update(X86* c) {
    const uint32_t interior = rd32(c->ecx + kInterior);
    if (interior && rd32(c->ecx + kState) == kHolding) {
        const uint32_t lever = rd32(interior + kLever);
        if (lever && rdf32(lever + kLength) > 0.0f && rdf32(lever + kTime) <= kDown)
            wrf32(lever + kTime, kPastDown);
    }
    rt::lookup(kUpdate)(c);
}

}  // namespace

void install_driver_handbrake() {
    if (rd32(kUpdateSlot) != kUpdate) {
        rt::log("driver: handbrake unchanged, vtable slot 0x%08X holds 0x%08X", kUpdateSlot, rd32(kUpdateSlot));
        return;
    }
    wr32(kUpdateSlot, rt::alloc_thunk(character_update));
}

}  // namespace shim
