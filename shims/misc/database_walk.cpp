// The game keeps meshes, shaders and textures in "databases": 512 lists by name and one per
// type, which go through the resources themselves. A database has a lock, but not everybody
// takes it.
//
// While a race loads, a loader thread packs the shaders (008E0B70) and walks WorldDatabase,
// with the lock. At the same time the main thread makes and deletes environment map cameras
// ("env map face camera N"), without it: 12 to 35 deletions fell into one load's walks. A Mac
// crashed in such a walk, in its callback 008FACA0, on an entry that was no resource any more:
// one deleted just then, or one that two threads at the same list had left in it.
//
// So a resource goes in or out only while no other thread walks that database, and one at a
// time. The game's lock is no help here. It is not recursive, and some callers have it already.
//
// A walk calls back into the game, which may wait for anything. So nobody waits for a walk
// longer than kPatience, rather than forever: then it goes on, as the game always did.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "../shim.h"

namespace {

constexpr std::chrono::seconds kPatience{1};

struct Walk {
    uint32_t database;
    std::thread::id thread;
};
std::mutex g_mu;  // held while a list changes, but not during a walk
std::condition_variable g_walk_over;
std::vector<Walk> g_walks;
int g_waiting = 0;

// Runs a function of the game that adds or removes a resource: thiscall (database, resource)
void change(X86* c, void(RECOMP_FN* change_list)(X86*)) {
    const auto in_the_way = [database = c->ecx, self = std::this_thread::get_id()](const Walk& w) {
        return w.database == database && w.thread != self;
    };
    std::unique_lock lk(g_mu);
    if (std::any_of(g_walks.begin(), g_walks.end(), in_the_way)) {
        ++g_waiting;
        const bool over = g_walk_over.wait_for(lk, kPatience, [&] { return std::none_of(g_walks.begin(), g_walks.end(), in_the_way); });
        --g_waiting;
        if (!over) {
            rt::log("database %08X: another thread still walks it after %d s, changed anyway", c->ecx, int(kPatience.count()));
            std::erase_if(g_walks, in_the_way);  // wait for it only once
        }
    }
    change_list(c);
}

}  // namespace

extern "C" {

// thiscall (database, callback object): calls it for every resource
void RECOMP_FN f_006F5CC0_orig(X86* c);
void RECOMP_FN f_006F5CC0(X86* c) {
    const uint32_t database = c->ecx;
    const std::thread::id self = std::this_thread::get_id();
    {
        const std::scoped_lock lk(g_mu);
        g_walks.push_back({database, self});
    }
    f_006F5CC0_orig(c);
    const std::scoped_lock lk(g_mu);
    const auto mine = std::find_if(g_walks.rbegin(), g_walks.rend(), [&](const Walk& w) { return w.database == database && w.thread == self; });
    if (mine != g_walks.rend()) g_walks.erase(std::next(mine).base());
    if (g_waiting) g_walk_over.notify_all();
}

// into the list of its type; 00F4E440 takes it out of both lists
void RECOMP_FN f_00F3BD10_orig(X86* c);
void RECOMP_FN f_00F3BD10(X86* c) { change(c, f_00F3BD10_orig); }

// into the list for its name
void RECOMP_FN f_00F4E3E0_orig(X86* c);
void RECOMP_FN f_00F4E3E0(X86* c) { change(c, f_00F4E3E0_orig); }

void RECOMP_FN f_00F4E440_orig(X86* c);
void RECOMP_FN f_00F4E440(X86* c) { change(c, f_00F4E440_orig); }

}  // extern "C"
