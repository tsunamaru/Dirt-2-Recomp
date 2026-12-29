// Host stack traces on Windows, which has no execinfo.h (win_backtrace.cpp).
#pragma once

namespace rt::win {

// Code addresses of the calling thread, innermost first. context is the
// CONTEXT* of an exception to start from, or null for the caller itself.
int capture(void** frames, int max, const void* context = nullptr);
// Prints one "module+0xoffset" line per frame to stderr. Name them with
//   llvm-symbolizer --relative-address --obj=dirt2.exe 0xoffset
void print(void* const* frames, int count);

}  // namespace rt::win
