// DIRT2_AUTOPILOT=1 lets the game's AI drive the player's car: a second player for LAN
// races when there is only one person to test them.
//
// The game can do this itself, as it does past the finish line: the object that holds the
// race's vehicles says who drives the player's. The cars' sound update (see
// gravel_hits.cpp) runs once a frame and leads to that object. As soon as the start
// releases the controls, the AI gets them; before that it would not notice the start.
//
// The race statistics count the metres of a human driver only, and the game removes a
// player from the session who drove less than 50 m in two network races in a row (0085FCE0,
// "You have lost your connection"). So its count of such races is kept at 0.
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

constexpr uint32_t kStateSlot = 0x01333EC8, kState = 0x008B8CB0;  // thiscall (listener, player): its state changed
constexpr uint32_t kSession = 4;                                  // listener field
constexpr uint32_t kIdleRaces = 0x12A0;                           // session field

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

void RECOMP_FN player_state(X86* c) {
    wr32(rd32(c->ecx + kSession) + kIdleRaces, 0);
    rt::lookup(kState)(c);
}

}  // namespace

void install_autopilot() {
    const char* on = std::getenv("DIRT2_AUTOPILOT");
    if (!on || *on != '1') return;
    g_update = rd32(kUpdateSlot);  // the game's, or the wrapper of install_gravel_hits()
    wr32(kUpdateSlot, rt::alloc_thunk(cars_update));
    if (rd32(kStateSlot) == kState) wr32(kStateSlot, rt::alloc_thunk(player_state));
    rt::log("autopilot: on");
}

}  // namespace shim
