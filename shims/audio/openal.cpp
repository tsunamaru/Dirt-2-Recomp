// OpenAL 1.1 (cdecl) passed through to OpenAL Soft. Devices and contexts are
// host pointers, so the game gets small handles; strings returned by OpenAL
// are copied into guest memory once. EAX is reported unavailable.
//
// The game has a mixing mode per device name (f_009DB6E0, f_010008F0): "Rapture3D"
// is its full one (four reverbs, filters, ambisonic ambience and its own volumes),
// "Generic Software" a reduced one. A mode counts only when the opened device
// answers to that name, so ours answers to the one it was opened by.
//
// When the system changes its output, the sound moves along; the original's is gone then.
#define AL_ALEXT_PROTOTYPES
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>
#include <AL/efx.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../shim.h"

using namespace shim;

namespace {

std::mutex g_mu;
std::unordered_map<uint32_t, void*> g_handles;  // guest handle -> ALCdevice*/ALCcontext*
std::unordered_map<void*, uint32_t> g_rev;
uint32_t g_next = 0x00A10000;
std::map<std::pair<uint32_t, uint32_t>, uint32_t> g_strings;  // (handle, enum) -> guest string
std::unordered_map<uint32_t, std::string_view> g_names;       // device handle -> the name it was opened by

// The device names we stand in for.
constexpr std::string_view kDeviceNames[] = {"Generic Software", "Rapture3D"};

uint32_t to_guest(void* p) {
    if (!p) return 0;
    std::lock_guard lk(g_mu);
    if (auto it = g_rev.find(p); it != g_rev.end()) return it->second;
    const uint32_t h = g_next += 0x10;
    g_handles[h] = p;
    g_rev[p] = h;
    return h;
}
template <typename T>
T* from_guest(uint32_t h) {
    std::lock_guard lk(g_mu);
    auto it = g_handles.find(h);
    return it == g_handles.end() ? nullptr : static_cast<T*>(it->second);
}
void forget(uint32_t h) {
    std::lock_guard lk(g_mu);
    if (auto it = g_handles.find(h); it != g_handles.end()) {
        g_rev.erase(it->second);
        g_handles.erase(it);
    }
    g_names.erase(h);
}

// Copies a (possibly double-NUL-terminated list) string to guest memory, cached.
uint32_t guest_string(uint32_t handle, uint32_t e, const char* s, bool list) {
    if (!s) return 0;
    std::lock_guard lk(g_mu);
    if (auto it = g_strings.find({handle, e}); it != g_strings.end()) return it->second;
    size_t len = std::strlen(s);
    if (list)
        while (s[len + 1]) len += 1 + std::strlen(s + len + 1);
    const uint32_t g = rt::heap_alloc(uint32_t(len + 2), true);
    std::memcpy(rt::host_ptr(g), s, len + 1);
    g_strings[{handle, e}] = g;
    return g;
}

float f(uint32_t bits) {
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
template <typename T>
T* p(uint32_t g) {
    return g ? reinterpret_cast<T*>(rt::host_ptr(g)) : nullptr;
}

bool extension_hidden(const char* name) {
#if defined(__SWITCH__)
    // Both modes need EFX; without it the game mixes plain sources. The cost of the
    // reverbs is not measured there.
    if (name && strcasecmp(name, "ALC_EXT_EFX") == 0) return true;
#endif
    // EAX needs shim support for its function table; the game uses EFX without it.
    // Rapture3D's licensing extension is absent, as in its unrestricted edition.
    return !name || strncasecmp(name, "EAX", 3) == 0 || strncasecmp(name, "ALC_EXT_BRS", 11) == 0;
}

// OpenAL Soft stays on the output it opened: switch headphones off or choose another
// output, and the game was silent until its next start. A thread moves the device to
// the new one instead. Only for systems that report the change (Windows, macOS): on the
// others OpenAL Soft plays through SDL, which moves by itself.
struct Output {
    std::mutex mu;
    ALCdevice* device = nullptr;     // the one the game has open
    std::vector<ALCint> attributes;  // of its context, 0 at the end
};
Output& output() {
    static Output* const o = new Output;  // never freed: its thread runs until the process ends
    return *o;
}
std::atomic<bool> g_output_changed{false};

// Called by the system's audio threads, which must not call OpenAL here.
void ALC_APIENTRY output_changed(ALCenum, ALCenum device_type, ALCdevice*, ALCsizei, const ALCchar*, void*) noexcept {
    if (device_type == ALC_PLAYBACK_DEVICE_SOFT) g_output_changed = true;
}

void follow_output() {
    using namespace std::chrono_literals;
    Output& o = output();
    bool moving = false;  // until the device plays on an output again
    for (;;) {
        std::this_thread::sleep_for(moving ? 500ms : 250ms);
        std::lock_guard lk(o.mu);
        if (!o.device) continue;
        const bool changed = g_output_changed.exchange(false);
        ALCint connected = ALC_FALSE;
        alcGetIntegerv(o.device, ALC_CONNECTED, 1, &connected);
        if (connected && !changed) {
            if (moving) rt::log("openal: playing on the new output");
            moving = false;
            continue;
        }
        if (!moving) rt::log("openal: the output changed");
        moving = true;
        // May report success and still not play, so the next round looks again.
        alcReopenDeviceSOFT(o.device, nullptr, o.attributes.empty() ? nullptr : o.attributes.data());
        alcGetError(o.device);  // an error here is not the game's
    }
}

void start_following_output() {
    static std::once_flag once;
    std::call_once(once, [] {
        constexpr ALCenum event = ALC_EVENT_TYPE_DEFAULT_DEVICE_CHANGED_SOFT;
        if (alcEventIsSupportedSOFT(event, ALC_PLAYBACK_DEVICE_SOFT) != ALC_EVENT_SUPPORTED_SOFT) return;
        alcEventCallbackSOFT(output_changed, nullptr);
        alcEventControlSOFT(1, &event, ALC_TRUE);
        std::thread(follow_output).detach();
    });
}

}  // namespace

// ---- ALC ----
CDECL(openal32, alcOpenDevice) {
    ALCdevice* d = alcOpenDevice(nullptr);  // the default device, whatever name the game asks for
    if (d) {
        std::lock_guard lk(output().mu);
        output().device = d;
        output().attributes.clear();
    }
    start_following_output();
    const char* name = a.str(0);
    rt::log("alcOpenDevice(%s) -> %p", name ? name : "default", static_cast<void*>(d));
    const uint32_t h = to_guest(d);
    for (std::string_view known : kDeviceNames)
        if (h && name && known == name) {
            std::lock_guard lk(g_mu);
            g_names[h] = known;
        }
    return h;
}
CDECL(openal32, alcCloseDevice) {
    ALCdevice* d = from_guest<ALCdevice>(a[0]);
    forget(a[0]);
    std::lock_guard lk(output().mu);
    if (output().device == d) output().device = nullptr;
    return d ? alcCloseDevice(d) : ALC_FALSE;
}
CDECL(openal32, alcCreateContext) {
    ALCdevice* d = from_guest<ALCdevice>(a[0]);
    // The game's attributes (pairs, 0 ends them) and one more: on headphones OpenAL Soft
    // filters the whole output to sound like speakers in a room (HRTF) unless told not to.
    // The original's output has no such filter, and it dulls everything, music too.
    std::vector<ALCint> attributes;
    for (const ALCint* pair = p<const ALCint>(a[1]); pair && *pair; pair += 2)
        attributes.insert(attributes.end(), pair, pair + 2);
    attributes.insert(attributes.end(), {ALC_HRTF_SOFT, ALC_FALSE, 0});
    std::lock_guard lk(output().mu);
    ALCcontext* context = d ? alcCreateContext(d, attributes.data()) : nullptr;
    // Without an output, sounds wait for the next one; by default they would all stop.
    constexpr ALenum stop_sources_on_disconnect = 0x19AB;  // AL_SOFTX_hold_on_disconnect, not in the public headers
    if (context) alDisableDirect(context, stop_sources_on_disconnect);
    if (output().device == d) output().attributes = std::move(attributes);
#if defined(DIRT2_SWITCH_DXVK)
    rt::log("alcCreateContext(%p) -> %p", static_cast<void*>(d), static_cast<void*>(context));
#endif
    return to_guest(context);
}
CDECL(openal32, alcDestroyContext) {
    if (ALCcontext* ctx = from_guest<ALCcontext>(a[0])) alcDestroyContext(ctx);
    forget(a[0]);
    return 0;
}
CDECL(openal32, alcMakeContextCurrent) { return alcMakeContextCurrent(from_guest<ALCcontext>(a[0])); }
CDECL(openal32, alcProcessContext) {
    if (ALCcontext* ctx = from_guest<ALCcontext>(a[0])) alcProcessContext(ctx);
    return 0;
}
CDECL(openal32, alcSuspendContext) {
    if (ALCcontext* ctx = from_guest<ALCcontext>(a[0])) alcSuspendContext(ctx);
    return 0;
}
CDECL(openal32, alcGetError) { return uint32_t(alcGetError(from_guest<ALCdevice>(a[0]))); }
CDECL(openal32, alcGetIntegerv) {
    alcGetIntegerv(from_guest<ALCdevice>(a[0]), ALCenum(a[1]), ALCsizei(a[2]), p<ALCint>(a[3]));
    return 0;
}
CDECL(openal32, alcGetString) {
    ALCdevice* d = from_guest<ALCdevice>(a[0]);
    const ALCenum e = ALCenum(a[1]);
    std::string_view name;
    if (d && e == ALC_DEVICE_SPECIFIER) {
        std::lock_guard lk(g_mu);
        if (auto it = g_names.find(a[0]); it != g_names.end()) name = it->second;
    }
    if (!name.empty()) return guest_string(a[0], uint32_t(e), name.data(), false);
    const bool list = !d && (e == ALC_DEVICE_SPECIFIER || e == 0x1013 /*ALC_ALL_DEVICES_SPECIFIER*/ ||
                             e == ALC_CAPTURE_DEVICE_SPECIFIER);
    return guest_string(a[0], uint32_t(e), alcGetString(d, e), list);
}
CDECL(openal32, alcIsExtensionPresent) {
    if (extension_hidden(a.str(1))) return ALC_FALSE;
    return alcIsExtensionPresent(from_guest<ALCdevice>(a[0]), a.str(1));
}
CDECL(openal32, alcGetEnumValue) { return uint32_t(alcGetEnumValue(from_guest<ALCdevice>(a[0]), a.str(1))); }
CDECL(openal32, alcGetProcAddress) {
    rt::log("alcGetProcAddress(%s): not provided", a.str(1) ? a.str(1) : "");
    return 0;
}

// ---- AL ----
CDECL(openal32, alGetError) { return uint32_t(alGetError()); }
CDECL(openal32, alGetString) { return guest_string(0, a[0], reinterpret_cast<const char*>(alGetString(ALenum(a[0]))), false); }
CDECL(openal32, alIsExtensionPresent) {
    if (extension_hidden(a.str(0))) return AL_FALSE;
    return alIsExtensionPresent(a.str(0));
}
CDECL(openal32, alGetEnumValue) { return uint32_t(alGetEnumValue(a.str(0))); }
CDECL(openal32, alGetProcAddress) {
    const uint32_t fn = a.str(0) ? resolve_export("openal32", a.str(0), 0) : 0;
    if (!fn) rt::log("alGetProcAddress(%s): not provided", a.str(0) ? a.str(0) : "");
    return fn;
}
CDECL(openal32, alDopplerFactor) {
    alDopplerFactor(f(a[0]));
    return 0;
}
CDECL(openal32, alDistanceModel) {
    alDistanceModel(ALenum(a[0]));
    return 0;
}
CDECL(openal32, alGenSources) {
    alGenSources(ALsizei(a[0]), p<ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alDeleteSources) {
    alDeleteSources(ALsizei(a[0]), p<const ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alGenBuffers) {
    alGenBuffers(ALsizei(a[0]), p<ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alDeleteBuffers) {
    alDeleteBuffers(ALsizei(a[0]), p<const ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alBufferData) {  // (buffer, format, data, size, freq)
    alBufferData(ALuint(a[0]), ALenum(a[1]), p<const void>(a[2]), ALsizei(a[3]), ALsizei(a[4]));
    return 0;
}
CDECL(openal32, alSourcei) {
    alSourcei(ALuint(a[0]), ALenum(a[1]), ALint(a[2]));
    return 0;
}
CDECL(openal32, alSource3i) {
    alSource3i(ALuint(a[0]), ALenum(a[1]), ALint(a[2]), ALint(a[3]), ALint(a[4]));
    return 0;
}
CDECL(openal32, alSourcef) {
    alSourcef(ALuint(a[0]), ALenum(a[1]), f(a[2]));
    return 0;
}
CDECL(openal32, alSource3f) {
    alSource3f(ALuint(a[0]), ALenum(a[1]), f(a[2]), f(a[3]), f(a[4]));
    return 0;
}
CDECL(openal32, alSourcefv) {
    alSourcefv(ALuint(a[0]), ALenum(a[1]), p<const ALfloat>(a[2]));
    return 0;
}
CDECL(openal32, alGetSourcei) {
    alGetSourcei(ALuint(a[0]), ALenum(a[1]), p<ALint>(a[2]));
    return 0;
}
CDECL(openal32, alSourcePlay) {
    alSourcePlay(ALuint(a[0]));
    return 0;
}
CDECL(openal32, alSourceStop) {
    alSourceStop(ALuint(a[0]));
    return 0;
}
CDECL(openal32, alSourcePause) {
    alSourcePause(ALuint(a[0]));
    return 0;
}
CDECL(openal32, alSourceRewind) {
    alSourceRewind(ALuint(a[0]));
    return 0;
}
CDECL(openal32, alSourceQueueBuffers) {
    alSourceQueueBuffers(ALuint(a[0]), ALsizei(a[1]), p<const ALuint>(a[2]));
    return 0;
}
CDECL(openal32, alSourceUnqueueBuffers) {
    alSourceUnqueueBuffers(ALuint(a[0]), ALsizei(a[1]), p<ALuint>(a[2]));
    return 0;
}

// ---- EFX, which the game gets through alGetProcAddress ----
CDECL(openal32, alGenEffects) {
    alGenEffects(ALsizei(a[0]), p<ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alDeleteEffects) {
    alDeleteEffects(ALsizei(a[0]), p<const ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alIsEffect) { return alIsEffect(ALuint(a[0])); }
CDECL(openal32, alEffecti) {
    alEffecti(ALuint(a[0]), ALenum(a[1]), ALint(a[2]));
    return 0;
}
CDECL(openal32, alEffectf) {
    alEffectf(ALuint(a[0]), ALenum(a[1]), f(a[2]));
    return 0;
}
CDECL(openal32, alEffectfv) {
    alEffectfv(ALuint(a[0]), ALenum(a[1]), p<const ALfloat>(a[2]));
    return 0;
}
CDECL(openal32, alGenFilters) {
    alGenFilters(ALsizei(a[0]), p<ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alDeleteFilters) {
    alDeleteFilters(ALsizei(a[0]), p<const ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alIsFilter) { return alIsFilter(ALuint(a[0])); }
CDECL(openal32, alFilteri) {
    alFilteri(ALuint(a[0]), ALenum(a[1]), ALint(a[2]));
    return 0;
}
CDECL(openal32, alFilterf) {
    alFilterf(ALuint(a[0]), ALenum(a[1]), f(a[2]));
    return 0;
}
CDECL(openal32, alGenAuxiliaryEffectSlots) {
    alGenAuxiliaryEffectSlots(ALsizei(a[0]), p<ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alDeleteAuxiliaryEffectSlots) {
    alDeleteAuxiliaryEffectSlots(ALsizei(a[0]), p<const ALuint>(a[1]));
    return 0;
}
CDECL(openal32, alIsAuxiliaryEffectSlot) { return alIsAuxiliaryEffectSlot(ALuint(a[0])); }
CDECL(openal32, alAuxiliaryEffectSloti) {
    alAuxiliaryEffectSloti(ALuint(a[0]), ALenum(a[1]), ALint(a[2]));
    return 0;
}
CDECL(openal32, alAuxiliaryEffectSlotf) {
    alAuxiliaryEffectSlotf(ALuint(a[0]), ALenum(a[1]), f(a[2]));
    return 0;
}
