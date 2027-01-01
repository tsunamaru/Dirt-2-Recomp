// The in-game ads (IGA Worldwide's SDK, 00401000 on), which must not run: at the start the
// SDK asks a fixed address, 72.3.184.153:4077, over plain HTTP for its settings, and
// downloads a Lua script from wherever the answer points to and runs it. The company is
// gone, and anyone could hold that address now.
//
// The game's "IngameAdvertsPlugin" creates everything that leads to the SDK, its thread
// included, when it loads (008CD700). All its other functions, and the game's calls into it,
// do nothing without that object, as after a failed allocation. So the plugin gets its
// parent class's load function, which only reports success.
#include "in_game_ads.h"

#include "../shim.h"

namespace shim {

void install_in_game_ads() {
    constexpr uint32_t kLoad = 0x008CD700, kLoadSlot = 0x0133A630;
    constexpr uint32_t kParentLoad = 0x008EA180;
    if (rd32(kLoadSlot) != kLoad) {
        rt::log("ads: NOT disabled, vtable slot holds 0x%08X", rd32(kLoadSlot));
        return;
    }
    wr32(kLoadSlot, kParentLoad);
}

}  // namespace shim
