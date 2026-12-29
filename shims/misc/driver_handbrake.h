#pragma once

namespace shim {

// Keeps the driver's hand on the handbrake while it is on, at any frame rate. Call once
// the game's image is loaded.
void install_driver_handbrake();

}  // namespace shim
