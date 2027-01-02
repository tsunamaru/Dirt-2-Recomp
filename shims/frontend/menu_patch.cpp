// Frontend data patches, served through vfs overrides so the game folder stays
// untouched (copies in <data>/overlay).
//
// MetalFX row: the graphics menu's Aspect Ratio row (item_5, combo
// pc_gfx_aspect) becomes METALFX Off/On. On these devices the render
// resolutions always have the window's shape, so only Normal is right: the
// game corrects the projection only for a fixed "A:B" ratio (f_00BED570) and
// any value without a colon renders as Normal. So the row's options are
//   off: <resolution aspect="normal"/>    on: <resolution aspect="metalfx"/>
// and the host reads aspect="metalfx" as MetalFX on, for both renderers.
//   system/states.bin                    item_5 titled METALFX, placed under
//                                         Multisampling (swapped with VSync)
//   system/hardware_settings_options.xml aspect options off/on; the detail
//                                         presets no longer set them
//   system/hardware_settings_config.xml  (first-run defaults) MetalFX on
// Its title: string ids missing from the language file show as "<id>", so the
// localisation lookup (0x01161960, tools/recomp/config/hooks.txt) answers the
// row's id itself.
//
// states.bin is the compiled frontend XML; tools/scripts/states_bin.py
// documents the format and dumps it.
//
// Crowd ultra: the high crowd with the nearest people tessellated, which hardly shows.
// Without hardware tessellation it costs far more than that is worth (M1 Max, outside the
// motorhome: 138 fps on high, 52 on ultra), so there system/hardware_settings_options.xml
// loses the option, and the ultra detail preset and saved settings get high instead.
//
// SHADOW DISTANCE, GROUND COVER DISTANCE and LOD DISTANCE: three rows more, after the
// other settings and under a heading of their own (distance_rows.h). system/states.bin
// gets the rows, hardware_settings_options.xml their options, and the first-run and saved
// settings the default.
//
// PlayStation button icons: a build with the player's own PS3 disc copy
// (DIRT2_PS3_DIR) has playstation_buttons.bin next to the executable, written by
// tools/scripts/ps3_button_icons.py. frontend/b_persistent.pssg gets those icons in
// place of the Xbox ones, for a PlayStation controller.
//
// Its name: the controls menu's preset for all XInput pads is "Xbox 360 Controller".
// With a PlayStation controller the localisation lookup answers that one's name.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../misc/draw_distance.h"
#include "../vfs.h"
#include "distance_rows.h"
#include "recomp/host.h"
#include "recomp/x86.h"

namespace shim {

namespace {

constexpr uint32_t kTag = 0x72522200;
// The row's title id; the game's localisation lookup (hooked below) answers it.
constexpr const char* kMetalFxTitle = "lng_metalfx_combo_title";
constexpr const char* kMetalFxText = "METALFX";  // the menu's titles are capitals
constexpr const char* kXInputPreset = "lng_controls_preset_xinput";  // "Xbox 360 Controller"
// The heading of the distance rows, a copy of "Detail" (item_7).
constexpr const char* kHeadingModel = "item_7";
constexpr const char* kHeadingItem = "item_30";
constexpr const char* kHeadingTitle = "lng_render_options_subheader";
constexpr const char* kHeadingText = "RENDER OPTIONS";
uint32_t g_metalfx_text = 0;  // guest copy of kMetalFxText once the row is installed
std::vector<std::pair<std::string, uint32_t>> g_distance_texts;  // ids and guest texts of the rows and their heading

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

bool write_file(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), std::streamsize(data.size()));
    return bool(out);
}

uint32_t u32(const std::string& d, size_t o) {
    uint32_t v;
    std::memcpy(&v, d.data() + o, 4);
    return v;
}

void put32(std::string& d, uint32_t v) { d.append(reinterpret_cast<const char*>(&v), 4); }

struct States {
    std::vector<std::string> strings;
    std::vector<uint32_t> nodes;  // 6 per node: name, text, attr_count, first_attr, child_count, first_child
    std::vector<uint32_t> attrs;  // 2 per attribute: name, value

    bool parse(const std::string& d) {
        std::string blob, offs, node_bytes, attr_bytes;
        auto walk = [&](auto&& self, size_t o, size_t end) -> void {
            while (o + 8 <= end) {
                const uint32_t tag = u32(d, o) & 0xFF, size = u32(d, o + 4);
                if (o + 8 + size > end) return;
                const std::string body = d.substr(o + 8, size);
                if (tag == 0x1A || tag == 0x17) self(self, o + 8, o + 8 + size);
                else if (tag == 0x1D) blob = body;
                else if (tag == 0x1E) offs = body;
                else if (tag == 0x1B) node_bytes = body;
                else if (tag == 0x1C) attr_bytes = body;
                o += 8 + size;
            }
        };
        walk(walk, 0, d.size());
        if (blob.empty() || offs.empty() || node_bytes.empty()) return false;
        for (size_t i = 0; i + 4 <= offs.size(); i += 4) strings.emplace_back(blob.c_str() + u32(offs, i));
        for (size_t i = 0; i + 4 <= node_bytes.size(); i += 4) nodes.push_back(u32(node_bytes, i));
        for (size_t i = 0; i + 4 <= attr_bytes.size(); i += 4) attrs.push_back(u32(attr_bytes, i));
        return true;
    }

    std::string encode() const {
        std::string blob, offs, node_bytes, attr_bytes;
        for (const std::string& s : strings) {
            put32(offs, uint32_t(blob.size()));
            blob += s;
            blob += '\0';
        }
        while (blob.size() % 4) blob += '\0';
        for (uint32_t v : nodes) put32(node_bytes, v);
        for (uint32_t v : attrs) put32(attr_bytes, v);
        auto chunk = [](uint32_t tag, const std::string& body) {
            std::string c;
            put32(c, kTag | tag);
            put32(c, uint32_t(body.size()));
            return c + body;
        };
        return chunk(0x1A, chunk(0x17, chunk(0x1D, blob) + chunk(0x1E, offs)) + chunk(0x1B, node_bytes) +
                               chunk(0x1C, attr_bytes));
    }

    uint32_t sid(const std::string& s) {
        for (size_t i = 0; i < strings.size(); ++i)
            if (strings[i] == s) return uint32_t(i);
        strings.push_back(s);
        return uint32_t(strings.size() - 1);
    }
    size_t count() const { return nodes.size() / 6; }
    const std::string& name(size_t n) const { return strings[nodes[6 * n]]; }
    // Index into attrs of the value of attribute key on node n, or -1.
    long attr(size_t n, const char* key) const {
        for (uint32_t k = 0; k < nodes[6 * n + 2]; ++k) {
            const size_t a = 2 * (nodes[6 * n + 3] + k);
            if (strings[attrs[a]] == key) return long(a + 1);
        }
        return -1;
    }
    void set(size_t n, const char* key, const std::string& value) {
        if (const long a = attr(n, key); a >= 0) attrs[a] = sid(value);
    }
    // Copies of nodes, with attributes of their own, as one more block of siblings at the
    // end. Returns the first one.
    uint32_t copy_nodes(const std::vector<uint32_t>& from) {
        const auto first = uint32_t(count());
        for (const uint32_t n : from) {
            std::vector<uint32_t> node(nodes.begin() + 6 * n, nodes.begin() + 6 * n + 6);
            const uint32_t a = 2 * node[3], size = 2 * node[2];
            const std::vector<uint32_t> own(attrs.begin() + a, attrs.begin() + a + size);
            if (size) node[3] = uint32_t(attrs.size() / 2);
            attrs.insert(attrs.end(), own.begin(), own.end());
            nodes.insert(nodes.end(), node.begin(), node.end());
        }
        return first;
    }
    std::vector<uint32_t> children(size_t n) const {
        std::vector<uint32_t> c;
        for (uint32_t k = 0; k < nodes[6 * n + 4]; ++k) c.push_back(nodes[6 * n + 5] + k);
        return c;
    }
    long child(size_t n, const char* node_name) const {
        const size_t first = nodes[6 * n + 5];
        for (uint32_t k = 0; k < nodes[6 * n + 4]; ++k)
            if (name(first + k) == node_name) return long(first + k);
        return -1;
    }
};

// rv_graphics_options' item_5 (aspect ratio): titled METALFX and moved under
// Multisampling. A row's place is its slot number (glyph "N.root.library",
// IBScreenGenericData index, IBGlyphLink "N.root.library.pill") and itemflow is
// the pad order, so it takes slot 4 and VSync (item_4) moves down one; item ids
// stay as they are.
constexpr int kMetalFxItem = 5, kMetalFxSlot = 4;

bool patch_states(const std::string& in, const std::string& out) {
    States s;
    if (!s.parse(read_file(in))) return false;
    auto value = [&](long a) -> const std::string& { return s.strings[s.attrs[a]]; };
    for (size_t n = 0; n < s.count(); ++n) {
        if (s.name(n) != "ScreenGarageDecorator") continue;
        const long id = s.attr(n, "id");
        if (id < 0 || value(id) != "rv_graphics_options") continue;
        const long generic = s.child(n, "ScreenGeneric"), flow = generic < 0 ? -1 : s.child(generic, "itemflow");
        if (flow < 0) return false;
        bool found = false;
        for (uint32_t k = 0; k < s.nodes[6 * generic + 4]; ++k) {
            const size_t item = s.nodes[6 * generic + 5] + k;
            const long item_id = s.attr(item, "id"), glyph = s.attr(item, "glyph");
            const long data = s.child(item, "IBScreenGenericData"), link = s.child(item, "IBGlyphLink");
            if (item_id < 0 || glyph < 0 || data < 0 || link < 0 || value(item_id).rfind("item_", 0) != 0) continue;
            const int num = std::atoi(value(item_id).c_str() + 5);
            if (num == kMetalFxItem) {
                const long title = s.child(item, "IBTextStatic"), combo = s.child(item, "IBHWConfigBasedCombo");
                const long text = title < 0 ? -1 : s.attr(title, "string"), cdata = combo < 0 ? -1 : s.attr(combo, "data");
                if (text < 0 || cdata < 0 || value(cdata) != "pc_gfx_aspect") return false;
                s.attrs[text] = s.sid(kMetalFxTitle);
                found = true;
            }
            const int slot = num == kMetalFxItem ? kMetalFxSlot : num >= kMetalFxSlot && num < kMetalFxItem ? num + 1 : num;
            const long index = s.attr(data, "index"), linked = s.attr(link, "linked_glyph");
            if (index < 0 || linked < 0) return false;
            s.attrs[glyph] = s.sid(std::to_string(slot) + ".root.library");
            s.attrs[index] = s.sid(std::to_string(slot));
            s.attrs[linked] = s.sid(std::to_string(slot) + ".root.library.pill");
        }
        // Pad order: MetalFX's line moves to just after item_3 (Multisampling).
        // The list is one id per line; the game splits it on line breaks.
        std::string order = s.strings[s.nodes[6 * flow + 1]];
        auto line = [&](int num, size_t& at, size_t& len) {
            const std::string id = "item_" + std::to_string(num);
            for (size_t p = order.find(id); p != std::string::npos; p = order.find(id, p + 1)) {
                const size_t end = p + id.size();
                if (end < order.size() && !std::isspace(static_cast<unsigned char>(order[end]))) continue;
                at = order.rfind('\n', p);  // the line starts after its line break
                if (at == std::string::npos) return false;
                at += 1;
                len = end - at;
                return true;
            }
            return false;
        };
        size_t mat, mlen, pat, plen;
        if (!line(kMetalFxItem, mat, mlen) || !line(kMetalFxSlot - 1, pat, plen)) return false;
        const std::string moved = order.substr(mat, mlen);
        order.erase(mat - 2, mlen + 2);  // with the "\r\n" before it
        if (!line(kMetalFxSlot - 1, pat, plen)) return false;
        order.insert(pat + plen, "\r\n" + moved);
        s.nodes[6 * flow + 1] = s.sid(order);
        return found && write_file(out, s.encode());
    }
    return false;
}

// A copy of an item of a menu, right behind another one and for now with the same slot.
// The menu's list of items moves to the end of the file with it. -1 if something is missing.
long add_item(States& s, size_t generic, const char* model, const char* after, const char* id, const char* title) {
    std::vector<uint32_t> list = s.children(generic);
    auto find = [&](const char* wanted) {
        return std::find_if(list.begin(), list.end(), [&](uint32_t item) {
            const long a = s.attr(item, "id");
            return a >= 0 && s.strings[s.attrs[a]] == wanted;
        });
    };
    const auto from = find(model), behind = find(after);
    if (from == list.end() || behind == list.end()) return -1;
    const long slot = s.attr(*behind, "glyph");
    if (slot < 0) return -1;
    const std::string glyph = s.strings[s.attrs[slot]];
    const auto place = uint32_t(behind - list.begin()) + 1;
    const uint32_t original = *from;
    list.insert(behind + 1, original);
    s.nodes[6 * generic + 5] = s.copy_nodes(list);
    s.nodes[6 * generic + 4] += 1;
    const uint32_t added = s.nodes[6 * generic + 5] + place;
    s.nodes[6 * added + 5] = s.copy_nodes(s.children(added));
    const long text = s.child(added, "IBTextStatic");
    if (text < 0) return -1;
    s.set(added, "id", id);
    s.set(added, "glyph", glyph);
    s.set(size_t(text), "string", title);
    return long(added);
}

// Adds the distance rows and their heading to one of the two graphics menus (motorhome, pause), and gives
// every row its slot number again.
bool add_distance_rows(States& s, size_t generic) {
    auto value = [&](long a) -> const std::string& { return s.strings[s.attrs[a]]; };
    for (const DistanceRow& row : kDistanceRow) {
        const long added = add_item(s, generic, row.after, row.after, row.item, row.title_id);
        const long combo = added < 0 ? -1 : s.child(size_t(added), "IBHWConfigBasedCombo");
        const long flow = s.child(generic, "itemflow");
        if (combo < 0 || flow < 0) return false;
        s.set(size_t(combo), "data", row.data);
        // The order for the pad: one id per line.
        std::string order = s.strings[s.nodes[6 * flow + 1]];
        const size_t line = order.find(std::string(row.after) + "\r\n");
        if (line == std::string::npos) return false;
        order.insert(line + std::strlen(row.after), std::string("\r\n") + row.item);
        s.nodes[6 * flow + 1] = s.sid(order);
    }
    // The pad skips a heading, so it is not in the order.
    if (add_item(s, generic, kHeadingModel, kDistanceRow[0].after, kHeadingItem, kHeadingTitle) < 0) return false;
    // Slots: in the order they had, a new item right behind the one it came after.
    std::vector<std::pair<int, uint32_t>> rows;
    for (const uint32_t item : s.children(generic))
        if (const long g = s.attr(item, "glyph"); g >= 0 && value(g).find(".root.library") != std::string::npos)
            rows.emplace_back(std::atoi(value(g).c_str()), item);
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t slot = 0; slot < rows.size(); ++slot) {
        const uint32_t item = rows[slot].second;
        const std::string number = std::to_string(slot);
        s.set(item, "glyph", number + ".root.library");
        for (const uint32_t part : s.children(item)) {
            if (s.name(part) == "IBScreenGenericData") s.set(part, "index", number);
            const long link = s.name(part) == "IBGlyphLink" ? s.attr(part, "linked_glyph") : -1;
            if (link >= 0) s.set(part, "linked_glyph", number + value(link).substr(value(link).find('.')));
        }
    }
    return true;
}

bool patch_distance_rows(const std::string& in, const std::string& out) {
    States s;
    if (!s.parse(read_file(in))) return false;
    int found = 0;
    for (size_t n = 0, count = s.count(); n < count; ++n) {
        if (s.name(n) != "ScreenGarageDecorator" && s.name(n) != "ScreenPauseDecorator") continue;
        const long id = s.attr(n, "id");
        const std::string name = id < 0 ? "" : s.strings[s.attrs[id]];
        if (name != "rv_graphics_options" && name != "pause_graphics_options") continue;
        const long generic = s.child(n, "ScreenGeneric");
        if (generic < 0 || !add_distance_rows(s, size_t(generic))) return false;
        ++found;
    }
    return found == 2 && write_file(out, s.encode());
}

std::string distance_label_id(int level) { return "lng_distance_" + std::to_string(kDistanceScale[level]) + "x"; }

// Their categories. An option's name is its level here.
bool patch_distance_options(const std::string& in, const std::string& out) {
    std::string x = read_file(in), categories;
    const size_t at = x.find("<category name=\"shadows\"");
    if (at == std::string::npos) return false;
    for (const DistanceRow& row : kDistanceRow) {
        categories += std::string("<category name=\"") + row.category + "\" >\r\n";
        for (int level = 0; level < kDistanceLevels; ++level) {
            const std::string number = std::to_string(level);
            categories += "      <option name=\"" + number + "\" translation=\"" + distance_label_id(level) + "\" >\r\n        <" +
                          row.element + " level=\"" + number + "\" />\r\n      </option>\r\n";
        }
        categories += "    </category>\r\n\r\n    ";
    }
    x.insert(at, categories);
    return write_file(out, x);
}

// The aspect category becomes off/on (the options' names give the Off/On
// labels, as for skidmarks) and leaves the detail presets.
bool patch_options(const std::string& in, const std::string& out) {
    std::string x = read_file(in);
    const size_t a = x.find("<category name=\"aspect\"");
    const size_t b = a == std::string::npos ? a : x.find("</category>", a);
    if (b == std::string::npos) return false;
    x.replace(a, b - a,
              "<category name=\"aspect\" >\r\n"
              "      <option name=\"off\" >\r\n        <graphics_card>\r\n"
              "          <resolution aspect=\"normal\" />\r\n        </graphics_card>\r\n      </option>\r\n"
              "      <option name=\"on\" >\r\n        <graphics_card>\r\n"
              "          <resolution aspect=\"metalfx\" />\r\n        </graphics_card>\r\n      </option>\r\n    ");
    for (size_t r; (r = x.find("<ref category=\"aspect\"")) != std::string::npos;) {
        size_t start = x.rfind('\n', r);
        start = start == std::string::npos ? r : start;
        x.erase(start, x.find("/>", r) + 2 - start);
    }
    return write_file(out, x);
}

// The value of an attribute in the first such element (start and length), or false.
bool find_attribute(const std::string& x, const std::string& element, const std::string& name, size_t& at, size_t& len) {
    const size_t tag = x.find("<" + element + " ");
    if (tag == std::string::npos) return false;
    const std::string key = " " + name + "=\"";
    const size_t end = x.find('>', tag), q = x.find(key, tag);
    if (q == std::string::npos || q > end) return false;
    at = q + key.size();
    len = x.find('"', at) - at;
    return true;
}
bool find_aspect(const std::string& x, size_t& at, size_t& len) { return find_attribute(x, "resolution", "aspect", at, len); }

// First-run defaults: MetalFX on.
bool patch_defaults(const std::string& in, const std::string& out) {
    std::string x = read_file(in);
    size_t at, len;
    if (!find_aspect(x, at, len)) return false;
    x.replace(at, len, "metalfx");
    return write_file(out, x);
}

// Settings saved before the distance rows existed get the game's own distances.
bool add_distance_settings(std::string& x) {
    const size_t end = x.rfind("</hardware_settings_config>");
    if (end == std::string::npos) return false;
    std::string missing;
    for (const DistanceRow& row : kDistanceRow)
        if (x.find(std::string("<") + row.element + " ") == std::string::npos)
            missing += std::string("\t<") + row.element + " level=\"0\" />\r\n";
    x.insert(end, missing);
    return true;
}

bool patch_distance_defaults(const std::string& in, const std::string& out) {
    std::string x = read_file(in);
    return add_distance_settings(x) && write_file(out, x);
}

// Takes ultra out of the crowd category; the detail presets that name it name high.
bool remove_crowd_ultra(std::string& x) {
    const size_t category = x.find("<category name=\"crowd\""), end = x.find("</category>", category);
    const size_t option = x.find("<option name=\"ultra\"", category);
    if (category == std::string::npos || end == std::string::npos || option >= end) return false;
    const std::string_view close = "</option>";
    const size_t last = x.find(close, option);
    if (last >= end) return false;
    x.erase(option, last + close.size() - option);
    const std::string_view preset = "<ref category=\"crowd\" option=\"ultra\"";
    for (size_t r; (r = x.find(preset)) != std::string::npos;) x.replace(r, preset.size(), "<ref category=\"crowd\" option=\"high\"");
    return true;
}

}  // namespace

int read_metalfx_setting(const std::string& path) {
    std::string x = read_file(path);
    size_t at, len;
    if (!find_aspect(x, at, len)) return -1;
    const std::string v = x.substr(at, len);
    if (v == "metalfx") return 1;
    if (v == "normal") return 0;
    // A fixed ratio (saved before the row existed) distorts the image here:
    // back to native, with MetalFX on.
    x.replace(at, len, "metalfx");
    write_file(path, x);
    return 1;
}

void install_menu_patches(bool metalfx_row) {
    if (!metalfx_row) return;  // the row stays hidden, as the game ships it
    const std::string dir = vfs::data_dir() + "/overlay";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    struct Patch {
        const char* rel;
        bool (*fn)(const std::string&, const std::string&);
    };
    const Patch patches[] = {{"system/states.bin", patch_states},
                             {"system/hardware_settings_options.xml", patch_options},
                             {"system/hardware_settings_config.xml", patch_defaults}};
    for (const Patch& p : patches) {  // all or nothing: half the patch shows the aspect options
        const std::string out = dir + "/" + std::filesystem::path(p.rel).filename().string();
        if (!p.fn(vfs::host_path(std::string(vfs::kInstallDir) + "\\" + p.rel), out)) {
            rt::log("menu: cannot patch %s, MetalFX row not added", p.rel);
            return;
        }
    }
    const uint32_t text_size = uint32_t(std::strlen(kMetalFxText) + 1);
    g_metalfx_text = rt::heap_alloc(text_size);
    std::memcpy(rt::host_ptr(g_metalfx_text), kMetalFxText, text_size);
    for (const Patch& p : patches)
        vfs::set_override(p.rel, dir + "/" + std::filesystem::path(p.rel).filename().string());
    rt::log("menu: MetalFX row added to the graphics options");
}

// After install_menu_patches, whose copy of the options it goes on from. saved: the
// game's saved settings. DIRT2_CROWD_ULTRA=1 or 0 decides instead of the GPU.
void install_crowd_options(bool tessellation, const std::string& saved) {
    const char* choice = std::getenv("DIRT2_CROWD_ULTRA");
    if (choice ? std::strcmp(choice, "0") != 0 : tessellation) return;
    constexpr const char* kOptions = "system/hardware_settings_options.xml";
    std::string options = read_file(vfs::host_path(std::string(vfs::kInstallDir) + "\\" + kOptions));
    const std::string dir = vfs::data_dir() + "/overlay", out = dir + "/hardware_settings_options.xml";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!remove_crowd_ultra(options) || !write_file(out, options)) {
        rt::log("menu: cannot take crowd ultra out of %s", kOptions);
        return;
    }
    vfs::set_override(kOptions, out);
    rt::log("menu: no hardware tessellation, crowd ultra not offered");
    std::string settings = read_file(saved);
    size_t at, len;
    if (!find_attribute(settings, "crowd", "tessellation", at, len) || settings.compare(at, len, "true") != 0) return;
    settings.replace(at, len, "false");
    if (write_file(saved, settings)) rt::log("menu: saved crowd setting changed from ultra to high");
}

// Also goes on from the other patches' copies. saved: the game's saved settings.
void install_distance_options(const std::string& saved) {
    const std::string dir = vfs::data_dir() + "/overlay";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const struct {
        const char* rel;
        bool (*fn)(const std::string&, const std::string&);
    } patches[] = {{"system/states.bin", patch_distance_rows},
                   {"system/hardware_settings_options.xml", patch_distance_options},
                   {"system/hardware_settings_config.xml", patch_distance_defaults}};
    std::vector<std::string> copies;
    for (const auto& p : patches) {  // all or nothing: a row without its setting stops the menu
        const std::string name = std::filesystem::path(p.rel).filename().string();
        copies.push_back(dir + "/distance_" + name);
        if (!p.fn(vfs::host_path(std::string(vfs::kInstallDir) + "\\" + p.rel), copies.back())) {
            rt::log("menu: cannot patch %s, distance rows not added", p.rel);
            return;
        }
    }
    if (!install_distance_rows()) return;
    for (size_t i = 0; i < copies.size(); ++i) vfs::set_override(patches[i].rel, copies[i]);
    for (const DistanceRow& row : kDistanceRow) g_distance_texts.emplace_back(row.title_id, rt::guest_strdup(row.title));
    g_distance_texts.emplace_back(kHeadingTitle, rt::guest_strdup(kHeadingText));
    for (int level = 0; level < kDistanceLevels; ++level)
        g_distance_texts.emplace_back(distance_label_id(level),
                                      rt::guest_strdup(std::to_string(kDistanceScale[level]) + (level ? "x" : "x (vanilla)")));

    std::string settings = read_file(saved);
    const std::string before = settings;
    if (add_distance_settings(settings) && settings != before) write_file(saved, settings);
    for (const DistanceRow& row : kDistanceRow) {
        size_t at, len;
        if (find_attribute(settings, row.element, "level", at, len)) row.set_level(std::atoi(settings.c_str() + at));
    }
}

namespace {

// playstation_buttons.bin: one record per icon, a texture's id and its new image
// (DXT5, 32x32 then 16x16), which is as large as the one it replaces.
constexpr size_t kIconId = 32, kIconImage = 1024 + 256;

std::string big_endian(uint32_t v) {
    return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
}

// In a PSSG bundle a texture's id (after its length) comes shortly before its image
// node: type, size, attribute bytes (none), data.
bool replace_icons(std::string& bundle, const std::string& icons) {
    for (size_t o = 0; o < icons.size(); o += kIconId + kIconImage) {
        const std::string id = icons.substr(o, kIconId).c_str();
        const size_t at = bundle.find(big_endian(uint32_t(id.size())) + id);
        if (id.empty() || at == std::string::npos) return false;
        const size_t node = bundle.find(big_endian(4 + kIconImage) + big_endian(0), at);
        if (node == std::string::npos || node - at > 512 || node + 8 + kIconImage > bundle.size()) return false;
        bundle.replace(node + 8, kIconImage, icons, o + kIconId, kIconImage);
    }
    return true;
}

// The first controller's type; no answer without controllers.
std::optional<SDL_GamepadType> first_pad() {
    int count = 0;
    SDL_JoystickID* pads = SDL_GetGamepads(&count);
    const SDL_JoystickID first = pads && count > 0 ? pads[0] : 0;
    SDL_free(pads);
    if (!first) return std::nullopt;
    return SDL_GetGamepadTypeForID(first);
}

// The controls menu's name for a PlayStation controller, null for any other type.
const char* playstation_name(std::optional<SDL_GamepadType> type) {
    switch (type.value_or(SDL_GAMEPAD_TYPE_UNKNOWN)) {
        case SDL_GAMEPAD_TYPE_PS3: return "DUALSHOCK 3 Controller";
        case SDL_GAMEPAD_TYPE_PS4: return "DUALSHOCK 4 Controller";
        case SDL_GAMEPAD_TYPE_PS5: return "DualSense Controller";
        default: return nullptr;
    }
}

// Guest copy of the connected PlayStation controller's name, or 0. The copies stay,
// as the menus keep the pointers.
uint32_t pad_name_text() {
    const char* name = playstation_name(first_pad());
    if (!name) return 0;
    static std::mutex mu;
    static std::map<std::string, uint32_t> copies;
    std::lock_guard lk(mu);
    uint32_t& copy = copies[name];
    if (!copy) copy = rt::guest_strdup(name);
    return copy;
}

}  // namespace

// The game loads the bundle once, some seconds after launch, and keeps its icons.
// The controller is looked up then, as iOS reports them late; if there is none, one
// seen at launch counts (Windows lists a sleeping Bluetooth pad only until it is used).
// DIRT2_BUTTON_ICONS=playstation or xbox decides instead of the controller.
void install_button_icons() {
    const char* choice = std::getenv("DIRT2_BUTTON_ICONS");
    const char* base = SDL_GetBasePath();
    if (!base || (choice && std::strcmp(choice, "playstation") != 0)) return;
    // SDL also reads it from Android's assets.
    size_t size = 0;
    void* data = SDL_LoadFile((std::string(base) + "playstation_buttons.bin").c_str(), &size);
    const std::string icons(static_cast<const char*>(data), data ? size : 0);
    SDL_free(data);
    if (icons.empty()) return;
    constexpr const char* kBundle = "frontend/b_persistent.pssg";
    std::string bundle = read_file(vfs::host_path(std::string(vfs::kInstallDir) + "\\" + kBundle));
    const std::string dir = vfs::data_dir() + "/overlay", out = dir + "/b_persistent.pssg";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (icons.size() % (kIconId + kIconImage) || !replace_icons(bundle, icons) || !write_file(out, bundle)) {
        rt::log("menu: cannot install the PlayStation button icons");
        return;
    }
    vfs::set_override(kBundle, out, [forced = choice != nullptr, at_launch = first_pad()] {
        static const bool use = [&] {  // the same answer for every lookup
            const auto pad = first_pad();
            const bool playstation = forced || playstation_name(pad ? pad : at_launch);
            rt::log("menu: %s button icons", playstation ? "PlayStation" : "Xbox");
            return playstation;
        }();
        return use;
    });
}

// Localisation lookup, thiscall (table, const char* id) -> text or 0, ret 4.
extern "C" void RECOMP_FN f_01161960_orig(X86* c);
extern "C" void RECOMP_FN f_01161960(X86* c) {
    if (const uint32_t p = rd32(c->esp + 4)) {
        const char* id = reinterpret_cast<const char*>(rt::host_ptr(p));
        uint32_t text = std::strcmp(id, kMetalFxTitle) == 0    ? g_metalfx_text
                        : std::strcmp(id, kXInputPreset) == 0 ? pad_name_text()
                                                              : 0;
        for (const auto& [own, guest] : g_distance_texts)
            if (own == id) text = guest;
        if (text) {
            c->eax = text;
            c->esp += 8;
            return;
        }
    }
    f_01161960_orig(c);
}

}  // namespace shim
