// Windows host layer tests (see CMakeLists.txt). Shims are called as the game
// calls them: by export name, with arguments on the guest stack.
#include <windows.h>
#include <psapi.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "../../platform/platform.h"
#include "../../shims/vfs.h"
#include "recomp/host.h"
#include "recomp/seh.h"

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stdout);                                        \
            std::_Exit(1);                                              \
        }                                                               \
    } while (0)

// ---- what the lifted game and the SDL host normally provide ----
extern "C" {
const RecompFnEntry recomp_fn_table[1] = {};
const uint32_t recomp_fn_count = 0;
const RecompImport recomp_import_table[1] = {};
const uint32_t recomp_import_count = 0;
const RecompImageInfo recomp_image_info = {"", 0x400000, 0x10000, 0, 0, 0, 0, 0};
}
static std::string g_game_dir;
std::string rt::game_dir() { return g_game_dir; }
platform::Renderer platform::renderer() { return Renderer::DX11; }
namespace shim {
uint32_t resolve_export(const std::string& dll, const char* name, uint16_t ordinal);
}

namespace {

X86* g_cpu = nullptr;

uint32_t kernel32(const char* name, std::initializer_list<uint32_t> args) {  //-V1071 some exports return nothing
    const uint32_t fn = shim::resolve_export("kernel32.dll", name, 0);
    CHECK(fn);
    return rt::invoke(g_cpu, fn, args, true);
}
uint32_t winsock(uint16_t ordinal, std::initializer_list<uint32_t> args) {
    const uint32_t fn = shim::resolve_export("ws2_32.dll", nullptr, ordinal);
    CHECK(fn);
    return rt::invoke(g_cpu, fn, args, true);
}
uint32_t str(const std::string& s) { return rt::guest_strdup(s); }

DWORD state_of(uint32_t guest) {
    MEMORY_BASIC_INFORMATION info{};
    CHECK(VirtualQuery(rt::host_ptr(guest), &info, sizeof info));
    return info.State;
}

// ---- memory ----
void test_memory() {
    CHECK(state_of(0x1000) == MEM_RESERVE);  // null pointers fault

    const uint32_t a = rt::vm_alloc(0, 0x30000, true);
    CHECK(a);
    std::memset(rt::host_ptr(a), 0xAB, 0x30000);
    CHECK(rt::vm_alloc(a + 0x1000, 0x1000, true) == a + 0x1000);
    CHECK(rd8(a + 0x1000) == 0xAB);  // committing again keeps the contents

    CHECK(rt::vm_free(a + 0x1000, 0x1000, false));
    CHECK(rd8(a + 0xFFF) == 0xAB && rd8(a + 0x1000) == 0 && rd8(a + 0x1FFF) == 0 && rd8(a + 0x2000) == 0xAB);
    CHECK(rt::vm_free(a + 0x5800, 0x1000, false));  // every page touched
    CHECK(rd8(a + 0x4FFF) == 0xAB && rd8(a + 0x5000) == 0 && rd8(a + 0x6FFF) == 0 && rd8(a + 0x7000) == 0xAB);

    const uint32_t r = rt::vm_alloc(0, 0x100000, false);
    CHECK(r && state_of(r) == MEM_RESERVE);
    CHECK(rt::vm_alloc(r + 0x4000, 0x1000, true));
    CHECK(state_of(r + 0x3000) == MEM_RESERVE && state_of(r + 0x4000) == MEM_COMMIT && state_of(r + 0x5000) == MEM_RESERVE);
    wr32(r + 0x4000, 0x12345678);
    CHECK(rt::vm_free(r, 0, true));
    CHECK(rt::vm_query(r).free);
    CHECK(rd32(r + 0x4000) == 0 && state_of(r + 0x5000) == MEM_RESERVE);  // only what was committed

    CHECK(rt::vm_free(a, 0, true));
    CHECK(rt::vm_alloc(a, 0x30000, true) == a);
    for (uint32_t i = 0; i < 0x30000; i += 4) CHECK(rd32(a + i) == 0);

    const uint32_t h = rt::heap_alloc(300 * 1024);  // a block with its own region
    wr32(h, 1);
    rt::heap_free(h);
    CHECK(rd32(h) == 0);  // still readable

    // and at no moment unreadable: another thread may be reading it
    std::atomic<bool> stop{false};
    const uint32_t b = rt::vm_alloc(0, 0x100000, true);
    std::thread reader([&] {
        while (!stop)
            for (uint32_t i = 0; i < 0x100000; i += 0x1000) (void)rd32(b + i);
    });
    for (int i = 0; i < 300; ++i) {
        CHECK(rt::vm_free(b, 0, true));
        CHECK(rt::vm_alloc(b, 0x100000, true) == b);
        wr32(b, 1);
    }
    stop = true;
    reader.join();
    CHECK(rt::vm_free(b, 0, true));
}

// ---- threads ----
[[gnu::noinline]] uint32_t recurse(uint32_t depth) {
    volatile char frame[4096];
    frame[0] = char(depth);
    const uint32_t below = depth ? recurse(depth - 1) : 0;
    return below + (frame[0] == char(depth));
}
void RECOMP_FN guest_recurse(X86* c) {
    c->eax = recurse(rd32(c->esp + 4));
    c->esp += 8;
}
void RECOMP_FN guest_exit(X86* c) {
    // ExitThread from under host frames, as a shim's callback would.
    std::function<void(int)> nest = [&](int n) {
        if (n) nest(n - 1);
        else rt::exit_current_thread(rd32(c->esp + 4));
    };
    nest(20);
}
std::atomic<bool> g_release{false};
void RECOMP_FN guest_wait(X86* c) {
    while (!g_release) Sleep(1);
    c->eax = 0;
    c->esp += 8;
}

uint32_t run_thread(recomp_fn fn, uint32_t param) {
    std::promise<uint32_t> done;
    rt::start_thread(rt::alloc_thunk(fn), param, 0, false, [&](uint32_t code) { done.set_value(code); });
    return done.get_future().get();
}
size_t committed_mb() {
    PROCESS_MEMORY_COUNTERS_EX m{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m));
    return m.PrivateUsage >> 20;
}

void test_threads() {
    CHECK(run_thread(guest_recurse, 12000) == 12001);  // about 48 MB of host stack
    for (int i = 0; i < 50; ++i) CHECK(run_thread(guest_exit, 7 + i) == uint32_t(7 + i));

    std::atomic<int> ended{0};
    const uint32_t id = rt::start_thread(rt::alloc_thunk(guest_exit), 1, 0, true, [&](uint32_t) { ++ended; });
    Sleep(50);
    CHECK(ended == 0);
    CHECK(rt::resume_thread(id) == 1);
    while (!ended) Sleep(1);  //-V776 the thread's exit callback changes it

    // Stacks are reserved, not committed: 16 threads would otherwise cost 1 GB.
    const size_t before = committed_mb();
    const uint32_t entry = rt::alloc_thunk(guest_wait);
    for (int i = 0; i < 16; ++i) rt::start_thread(entry, 0, 0, false, [&](uint32_t) { ++ended; });
    Sleep(100);
    const size_t during = committed_mb();
    g_release = true;
    while (ended != 17) Sleep(1);  //-V776 the threads' exit callbacks change it
    std::printf("16 guest threads commit %zu MB\n", during - before);
    CHECK(during - before < 64);
}

// ---- SEH frames ----
[[gnu::noinline]] void resume_from_below(int depth, uint32_t target) {
    std::string local(64, 'x');  // a frame with a destructor to skip
    if (depth) resume_from_below(depth - 1, target);
    else recomp_resume_at(target);
    CHECK(local.size() == 0);  // never returns here
}
[[gnu::noinline]] void inner_frame(uint32_t target) {
    static const uint32_t labels[] = {0x3000};
    RecompFrame f;
    recomp_frame_enter(&f, labels, 1);
    if (RECOMP_SETJMP(f.jb)) CHECK(!"resumed in the wrong frame");
    resume_from_below(10, target);
}
void test_frames() {
    static const uint32_t labels[] = {0x1000, 0x2000};
    for (volatile int i = 0; i < 1000; i = i + 1) {
        RecompFrame f;
        recomp_frame_enter(&f, labels, 2);
        if (!RECOMP_SETJMP(f.jb)) {
            inner_frame(i & 1 ? 0x1000 : 0x2000);
            CHECK(!"not resumed");
        }
        CHECK(f.target == (i & 1 ? 0x1000u : 0x2000u));
        recomp_frame_leave(&f);
    }
    recomp_resume_at(0x1000);  // no active frame owns it: returns
}

// ---- files ----
constexpr uint32_t kRead = 0x80000000, kWrite = 0x40000000, kInvalid = 0xFFFFFFFF;
constexpr uint32_t kCreateAlways = 2, kOpenExisting = 3;

std::string found_names(const std::string& pattern) {
    const uint32_t data = rt::heap_alloc(320, true);
    std::string names;
    const uint32_t h = kernel32("FindFirstFileA", {str(pattern), data});
    if (h == kInvalid) return names;
    do names += std::string(reinterpret_cast<const char*>(rt::host_ptr(data + 44))) + ";";
    while (kernel32("FindNextFileA", {h, data}));
    CHECK(kernel32("FindClose", {h}));
    return names;
}

// A missing (NULL) or empty name or string: what the system's own functions answer.
void test_missing_names() {
    const uint32_t buf = rt::heap_alloc(1024, true), file = str("C:\\Users\\Player\\kept.txt");
    auto refused = [](uint32_t result, uint32_t failure, uint32_t error) {
        return result == failure && kernel32("GetLastError", {}) == error;
    };
    CHECK(kernel32("CloseHandle", {kernel32("CreateFileA", {file, kWrite, 0, 0, kCreateAlways, 0, 0})}));
    for (const uint32_t name : {0u, str("")}) {
        for (const uint32_t how : {kCreateAlways, kOpenExisting})
            CHECK(refused(kernel32("CreateFileA", {name, kRead, 0, 0, how, 0, 0}), kInvalid, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("GetFileAttributesA", {name}), kInvalid, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("GetFileAttributesExA", {name, 0, buf}), 0, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("CreateDirectoryA", {name, 0}), 0, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("RemoveDirectoryA", {name}), 0, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("DeleteFileA", {name}), 0, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("FindFirstFileA", {name, buf}), kInvalid, ERROR_PATH_NOT_FOUND));
        CHECK(refused(kernel32("GetFullPathNameA", {name, 1024, buf, 0}), 0, ERROR_INVALID_NAME));
        CHECK(refused(kernel32("SetCurrentDirectoryA", {name}), 0, name ? ERROR_INVALID_NAME : ERROR_INVALID_PARAMETER));
    }
    CHECK(kernel32("GetFileAttributesA", {file}) != kInvalid);

    const uint32_t all = uint32_t(-1), empty = str("");
    CHECK(refused(kernel32("MultiByteToWideChar", {1252, 0, 0, all, buf, 64}), 0, ERROR_INVALID_PARAMETER));
    CHECK(refused(kernel32("GetStringTypeA", {0x809, 1, 0, all, buf}), 0, ERROR_INVALID_PARAMETER));
    CHECK(refused(kernel32("LCMapStringA", {0x809, 0x100, 0, all, buf, 64}), 0, ERROR_INVALID_PARAMETER));
    CHECK(kernel32("MultiByteToWideChar", {1252, 0, empty, all, buf, 64}) == 1);
    CHECK(kernel32("LCMapStringA", {0x809, 0x100, empty, all, buf, 64}) == 1);
    CHECK(kernel32("lstrlenA", {0}) == 0 && kernel32("lstrlenA", {file}) == 24);
    CHECK(kernel32("lstrcmpiA", {0, 0}) == 0 && kernel32("lstrcmpiA", {empty, 0}) == 1);
    CHECK(kernel32("lstrcmpiA", {0, empty}) == all && kernel32("lstrcmpiA", {str("A"), str("a")}) == 0);
}

void test_files() {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / ("dirt2-windows-test-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(base / "game" / "System");
    g_game_dir = (base / "game").string();
    vfs::set_data_dir((base / "data").string());  // backslashes, as the user or Windows supplies them
    CHECK(vfs::is_data_path(vfs::host_path("C:\\Users\\Player\\x")));

    // Every byte value: text mode would change line endings and stop at Ctrl-Z.
    const std::string dir = "C:\\Users\\Player\\Documents\\My Games";
    std::vector<uint8_t> bytes(1024);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i);
    const uint32_t buf = rt::heap_alloc(4096, true), n = rt::heap_alloc(8, true), ov = rt::heap_alloc(32, true);
    std::memcpy(rt::host_ptr(buf), bytes.data(), bytes.size());
    const uint32_t f = kernel32("CreateFileA", {str(dir + "\\data.bin"), kRead | kWrite, 0, 0, kCreateAlways, 0, 0});
    CHECK(f != kInvalid);  // missing parent folders are created
    CHECK(kernel32("WriteFile", {f, buf, 1024, n, 0}) && rd32(n) == 1024);
    const fs::path host = base / "data/C/Users/Player/Documents/My Games/data.bin";
    CHECK(fs::file_size(host) == 1024);

    // A read at an offset leaves the sequential position alone.
    CHECK(kernel32("SetFilePointer", {f, 10, 0, 0}) == 10);
    wr32(ov + 8, 512);
    std::memset(rt::host_ptr(buf), 0, 4096);
    CHECK(kernel32("ReadFile", {f, buf, 300, n, ov}) && rd32(n) == 300);
    CHECK(!std::memcmp(rt::host_ptr(buf), bytes.data() + 512, 300));
    CHECK(kernel32("ReadFile", {f, buf, 4096, n, 0}) && rd32(n) == 1014);
    CHECK(!std::memcmp(rt::host_ptr(buf), bytes.data() + 10, 1014));
    wr32(ov + 8, 1024);
    CHECK(!kernel32("ReadFile", {f, buf, 16, n, ov}) && kernel32("GetLastError", {}) == 38);  // ERROR_HANDLE_EOF

    // Offsets past 4 GB.
    CHECK(kernel32("SetFilePointerEx", {f, 0x40000000, 1, n, 0}) && rd64(n) == 0x140000000ull);
    CHECK(kernel32("SetFilePointer", {f, 100, 0, 0}) == 100 && kernel32("SetEndOfFile", {f}));
    CHECK(kernel32("GetFileSizeEx", {f, n}) && rd64(n) == 100);

    // Growing a file (the game's 2 GB replay) must not write its contents.
    IO_COUNTERS before, after;
    CHECK(GetProcessIoCounters(GetCurrentProcess(), &before));
    CHECK(kernel32("SetFilePointer", {f, 256 << 20, 0, 0}) == 256 << 20 && kernel32("SetEndOfFile", {f}));
    CHECK(GetProcessIoCounters(GetCurrentProcess(), &after));
    CHECK(after.WriteTransferCount - before.WriteTransferCount < 1 << 20);
    CHECK(kernel32("SetFilePointer", {f, 0, 0, 1}) == 256 << 20 && fs::file_size(host) == 256 << 20);
    CHECK(kernel32("SetFilePointer", {f, 100, 0, 0}) == 100 && kernel32("SetEndOfFile", {f}));

    // Names: wildcards, any case, and beyond ASCII.
    const uint32_t wide = rt::heap_alloc(512, true);
    const std::u16string name = u"C:\\Users\\Player\\Documents\\My Games\\Zo\u00eb \u65e5.sav";
    std::memcpy(rt::host_ptr(wide), name.data(), name.size() * 2);
    const uint32_t g = kernel32("CreateFileW", {wide, kWrite, 0, 0, kCreateAlways, 0, 0});
    CHECK(g != kInvalid && fs::exists(host.parent_path() / fs::path(u"Zo\u00eb \u65e5.sav")));
    CHECK(found_names(dir + "\\*.BIN") == "data.bin;");
    CHECK(found_names(dir + "\\d?t*.b*n") == "data.bin;");
    CHECK(found_names(dir + "\\d?.bin").empty() && found_names(dir + "\\*.bi").empty());
    CHECK(vfs::host_path("system").ends_with("game/System"));

    // A file served in place of the game's own: both can be found.
    vfs::set_override("system/states.bin", "patched.bin");
    CHECK(vfs::host_path("C:\\Dirt2\\System\\states.bin") == "patched.bin");
    CHECK(vfs::game_file("C:\\Dirt2\\system\\States.bin").ends_with("game/System/States.bin"));
    CHECK(vfs::game_file("system") == vfs::host_path("system"));

    // Handle information: attributes, index and times, for files and folders.
    const uint32_t info = rt::heap_alloc(64, true), info2 = rt::heap_alloc(64, true);
    CHECK(kernel32("GetFileInformationByHandle", {f, info}) && kernel32("GetFileInformationByHandle", {g, info2}));
    CHECK(rd64(info + 44) && rd64(info + 44) != rd64(info2 + 44));
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const uint64_t t = uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime, minute = 600000000;
    CHECK(rd64(info + 20) > t - minute && rd64(info + 20) < t + minute);
    const uint32_t d = kernel32("CreateFileA", {str(dir), kRead, 0, 0, kOpenExisting, 0x02000000, 0});
    CHECK(d != kInvalid && kernel32("GetFileInformationByHandle", {d, info}) && (rd32(info) & 0x10));
    CHECK(kernel32("CreateFileA", {str(dir + "\\none"), kRead, 0, 0, kOpenExisting, 0, 0}) == kInvalid);
    CHECK(kernel32("GetLastError", {}) == 2);  // ERROR_FILE_NOT_FOUND

    for (const uint32_t h : {f, g, d}) CHECK(kernel32("CloseHandle", {h}));
    CHECK(kernel32("CreateDirectoryA", {str(dir + "\\sub"), 0}) && !kernel32("CreateDirectoryA", {str(dir + "\\sub"), 0}));
    CHECK(kernel32("GetLastError", {}) == 183);  // ERROR_ALREADY_EXISTS
    CHECK(kernel32("RemoveDirectoryA", {str(dir + "\\sub")}));
    CHECK(kernel32("DeleteFileA", {str(dir + "\\data.bin")}) && !fs::exists(host));

    SYSTEMTIME local;
    GetLocalTime(&local);
    kernel32("GetLocalTime", {info});
    CHECK(rd16(info) == local.wYear && rd16(info + 2) == local.wMonth);
    test_missing_names();
    fs::remove_all(base);
}

void test_network() {
    CHECK(winsock(11, {str("127.0.0.1")}) == 0x0100007F);
    for (const char* bad : {"256.1.1.1", "1.2.3", "1.2.3.4x", "host"}) CHECK(winsock(11, {str(bad)}) == 0xFFFFFFFF);
    CHECK(!std::strcmp(rt::host_str(winsock(12, {0xFE01A8C0})), "192.168.1.254"));
}

[[gnu::noinline]] uint32_t overflow(uint32_t n) {
    volatile char frame[4096];
    frame[n % 4096] = 1;
    return n == ~0u ? 0 : overflow(n + 1) + frame[n % 4096];
}
void RECOMP_FN guest_overflow(X86* c) { c->eax = overflow(0); }

// Runs a test that ends its process, and passes on its output and exit code
// (ctest itself counts an exception code as a failure, whatever was printed).
int run_child(const std::string& exe, const std::string& test) {
    FILE* child = _popen(("\"\"" + exe + "\" " + test + " 2>&1\"").c_str(), "r");
    CHECK(child);
    char line[1024];
    while (std::fgets(line, sizeof line, child)) std::fputs(line, stdout);
    std::printf("exit code %08X\n", unsigned(_pclose(child)));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string test = argc > 1 ? argv[1] : "";
    if (argc > 2 && test == "child") return run_child(argv[0], argv[2]);
    rt::install_crash_handler();
    if (test == "crash") {  // before there is a guest
        volatile uintptr_t bad = 0x10;
        *reinterpret_cast<volatile int*>(bad) = 1;  //-V566 the crash under test
    }
    CHECK(rt::mem_init());
    g_cpu = rt::create_main_thread();
    if (test == "memory") test_memory();
    else if (test == "threads") test_threads();
    else if (test == "frames") test_frames();
    else if (test == "files") test_files();
    else if (test == "network") test_network();
    else if (test == "guest_crash") {
        g_cpu->eax = 42;
        return int(rd32(0x10));
    } else if (test == "overflow") {
        run_thread(guest_overflow, 0);
    } else if (test == "fatal") {
        g_cpu->ebx = 0x70000000;
        rt::fatal("test message %d", 7);
    } else {
        CHECK(!"unknown test");
    }
    std::printf("%s: ok\n", test.c_str());
    return 0;
}
