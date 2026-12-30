#pragma once

#include <cstdint>
#include <cstdlib>

namespace shim {
// Keep development controls out of release hot paths, even if a launcher
// supplies environment variables itself.
#if defined(DIRT2_SWITCH_RELEASE)
inline constexpr const char* debug_env(const char*) { return nullptr; }
#else
inline const char* debug_env(const char* key) { return std::getenv(key); }
#endif
// The number in a development control, or fallback when it is not set.
inline uint32_t debug_env_number(const char* key, uint32_t fallback = 0) {
    const char* value = debug_env(key);
    return value ? uint32_t(std::atoi(value)) : fallback;
}
} // namespace shim
