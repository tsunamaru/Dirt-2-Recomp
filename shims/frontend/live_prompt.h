#pragma once

namespace shim {

// Keeps the menus' "LIVE [Home]" prompt hidden: there is no Games for Windows Live to
// open. Call once the game's image is loaded.
void install_live_prompt();

}  // namespace shim
