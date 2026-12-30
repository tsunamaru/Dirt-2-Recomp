// The "LIVE [Home]" prompt in the top right corner: it says which key opens the Games for
// Windows Live overlay, which the port does not have.
//
// The game sets the prompt up hidden (005675E0). One screen class fades it in when it
// opens (005CD5F0) and out when it closes (005B73A0); otherwise these two do what its
// parent class does. The fade-out starts from visible, so both have to go: the class gets
// its parent's close, and an open without the fade-in.
#include "live_prompt.h"

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kOpen = 0x005CD5F0, kOpenSlot = 0x013087BC;    // thiscall (screen, arg)
constexpr uint32_t kClose = 0x005B73A0, kCloseSlot = 0x013087D0;  // thiscall (screen, arg)
constexpr uint32_t kParentOpen = 0x005CD530, kParentClose = 0x005B7320;
constexpr uint32_t kSetUser = 0x005087A0;  // thiscall (pointer to the context, user)
constexpr uint32_t kContext = 0x28;        // screen field
constexpr uint32_t kAnyUser = 0xFFFFFFFF;

// 005CD5F0 without its call of the fade-in (00562730).
void RECOMP_FN screen_open(X86* c) {
    const uint32_t screen = c->ecx, esp = c->esp;
    c->esp -= 4;
    wr32(c->esp, rd32(screen + kContext));
    c->ecx = c->esp;
    rt::invoke(c, kSetUser, {kAnyUser}, true);
    c->esp = esp;
    c->ecx = screen;
    rt::lookup(kParentOpen)(c);
}

}  // namespace

void install_live_prompt() {
    if (rd32(kOpenSlot) != kOpen || rd32(kCloseSlot) != kClose) {
        rt::log("menu: LIVE prompt kept, vtable slots hold 0x%08X and 0x%08X", rd32(kOpenSlot), rd32(kCloseSlot));
        return;
    }
    wr32(kOpenSlot, rt::alloc_thunk(screen_open));
    wr32(kCloseSlot, kParentClose);
}

}  // namespace shim
