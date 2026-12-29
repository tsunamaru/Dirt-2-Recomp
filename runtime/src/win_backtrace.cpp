#include "win_backtrace.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

namespace rt::win {

int capture(void** frames, int max, const void* context) {
    CONTEXT c;
    if (context) c = *static_cast<const CONTEXT*>(context);
    else RtlCaptureContext(&c);
    int n = 0;
    while (n < max && c.Rip) {
        frames[n++] = reinterpret_cast<void*>(c.Rip);
        DWORD64 base = 0;
        if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handler_data, &frame, nullptr);
        } else {
            // No unwind data: a leaf function, or a call to a bad address. Either
            // way the return address is on top of the stack.
            c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
            c.Rsp += 8;
        }
    }
    return n;
}

void print(void* const* frames, int count) {
    for (int i = 0; i < count; ++i) {
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<const char*>(frames[i]), &module))
            GetModuleFileNameA(module, path, sizeof path);
        const char* slash = std::strrchr(path, '\\');
        std::fprintf(stderr, "  %2d %s+0x%llx\n", i, slash ? slash + 1 : path,
                     (unsigned long long)(reinterpret_cast<uintptr_t>(frames[i]) - reinterpret_cast<uintptr_t>(module)));
    }
}

}  // namespace rt::win
