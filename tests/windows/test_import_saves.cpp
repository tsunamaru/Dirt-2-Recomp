// Taking over the original game's profiles, with made-up saves in the temporary folder.
#include <windows.h>

#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "platform/windows/import_saves.h"

namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string words(const std::vector<uint32_t>& values) {
    return {reinterpret_cast<const char*>(values.data()), values.size() * 4};
}

// The details of two profiles, encrypted by OpenSSL (-aes-256-ecb) with kKey:
// "Zo\u00eb \u0416", "XP: 12", saved 20221028163213; "Player One", "XP: 0", saved 20241217183527.
const std::string kKey = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
constexpr const char* kFirst =
        "b3ba710f40a85abc7e1bbd2f815bb2976262dfe4f27a965aeec9dd871e957411fbd5db381069ee083e91bc251bebd4cf"
        "9e22deef1d78d902b9de259cbca9730b";
constexpr const char* kSecond =
        "285e2233055b00c1205d82bab03c9a1d53deb167eb3238697cf9397f489ea3f7a58b4fc49e0f8bbe5dcd1306b356f5f9"
        "421512dbda885ec8f28dc8afb75f8998";
constexpr const char* kZeros = "f29000b62a499fd0a9f39a6add2e7780";

// A details file as the game with Games for Windows LIVE writes it, or with a plain header.
std::string details(const std::string& hex, bool sealed) {
    std::string piece;
    for (std::string all = hex; piece.size() < 1024; all = kZeros)
        for (size_t i = 0; i < all.size(); i += 2) piece += char(std::stoi(all.substr(i, 2), nullptr, 16));
    const std::string data = words({1024}) + piece;
    if (sealed) return words({376}) + std::string(376, 'x') + data;
    uint32_t sum = 0;
    for (size_t i = 0; i < data.size(); i += 4) {
        uint32_t word;
        std::memcpy(&word, data.data() + i, 4);
        sum += word;
    }
    return words({24, sum, 623, uint32_t(data.size()), 0, 0, 0}) + data;
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / (L"dirt2-import-\u00e9\u0416-" + std::to_wstring(GetCurrentProcessId()));
    const fs::path from = root / "original" / "savegame", to = root / "port" / "DiRT2" / "savegame";
    assert(import_saves::find(from, kKey).empty());  // no folder

    const std::string data = words({1024, 0xFFFFFFFF, 5, 7});
    const std::string plain = words({24, 1035, 623, 16, 9, 1234, 0}) + data;
    const std::string sealed = words({376}) + std::string(376, 'x') + data;
    const std::string rebuilt = words({24, 1035, 623, 16, 0, 0, 0}) + data;
    const std::string broken = words({5000}) + "abc";
    write(from / "PB0161290" / "ENDFXWSF", sealed);
    fs::create_directories(from / "Autosave7");
    write(from / "Autosave8", "a file");
    assert(import_saves::find(from, kKey).empty());  // ghosts, an empty profile and a file

    write(from / "Autosave0" / "A B", plain);
    write(from / "Autosave1" / "A B", sealed);
    write(from / "Autosave1" / "BROKEN", broken);
    write(from / "Autosave1" / "EMPTY", "");
    const auto is = [](const import_saves::Profile& p, const char* folder, const char* name, const char* progress, uint64_t saved) {
        return p.folder == folder && p.name == name && p.progress == progress && p.saved == saved;
    };
    auto found = import_saves::find(from, kKey);  // no details
    assert(found.size() == 2 && is(found[0], "Autosave0", "Autosave0", "", 0) && is(found[1], "Autosave1", "Autosave1", "", 0));
    write(from / "Autosave0" / "QEHGIXXYKM", details(kFirst, true));
    write(from / "Autosave1" / "QEHGIXXYKM", details(kSecond, false));
    fs::permissions(from / "Autosave0" / "A B", fs::perms::owner_write, fs::perm_options::remove);
    found = import_saves::find(from, kKey);  // the last one saved comes first
    assert(found.size() == 2 && is(found[0], "Autosave1", "Player One", "XP: 0", 20241217183527));
    assert(is(found[1], "Autosave0", "Zo\u00eb \u0416", "XP: 12", 20221028163213));
    assert(import_saves::find(from, std::string(64, '0'))[0].name == "Autosave0");  // another key

    const auto check = [&] {
        assert(import_saves::find(to, kKey).size() == 2);
        assert(read(to / "Autosave0" / "A B") == plain);
        assert(read(to / "Autosave1" / "A B") == rebuilt);
        assert(read(to / "Autosave1" / "BROKEN") == broken && read(to / "Autosave1" / "EMPTY").empty());
        assert(read(to / "PB0161290" / "ENDFXWSF") == rebuilt);
        write(to / "Autosave0" / "A B", "new");  // not read-only as the original is
        assert(read(to / "Autosave0" / "A B") == "new");
        assert(read(from / "Autosave0" / "A B") == plain && read(from / "Autosave1" / "A B") == sealed);
        assert(!fs::exists(to.parent_path() / "savegame.import"));
    };
    // No folder yet, and the remains of an interrupted import.
    write(to.parent_path() / "savegame.import" / "Autosave5" / "HALF", "x");
    import_saves::copy(from, to, kKey);
    check();
    assert(read(to / "Autosave0" / "QEHGIXXYKM") == details(kFirst, false));
    assert(read(to / "Autosave1" / "QEHGIXXYKM") == details(kSecond, false));
    assert(!fs::exists(to.parent_path() / "savegame.old"));
    // An empty folder is replaced, one with something in it is kept.
    fs::remove_all(to);
    fs::create_directories(to);
    import_saves::copy(from, to, kKey, "Autosave0", 20270102120000);
    check();
    assert(!fs::exists(to.parent_path() / "savegame.old"));
    // The chosen profile is now the last one saved, and nothing else about it changed.
    found = import_saves::find(to, kKey);
    assert(is(found[0], "Autosave0", "Zo\u00eb \u0416", "XP: 12", 20270102120000));
    assert(is(found[1], "Autosave1", "Player One", "XP: 0", 20241217183527));
    const std::string before = details(kFirst, false), after = read(to / "Autosave0" / "QEHGIXXYKM");
    size_t changed = 0;
    for (size_t i = 8; i < before.size(); ++i) changed += before[i] != after[i];
    assert(after.size() == before.size() && changed > 0 && changed <= 32);
    uint32_t sum = 0, stored, word;
    std::memcpy(&stored, after.data() + 4, 4);
    for (size_t i = 28; i < after.size(); i += 4) std::memcpy(&word, after.data() + i, 4), sum += word;
    assert(sum == stored);
    for (const char* kept : {"savegame.old", "savegame.old2"}) {
        fs::remove_all(to);
        write(to / "PB0000000" / "GHOST", kept);
        import_saves::copy(from, to, kKey);
        check();
        assert(read(to.parent_path() / kept / "PB0000000" / "GHOST") == kept);
    }

    // A file that cannot be read: what was there stays.
    const HANDLE locked = CreateFileW((from / "Autosave1" / "A B").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    assert(locked != INVALID_HANDLE_VALUE);
    bool failed = false;
    try {
        import_saves::copy(from, to, kKey);
    } catch (const fs::filesystem_error&) {
        failed = true;
    }
    CloseHandle(locked);
    assert(failed && read(to / "Autosave0" / "A B") == "new");

    fs::permissions(from / "Autosave0" / "A B", fs::perms::owner_write, fs::perm_options::add);
    fs::remove_all(root);
}
