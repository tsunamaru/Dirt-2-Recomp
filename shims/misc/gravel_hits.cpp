// Gravel hitting the car (sound bank sfc_kickup): at the end of its sound update each
// wheel rolls the dice once (009DFCB0: rand() % 100 < chance, from speed and surface)
// and starts one short clip. The roll does not look at the time that passed, so the
// hits thin out with the frame rate: in one race 5,300 at 400 fps, 1,100 at 115.
//
// The original runs at about 400 fps on a current PC. The cars' sound update
// (00A03A20) is wrapped to add the rolls it would have made in the same time; above
// that rate nothing is added.
#include <algorithm>

#include "../shim.h"
#include "gravel_hits.h"

namespace shim {
namespace {

constexpr uint32_t kUpdate = 0x00A03A20, kUpdateSlot = 0x013454B4;  // thiscall (cars, double* dt)
constexpr uint32_t kRoll = 0x009DFCB0;                              // thiscall (wheel, double* dt)
constexpr uint32_t kCars = 0x80, kCarCount = 8;                     // cars field: pointers
constexpr uint32_t kWheels = 0x40, kWheelSize = 0x260, kWheelCount = 4;  // car field
constexpr uint32_t kNear = 0xA278;     // car field, byte: it updates all four wheels and they roll
constexpr uint32_t kUpdates = 0x258;   // wheel field: updates so far
constexpr uint32_t kView = 0x34, kViewState = 0x20, kViewMode = 0x9A58;
constexpr uint32_t kSilentMode = 0xB;  // the wheels do not roll in this view
constexpr double kRollsPerSecond = 400.0;
constexpr int kMaxExtra = 40;  // after a long frame

uint32_t wheel_of(uint32_t car, uint32_t i) { return car + kWheels + i * kWheelSize; }

bool rolls(uint32_t car) {
    if (!car || !rd8(car + kNear)) return false;
    const uint32_t view = rd32(car + kView);
    const uint32_t state = view ? rd32(view + kViewState) : 0;
    return state && rd32(state + kViewMode) != kSilentMode;
}

void RECOMP_FN cars_update(X86* c) {
    static double due = 0.0;  // rolls; the game's one update thread
    const uint32_t cars = c->ecx, dt = rd32(c->esp + 4);
    uint32_t before[kCarCount][kWheelCount] = {};
    for (uint32_t i = 0; i < kCarCount; ++i)
        if (const uint32_t car = rd32(cars + kCars + 4 * i); rolls(car))
            for (uint32_t w = 0; w < kWheelCount; ++w) before[i][w] = rd32(wheel_of(car, w) + kUpdates);

    rt::lookup(kUpdate)(c);

    due = std::max(0.0, due + rdf64(dt) * kRollsPerSecond - 1.0);  // one is made already
    const int extra = std::min(int(due), kMaxExtra);
    due -= int(due);
    if (extra == 0) return;
    for (uint32_t i = 0; i < kCarCount; ++i) {
        const uint32_t car = rd32(cars + kCars + 4 * i);
        if (!rolls(car)) continue;
        for (uint32_t w = 0; w < kWheelCount; ++w) {
            const uint32_t wheel = wheel_of(car, w);
            if (rd32(wheel + kUpdates) != before[i][w] + 1) continue;  // skipped this time
            for (int k = 0; k < extra; ++k) {
                c->ecx = wheel;
                rt::invoke(c, kRoll, {dt}, true);
            }
        }
    }
}

}  // namespace

void install_gravel_hits() {
    if (rd32(kUpdateSlot) != kUpdate) {
        rt::log("audio: gravel hits unchanged, vtable slot 0x%08X holds 0x%08X", kUpdateSlot, rd32(kUpdateSlot));
        return;
    }
    wr32(kUpdateSlot, rt::alloc_thunk(cars_update));
}

}  // namespace shim
