#pragma once

namespace shim {

// Two threads that need the same new texture on the GPU do not both create it.
void install_texture_create();

}  // namespace shim
