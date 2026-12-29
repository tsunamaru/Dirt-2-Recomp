// Unlock code (input/cheat_code.h): opens all events and locations and gives the player
// every car with its top upgrade and the liveries, for testing without playing a career.
//
// The game can do this itself. It was made to sell two unlock packs, "unlock_all_events"
// and "unlock_all_vehicles": 007AC480 applies one, and the downloadable content screen
// (005AE460) calls it, then reloads the career menus. The packs never came out for this
// version, so that screen stays empty. The code runs the same calls.
//
// They must run where the menus' states do, inside the flow update 00473DE0: it has the
// menus' lock and context, and what is sent to the menus' display from elsewhere is lost.
// The update is called through a vtable, which the host's wrapper goes into.
//
// The unlock waits until the tour map is closed. An open map keeps what it was drawn
// with, and the game crashes when an event is entered from one that no longer fits.
#include "cheats.h"

#include <SDL3/SDL.h>

#include <atomic>

#include "../input/cheat_code.h"
#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kFlowUpdate = 0x00473DE0, kFlowUpdateSlot = 0x012F2A68;  // thiscall (flow, dt)
constexpr uint32_t kFlowMachine = 0x0C, kMachineStates = 0x08;  // flow -> state machine -> its states
constexpr uint32_t kFindState = 4;                              // states' vtable: thiscall (states, name)
constexpr uint32_t kCareerName = 0x013137F8, kOnlineName = 0x01319D6C;  // "career" (the tour map), "network_menu"
constexpr uint32_t kStateServices = 0x28, kStateUsers = 0x44;   // state fields

// The services are an array of objects; the game keeps each one's index in a global.
constexpr uint32_t kCareerIndex = 0x0147F3D8, kAudioIndex = 0x0147DD30;
constexpr uint32_t kCareerPacks = 0x2F0C;         // the career's pack manager
constexpr uint32_t kMenusLoaded = 0x0147FC90;     // bool: the motorhome is loaded and holds both states

constexpr uint32_t kApplyPack = 0x007AC480;       // thiscall (packs, pack)
constexpr uint32_t kEventsPack = 0, kVehiclesPack = 1;
constexpr uint32_t kReloadMenus = 0x00645A10;     // cdecl (services, true as when the motorhome loads)
constexpr uint32_t kPlaySound = 0x00457220;       // thiscall (audio, const char** name, 1, 0, 0)
constexpr uint32_t kCarBoughtSound = 0x0131AE9C;  // "carsel_buy_successful"

CheatCode g_code;  // fed under xinput.cpp's lock
std::atomic<uint16_t> g_reserved{0};
std::atomic<bool> g_requested{false};

uint32_t service(uint32_t services, uint32_t index) { return rd32(services + 4 * rd32(index)); }

uint32_t call_method(X86* c, uint32_t self, uint32_t fn, std::initializer_list<uint32_t> args) {
    c->ecx = self;
    return rt::invoke(c, fn, args, true);
}

void unlock_all(X86* c, uint32_t services) {
    const uint32_t packs = rd32(service(services, kCareerIndex) + kCareerPacks);
    call_method(c, packs, kApplyPack, {kEventsPack});
    call_method(c, packs, kApplyPack, {kVehiclesPack});
    rt::invoke(c, kReloadMenus, {services, 1}, false);
    c->esp -= 4;  // the sound's name is passed by reference
    const uint32_t name = c->esp;
    wr32(name, kCarBoughtSound);
    call_method(c, service(services, kAudioIndex), kPlaySound, {name, 1, 0, 0});
    c->esp += 4;
    rt::log("cheats: all events, cars, upgrades and liveries unlocked");
}

// The services once the motorhome is loaded and neither the tour map nor the online
// menus are open, else 0.
uint32_t motorhome_services(X86* c, uint32_t flow) {
    if (!rd8(kMenusLoaded)) return 0;
    const uint32_t states = rd32(rd32(flow + kFlowMachine) + kMachineStates);
    uint32_t state = 0;
    for (uint32_t name : {kOnlineName, kCareerName}) {
        state = call_method(c, states, rd32(rd32(states) + kFindState), {name});
        if (!state || rd32(state + kStateUsers) != 1) return 0;  // 1: only the motorhome itself
    }
    return rd32(state + kStateServices);
}

void RECOMP_FN flow_update(X86* c) {
    if (g_requested) {
        const uint32_t flow = c->ecx;
        if (const uint32_t services = motorhome_services(c, flow)) {
            g_requested = false;
            unlock_all(c, services);
        }
        c->ecx = flow;
    }
    rt::lookup(kFlowUpdate)(c);
}

}  // namespace

void install_cheats() {
    if (rd32(kFlowUpdateSlot) != kFlowUpdate) {
        rt::log("cheats: unlock code off, vtable slot 0x%08X holds 0x%08X", kFlowUpdateSlot, rd32(kFlowUpdateSlot));
        return;
    }
    wr32(kFlowUpdateSlot, rt::alloc_thunk(flow_update));
}

uint16_t cheat_filter(uint16_t buttons) {
    const uint16_t shown = g_code.feed(buttons, SDL_GetTicks());
    g_reserved = g_code.reserved();
    if (g_code.take_entered()) g_requested = true;
    return shown;
}

uint16_t cheat_reserved_buttons() { return g_reserved; }

}  // namespace shim
