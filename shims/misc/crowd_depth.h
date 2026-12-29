#pragma once

namespace shim {

// Puts the crowd into the depth pass, so dust behind it stays hidden. Call once the
// game's image is loaded.
void install_crowd_depth();

}  // namespace shim
