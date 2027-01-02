// Guest memory on POSIX hosts (runtime/src/memory.cpp): what faults, and what reads as zero.
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "recomp/host.h"

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
            std::exit(1);                                                   \
        }                                                                   \
    } while (0)

void rt::log(const char*, ...) {}
void rt::fatal(const char*, ...) { std::abort(); }
uint32_t rt::heap_alloc(uint32_t, bool) { return 0; }  // for guest_strdup, not used here

// Whether writing this byte, relative to the guest window, kills the process.
static bool faults(int64_t offset) {
    std::fflush(stdout);
    const pid_t child = fork();
    if (!child) {
        for (int s : {SIGSEGV, SIGBUS}) std::signal(s, SIG_DFL);
        *reinterpret_cast<volatile uint8_t*>(reinterpret_cast<intptr_t>(recomp_mem) + intptr_t(offset)) = 1;
        _exit(0);
    }
    int status = 0;
    CHECK(child > 0 && waitpid(child, &status, 0) == child);
    return WIFSIGNALED(status) && (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS);
}

int main() {
    constexpr int64_t kSpace = int64_t(1) << 32;
    CHECK(rt::mem_init());

    // Null pointers fault; the rest of the window does not.
    CHECK(faults(0) && faults(0xFFFF));
    CHECK(!faults(0x10000) && !faults(kSpace - 1));
#if defined(__x86_64__)
    // Lifted code adds small offsets to an address without wrapping at 4 GB (RECOMP_EA).
    // Offer the host the places next to the window, where its own mappings would otherwise
    // end up sooner or later: only the guards keep them out.
    for (uint8_t* beside : {recomp_mem - 0x10000, recomp_mem + kSpace})
        CHECK(mmap(beside, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0) != MAP_FAILED);
    CHECK(faults(-1) && faults(-0x10000));
    CHECK(faults(kSpace) && faults(kSpace + 0xFFFF));
#endif

    // Released and decommitted pages read as zero, also where the range is not page aligned.
    const uint32_t a = rt::vm_alloc(0, 0x30000, true);
    CHECK(a);
    std::memset(rt::host_ptr(a), 0xAB, 0x30000);
    CHECK(rt::vm_alloc(a + 0x1000, 0x1000, true) == a + 0x1000);
    CHECK(recomp_mem[a + 0x1000] == 0xAB);  // committing again keeps the contents
    CHECK(rt::vm_free(a + 0x1000, 0x1000, false));
    CHECK(recomp_mem[a + 0xFFF] == 0xAB && recomp_mem[a + 0x1000] == 0 && recomp_mem[a + 0x1FFF] == 0 &&
          recomp_mem[a + 0x2000] == 0xAB);
    CHECK(rt::vm_free(a, 0, true));
    CHECK(rt::vm_alloc(a, 0x30000, true) == a);
    for (uint32_t i = 0; i < 0x30000; ++i) CHECK(recomp_mem[a + i] == 0);
    std::puts("guest memory: guards, commits and releases checked");
}
