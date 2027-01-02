// Shadows, ground cover and detailed models that reach further than the game's own
// settings allow.
//
// Shadows: the sun's shadows come from two shadow maps around the camera, the near one
// for 14 m and the far one for 80 m, and already fade out from 27 m on. No setting changes
// that, Shadows only picks the size of both maps. A longer range enlarges the far map with
// it, up to what graphics cards take, so the shadows stay as sharp up to 8x. The sun's
// camera has to stand further back as well. The game also limits how far away, how small
// and how many the objects in that map may be.
//
// Ground cover has two parts:
//   - grass drawn as flat pictures, up to 100-250 m (ground_cover.xml of the track); the
//     room for it has to grow too, or it ends at the same place from 2x on, without a fade
//   - modelled plants, which appear between 45 and 25 m on every track; the game's file
//     for other distances is on none of them
//
// Levels of detail (LOD) come from four places, each with its own distances:
//   - objects and trees, for every type of them in three steps, at the last of which they
//     disappear; more of them need more room, or all of a type are missing
//   - the track itself, with one distance for each of its sections
//   - cars, which also limit how many of them use each model
//   - everything small: it disappears below a size on the screen
//
// All of it goes through the game's vtables, so nothing has to be lifted again.
#include "draw_distance.h"

#include <SDL3/SDL_platform_defines.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

#include "../shim.h"

namespace shim {
namespace {

std::atomic<int> g_shadow_level{0}, g_ground_level{0}, g_lod_level{0};
std::atomic<int> g_track_lod_level{0};  // what the track was loaded with

uint32_t call_method(X86* c, uint32_t object, uint32_t slot, std::initializer_list<uint32_t> args) {
    c->ecx = object;
    rt::invoke(c, rd32(rd32(object) + slot), args, true);
    return c->eax;
}

// ---- shadows ----

constexpr uint32_t kShadowFrame = 0x006AB8D0, kShadowFrameSlot = 0x01320564;  // thiscall (shadows, ...)
constexpr uint32_t kResizeTexture = 0x00F66A60;  // thiscall (texture, width, height, format, 0)
constexpr uint32_t kSetParameter = 0x00F437D0;   // thiscall (parameters, name, 4 floats, 0)
constexpr uint32_t kNearMapSize = 0x0131FDA4, kFarMapSize = 0x0131FD94;  // "depthMap1IDim", "depthMap2IDim"

constexpr uint32_t kShadowsOn = 0x6F8, kNearMap = 0x704, kFarMap = 0x708, kShader = 0x718, kMapSize = 0x728;
constexpr uint32_t kColourMap = 0x724;  // with DX9; both maps are drawn with it, so all three have one size
constexpr uint32_t kTextureWidth = 0x44, kTextureFormat = 0x54, kShaderParameters = 0x2C;
#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_ANDROID) || defined(__SWITCH__)
constexpr uint32_t kMaxMapSize = 4096, kMaxMapSizeDx9 = 4096;  // 32 MB, and 64 MB each
#else
constexpr uint32_t kMaxMapSize = 16384, kMaxMapSizeDx9 = 8192;  // 512 MB, and 256 MB each
#endif

constexpr uint32_t kViews = 0xC78, kViewSize = 0x94;      // settings by kind of camera
constexpr uint32_t kViewInUse = 0x2C;
constexpr uint32_t kFarRange = 0x74;                      // m; the shadows fade out over its last 80%
constexpr uint32_t kChaseView = 0, kGarageView = 2, kViewCount = 4;

// The sun's camera stands this far from the middle of a map. What lies behind it is not
// in the map, so it has to move back as the far map grows. The chase view takes its
// distance from the track every frame.
constexpr uint32_t kNearCamera = 0x2B0, kViewProjection = 0x50;  // field of the shadows, and of a camera
constexpr uint32_t kSunDistance = 0x24, kTrackSunDistance = 0x01515AA0;  // m; field of a view, and a global

// The track's limits for objects in the shadow maps, defaults that it copies every frame.
constexpr uint32_t kObjectRange = 0x014607F8, kObjectSize = 0x0146080C;  // m; size over distance
constexpr float kFarRangeDefault = 80.0f;
constexpr float kSmallObjects = 5.0f;  // above 1x, so that stones and walls come in while their shadows are still faint

// A setting of the game that grows with the level.
struct Setting {
    float value = 0.0f;  // the game's
    uint32_t set = 0;    // what was written here, as bits

    void grow(uint32_t address, float factor, float metres) {
        if (rd32(address) != set) value = rdf32(address);  // the game has set it since
        wrf32(address, value * factor + metres);
        set = rd32(address);
    }
};

void resize_map(X86* c, uint32_t shadows, uint32_t map, uint32_t size, uint32_t parameter) {
    c->ecx = map;
    rt::invoke(c, kResizeTexture, {size, size, rd32(map + kTextureFormat), 0}, true);
    if (!parameter) return;
    static const uint32_t values = (rt::heap_alloc(32) + 15) & ~15u;
    for (uint32_t i = 0; i < 4; ++i) wrf32(values + 4 * i, i < 2 ? 1.0f / float(size) : float(size));
    c->ecx = rd32(shadows + kShader) + kShaderParameters;
    rt::invoke(c, kSetParameter, {parameter, values, 0}, true);
}

void scale_maps(X86* c, uint32_t shadows, int level) {
    const uint32_t base = rd32(shadows + kMapSize), far_map = rd32(shadows + kFarMap);
    const uint32_t near_map = rd32(shadows + kNearMap), colour = rd32(shadows + kColourMap);
    if (!rd8(shadows + kShadowsOn) || !base || !far_map || !near_map) return;
    const uint32_t most = colour ? kMaxMapSizeDx9 : kMaxMapSize;
    const uint32_t size = std::max(base, std::min(base * kDistanceScale[level], most));
    if (rd32(far_map + kTextureWidth) == size) return;  // the game sets its own size again with Shadows
    resize_map(c, shadows, far_map, size, kFarMapSize);
    if (colour) {
        resize_map(c, shadows, near_map, size, kNearMapSize);
        resize_map(c, shadows, colour, size, 0);
    }
    rt::log("shadows: far map %ux%u", size, size);
}

// Both maps are drawn from the same distance. The near one holds the shadows of cars on
// themselves and has only 16 bits for the depth: with the longer way to the sun in it, the
// edges of those shadows get jagged. This takes the additional metres out of it again.
void restore_near_depth(uint32_t shadows, float further) {
    const uint32_t matrix = shadows + kNearCamera + kViewProjection;  // rows of 4 floats, the third is the depth
    float square = 0.0f;
    for (uint32_t row = 0; row < 3; ++row) square += rdf32(matrix + 16 * row + 8) * rdf32(matrix + 16 * row + 8);
    if (!(square > 0.0f)) return;
    const float span = 1.0f / std::sqrt(square), vanilla = span - further;  // m
    if (!(vanilla > 1.0f)) return;
    for (uint32_t row = 0; row < 3; ++row) wrf32(matrix + 16 * row + 8, rdf32(matrix + 16 * row + 8) * span / vanilla);
    wrf32(matrix + 16 * 3 + 8, (rdf32(matrix + 16 * 3 + 8) * span - further) / vanilla);
}

void RECOMP_FN shadow_frame(X86* c) {
    static Setting range[kViewCount], sun[kViewCount], track_sun;  // only the render thread comes here
    static const float object_range = rdf32(kObjectRange), object_size = rdf32(kObjectSize);
    const uint32_t shadows = c->ecx;
    const int level = g_shadow_level;
    const float scale = float(kDistanceScale[level]), further = kFarRangeDefault * (scale - 1.0f);
    for (uint32_t v = 0; v < kViewCount; ++v) {
        const uint32_t view = shadows + kViews + v * kViewSize;
        if (v != kGarageView) range[v].grow(view + kFarRange, scale, 0.0f);
        if (v != kGarageView && v != kChaseView) sun[v].grow(view + kSunDistance, 1.0f, further);
    }
    track_sun.grow(kTrackSunDistance, 1.0f, further);
    wrf32(kObjectRange, object_range + further);
    wrf32(kObjectSize, level ? object_size / (scale * kSmallObjects) : object_size);
    scale_maps(c, shadows, level);
    c->ecx = shadows;
    rt::lookup(kShadowFrame)(c);
    if (level && rd32(shadows + kViewInUse) != kGarageView) restore_near_depth(shadows, further);
}

// ---- cars ----

// carlodsettings.xml, read once as the game starts: for each option of Distant vehicles how
// many cars may use each model, and up to which distance. The last row is the motorhome's.
constexpr uint32_t kCars = 0x01516F14;  // pointer to them
constexpr uint32_t kCarCounts = 0x1B94, kCarDistances = 0x1CB4;
constexpr uint32_t kCarValues = 8 * 8;  // without the last row
constexpr uint32_t kCarsInRace = 8;

void scale_cars(int level) {
    struct Value {
        uint32_t count;
        float distance;
    };
    static std::vector<Value> vanilla;  // only the thread that loads tracks comes here
    const uint32_t cars = rd32(kCars), scale = kDistanceScale[level];
    if (!cars) return;
    for (uint32_t i = 0; vanilla.size() < kCarValues; ++i)
        vanilla.push_back({rd32(cars + kCarCounts + 4 * i), rdf32(cars + kCarDistances + 4 * i)});
    for (uint32_t i = 0; i < kCarValues; ++i) {
        const Value& v = vanilla[i];
        wr32(cars + kCarCounts + 4 * i, std::max(v.count, std::min(v.count * scale, kCarsInRace)));
        wrf32(cars + kCarDistances + 4 * i, v.distance * float(scale));
    }
}

// ---- objects and trees ----

// Trees and track objects have room for a fixed number of them in each pass, by track
// (tree_system_settings.xml, ornament_system_settings.xml).
constexpr uint32_t kTreesFile = 0x008CB4E0, kTreesFileSlot = 0x0133877C;      // thiscall (plugin, file)
constexpr uint32_t kObjectsFile = 0x008D57D0, kObjectsFileSlot = 0x01338724;  // the same
constexpr uint32_t kFileName = 0x8, kPluginSystem = 0x98;
constexpr uint32_t kFileKind = 0x4;  // method of a file: "xml" or "binary" as it is read

struct System {
    uint32_t rooms, room_count, room_size;  // fields of the system, and the size of an entry
    uint32_t passes;                        // in an entry; trees have them twice, as models and as flat pictures
    uint32_t types, type_count, items;      // fields of the system
};
constexpr System kTrees = {0x180, 0x184, 0x78, 11, 0x160, 0x174, 0x1D0};
constexpr System kObjects = {0x468, 0x46C, 0x50, 12, 0x24, 0x38, 0x3C4};
constexpr uint32_t kFirstRoom = 0x20, kFarMapPass = 2;

// The distance at which a type disappears. Its other two are kept as parts of this one.
constexpr uint32_t kTypeSize = 0x170, kTypeRange = 0x30;

bool is_text(uint32_t text, const char* wanted) {
    return text && std::strcmp(reinterpret_cast<const char*>(rt::host_ptr(text)), wanted) == 0;
}

// With the distance, the area in view grows by its square, up to all there is. DX9 takes
// time for the whole room, used or not.
void enlarge_rooms(uint32_t system, const System& fields) {
    const int lod = g_track_lod_level, far_map = std::max(lod, int(g_shadow_level));
    const uint32_t most = 2 * rd32(system + fields.items) + 1;  // two levels overlap, and the last place stays free
    const uint32_t entries = rd32(system + fields.rooms);
    for (uint32_t i = 0, n = entries ? rd32(system + fields.room_count) : 0; i < n; ++i) {
        const uint32_t rooms = entries + i * fields.room_size + kFirstRoom;
        for (uint32_t k = 0; k < (fields.room_size - kFirstRoom) / 4; ++k) {
            const uint32_t room = rd32(rooms + 4 * k);
            const uint32_t scale = kDistanceScale[k % fields.passes == kFarMapPass ? far_map : lod];
            wr32(rooms + 4 * k, std::max(room, std::min(room * scale * scale, most)));
        }
    }
}

void load_file(X86* c, uint32_t original, const System& fields) {
    const uint32_t plugin = c->ecx, file = rd32(c->esp + 4), system = rd32(plugin + kPluginSystem);
    const uint32_t name = rd32(file + kFileName);
    const bool settings = is_text(name, "system_settings") && is_text(call_method(c, file, kFileKind, {}), "xml");
    const bool list = is_text(name, "instance_list");  // makes the types, once the files for it are there
    const uint32_t known = system ? rd32(system + fields.type_count) : 0;
    c->ecx = plugin;
    rt::lookup(original)(c);
    if (!system || !(settings || list)) return;

    const int level = g_track_lod_level = int(g_lod_level);
    const uint32_t types = rd32(system + fields.types), count = rd32(system + fields.type_count);
    if (settings) scale_cars(level);
    if (settings ? known != 0 : count > known) enlarge_rooms(system, fields);  // with the second of the two files
    for (uint32_t i = known; i < count; ++i) {
        const uint32_t range = types + i * kTypeSize + kTypeRange;
        wrf32(range, rdf32(range) * float(kDistanceScale[level]));
    }
}

void RECOMP_FN trees_file(X86* c) { load_file(c, kTreesFile, kTrees); }
void RECOMP_FN objects_file(X86* c) { load_file(c, kObjectsFile, kObjects); }

// ---- the track ----

// Each section of a track has the distance at which its surface changes to simple pieces,
// 40 to 400 m, and the one at which it ends (route_overrides.xml). The surface asks for
// each piece how much to show of both kinds; here it comes closer by what the first
// distance grows. Beyond the second one nothing changes, so what the track hides stays so.
constexpr uint32_t kSurfaceParts = 0x00D59E10, kSurfacePartsSlot = 0x01365EC8;  // thiscall (surface, distance, zoom, 2 results)
constexpr uint32_t kSurfaceZoom = 0x5814, kSurfaceLod = 0x5818, kSurfaceEnd = 0x5820;

void RECOMP_FN surface_parts(X86* c) {  // the game's worker threads come here
    const uint32_t surface = c->ecx, argument = c->esp + 4;
    const float added = rdf32(surface + kSurfaceLod) * float(kDistanceScale[g_track_lod_level] - 1);
    const float distance = rdf32(argument) / rdf32(surface + kSurfaceZoom) * rdf32(argument + 4);
    if (added > 0.0f && distance > 0.0f && distance <= rdf32(surface + kSurfaceEnd))
        wrf32(argument, rdf32(argument) * std::max(distance - added, 0.0f) / distance);
    rt::lookup(kSurfaceParts)(c);
}

// The section also has the size, as a part of the distance, below which things disappear.
constexpr uint32_t kSectionFrame = 0x00CD2A20, kSectionFrameSlot = 0x0135E1A0;  // thiscall (track, x)
constexpr uint32_t kSmallestSize = 0x778;  // field; the render thread passes it on later in the frame

void RECOMP_FN section_frame(X86* c) {
    const uint32_t smallest = c->ecx + kSmallestSize;
    rt::lookup(kSectionFrame)(c);
    if (const int level = g_track_lod_level) wrf32(smallest, rdf32(smallest) / float(kDistanceScale[level]));
}

// ---- grass ----

constexpr uint32_t kGrassFile = 0x008CD290, kGrassFileSlot = 0x01338A1C;  // thiscall (plugin, file)
constexpr uint32_t kGrassRange = 0x53C, kGrassItems = 0x544, kGrassZones = 0x548;  // plugin fields
constexpr uint32_t kMaxItems = 32000;  // the game doubles it and counts in 16 bits
constexpr uint32_t kMaxZones = 1000;   // more than any place shows
constexpr uint32_t kNotRead = 0xFFFFFFFF;
std::atomic<int> g_track_ground_level{0};  // what the track was loaded with

void RECOMP_FN grass_file(X86* c) {
    const uint32_t plugin = c->ecx, before = rd32(plugin + kGrassRange);
    wr32(plugin + kGrassRange, kNotRead);  // to see whether this file has the distances
    rt::lookup(kGrassFile)(c);
    if (rd32(plugin + kGrassRange) == kNotRead) {
        wr32(plugin + kGrassRange, before);
        return;
    }
    const int level = g_ground_level;
    g_track_ground_level = level;
    if (level == 0) return;
    const uint32_t scale = kDistanceScale[level];
    wrf32(plugin + kGrassRange, rdf32(plugin + kGrassRange) * float(scale));
    const uint32_t items = rd32(plugin + kGrassItems), zones = rd32(plugin + kGrassZones);
    wr32(plugin + kGrassItems, std::max(items, std::min(items * scale * scale, kMaxItems)));
    wr32(plugin + kGrassZones, std::max(zones, std::min(zones * scale * scale, kMaxZones)));
}

// The main camera's list of grass has room for 10000 pieces from 300 zones, nearest zone
// first. Beyond that the grass just ends, so the list grows with the range, and where even
// that is too small the range shrinks to what fits: the grass then fades out as usual.
constexpr uint32_t kNewView = 0x00D81E10, kNewViewSlot = 0x013638C0;    // thiscall (system, size)
constexpr uint32_t kFillView = 0x00D8E5E0, kFillViewSlot = 0x013638DC;  // thiscall (system, view, matrix, camera, count, list)
constexpr uint32_t kSizeItems = 0x4, kSizeZones = 0xC;                  // fields of the size
constexpr uint32_t kViewItems = 10000, kViewZones = 300;                // the game's
constexpr uint32_t kLongViewItems = 50000;  // the pool has 64000 for all views, and is slow when nearly full
constexpr uint32_t kViewRange = 0x4, kZoneLimit = 0x1C, kItemLimit = 0x28, kBuildAtOnce = 0x360;  // fields of the view
constexpr uint32_t kZoneCount = 0x8, kZoneTable = 0xC, kSlotCount = 0x74C, kSlots = 0x750;  // fields of the system
constexpr uint32_t kZoneItems = 0x4;                                        // field of a zone
constexpr uint32_t kSlotSize = 0x30, kSlotZone = 0x4;                       // a built zone
constexpr uint32_t kNoZone = 0xFFFFFFFF;                                    // the game skips it
constexpr uint32_t kDevice = 0x718, kIndices = 0x760;                       // fields of the system
constexpr uint32_t kResizeIndices = 0x3C, kLockIndices = 0x68, kUnlockIndices = 0x78;  // methods: list, device, device
constexpr uint32_t kUint = 0x0146C890;                                      // the game's type "uint"
constexpr uint32_t kDx9Device = 0x0137D308;                                 // vtable

// The game builds only 300 new pieces in a frame, so after a turn distant grass would come
// in patch by patch. This many a second take about a quarter of the time of a frame.
constexpr float kItemsPerSecond = 600000.0f;
constexpr float kRangePerSecond = 8.0f;  // part of the way to a new range

uint32_t g_main_view = 0, g_view_items = kViewItems, g_view_zones = kViewZones;  // and what it has room for
float g_view_range = 0.0f, g_shown_range = 0.0f;  // the track's range, and the one in use

// All views draw their pieces with one index list, 16 bits wide and for 10922 pieces.
bool lengthen_indices(X86* c, uint32_t system) {
    const uint32_t indices = rd32(system + kIndices), device = rd32(system + kDevice);
    if (!indices || !device) return false;
    call_method(c, indices, kResizeIndices, {kLongViewItems * 6, kUint, 0});
    const uint32_t data = call_method(c, device, kLockIndices, {indices});
    if (!data) {
        rt::log("ground cover: no memory for the index list");
        return false;
    }
    for (uint32_t i = 0; i < kLongViewItems; ++i) {
        uint32_t corner = 0;
        for (const uint32_t vertex : {0u, 1u, 3u, 0u, 3u, 2u}) wr32(data + 4 * (6 * i + corner++), 4 * i + vertex);
    }
    call_method(c, device, kUnlockIndices, {indices});
    return true;
}

void RECOMP_FN new_view(X86* c) {
    const uint32_t size = rd32(c->esp + 4), system = c->ecx, device = rd32(system + kDevice);
    const bool is_main = rd32(size + kSizeItems) == kViewItems && rd32(size + kSizeZones) == kViewZones;
    // The game makes its views once, as it starts. With DX9 a longer list takes time even
    // when it is not used (0.4 ms a frame), so a game that starts at 1x keeps the short one.
    const bool wanted = g_ground_level != 0 || !device || rd32(device) != kDx9Device;
    if (is_main && wanted && lengthen_indices(c, system)) {
        g_view_items = kLongViewItems;
        g_view_zones = kMaxZones;
        wr32(size + kSizeItems, g_view_items);
        wr32(size + kSizeZones, g_view_zones);
    }
    c->ecx = system;
    rt::lookup(kNewView)(c);
    if (is_main) {
        g_main_view = c->eax;
        g_view_range = g_shown_range = 0.0f;
    }
}

float seconds_since_last_frame() {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last;  // only the render thread comes here
    const Clock::time_point now = Clock::now();
    const float seconds = std::chrono::duration<float>(now - last).count();
    last = now;
    return std::min(seconds, 0.05f);
}

// Leaves the zones out of the list that the view has no room for, and those not built yet
// that are more than one frame should build, until the list is put back.
class LateZones {
public:
    LateZones(uint32_t system, uint32_t list, uint32_t count, float range, uint32_t room) {
        static std::vector<uint32_t> built;  // only the render thread comes here
        built.clear();
        const uint32_t slots = rd32(system + kSlots);
        for (uint32_t i = 0, n = rd32(system + kSlotCount); i < n; ++i)
            if (const uint32_t zone = rd32(slots + i * kSlotSize + kSlotZone)) built.push_back(zone);
        std::sort(built.begin(), built.end());

        const uint32_t zones = rd32(system + kZoneTable), zone_count = rd32(system + kZoneCount);
        uint32_t items = 0, added = 0;
        for (uint32_t at = list; at != list + 8 * count; at += 8) {
            const uint32_t index = rd32(at);
            if (rdf32(at + 4) >= range) break;  // the nearest come first
            if (index >= zone_count) continue;
            const uint32_t zone = rd32(zones + 4 * index), zone_items = rd32(zone + kZoneItems);
            items += zone_items;
            const bool fits = items <= g_view_items;
            if (fits && std::binary_search(built.begin(), built.end(), zone)) continue;
            if (fits && added <= room) {
                added += zone_items;
            } else {
                hidden().emplace_back(at, index);
                wr32(at, kNoZone);
            }
        }
    }
    ~LateZones() {
        for (const auto& [at, index] : hidden()) wr32(at, index);
        hidden().clear();
    }
    LateZones(const LateZones&) = delete;
    LateZones& operator=(const LateZones&) = delete;

private:
    static std::vector<std::pair<uint32_t, uint32_t>>& hidden() {
        static std::vector<std::pair<uint32_t, uint32_t>> zones;
        return zones;
    }
};

// How far the zones of the list reach before they have more pieces than the view has room for.
float reach(uint32_t system, uint32_t list, uint32_t count, float range) {
    const uint32_t zones = rd32(system + kZoneTable), zone_count = rd32(system + kZoneCount);
    uint32_t items = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t zone = rd32(list + 8 * i);
        const float distance = rdf32(list + 8 * i + 4);
        if (distance >= range) break;
        if (zone >= zone_count) continue;
        items += rd32(rd32(zones + 4 * zone) + kZoneItems);
        if (items > g_view_items) return distance;
    }
    return range;
}

void RECOMP_FN fill_view(X86* c) {
    const uint32_t system = c->ecx, view = rd32(c->esp + 4);
    const int level = g_track_ground_level;
    const bool is_main = view && view == g_main_view;
    if (is_main) {
        wr32(view + kItemLimit, level ? g_view_items : kViewItems);
        wr32(view + kZoneLimit, level ? g_view_zones : kViewZones);
    }
    if (!is_main || level == 0) return rt::lookup(kFillView)(c);

    const uint32_t count = std::min(rd32(c->esp + 16), g_view_zones), list = rd32(c->esp + 20);
    const float seconds = seconds_since_last_frame();
    const float now = rdf32(view + kViewRange);
    if (now > g_shown_range || now < g_shown_range) g_view_range = g_shown_range = now;  // a new track
    const float vanilla = g_view_range / float(kDistanceScale[level]);
    const float wanted = std::max(reach(system, list, count, g_view_range), vanilla);
    g_shown_range += (wanted - g_shown_range) * std::min(seconds * kRangePerSecond, 1.0f);
    wrf32(view + kViewRange, g_shown_range);

    const uint8_t at_once = rd8(view + kBuildAtOnce);
    wr8(view + kBuildAtOnce, 1);
    {
        const LateZones late(system, list, count, g_shown_range, uint32_t(seconds * kItemsPerSecond));
        rt::lookup(kFillView)(c);
    }
    wr8(view + kBuildAtOnce, at_once);
}

// ---- modelled plants ----

constexpr uint32_t kPlantsReady = 0x00CD3AD0, kPlantsReadySlot = 0x0133858C;  // thiscall (plugin)
constexpr uint32_t kPlants = 0x9C;  // plugin field
constexpr uint32_t kMaxPlants = 0x44, kPlantRange = 0x48, kPlantFadeStart = 0x4C, kPlantFadeEnd = 0x50;
constexpr uint32_t kDefaultMaxPlants = 1016;

void RECOMP_FN plants_ready(X86* c) {
    const uint32_t plugin = c->ecx, plants = rd32(plugin + kPlants);
    const int level = g_ground_level;
    // The game sets these again when it unloads a track.
    if (plants && level != 0 && rd32(plants + kMaxPlants) == kDefaultMaxPlants) {
        const uint32_t scale = kDistanceScale[level];
        for (const uint32_t field : {kPlantRange, kPlantFadeStart, kPlantFadeEnd})
            wrf32(plants + field, rdf32(plants + field) * float(scale));
        wr32(plants + kMaxPlants, kDefaultMaxPlants * scale);
    }
    rt::lookup(kPlantsReady)(c);
}

}  // namespace

void set_shadow_distance(int level) { g_shadow_level = std::clamp(level, 0, kDistanceLevels - 1); }
void set_ground_cover_distance(int level) { g_ground_level = std::clamp(level, 0, kDistanceLevels - 1); }
void set_lod_distance(int level) { g_lod_level = std::clamp(level, 0, kDistanceLevels - 1); }

void install_draw_distance() {
    const struct {
        uint32_t slot, original;
        recomp_fn fn;
    } hooks[] = {{kShadowFrameSlot, kShadowFrame, shadow_frame}, {kTreesFileSlot, kTreesFile, trees_file},
                 {kObjectsFileSlot, kObjectsFile, objects_file}, {kGrassFileSlot, kGrassFile, grass_file},
                 {kPlantsReadySlot, kPlantsReady, plants_ready}, {kNewViewSlot, kNewView, new_view},
                 {kFillViewSlot, kFillView, fill_view}, {kSurfacePartsSlot, kSurfaceParts, surface_parts},
                 {kSectionFrameSlot, kSectionFrame, section_frame}};
    for (const auto& h : hooks)
        if (rd32(h.slot) != h.original) {
            rt::log("draw distance: unchanged, vtable slot 0x%08X holds 0x%08X", h.slot, rd32(h.slot));
            return;
        }
    for (const auto& h : hooks) wr32(h.slot, rt::alloc_thunk(h.fn));
}

}  // namespace shim
