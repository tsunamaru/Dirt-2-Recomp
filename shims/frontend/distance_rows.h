#pragma once

#include <string>

namespace shim {

// The graphics options SHADOW DISTANCE, GROUND COVER DISTANCE and LOD DISTANCE
// (misc/draw_distance.h).
struct DistanceRow {
    const char* category;  // in hardware_settings_options.xml
    const char* element;   // in the saved settings: <element level="0" />
    const char* data;      // the row's setting, by the name the menu file uses
    const char* title_id;
    const char* title;     // the menu's titles are capitals
    const char* after;     // the menu row it comes after
    const char* item;      // its own id there
    void (*set_level)(int);
};
constexpr int kDistanceRows = 3;
extern const DistanceRow kDistanceRow[kDistanceRows];

// Gives the menus the settings for the rows; false if this game file is not the known one.
// Call once the game's image is loaded.
bool install_distance_rows();

}  // namespace shim
