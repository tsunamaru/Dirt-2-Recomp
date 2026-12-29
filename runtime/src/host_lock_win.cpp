// Windows locks behind recomp/host_lock.h, kept out of the header so that it
// does not bring in windows.h.
#include "recomp/host_lock.h"

#include <windows.h>

#include <algorithm>
#include <new>

namespace rt {

namespace {
SRWLOCK* srw(void*& state) { return reinterpret_cast<SRWLOCK*>(&state); }
CONDITION_VARIABLE* cv(void*& state) { return reinterpret_cast<CONDITION_VARIABLE*>(&state); }
}  // namespace

static_assert(sizeof(SRWLOCK) == sizeof(void*) && sizeof(CONDITION_VARIABLE) == sizeof(void*));
static_assert(sizeof(CRITICAL_SECTION) == 40 && alignof(CRITICAL_SECTION) <= alignof(void*));

void Mutex::lock() { AcquireSRWLockExclusive(srw(state)); }
bool Mutex::try_lock() { return TryAcquireSRWLockExclusive(srw(state)) != 0; }
void Mutex::unlock() { ReleaseSRWLockExclusive(srw(state)); }

RecursiveMutex::RecursiveMutex() { InitializeCriticalSection(new (state) CRITICAL_SECTION); }  //-V730 which fills state
RecursiveMutex::~RecursiveMutex() { DeleteCriticalSection(std::launder(reinterpret_cast<CRITICAL_SECTION*>(state))); }
void RecursiveMutex::lock() { EnterCriticalSection(std::launder(reinterpret_cast<CRITICAL_SECTION*>(state))); }
bool RecursiveMutex::try_lock() {
    return TryEnterCriticalSection(std::launder(reinterpret_cast<CRITICAL_SECTION*>(state))) != 0;
}
void RecursiveMutex::unlock() { LeaveCriticalSection(std::launder(reinterpret_cast<CRITICAL_SECTION*>(state))); }

void Condition::notify_one() { WakeConditionVariable(cv(state)); }
void Condition::notify_all() { WakeAllConditionVariable(cv(state)); }
void Condition::wait(std::unique_lock<Mutex>& lock) {
    SleepConditionVariableSRW(cv(state), srw(lock.mutex()->state), INFINITE, 0);
}
void Condition::wait_until(std::unique_lock<Mutex>& lock, std::chrono::steady_clock::time_point end) {
    // Round up: waking early would only make the caller come back with 0 ms.
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
    SleepConditionVariableSRW(cv(state), srw(lock.mutex()->state), DWORD(std::clamp<long long>(left, 0, INFINITE - 1)), 0);
}

}  // namespace rt
