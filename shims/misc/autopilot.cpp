// DIRT2_AUTOPILOT=1 lets the game's AI drive the player's car: a second player for LAN
// races when there is only one person to test them.
//
// The game can do this itself, as it does past the finish line: the object that holds the
// race's vehicles says who drives the player's. The cars' sound update (see
// gravel_hits.cpp) runs once a frame and leads to that object. As soon as the start
// releases the controls, the AI gets them; before that it would not notice the start.
#include "autopilot.h"

#include <cstdlib>

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kUpdateSlot = 0x013454B4;           // thiscall (cars, double* dt)
constexpr uint32_t kCars = 0x80, kCarCount = 8;        // cars field: pointers
constexpr uint32_t kVehicle = 0x2C;                    // car field
constexpr uint32_t kVehicles = 0x55A0;                 // vehicle field: all of the race
constexpr uint32_t kControls = 0x15C, kDriver = 0x160;  // vehicles fields
constexpr uint32_t kReleased = 4, kAi = 0;

uint32_t g_update = 0;

void RECOMP_FN cars_update(X86* c) {
    for (uint32_t i = 0; i < kCarCount; ++i) {
        const uint32_t car = rd32(c->ecx + kCars + 4 * i);
        const uint32_t vehicle = car ? rd32(car + kVehicle) : 0;
        const uint32_t vehicles = vehicle ? rd32(vehicle + kVehicles) : 0;
        if (!vehicles) continue;
        if (rd32(vehicles + kControls) == kReleased) wr32(vehicles + kDriver, kAi);  // the game sets it again and again
        break;
    }
    rt::lookup(g_update)(c);
}

}  // namespace

void install_autopilot() {
    const char* on = std::getenv("DIRT2_AUTOPILOT");
    if (!on || *on != '1') return;
    g_update = rd32(kUpdateSlot);  // the game's, or the wrapper of install_gravel_hits()
    wr32(kUpdateSlot, rt::alloc_thunk(cars_update));
    rt::log("autopilot: on");
}

}  // namespace shim
