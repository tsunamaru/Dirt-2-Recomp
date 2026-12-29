// Dust behind the crowd showed through it in daytime races.
//
// The game draws most dust at a quarter of the resolution before the main scene and lays
// it over the finished picture. Only the depth pass (006930E0) can hide it. That pass
// leaves the crowd out by day: the crowd's lists are built after it (0069365C), the
// crowd's layer is skipped, and the tessellated shader of the nearest people has no depth
// pass at all. Night races have shaders of their own and draw the crowd there.
//
// The wrapper goes into the renderer's vtable. It has the game build the crowd's lists
// first; the main pass then uses the same ones. During the depth pass the crowd is on no
// layer, so the game draws it, and the nearest people have their plain shader. Only depth
// is written: the crowd's depth pass would also write motion, and the crowd would be
// blurred more than in the original.
//
// Beyond about 40 m the crowd is flat cut-outs whose day shader has no depth pass. Those
// stay as they were.
#include "crowd_depth.h"

#include <utility>
#include <vector>

#include "../shim.h"

namespace shim {

namespace {

constexpr uint32_t kDepthPass = 0x006930E0, kDepthPassSlot = 0x01320738;  // thiscall (renderer, view, lists)
constexpr uint32_t kBuildLists = 0x009239C0;  // thiscall (crowd, lists, in the night depth pass, first view)
constexpr uint32_t kDepthMask = 2;            // shader passes for the day depth pass

constexpr uint32_t kNight = 0xA2, kPlugin = 0x5D0, kView = 0x960;                         // renderer fields
constexpr uint32_t kPluginState = 0x8C, kPluginCrowd = 0x98, kReady = 4;                  // crowd plugin fields
constexpr uint32_t kPending = 0x40, kLoaded = 0x64, kModels = 0x70, kNightPass = 0x493E;  // crowd fields
constexpr uint32_t kCrowdList = 0x84;                                                     // lists field

// The crowd's models: sets of models, each with levels of detail made of up to 5 parts.
constexpr uint32_t kSets = 0x38B8, kSetSize = 0x34, kSetModels = 0x2218, kSetCount = 0x2226;
constexpr uint32_t kLevels = 0x1DC, kTessellated = 0x49C, kPlainShaders = 0x2A8, kTessShaders = 0x370;
constexpr uint32_t kLevelSize = 0x60, kLevelParts = 0x4DC, kLevelInstances = 0x508, kMaxParts = 5;

constexpr uint32_t kNodeInstance = 0xC;                                 // list node: next node, then this
constexpr uint32_t kShader = 0x3C, kLayers = 0x60;                      // instance fields; 64 bits of layers
constexpr uint32_t kShaderGroup = 0x3C;                                 // shader field
constexpr uint32_t kPassCount = 0x60, kPasses = 0x64, kVersion = 0x68;  // shader group fields
constexpr uint32_t kPassSize = 0x10C, kColorWrites = 0x74;              // a pass starts with its mask; 4 flags

// What the depth pass gets instead of the game's values: address, the game's value.
using Changes = std::vector<std::pair<uint32_t, uint32_t>>;

void change(Changes& changes, uint32_t address, uint32_t value) {
    const uint32_t old = rd32(address);
    if (old == value) return;
    changes.emplace_back(address, old);
    wr32(address, value);
}

void use_plain_shaders(uint32_t model, Changes& changes) {
    for (uint32_t l = 0, levels = rd32(model + kLevels); l < levels; ++l) {
        const uint32_t level = model + l * kLevelSize, parts = rd32(level + kLevelParts);
        for (uint32_t p = 0; p < parts && p < kMaxParts; ++p) {
            const uint32_t shaders = model + 4 * (l * kMaxParts + p);
            const uint32_t instance = rd32(level + kLevelInstances + 4 * p);
            const uint32_t plain = rd32(shaders + kPlainShaders), tess = rd32(shaders + kTessShaders);
            if (instance && plain && tess && rd32(instance + kShader) == tess) change(changes, instance + kShader, plain);
        }
    }
}

// Lasts until the shader is loaded again; nothing else uses these passes. A new version
// makes the renderer take over the change, as in the game's own setters (00F6CEC0).
void write_only_depth(uint32_t group) {
    for (uint32_t p = 0, count = rd32(group + kPassCount), pass = rd32(group + kPasses); p < count; ++p, pass += kPassSize) {
        if (!(rd32(pass) & kDepthMask) || !rd32(pass + kColorWrites)) continue;
        wr32(pass + kColorWrites, 0);
        wr32(group + kVersion, rd32(group + kVersion) + 1);
    }
}

void add_crowd(X86* c, uint32_t renderer, uint32_t lists, Changes& changes) {
    const uint32_t plugin = rd32(renderer + kPlugin);
    if (rd8(renderer + kNight) || !plugin || rd32(plugin + kPluginState) != kReady) return;
    const uint32_t crowd = rd32(plugin + kPluginCrowd);
    if (!crowd || !rd8(crowd + kLoaded) || !rd8(crowd + kPending) || rd8(crowd + kNightPass)) return;

    c->ecx = crowd;
    rt::invoke(c, kBuildLists, {lists, 0, rd32(renderer + kView) == 0}, true);

    const uint32_t models = crowd + kModels;
    for (uint32_t s = 0, sets = rd8(models + kSets); s < sets; ++s) {
        const uint32_t set = models + s * kSetSize, list = rd32(set + kSetModels);
        for (uint32_t m = 0, count = rd8(set + kSetCount); m < count; ++m) {
            const uint32_t model = rd32(list + 4 * m);
            if (model && rd8(model + kTessellated)) use_plain_shaders(model, changes);
        }
    }
    for (uint32_t node = rd32(lists + kCrowdList); node; node = rd32(node)) {
        const uint32_t instance = rd32(node + kNodeInstance), shader = instance ? rd32(instance + kShader) : 0;
        const uint32_t group = shader ? rd32(shader + kShaderGroup) : 0;
        if (!group) continue;
        write_only_depth(group);
        change(changes, instance + kLayers, 0);
        change(changes, instance + kLayers + 4, 0);
    }
}

void RECOMP_FN depth_pass(X86* c) {
    static Changes changes;  // only the render thread comes here
    const uint32_t renderer = c->ecx;
    add_crowd(c, renderer, rd32(c->esp + 8), changes);
    c->ecx = renderer;
    rt::lookup(kDepthPass)(c);
    for (const auto& [address, value] : changes) wr32(address, value);
    changes.clear();
}

}  // namespace

void install_crowd_depth() {
    if (rd32(kDepthPassSlot) != kDepthPass) {
        rt::log("crowd: depth pass unchanged, vtable slot 0x%08X holds 0x%08X", kDepthPassSlot, rd32(kDepthPassSlot));
        return;
    }
    wr32(kDepthPassSlot, rt::alloc_thunk(depth_pass));
}

}  // namespace shim
