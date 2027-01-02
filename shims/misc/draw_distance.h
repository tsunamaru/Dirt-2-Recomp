#pragma once

#include <cstdint>

namespace shim {

// The levels of the graphics options SHADOW DISTANCE, GROUND COVER DISTANCE and LOD
// DISTANCE, as a multiple of the game's own distance.
constexpr int kDistanceLevels = 5;
constexpr uint32_t kDistanceScale[kDistanceLevels] = {1, 2, 4, 8, 16};

// Shadows follow a new level at once, the others from the next track on.
void set_shadow_distance(int level);
void set_ground_cover_distance(int level);
void set_lod_distance(int level);

// Call once the game's image is loaded.
void install_draw_distance();

}  // namespace shim
