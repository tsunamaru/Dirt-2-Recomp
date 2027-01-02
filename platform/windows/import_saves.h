// Taking over the original game's profiles (platform::offer_save_import).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace import_saves {

// What the game's own list of profiles shows.
struct Profile {
    std::string folder;
    std::string name;  // the driver's; the folder's if the details cannot be read
    std::string progress;  // "DiRT Tour XP: 1234", in the language it was saved in
    uint64_t saved = 0;  // local time as decimal digits, YYYYMMDDhhmmss; 0 if unknown
};
// The profiles in a savegame folder, last saved first; none if there is no such folder.
// key: the game's own for its saves, 64 hexadecimal digits.
std::vector<Profile> find(const std::filesystem::path& savegame, const std::string& key);

// Copies a whole savegame folder of the original game to `to`, which appears only once the
// copy is complete. What `to` held stays next to it, as <to>.old. The game opens the profile
// that was saved last: `open`, if given, is a profile's folder whose copy gets the time `now`.
// Throws std::filesystem::filesystem_error.
void copy(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& key,
          const std::string& open = "", uint64_t now = 0);

}  // namespace import_saves
