// Host locks for the paths the game takes thousands of times per frame.
//
// On Windows, winpthreads' mutex and condition variable (behind std::mutex and
// std::condition_variable) cost several kernel calls per wake-up; the system's
// own locks stay in user mode when nobody waits. Elsewhere these are the
// standard types.
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace rt {

#if defined(_WIN32)

class Mutex {
    void* state = nullptr;  // SRWLOCK
    friend class Condition;

public:
    constexpr Mutex() = default;
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;
    void lock();
    bool try_lock();
    void unlock();
};

class RecursiveMutex {
    alignas(void*) unsigned char state[40];  // CRITICAL_SECTION

public:
    RecursiveMutex();
    ~RecursiveMutex();
    RecursiveMutex(const RecursiveMutex&) = delete;
    RecursiveMutex& operator=(const RecursiveMutex&) = delete;
    void lock();
    bool try_lock();
    void unlock();
};

class Condition {
    void* state = nullptr;  // CONDITION_VARIABLE

public:
    constexpr Condition() = default;
    Condition(const Condition&) = delete;
    Condition& operator=(const Condition&) = delete;
    void notify_one();
    void notify_all();
    // May wake spuriously, like the standard one.
    void wait(std::unique_lock<Mutex>& lock);
    void wait_until(std::unique_lock<Mutex>& lock, std::chrono::steady_clock::time_point end);
};

#else

using Mutex = std::mutex;
using RecursiveMutex = std::recursive_mutex;
using Condition = std::condition_variable;

#endif

}  // namespace rt
