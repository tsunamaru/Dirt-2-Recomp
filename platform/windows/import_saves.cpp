#include "import_saves.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

namespace fs = std::filesystem;

namespace import_saves {
namespace {

// What precedes a save file's data (00B1EA80 writes it, 00B0A290 checks the sum and the
// version): this header's size, then the header, which the game passes through
// XLiveProtectData. Games for Windows LIVE encrypts it there, for its user and PC. The data
// itself has the game's own encryption, the same everywhere.
struct Header {
    uint32_t sum;  // of the data's 32-bit words
    uint32_t version;
    uint32_t size;  // of the data
    uint32_t padding;
    uint64_t profile;  // the profile's number, which the game never reads back from here
};
constexpr uint32_t kVersion = 623;
constexpr size_t kData = sizeof(uint32_t) + sizeof(Header);

// Puts the sum of the data into a file's plain header.
void add_up(std::vector<char>& file) {
    uint32_t sum = 0;
    for (size_t i = kData; i + 4 <= file.size(); i += 4) {
        uint32_t word;
        std::memcpy(&word, file.data() + i, sizeof word);
        sum += word;
    }
    std::memcpy(file.data() + sizeof(uint32_t), &sum, sizeof sum);
}

// Gives a file whose header is encrypted a new one: everything in it follows from the data.
void unseal(std::vector<char>& file) {
    uint32_t sealed = 0;
    if (file.size() < sizeof sealed) return;
    std::memcpy(&sealed, file.data(), sizeof sealed);
    if (sealed == sizeof(Header) || sealed > file.size() - sizeof sealed) return;
    file.erase(file.begin(), file.begin() + std::ptrdiff_t(sizeof sealed + sealed));
    constexpr uint32_t plain = sizeof(Header);
    const Header header{0, kVersion, uint32_t(file.size()), 0, 0};
    char start[kData];
    std::memcpy(start, &plain, sizeof plain);
    std::memcpy(start + sizeof plain, &header, sizeof header);
    file.insert(file.begin(), std::begin(start), std::end(start));
    add_up(file);
}

// The data is encrypted with AES-256, each 16 bytes for themselves, in pieces of 1024 bytes
// that follow their size (00BF9480, 00BF9680).
constexpr size_t kPiece = 1024;
bool crypt(char* piece, const std::string& key, bool encrypt) {
    UCHAR bytes[32];
    if (key.size() != 2 * sizeof bytes) return false;
    for (size_t i = 0; i < sizeof bytes; ++i) bytes[i] = UCHAR(std::strtoul(key.substr(2 * i, 2).c_str(), nullptr, 16));
    BCRYPT_ALG_HANDLE aes = nullptr;
    BCRYPT_KEY_HANDLE secret = nullptr;
    wchar_t mode[] = BCRYPT_CHAIN_MODE_ECB;
    const auto data = reinterpret_cast<PUCHAR>(piece);
    ULONG size = 0;
    const bool done = BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(mode), sizeof mode, 0) >= 0 &&
        BCryptGenerateSymmetricKey(aes, &secret, nullptr, 0, bytes, sizeof bytes, 0) >= 0 &&
        (encrypt ? BCryptEncrypt : BCryptDecrypt)(secret, data, kPiece, nullptr, nullptr, 0, data, kPiece, &size, 0) >= 0;
    if (secret) BCryptDestroyKey(secret);
    if (aes) BCryptCloseAlgorithmProvider(aes, 0);
    return done;  //-V1020 aes is null if it never opened
}

// Each save folder has a file with what the game's lists show: the lengths of four texts
// (the folder, "DiRT 2", the driver's name, the progress), another number, the texts, and
// the times of the first and the last save.
constexpr const char* kDetails = "QEHGIXXYKM";
struct Details {
    std::vector<char> piece;  // decrypted
    std::string name, progress;
    size_t saved_at = 0;
    uint64_t saved = 0;
};
constexpr size_t kPieceAt = kData + sizeof(uint32_t);

std::optional<Details> read_details(const std::vector<char>& file, const std::string& key) {
    if (file.size() < kPieceAt + kPiece) return {};
    Details d;
    d.piece.assign(file.begin() + kPieceAt, file.begin() + kPieceAt + kPiece);
    if (!crypt(d.piece.data(), key, false)) return {};
    uint16_t length[4];
    std::memcpy(length, d.piece.data(), sizeof length);
    const size_t texts = sizeof length + sizeof(uint32_t), name = texts + length[0] + length[1];
    d.saved_at = name + length[2] + length[3] + sizeof(uint64_t);
    if (d.saved_at + sizeof d.saved > kPiece || std::memcmp(d.piece.data() + texts, "Autosave", 8) != 0) return {};
    d.name.assign(d.piece.data() + name, length[2]);
    d.progress.assign(d.piece.data() + name + length[2], length[3]);
    std::memcpy(&d.saved, d.piece.data() + d.saved_at, sizeof d.saved);
    return d;
}

std::vector<char> read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<char> file{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (!in.is_open() || in.bad() || file.size() != fs::file_size(path))
        throw fs::filesystem_error("cannot read a saved game", path, std::make_error_code(std::errc::io_error));
    unseal(file);
    return file;
}

void write(const fs::path& path, const std::vector<char>& file) {
    std::ofstream out(path, std::ios::binary);
    out.write(file.data(), std::streamsize(file.size()));
    out.close();
    if (!out) throw fs::filesystem_error("cannot write a saved game", path, std::make_error_code(std::errc::io_error));
}

// Changes when a profile was last saved.
void set_saved(const fs::path& path, const std::string& key, uint64_t now) {
    std::vector<char> file = read(path);
    auto details = read_details(file, key);
    if (!details) return;
    std::memcpy(details->piece.data() + details->saved_at, &now, sizeof now);
    if (!crypt(details->piece.data(), key, true)) return;
    std::copy(details->piece.begin(), details->piece.end(), file.begin() + kPieceAt);
    add_up(file);
    write(path, file);
}

// `path` with something added to its last part.
fs::path beside(fs::path path, const std::string& suffix) { return path += suffix; }

}  // namespace

// Each profile is a folder "Autosave<number>". The "PB<numbers>" folders next to them hold
// the ghosts of the best laps.
std::vector<Profile> find(const fs::path& savegame, const std::string& key) {
    std::vector<Profile> found;
    std::error_code ec;
    for (fs::directory_iterator it(savegame, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path folder = it->path().filename();
        std::error_code unknown;
        if (_wcsnicmp(folder.c_str(), L"Autosave", 8) != 0 || !it->is_directory(unknown) || fs::is_empty(*it, unknown) ||
            unknown)
            continue;
        Profile profile{folder.string(), folder.string(), "", 0};
        try {
            if (const auto details = read_details(read(it->path() / kDetails), key)) {
                profile.name = details->name;
                profile.progress = details->progress;
                profile.saved = details->saved;
            }
        } catch (const fs::filesystem_error&) {  //-V565 missing or locked: listed without details
        }
        found.push_back(std::move(profile));
    }
    std::stable_sort(found.begin(), found.end(), [](const Profile& a, const Profile& b) { return a.saved > b.saved; });
    return found;
}

void copy(const fs::path& from, const fs::path& to, const std::string& key, const std::string& open, uint64_t now) {
    const fs::path fresh = beside(to, ".import");
    fs::remove_all(fresh);  // what an interrupted import left
    fs::create_directories(fresh);
    for (const auto& folder : fs::directory_iterator(from)) {
        if (!folder.is_directory()) continue;
        const fs::path target = fresh / folder.path().filename();
        fs::create_directory(target);
        for (const auto& file : fs::directory_iterator(folder))
            if (file.is_regular_file()) write(target / file.path().filename(), read(file));
    }
    if (!open.empty()) set_saved(fresh / open / kDetails, key, now);
    std::error_code not_empty;
    if (fs::exists(to) && !fs::remove(to, not_empty)) {
        fs::path old = beside(to, ".old");
        for (int i = 2; fs::exists(old); ++i) old = beside(to, ".old" + std::to_string(i));
        fs::rename(to, old);
    }
    fs::rename(fresh, to);
}

}  // namespace import_saves
