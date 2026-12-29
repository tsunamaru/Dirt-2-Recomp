#pragma once

#include <cstdint>

namespace shim {

// Hooks the menus' flow update, where the unlock code takes effect.
void install_cheats();

// Player 1's buttons on their way to the game: watches for the unlock code and returns
// the buttons the game may see.
uint16_t cheat_filter(uint16_t buttons);

// Buttons (XInput bits) that belong to the code right now, so that the keyboard's own
// path to the game leaves them out as well.
uint16_t cheat_reserved_buttons();

}  // namespace shim
