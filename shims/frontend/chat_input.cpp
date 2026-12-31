// Typing in the multiplayer chat.
//
// The chat takes its text from the WM_CHAR messages that Windows makes of key presses
// (queued by the window procedure 01129280, read at each keyboard poll by 00EE40D0). The
// host sends them only while the chat is open: text input may bring up an input method's
// window or an on-screen keyboard, which a race must not.
//
// The wrapper goes into the vtable of the menus' overlay, which updates the chat.
#include "chat_input.h"

#include <SDL3/SDL_timer.h>

#include <atomic>

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kUpdate = 0x00577DE0, kUpdateSlot = 0x01300B14;  // thiscall (overlay, dt)
constexpr uint32_t kPanel = 0x3C, kChat = 0x24, kState = 0x04;      // overlay, panel and chat fields
constexpr uint32_t kOpening = 1, kOpen = 2;                         // states; 0: closed, 3: closing
constexpr uint32_t WM_CHAR = 0x102;
constexpr uint64_t kStale = 500;  // ms without an update: the overlay is gone, or the game is loading

std::atomic<uint64_t> g_last_open{0};  // SDL_GetTicks(); 0: closed

void RECOMP_FN overlay_update(X86* c) {
    const uint32_t panel = rd32(c->ecx + kPanel);
    const uint32_t chat = panel ? rd32(panel + kChat) : 0;
    const uint32_t state = chat ? rd32(chat + kState) : 0;
    g_last_open = state == kOpening || state == kOpen ? SDL_GetTicks() : 0;
    rt::lookup(kUpdate)(c);
}

}  // namespace

bool chat_open() {
    const uint64_t last = g_last_open;
    return last && SDL_GetTicks() - last < kStale;
}

void type_into_chat(const char* text) {
    for (const char16_t unit : to_utf16(text)) post_message(0, WM_CHAR, unit, 1);
}

void install_chat_input() {
    if (rd32(kUpdateSlot) != kUpdate) {
        rt::log("chat: no typing, vtable slot 0x%08X holds 0x%08X", kUpdateSlot, rd32(kUpdateSlot));
        return;
    }
    wr32(kUpdateSlot, rt::alloc_thunk(overlay_update));
}

}  // namespace shim
