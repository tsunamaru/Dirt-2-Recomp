// DIRT2_AUTOPILOT=1 lets the game's AI drive the player's car, as fast as it can: a second
// player for LAN races when there is only one person to test them, and races that run alone.
//
// The game can do this itself, as it does past the finish line: the object that holds the
// race's vehicles says who drives the player's. As soon as the start releases the controls,
// the AI gets them; before that it would not notice the start.
//
// How fast an AI drives comes from values blended from the difficulty, and in network races
// the player's AI keeps to 81 km/h with half the throttle: there it is only meant to roll
// out after the finish. The autopilot gets the values of the best driver at the highest
// difficulty. That is all the car can do: asked for higher speeds in corners it gained
// little alone on the track, and lost time or crashed among others.
//
// The game works the values out again all the time, one driver a frame, while the AIs are
// already thinking on other threads: with two cars every second frame. It skips a value
// that comes from none of the driver's traits.
//
// An AI gives up for good when it stands for 20 s. The time before the start counts.
//
// Until the start lets a car go, the game keeps the AI's throttle from the engine: it idles at
// the lights, and the car hardly moves for half a second, where a player has the revs up. So the
// autopilot's engine gets them, and the AI its foot on the throttle, when the handbrake opens. Not
// before: the game does not tell the wait for the lights from the vehicle setup.
//
// The race statistics count the metres of a human driver only, and the game removes a
// player from the session who drove less than 50 m in two network races in a row (0085FCE0,
// "You have lost your connection"). So its count of such races is kept at 0.
#include "autopilot.h"

#include <cstdlib>

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kRace = 0x004405B0, kRaceSlot = 0x012EE0CC;  // thiscall (race, double* dt): once a frame
constexpr uint32_t kVehicles = 0x1C, kDrivers = 0x30;           // race fields
constexpr uint32_t kControls = 0x15C, kDriver = 0x160;          // vehicles fields
constexpr uint32_t kReleased = 4, kAi = 0;
constexpr uint32_t kPlayersVehicle = 0x00DCA040;  // thiscall (vehicles, n): the player's n-th
constexpr uint32_t kDriverOf = 0x00945400;        // thiscall (drivers, vehicle): its AI driver

constexpr uint32_t kCar = 0x30;  // vehicle field

// car fields
constexpr uint32_t kHandbrake = 0x1208;
constexpr uint32_t kBody = 0x1180, kMotion = 0xC, kVelocity = 0x1D0;    // pointer; its pointer; the field of that, m/s
constexpr uint32_t kRevLimit = 0x1A88;                                  // rad/s
constexpr uint32_t kRevs[] = {0x1AB4, 0x1AC0, 0x1AF0, 0x1AF4};          // rad/s; the game sets all four when it resets a car

// AI driver fields
constexpr uint32_t kThrottlePedal = 0x94, kBrakePedal = 0x90;  // before the driver: they follow what the AI wants
constexpr uint32_t kConfig = 0x9D8, kTopSpeed = 0xCAC;  // pointer; its field: 0 is none
constexpr uint32_t kTests = 0x2CC4, kWaitForStart = 3, kGiveUp = 8;  // pointer to pointers: what it checks all the time
constexpr uint32_t kTrue = 8;                           // field of every one: a byte
constexpr uint32_t kGaveUp = 0x14, kStoodFor = 0x18;    // fields of kGiveUp: a byte, seconds
constexpr uint32_t kValues = 0x31A4, kValue = 8;        // pointers to objects; their field
constexpr uint32_t kCornerSpeed = 10, kBrakeDistance = 11, kThrottle = 12;  // 1 is the best driver's
constexpr uint32_t kTraits = 0x3288, kNone = ~0U;       // the driver's trait each value comes from

constexpr uint32_t kPlayerState = 0x008B8CB0, kPlayerStateSlot = 0x01333EC8;  // thiscall (listener, player): it changed
constexpr uint32_t kSession = 4;                                              // listener field
constexpr uint32_t kIdleRaces = 0x12A0;                                       // session field

uint32_t call(X86* c, uint32_t fn, uint32_t object, uint32_t arg) {
    c->ecx = object;
    return rt::invoke(c, fn, {arg}, true);
}

bool stands(uint32_t car) {
    const uint32_t body = rd32(car + kBody), motion = body ? rd32(body + kMotion) : 0;
    if (!motion) return false;
    const float x = rdf32(motion + kVelocity), y = rdf32(motion + kVelocity + 4), z = rdf32(motion + kVelocity + 8);
    return x * x + y * y + z * z < 1.0F;
}

// Starts the car like a player who holds the throttle down at the lights.
void launch(uint32_t vehicle, uint32_t driver, bool released) {
    static bool waiting = false;
    const uint32_t car = rd32(vehicle + kCar), test = rd32(rd32(driver + kTests) + 4 * kWaitForStart);
    if (!released || (test && rd8(test + kTrue))) {  // in rallies the cars behind the first still drive up to the line
        waiting = true;
    } else if (waiting && car && !rd8(car + kHandbrake)) {
        waiting = false;
        if (!stands(car)) return;
        for (const uint32_t revs : kRevs) wrf32(car + revs, rdf32(car + kRevLimit));
        wrf32(driver - kThrottlePedal, 1.0F);
        wrf32(driver - kBrakePedal, 0.0F);
    }
}

void RECOMP_FN race_update(X86* c) {
    const uint32_t race = c->ecx, vehicles = rd32(race + kVehicles), drivers = rd32(race + kDrivers);
    if (vehicles && drivers) {
        const bool released = rd32(vehicles + kControls) == kReleased;
        if (released) wr32(vehicles + kDriver, kAi);  // the game sets it again and again
        const uint32_t vehicle = call(c, kPlayersVehicle, vehicles, 0);
        const uint32_t driver = vehicle ? call(c, kDriverOf, drivers, vehicle) : 0;
        if (driver) launch(vehicle, driver, released);
        if (driver && released) {
            for (const uint32_t i : {kCornerSpeed, kBrakeDistance, kThrottle}) {
                wr32(driver + kTraits + 4 * i, kNone);
                if (const uint32_t object = rd32(driver + kValues + 4 * i)) wrf32(object + kValue, 1.0F);
            }
            wrf32(rd32(driver + kConfig) + kTopSpeed, 0.0F);
            if (const uint32_t test = rd32(rd32(driver + kTests) + 4 * kGiveUp)) {
                wr8(test + kGaveUp, 0);
                wrf32(test + kStoodFor, 0.0F);
            }
        }
    }
    c->ecx = race;
    rt::lookup(kRace)(c);
}

void RECOMP_FN player_state(X86* c) {
    wr32(rd32(c->ecx + kSession) + kIdleRaces, 0);
    rt::lookup(kPlayerState)(c);
}

}  // namespace

void install_autopilot() {
    const char* on = std::getenv("DIRT2_AUTOPILOT");
    if (!on || *on != '1') return;
    if (rd32(kRaceSlot) != kRace || rd32(kPlayerStateSlot) != kPlayerState) {
        rt::log("autopilot: not available, vtable slots hold 0x%08X and 0x%08X", rd32(kRaceSlot), rd32(kPlayerStateSlot));
        return;
    }
    wr32(kRaceSlot, rt::alloc_thunk(race_update));
    wr32(kPlayerStateSlot, rt::alloc_thunk(player_state));
    rt::log("autopilot: on");
}

}  // namespace shim
