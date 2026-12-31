// Creating a texture on the GPU (DX11 renderer): the game does it when a texture is first
// needed (00F66AE0). A loader thread asks as soon as it has read one and frees the pixels
// right after; the main thread asks when it draws. Nothing keeps them apart: if both find
// it missing, both create it, and the slower one copies pixels the other has freed. This is
// the most likely cause of a rare crash in the graphics driver while a race loaded.
//
// The two calls of 00F66AE0 that read the pixels now run one at a time. The result is
// stored before the next thread gets its turn, which then takes it as it is.
#include "texture_create.h"

#include <atomic>
#include <mutex>

#include "../shim.h"

namespace shim {

namespace {

// The renderer's vtable: both return the GPU texture.
constexpr uint32_t kCreate = 0x00FC0310, kCreateSlot = 0x013856EC;  // thiscall (renderer, context, texture)
constexpr uint32_t kUpdate = 0x00FC0360, kUpdateSlot = 0x01385728;  // thiscall (renderer, context, gpu, texture, flag)
constexpr uint32_t kCreateReturn = 0x00F66B0C, kUpdateReturn = 0x00F66B5A;  // the calls in 00F66AE0
constexpr uint32_t kGpu = 0x2C, kState = 0x30, kChanged = 0x34;  // texture fields
constexpr uint32_t kCreated = 1;                                 // state: kGpu is set
constexpr uint32_t kChangedMask = 0xF;                           // new pixels to upload

std::recursive_mutex g_mu;  // creating a texture calls kUpdate too

bool ready(uint32_t texture) {
    return rd32(texture + kState) == kCreated && !(rd32(texture + kChanged) & kChangedMask);
}

// Calls fn, whose texture is argument arg of args, unless another thread did the same meanwhile.
template <uint32_t fn, uint32_t from, uint32_t arg, uint32_t args>
void RECOMP_FN one_at_a_time(X86* c) {
    const bool ours = rd32(c->esp) == from;
    const uint32_t texture = rd32(c->esp + 4 + 4 * arg);
    std::lock_guard lk(g_mu);
    if (ours && ready(texture)) {
        c->eax = rd32(texture + kGpu);
        c->esp += 4 + 4 * args;
        return;
    }
    rt::lookup(fn)(c);
    if (!ours || !c->eax) return;
    wr32(texture + kGpu, c->eax);  // as 00F66AE0 does next
    wr32(texture + kChanged, 0);
    std::atomic_thread_fence(std::memory_order_release);
    wr32(texture + kState, kCreated);
}

}  // namespace

void install_texture_create() {
    if (rd32(kCreateSlot) != kCreate || rd32(kUpdateSlot) != kUpdate) {
        rt::log("textures: creation unchanged, vtable slots hold 0x%08X and 0x%08X", rd32(kCreateSlot), rd32(kUpdateSlot));
        return;
    }
    wr32(kCreateSlot, rt::alloc_thunk(one_at_a_time<kCreate, kCreateReturn, 1, 2>));
    wr32(kUpdateSlot, rt::alloc_thunk(one_at_a_time<kUpdate, kUpdateReturn, 2, 4>));
}

}  // namespace shim
