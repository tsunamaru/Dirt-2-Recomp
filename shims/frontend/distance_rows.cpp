// The settings behind three more rows of the graphics options, in the motorhome and in the
// pause menu.
//
// A row of these menus names its setting ("pc_gfx_shadows"). The menu makes one object for
// each of them when it opens, from a category of hardware_settings_options.xml, and
// registers it under that name. This adds three such objects. The game then does the rest:
// the row shows the category's options, and the chosen one goes into the saved settings.
#include "distance_rows.h"

#include "../misc/draw_distance.h"
#include "../shim.h"

namespace shim {

const DistanceRow kDistanceRow[kDistanceRows] = {
    {"shadowDistance", "shadow_distance", "pc_gfx_shadow_distance", "lng_shadow_distance_combo_title",
     "SHADOW DISTANCE", "item_24", "item_27", set_shadow_distance},
    {"groundCoverDistance", "groundcover_distance", "pc_gfx_ground_cover_distance",
     "lng_ground_cover_distance_combo_title", "GROUND COVER DISTANCE", "item_27", "item_28",
     set_ground_cover_distance},
    {"lodDistance", "lod_distance", "pc_gfx_lod_distance", "lng_lod_distance_combo_title", "LOD DISTANCE", "item_28",
     "item_29", set_lod_distance},
};

namespace {

constexpr uint32_t kOpen = 0x00655750, kOpenSlot = 0x0131B744;    // thiscall (menu, x)
constexpr uint32_t kClose = 0x006511F0, kCloseSlot = 0x0131B760;  // thiscall (menu)
constexpr uint32_t kServices = 0x28, kSettings = 0x2C;            // menu fields; the second is a list
constexpr uint32_t kAllocatorIndex = 0x0147DD18, kRegistryIndex = 0x0147DD6C;  // places in the services

constexpr uint32_t kCreate = 0x00578710, kCreateSize = 0x90;  // thiscall (object, services, category, 0)
constexpr uint32_t kAddToList = 0x0067A310;                   // thiscall (list, object*)
constexpr uint32_t kRegister = 0x0049E750;                    // thiscall (registry, object, type, name)
constexpr uint32_t kUnregister = 0x00494B80;                  // thiscall (registry, type, name) -> object
constexpr uint32_t kSettingType = 0x0147E210;
constexpr uint32_t kDestroy = 0x4, kGetChoice = 0x14, kRefresh = 0x1C;  // vtable
constexpr uint32_t kOpenedWith = 0x1C;                                 // object field: choice on opening
constexpr uint32_t kAllocate = 0x8, kFree = 0x10;                      // allocator vtable

constexpr uint32_t kConfig = 0x0147F448;        // the settings
constexpr uint32_t kFindElement = 0x00EC1CB0;   // thiscall (config, query, element)
constexpr uint32_t kReadInt = 0x00EC0DC0;       // thiscall (query, attribute, value*)
constexpr uint32_t kDestroyQuery = 0x00EB7FD0;  // thiscall (query)
constexpr uint32_t kQuerySize = 8;

struct Names {
    uint32_t category, element, data;
};
Names g_names[kDistanceRows];
uint32_t g_level_attribute = 0, g_scratch = 0;  // guest memory; only the menu's thread uses it

uint32_t call(X86* c, uint32_t object, uint32_t fn, std::initializer_list<uint32_t> args) {
    c->ecx = object;
    return rt::invoke(c, fn, args, true);
}
uint32_t call_virtual(X86* c, uint32_t object, uint32_t method, std::initializer_list<uint32_t> args) {
    return call(c, object, rd32(rd32(object) + method), args);
}
uint32_t service(uint32_t menu, uint32_t index) { return rd32(rd32(menu + kServices) + 4 * rd32(index)); }

void RECOMP_FN menu_open(X86* c) {
    const uint32_t menu = c->ecx;
    rt::lookup(kOpen)(c);
    for (const Names& n : g_names) {
        const uint32_t memory = call_virtual(c, service(menu, kAllocatorIndex), kAllocate, {kCreateSize, 1});
        if (!memory) continue;
        const uint32_t setting = call(c, memory, kCreate, {rd32(menu + kServices), n.category, 0});
        wr32(g_scratch, setting);
        call(c, menu + kSettings, kAddToList, {g_scratch});
        call(c, service(menu, kRegistryIndex), kRegister, {setting, kSettingType, n.data});
        call_virtual(c, setting, kRefresh, {});
        wr32(setting + kOpenedWith, call_virtual(c, setting, kGetChoice, {}));
    }
}

void read_levels(X86* c) {
    for (int i = 0; i < kDistanceRows; ++i) {
        const uint32_t value = g_scratch, query = g_scratch + 4;
        wr32(value, 0);
        call(c, kConfig, kFindElement, {query, g_names[i].element});
        call(c, query, kReadInt, {g_level_attribute, value});
        call(c, query, kDestroyQuery, {});
        kDistanceRow[i].set_level(int(rd32(value)));
    }
}

void RECOMP_FN menu_close(X86* c) {
    const uint32_t menu = c->ecx;
    rt::lookup(kClose)(c);
    for (const Names& n : g_names) {
        const uint32_t setting = call(c, service(menu, kRegistryIndex), kUnregister, {kSettingType, n.data});
        if (!setting) continue;
        call_virtual(c, setting, kDestroy, {0});
        call_virtual(c, service(menu, kAllocatorIndex), kFree, {setting});
    }
    read_levels(c);
}

}  // namespace

bool install_distance_rows() {
    if (rd32(kOpenSlot) != kOpen || rd32(kCloseSlot) != kClose) {
        rt::log("menu: no settings for the distance rows, vtable slots hold 0x%08X and 0x%08X", rd32(kOpenSlot),
                rd32(kCloseSlot));
        return false;
    }
    for (int i = 0; i < kDistanceRows; ++i)
        g_names[i] = {rt::guest_strdup(kDistanceRow[i].category), rt::guest_strdup(kDistanceRow[i].element),
                      rt::guest_strdup(kDistanceRow[i].data)};
    g_level_attribute = rt::guest_strdup("level");
    g_scratch = rt::heap_alloc(4 + kQuerySize, true);
    wr32(kOpenSlot, rt::alloc_thunk(menu_open));
    wr32(kCloseSlot, rt::alloc_thunk(menu_close));
    return true;
}

}  // namespace shim
