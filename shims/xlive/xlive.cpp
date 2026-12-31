// Games for Windows Live, offline (its network half is in xnet.cpp and xsession.cpp, for
// LAN play). One local profile ("Player") is signed in,
// online services report failure, enumerations are empty, protected data is
// stored in the clear. Asynchronous calls complete immediately: XOVERLAPPED
// gets its result, its event is signalled, and ERROR_IO_PENDING is returned,
// which is what the game expects from real GFWL.
//
// Argument counts were taken from the `ret N` of each export in the xliveless
// emulator shipped with the game, from the documented winsock signatures for
// the X* socket forwards, and from the GFWL signatures for exports that tail-
// jump in the emulator. A wrong count shifts the caller's esp and corrupts its
// frame silently (XUserCheckPrivilege did exactly that), so check new ones with
// a --check-esp build.
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef __SWITCH__
#include <SDL3/SDL.h>
#endif

#include "live.h"
#include "../../platform/platform.h"
#include "../vfs.h"

using namespace shim;
using namespace shim::live;

namespace {

constexpr uint32_t S_OK = 0, E_FAIL = 0x80004005;
constexpr uint32_t ERROR_NO_SUCH_USER = 0x525, ERROR_NOT_LOGGED_ON = 0x4DD, ERROR_FUNCTION_FAILED = 0x65B;
constexpr uint32_t XN_SYS_SIGNINCHANGED = 0x0000000A;
const char* const kUserName = "Player";  // the game shows the driver's name from the career instead

std::atomic<uint32_t> g_next_handle{0x0F000010};
std::atomic<bool> g_signin_notified{false};

uint32_t new_handle() { return g_next_handle += 4; }

// PBuffers: [size][data...]
std::mutex g_pb_mu;

}  // namespace

// Completes an XOVERLAPPED: InternalLow (+0) result, InternalHigh (+4)
// bytes/items, hEvent (+12), dwExtendedError (+24).
uint32_t live::complete(uint32_t ov, uint32_t result, uint32_t info) {
    if (!ov) return result;
    wr32(ov + 0, result);
    wr32(ov + 4, info);
    wr32(ov + 24, result);
    if (const uint32_t ev = rd32(ov + 12)) set_event(ev);
    return ERROR_IO_PENDING;
}

// Players in a LAN game are told apart by it, so every computer makes up its own once and
// keeps it next to the settings. Saved games do not depend on it.
uint64_t live::local_xuid() {
    static const uint64_t xuid = [] {
        const std::string file = vfs::data_dir() + "/player_id.txt";
        unsigned id = 0;
        if (FILE* f = std::fopen(file.c_str(), "r")) {
            if (std::fscanf(f, "%8x", &id) != 1) id = 0;
            std::fclose(f);
        }
        if (!id) {
            std::random_device rd;
            while (!id) id = uint32_t(rd());
            std::error_code ec;
            std::filesystem::create_directories(vfs::data_dir(), ec);
            if (FILE* f = std::fopen(file.c_str(), "w")) {
                std::fprintf(f, "%08x\n", id);
                std::fclose(f);
            }
        }
        return 0xE000007300000000ull | id;  // an offline XUID
    }();
    return xuid;
}

// ---- lifecycle ----
STDCALL_ORD(xlive, 5297, 2) { return S_OK; }   // XLiveInitializeEx
STDCALL_ORD(xlive, 5003, 0) { return S_OK; }   // XLiveUninitialize
STDCALL_ORD(xlive, 5001, 1) { return 1; }      // XLiveInput: not handled
STDCALL_ORD(xlive, 5002, 0) { return S_OK; }   // XLiveRender
STDCALL_ORD(xlive, 5005, 2) { return S_OK; }   // XLiveOnCreateDevice
STDCALL_ORD(xlive, 5006, 0) { return S_OK; }   // XLiveOnDestroyDevice
STDCALL_ORD(xlive, 5007, 1) { return S_OK; }   // XLiveOnResetDevice
STDCALL_ORD(xlive, 5030, 1) { return 0; }      // XLivePreTranslateMessage
STDCALL_ORD(xlive, 5022, 1) { return 0x80070490; }  // XLiveGetUpdateInformation: no update
STDCALL_ORD(xlive, 5024, 1) { return S_OK; }   // XLiveUpdateSystem
STDCALL_ORD(xlive, 5008, 3) { return E_FAIL; } // XHVCreateEngine: no voice chat
STDCALL_ORD(xlive, 5310, 0) { return S_OK; }   // XOnlineStartup
STDCALL_ORD(xlive, 5311, 0) { return S_OK; }   // XOnlineCleanup
STDCALL_ORD(xlive, 476, 5) { return 0; }       // XCustomGetLastActionPressEx

// ---- handles and overlapped ----
STDCALL_ORD(xlive, 5251, 1) {                  // XCloseHandle: also closes kernel handles
    handle_close(a[0]);
    return 1;
}
STDCALL_ORD(xlive, 5254, 1) { return 0; }      // XCancelOverlapped
STDCALL_ORD(xlive, 1082, 1) { return a[0] ? rd32(a[0] + 24) : 0; }  // XGetOverlappedExtendedError
STDCALL_ORD(xlive, 1083, 3) {  // XGetOverlappedResult(ov, *result, wait)
    if (a[1]) wr32(a[1], rd32(a[0] + 4));
    return rd32(a[0]);
}

STDCALL_ORD(xlive, 29, 0) { return new_handle(); }  // XWSACreateEvent

// ---- notifications ----
STDCALL_ORD(xlive, 5270, 2) { return new_handle(); }  // XNotifyCreateListener
STDCALL_ORD(xlive, 651, 4) {  // XNotifyGetNext(h, filter, *id, *param)
    if (!g_signin_notified.exchange(true)) {
        if (a[2]) wr32(a[2], XN_SYS_SIGNINCHANGED);
        if (a[3]) wr32(a[3], 1);  // user 0 signed in
        return 1;
    }
    return 0;
}

// ---- users ----
STDCALL_ORD(xlive, 5262, 1) { return a[0] == 0 ? 1 : 0; }  // XUserGetSigninState: signed in locally
STDCALL_ORD(xlive, 5263, 3) {  // XUserGetName(user, buf, len)
    if (a[0] != 0) return ERROR_NO_SUCH_USER;
    copy_out(a[1], a[2], kUserName);
    return 0;
}
STDCALL_ORD(xlive, 5267, 3) {  // XUserGetSigninInfo(user, flags, *info)
    if (a[0] != 0) return ERROR_NO_SUCH_USER;
    const uint32_t i = a[2];
    std::memset(rt::host_ptr(i), 0, 40);
    wr64(i + 0, local_xuid());
    wr32(i + 12, 1);  // eXUserSigninState_SignedInLocally
    copy_out(i + 24, 16, kUserName);
    return 0;
}
// XUserCheckPrivilege(user, priv, *result): only LIVE accounts have privileges. The game
// takes this answer for a yes; with any other the multiplayer chat accepts no text.
STDCALL_ORD(xlive, 5265, 3) {
    constexpr uint32_t any_user = 0xFF;  // XUSER_INDEX_ANY
    if (a[2]) wr32(a[2], 0);
    return a[0] == 0 || a[0] == any_user ? ERROR_NOT_LOGGED_ON : ERROR_NO_SUCH_USER;
}
STDCALL_ORD(xlive, 5264, 5) { return ERROR_NOT_LOGGED_ON; }  // XUserAreUsersFriends
STDCALL_ORD(xlive, 5292, 4) { return complete(a[3], 0); }    // XUserSetContextEx(user, id, value, ov)
STDCALL_ORD(xlive, 5293, 5) { return complete(a[4], 0); }    // XUserSetPropertyEx(user, id, size, data, ov)
STDCALL_ORD(xlive, 5278, 3) { return complete(a[2], 0); }    // XUserWriteAchievements(count, ach, ov)
STDCALL_ORD(xlive, 5274, 4) { return complete(a[3], 0); }    // XUserAwardGamerPicture
STDCALL_ORD(xlive, 5314, 4) {                                // XUserMuteListQuery(user, xuid, *muted)
    if (a[3]) wr32(a[3], 0);
    return 0;
}

// ---- enumerators: always empty ----
STDCALL_ORD(xlive, 5280, 9) {  // XUserCreateAchievementEnumerator(title, user, xuid, flags, start, count, *cb, *h)
    if (a[7]) wr32(a[7], 0);
    if (a[8]) wr32(a[8], new_handle());
    return 0;
}
STDCALL_ORD(xlive, 5284, 7) {  // XUserCreateStatsEnumeratorByRank(title, rank, rows, nspecs, specs, *cb, *h)
    if (a[5]) wr32(a[5], 0);
    if (a[6]) wr32(a[6], new_handle());
    return 0;
}
STDCALL_ORD(xlive, 5286, 8) {  // XUserCreateStatsEnumeratorByXuid(title, xuid(8), rows, nspecs, specs, *cb, *h)
    if (a[6]) wr32(a[6], 0);
    if (a[7]) wr32(a[7], new_handle());
    return 0;
}
STDCALL_ORD(xlive, 5281, 8) { return complete(a[7], ERROR_NOT_LOGGED_ON); }  // XUserReadStats
STDCALL_ORD(xlive, 5312, 5) {  // XFriendsCreateEnumerator(user, start, count, *cb, *h)
    if (a[3]) wr32(a[3], 0);
    if (a[4]) wr32(a[4], new_handle());
    return 0;
}
STDCALL_ORD(xlive, 5360, 4) {  // XContentCreateEnumerator
    rt::log("XContentCreateEnumerator: no downloadable content");
    return ERROR_NO_MORE_FILES;
}
STDCALL_ORD(xlive, 5256, 5) {  // XEnumerate(h, buf, cb, *items, ov)
    if (a[3]) wr32(a[3], 0);
    if (a[4]) return complete(a[4], ERROR_NO_MORE_FILES);
    return ERROR_NO_MORE_FILES;
}
STDCALL_ORD(xlive, 5335, 4) { return ERROR_FUNCTION_FAILED; }  // XTitleServerCreateEnumerator
STDCALL_ORD(xlive, 5287, 3) { return complete(a[2], 0); }      // XUserResetStatsView
STDCALL_ORD(xlive, 5291, 2) { return complete(a[1], 0); }      // XUserResetStatsViewAllUsers

// ---- UI: nothing to show ----
STDCALL_ORD(xlive, 5210, 3) { return 0; }  // XShowFriendRequestUI
STDCALL_ORD(xlive, 5214, 3) { return 0; }  // XShowPlayerReviewUI
// XShowKeyboardUI(user, flags, default, title, description, result, cchResult, overlapped):
// the GFWL on-screen keyboard (name entry with a controller). A native text
// prompt stands in for it; the overlapped stays pending until the user answers.
STDCALL_ORD(xlive, 5216, 8) {
    const std::string initial = a[2] ? from_utf16(a[2]) : "";
    const std::string title = a[3] ? from_utf16(a[3]) : "";
    const std::string message = a[4] ? from_utf16(a[4]) : "";
    const uint32_t out = a[5], cch = a[6], ov = a[7];
    rt::log("XShowKeyboardUI(\"%s\", \"%s\", default \"%s\", %u chars)", title.c_str(), message.c_str(),
            initial.c_str(), cch);
    auto run = [=] {
        // DIRT2_TEXT_INPUT answers without a dialog (scripted test runs; "" keeps the default).
        std::string text;
        const char* scripted = std::getenv("DIRT2_TEXT_INPUT");
        const bool ok = scripted ? (text = *scripted ? scripted : initial, true)
                                 : platform::prompt_text(title, message, initial, text);
        if (ok && out && cch) {
            std::u16string w = to_utf16(text);
            if (w.size() > cch - 1) w.resize(cch - 1);
            for (size_t i = 0; i < w.size(); ++i) wr16(out + 2 * uint32_t(i), uint16_t(w[i]));
            wr16(out + 2 * uint32_t(w.size()), 0);
        }
        rt::log("XShowKeyboardUI -> %s \"%s\"", ok ? "ok" : "cancelled", text.c_str());
        return ok ? uint32_t(0) : ERROR_CANCELLED;
    };
    if (!ov) return run();
    wr32(ov + 0, ERROR_IO_PENDING);
#ifdef __SWITCH__
    // Horizon's pthread_detach is an ENOSYS stub: std::thread(...).detach()
    // throws, and the still-joinable thread's destructor terminates the app.
    // Queue the native modal UI itself; SDL owns its main-thread lifetime.
    struct KeyboardRequest {
        decltype(run) action;
        uint32_t overlapped;
    };
    auto* request = new KeyboardRequest{run, ov};
    if (!SDL_RunOnMainThread([](void* data) {
            std::unique_ptr<KeyboardRequest> r(static_cast<KeyboardRequest*>(data));
            complete(r->overlapped, r->action());
        }, request, false)) {
        delete request;
        return complete(ov, ERROR_FUNCTION_FAILED);
    }
#else
    std::thread([=] { complete(ov, run()); }).detach();
#endif
    return ERROR_IO_PENDING;
}
STDCALL_ORD(xlive, 5250, 1) { return 0; }  // XShowAchievementsUI
STDCALL_ORD(xlive, 5252, 3) { return 0; }  // XShowGamerCardUI
STDCALL_ORD(xlive, 5260, 2) { return 0; }  // XShowSigninUI
// XShowMessageBoxUI(user, title, text, nbuttons, buttons, focus, flags, *result, ov)
STDCALL_ORD(xlive, 5266, 9) {
    if (a[7]) wr32(a[7], 0);  // first button
    return complete(a[8], 0);
}
STDCALL_ORD(xlive, 5275, 1) { return 0; }  // XShowFriendsUI
STDCALL_ORD(xlive, 5365, 5) { return 0; }  // XShowMarketplaceUI

// ---- online storage and invitations: gone (sessions are in xsession.cpp) ----
STDCALL_ORD(xlive, 5315, 2) { return ERROR_FUNCTION_FAILED; }                   // XInviteGetAcceptedInfo
STDCALL_ORD(xlive, 5305, 5) { return complete(a[4], ERROR_FUNCTION_FAILED); }   // XStorageUploadFromMemory
STDCALL_ORD(xlive, 5309, 8) { return ERROR_FUNCTION_FAILED; }                   // XStorageBuildServerPathByXuid
STDCALL_ORD(xlive, 5344, 7) { return ERROR_FUNCTION_FAILED; }                   // XStorageBuildServerPath(user, facility, info, size, name, path, *len)
STDCALL_ORD(xlive, 5345, 7) { return complete(a[6], ERROR_FUNCTION_FAILED); }   // XStorageDownloadToMemory

// ---- content and protected files ----
STDCALL_ORD(xlive, 5350, 5) { return E_FAIL; }  // XLiveContentCreateAccessHandle
STDCALL_ORD(xlive, 5355, 4) { return E_FAIL; }  // XLiveContentGetPath
STDCALL_ORD(xlive, 5356, 4) { return E_FAIL; }  // XLiveContentGetDisplayName
STDCALL_ORD(xlive, 5354, 2) { return S_OK; }    // XLiveContentVerifyInstalledPackage
STDCALL_ORD(xlive, 5349, 3) {                   // XLiveProtectedVerifyFile(content, buf, path)
    return S_OK;
}
STDCALL_ORD(xlive, 5348, 9) {  // XLiveProtectedCreateFile(content, reserved, wpath, access, share, sec, disp, flags, *h)
    const uint32_t h = open_file(from_utf16(a[2]), a[3], a[6]);
    if (a[8]) wr32(a[8], h);
    return h == kInvalidHandle ? E_FAIL : S_OK;
}

// ---- protected data: stored as-is ----
STDCALL_ORD(xlive, 5036, 2) {  // XLiveCreateProtectedDataContext(info, *ctx)
    if (a[1]) wr32(a[1], new_handle());
    return S_OK;
}
STDCALL_ORD(xlive, 5037, 2) { return S_OK; }  // XLiveQueryProtectedDataInformation
STDCALL_ORD(xlive, 5038, 1) { return S_OK; }  // XLiveCloseProtectedDataContext
static uint32_t copy_protected(const Args& a) {  // (in, in_size, out, *out_size, ctx)
    const uint32_t need = a[1];
    const uint32_t have = rd32(a[3]);
    wr32(a[3], need);
    if (!a[2] || have < need) return 0x8007007A;  // insufficient buffer
    std::memmove(rt::host_ptr(a[2]), rt::host_ptr(a[0]), need);
    return S_OK;
}
STDCALL_ORD(xlive, 5034, 5) { return copy_protected(a); }  // XLiveProtectData
STDCALL_ORD(xlive, 5035, 5) { return copy_protected(a); }  // XLiveUnprotectData

// ---- PBuffers ----
STDCALL_ORD(xlive, 5016, 2) {  // XLivePBufferAllocate(size, *buf)
    const uint32_t p = rt::heap_alloc(a[0] + 4, true);
    wr32(p, a[0]);
    wr32(a[1], p);
    return S_OK;
}
STDCALL_ORD(xlive, 5017, 1) {  // XLivePBufferFree
    rt::heap_free(a[0]);
    return S_OK;
}
STDCALL_ORD(xlive, 5294, 4) {  // XLivePBufferGetByteArray(buf, offset, dst, size)
    std::lock_guard lk(g_pb_mu);
    if (!a[0] || a[1] + a[3] > rd32(a[0])) return E_FAIL;
    std::memcpy(rt::host_ptr(a[2]), rt::host_ptr(a[0] + 4 + a[1]), a[3]);
    return S_OK;
}
STDCALL_ORD(xlive, 5295, 4) {  // XLivePBufferSetByteArray(buf, offset, src, size)
    std::lock_guard lk(g_pb_mu);
    if (!a[0] || a[1] + a[3] > rd32(a[0])) return E_FAIL;
    std::memcpy(rt::host_ptr(a[0] + 4 + a[1]), rt::host_ptr(a[2]), a[3]);
    return S_OK;
}
