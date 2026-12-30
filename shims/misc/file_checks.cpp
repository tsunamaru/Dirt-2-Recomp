// Before a network race the game compares the CRC-32 of about 60 of its data files with a
// list (network/csdata.xml), and with the other players'. A copy with a changed file leaves
// the race right after loading it: "connection lost".
//
// One of them is system/states.bin, the menus. The port serves the game a patched copy of
// it, and not the same one everywhere: the options depend on the graphics hardware. Such a
// file is checked as it is in the game folder; everything else as before.
#include "file_checks.h"

#include <array>
#include <cstdio>
#include <map>
#include <string>

#include "../shim.h"
#include "../vfs.h"

namespace shim {

namespace {

constexpr uint32_t kCheck = 0x00C9C760, kCheckSlot = 0x0135D46C;  // thiscall (checks): all files match
constexpr uint32_t kState = 0x54, kListsRead = 3;                 // checks fields
constexpr uint32_t kGroups = 0x10, kGroupCount = 3;               // the game's files, the cars', the track's
constexpr uint32_t kFiles = 0x28, kFilesEnd = 0x2C, kFileSize = 0x20;                // group fields
constexpr uint32_t kListed = 0x00, kFound = 0x04, kName = 0x10, kHasListed = 0x1C, kHasFound = 0x1D;  // file fields

// CRC-32 of a file as zlib has it; 0 if it cannot be read.
uint32_t file_crc(const std::string& path) {
    static constexpr auto kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t v = i;
            for (int k = 0; k < 8; ++k) v = v & 1 ? v >> 1 ^ 0xEDB88320 : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return 0;
    uint32_t crc = 0xFFFFFFFF;
    std::array<uint8_t, 16384> buffer;
    for (size_t n; (n = std::fread(buffer.data(), 1, buffer.size(), f)) > 0;)
        for (size_t i = 0; i < n; ++i) crc = kTable[(crc ^ buffer[i]) & 0xFF] ^ crc >> 8;
    std::fclose(f);
    return ~crc;
}

void RECOMP_FN check(X86* c) {
    static std::map<std::string, uint32_t> own;  // the game folder's files do not change while it runs
    const uint32_t checks = c->ecx;
    for (uint32_t g = 0; g < kGroupCount && rd32(checks + kState) == kListsRead; ++g) {
        const uint32_t group = rd32(checks + kGroups + 4 * g);
        for (uint32_t file = rd32(group + kFiles); file != rd32(group + kFilesEnd); file += kFileSize) {
            if (!rd8(file + kHasFound)) continue;
            const std::string name = rt::guest_str(rd32(file + kName));
            const std::string path = std::string(vfs::kInstallDir) + "\\" + name;
            if (const std::string original = vfs::game_file(path); original != vfs::host_path(path)) {
                const auto [it, added] = own.try_emplace(name);
                if (added) it->second = file_crc(original);
                wr32(file + kFound, it->second);
            }
            if (rd8(file + kHasListed) && rd32(file + kListed) != rd32(file + kFound))
                rt::log("network: %s is not the original (%08X, listed %08X): no network races", name.c_str(),
                        rd32(file + kFound), rd32(file + kListed));
        }
    }
    rt::lookup(kCheck)(c);
}

}  // namespace

void install_file_checks() {
    if (rd32(kCheckSlot) != kCheck) {
        rt::log("network: file check unchanged, vtable slot 0x%08X holds 0x%08X", kCheckSlot, rd32(kCheckSlot));
        return;
    }
    wr32(kCheckSlot, rt::alloc_thunk(check));
}

}  // namespace shim
