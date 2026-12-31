// Network races throw out a player who stops, drives backwards or makes no progress
// ("You stopped moving."). The game checks its own player every frame (008601C0) and
// takes the car for stopped when it moved less than 0.1 m along the track since the last
// frame; 20 s of that and the player is out. That is 11 km/h at 30 frames per second,
// but 108 km/h at 300: there the timer ran while the car raced. Driving backwards below
// that speed counted as stopped too.
//
// The check runs 30 times a second instead, with the time that passed since the last one.
#include "griefing.h"

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kCheck = 0x008B8A90, kCheckSlot = 0x013346B8;  // thiscall (player, double* dt)
constexpr double kInterval = 0.033;  // seconds; just under 1/30, so that two frames of 1/60 are enough

void RECOMP_FN check(X86* c) {
    static double passed = 0.0;  // one player per copy, the game's one update thread
    const uint32_t dt = rd32(c->esp + 4);
    const double frame = rdf64(dt);
    passed += frame;
    if (passed < kInterval) {
        c->esp += 8;  // return address and dt
        return;
    }
    wrf64(dt, passed);
    passed = 0.0;
    rt::lookup(kCheck)(c);
    wrf64(dt, frame);  // the caller passes it on to others
}

}  // namespace

void install_griefing() {
    if (rd32(kCheckSlot) != kCheck) {
        rt::log("network: stopped cars unchanged, vtable slot 0x%08X holds 0x%08X", kCheckSlot, rd32(kCheckSlot));
        return;
    }
    wr32(kCheckSlot, rt::alloc_thunk(check));
}

}  // namespace shim
