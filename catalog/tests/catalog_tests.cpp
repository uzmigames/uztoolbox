// Windowless checks of UzCatalog: the list, a skinned GLB made here, the studio, the helpers and the interface driven by
// simulated input. Everything is written below the folder given on the command line.
#include "app.hpp"
#include "fall.hpp"
#include "follow.hpp"
#include "hologram.hpp"
#include "icons.hpp"
#include "making.hpp"
#include <imgui_internal.h>
#include "ui_draw.hpp"
#include "vfx.hpp"

#include <nlohmann/json.hpp>
#ifndef _WIN32
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <random>
#include <sstream>
#include <stdexcept>

using namespace catalog;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

int failures = 0;
#define CHECK(what) do { if (!(what)) { ++failures; std::printf("%s(%d): %s\n", "catalog_tests.cpp", __LINE__, #what); } } while (false)
bool about(float a, float b, float within = 1e-3f) { return std::abs(a - b) <= within; }
bool throws(const std::function<void()>& run) { try { run(); } catch (const std::runtime_error&) { return true; } return false; }
void write(const fs::path& file, const std::string& text) {   // a file that is written again is newer than it was, also when both writes fall into one tick of the clock of the files
    fs::create_directories(file.parent_path());
    std::error_code none;
    const auto before = fs::last_write_time(file, none);
    std::ofstream(file, std::ios::binary) << text;
    if (!none && fs::last_write_time(file) <= before) fs::last_write_time(file, before + std::chrono::milliseconds(10));
}

// A block 1 x 2 x 1 m standing on the floor: its lower corners follow the bone "root", its upper ones "tip" (1 m up).
// Clips: "Attack" turns tip by 90 degrees in 2 s, "idle" moves tip 1 m along X in 1 s (absent without clips).
// A level of detail has fewer sides, its bones in the other order and other names for its material; "lost" names a bone wrong.
// A scene has two of the blocks instead, without bones: "Altar" 2 m to the left, "Bell" 2 m to the right and twice as large.
// Rooms: "Hall" 10 m to the left holds three of the blocks, 2 m apart, the last twice as high; "Cell" has one of its own.
// A leaning block is turned by 45 degrees: "Pulled" is then three times as wide by the scale of its node, "Broad" by its own points and normals.
// "Stone" has a second picture, of small squares.
enum class Made { Whole, Level, Lost, Scene, Rooms, Pulled, Broad, Stone };
void write_glb(const fs::path& file, std::array<std::uint8_t, 3> paint, bool clips = true, Made made = Made::Whole) {
    std::string bytes;
    json views = json::array(), accessors = json::array();
    const auto add = [&](const void* data, std::size_t size) {
        while (bytes.size() % 4) bytes += '\0';
        views.push_back({{"buffer", 0}, {"byteOffset", bytes.size()}, {"byteLength", size}});
        bytes.append(static_cast<const char*>(data), size);
        return views.size() - 1;
    };
    const auto accessor = [&](const auto& data, int component, const char* type, std::size_t count, json more = json::object()) {
        more.update({{"bufferView", add(data.data(), data.size() * sizeof(data[0]))}, {"componentType", component}, {"type", type}, {"count", count}});
        accessors.push_back(more);
        return accessors.size() - 1;
    };
    std::vector<float> position, normal, uv, weight;
    std::vector<std::uint8_t> joint;
    std::vector<std::uint16_t> index;
    const bool level = made == Made::Level || made == Made::Lost;
    for (int axis = level; axis < 3; ++axis)   // a level: without the sides that face X
        for (const float side : {-1.f, 1.f}) {
            const auto first = static_cast<std::uint16_t>(position.size() / 3);
            for (int corner = 0; corner < 4; ++corner) {
                const float a = corner & 1 ? 1.f : -1.f, b = corner & 2 ? 1.f : -1.f;
                float p[3];
                p[axis] = side; p[(axis + 1) % 3] = a; p[(axis + 2) % 3] = b;
                position.insert(position.end(), {p[0] / 2, p[1] + 1, p[2] / 2});
                for (int k = 0; k < 3; ++k) normal.push_back(k == axis ? side : 0.f);
                if (made == Made::Pulled || made == Made::Broad) {
                    float *q = &position[position.size() - 3], *n = &normal[normal.size() - 3];
                    const float x = q[0], y = q[1], nx = n[0], ny = n[1], turn = std::sqrt(.5f), wide = made == Made::Broad ? 3.f : 1.f;
                    q[0] = (x - y) * turn * wide; q[1] = (x + y) * turn;
                    n[0] = (nx - ny) * turn / wide; n[1] = (nx + ny) * turn;
                    const float length = std::hypot(n[0], n[1], n[2]);
                    for (int k = 0; k < 3; ++k) n[k] /= length;
                }
                uv.insert(uv.end(), {(a + 1) / 2, (b + 1) / 2});
                joint.insert(joint.end(), {static_cast<std::uint8_t>((p[1] > 0) != level), 0, 0, 0});
                weight.insert(weight.end(), {1, 0, 0, 0});
            }
            for (const int k : side > 0 ? std::array{0, 1, 2, 2, 1, 3} : std::array{0, 2, 1, 1, 2, 3}) index.push_back(static_cast<std::uint16_t>(first + k));
        }
    const auto points = position.size() / 3;
    std::vector<float> low(3, 1e9f), high(3, -1e9f);
    for (std::size_t i = 0; i < position.size(); ++i) { low[i % 3] = std::min(low[i % 3], position[i]); high[i % 3] = std::max(high[i % 3], position[i]); }
    json attributes{{"POSITION", accessor(position, 5126, "VEC3", points, {{"min", low}, {"max", high}})}, {"NORMAL", accessor(normal, 5126, "VEC3", points)},
                    {"TEXCOORD_0", accessor(uv, 5126, "VEC2", points)}, {"JOINTS_0", accessor(joint, 5121, "VEC4", points)}, {"WEIGHTS_0", accessor(weight, 5126, "VEC4", points)}};
    const auto indices = accessor(index, 5123, "SCALAR", index.size());
    std::vector<float> bind{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1};
    if (level) std::swap(bind[13], bind[29]);
    const auto inverse = accessor(bind, 5126, "MAT4", 2);
    Picture flat{8, 8, {}};
    for (int i = 0; i < 64; ++i) flat.rgba.insert(flat.rgba.end(), {paint[0], paint[1], paint[2], 255});
    const auto drawn = fs::path(file).replace_extension(".png");
    write_png(drawn, flat);
    std::ifstream in(drawn, std::ios::binary);
    const std::string png((std::istreambuf_iterator<char>(in)), {});
    const auto image = add(png.data(), png.size());
    json doc{{"asset", {{"version", "2.0"}}}, {"scene", 0}, {"scenes", {{{"nodes", {0, 1}}}}},
             {"nodes", {{{"mesh", 0}, {"skin", 0}}, {{"name", "root"}, {"children", {2}}}, {{"name", "tip"}, {"translation", {0, 1, 0}}}}},
             {"skins", {{{"joints", {1, 2}}, {"inverseBindMatrices", inverse}}}},
             {"meshes", {{{"primitives", {{{"attributes", attributes}, {"indices", indices}, {"material", 0}}}}}}},
             {"materials", {{{"name", "preview_Body"}, {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}, {"metallicFactor", 0}, {"roughnessFactor", .8}}}}}},
             {"textures", {{{"source", 0}}}}, {"images", {{{"bufferView", image}, {"mimeType", "image/png"}}}}};
    if (level) {
        doc["skins"][0]["joints"] = {2, 1};
        doc["materials"][0]["name"] = "Body";
        if (made == Made::Lost) doc["nodes"][2]["name"] = "tail";
    }
    if (made == Made::Scene) {
        doc["nodes"] = {{{"name", "Altar"}, {"mesh", 0}, {"translation", {-2, 0, 0}}}, {{"name", "Bell"}, {"mesh", 0}, {"translation", {2, 0, 0}}, {"scale", {2, 2, 2}}}};
        doc.erase("skins");
    }
    if (made == Made::Pulled || made == Made::Broad) {
        doc["nodes"] = {{{"name", "Slope"}, {"mesh", 0}}};
        doc["scenes"][0]["nodes"] = {0};
        if (made == Made::Pulled) doc["nodes"][0]["scale"] = {3, 1, 1};
        doc.erase("skins");
    }
    if (made == Made::Stone) {
        Picture squares{64, 64, {}};
        for (int i = 0; i < 64 * 64; ++i) { const std::uint8_t c = ((i / 8 + i / 64 / 8) & 1) ? 190 : 70; squares.rgba.insert(squares.rgba.end(), {c, c, c, 255}); }
        write_png(drawn, squares);
        std::ifstream more(drawn, std::ios::binary);
        const std::string second((std::istreambuf_iterator<char>(more)), {});
        doc["images"].push_back({{"bufferView", add(second.data(), second.size())}, {"mimeType", "image/png"}});
        doc["textures"].push_back({{"source", 1}});
    }
    if (made == Made::Rooms) {
        const std::vector<float> where{-2, 0, 0, 0, 0, 0, 2, 0, 0}, size{1, 1, 1, 1, 1, 1, 1, 2, 1}, one{0, 0, 0};
        const auto many = [&](std::size_t translation) { return json{{"mesh", 0}, {"extensions", {{"EXT_mesh_gpu_instancing", {{"attributes", {{"TRANSLATION", translation}}}}}}}}; };
        auto three = many(accessor(where, 5126, "VEC3", 3));
        three["extensions"]["EXT_mesh_gpu_instancing"]["attributes"]["SCALE"] = accessor(size, 5126, "VEC3", 3);
        doc["nodes"] = {{{"name", "Hall"}, {"translation", {-10, 0, 0}}, {"children", {1}}}, three, {{"name", "Cell"}, {"children", {3}}}, many(accessor(one, 5126, "VEC3", 1))};
        doc["scenes"][0]["nodes"] = {0, 2};
        doc["extensionsUsed"] = {"EXT_mesh_gpu_instancing"};
        doc.erase("skins");
    }
    if (clips) {
        const auto clip = [&](const char* name, const char* path, float end, const std::vector<float>& values) {
            const std::vector<float> times{0, end};
            const auto input = accessor(times, 5126, "SCALAR", 2, {{"min", {0}}, {"max", {end}}});
            const auto output = accessor(values, 5126, values.size() == 8 ? "VEC4" : "VEC3", 2);
            return json{{"name", name}, {"samplers", {{{"input", input}, {"output", output}}}}, {"channels", {{{"sampler", 0}, {"target", {{"node", 2}, {"path", path}}}}}}};
        };
        const float half = std::sqrt(.5f);
        doc["animations"] = {clip("idle", "translation", 1, {0, 1, 0, 1, 1, 0}), clip("Attack", "rotation", 2, {0, 0, 0, 1, 0, 0, half, half})};
    }
    while (bytes.size() % 4) bytes += '\0';
    doc["bufferViews"] = views; doc["accessors"] = accessors; doc["buffers"] = {{{"byteLength", bytes.size()}}};
    std::string head = doc.dump();
    while (head.size() % 4) head += ' ';
    const auto word = [](std::size_t n) { const auto v = static_cast<std::uint32_t>(n); return std::string(reinterpret_cast<const char*>(&v), 4); };
    write(file, "glTF" + word(2) + word(28 + head.size() + bytes.size()) + word(head.size()) + "JSON" + head + word(bytes.size()) + std::string("BIN\0", 4) + bytes);
}

// The same file with something in it changed; `block`: more bytes at its end, a last bufferView of their own.
void write_changed(const fs::path& from, const fs::path& to, const std::function<void(json&)>& change, const std::string& block = {}) {
    std::ifstream in(from, std::ios::binary);
    std::string all((std::istreambuf_iterator<char>(in)), {});
    std::uint32_t size = 0;
    std::memcpy(&size, &all[12], 4);
    auto doc = json::parse(all.substr(20, size));
    const auto held = all.size() - size - 28;
    if (!block.empty()) doc["bufferViews"].push_back({{"buffer", 0}, {"byteOffset", held}, {"byteLength", block.size()}});
    doc["buffers"][0]["byteLength"] = held + block.size();
    change(doc);
    auto head = doc.dump();
    while (head.size() % 4) head += ' ';
    all.replace(20, size, head);
    all += block;
    const std::uint32_t sizes[] = {static_cast<std::uint32_t>(all.size()), static_cast<std::uint32_t>(head.size()), static_cast<std::uint32_t>(held + block.size())};
    std::memcpy(&all[8], &sizes[0], 4);
    std::memcpy(&all[12], &sizes[1], 4);
    std::memcpy(&all[20 + head.size()], &sizes[2], 4);
    write(to, all);
}
// The same file with something of ours written into the extras of the whole and of its material.
void write_told(const fs::path& from, const fs::path& to, const json& whole, const json& material) {
    write_changed(from, to, [&](json& doc) { doc["asset"]["extras"] = whole; doc["materials"][0]["extras"] = material; });
}

struct Pixel { int r, g, b; };
Pixel at(const Picture& p, int x, int y) { const auto* c = &p.rgba[(std::size_t(y) * p.width + x) * 4]; return {c[0], c[1], c[2]}; }
int apart(Pixel a, Pixel b) { return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b); }
constexpr Pixel kBack{0x25, 0x26, 0x28};

// ---- the list

json listed(const std::string& piece, const std::string& glb, int triangles, int clips) {
    return {{"piece", piece}, {"name", piece == "00-Body" ? "Whole creature" : piece}, {"label", ""}, {"glb", glb.empty() ? json() : json(glb)}, {"key", fs::path(glb).stem().string()},
            {"time", 100}, {"stats", {{"triangles", triangles}, {"clips", clips}}},
            {"textures", json::array({{{"set", "Body"}, {"maps", json::array({{{"kind", "basecolor"}, {"path", "paint.png"}, {"size", "8 x 8"}}})}}})}};
}
json entry(const std::string& id, const std::string& name, double time, const std::vector<json>& models, bool scenery = false) {
    return {{"id", id}, {"name", name}, {"family", scenery ? "Environments" : "Demons"}, {"section", scenery ? "scenery" : "creatures"}, {"time", time}, {"models", models}};
}
std::string glb_of(const char* name) { return std::string("Pipeline/panel/cache/glb/") + name + ".glb"; }
std::string index_of(const std::vector<json>& entries) { return json{{"format", "uz.catalog/1"}, {"entries", entries}, {"problems", json::array()}}.dump(); }

void test_list(const fs::path& work) {
    const auto file = work / "list/catalog.json";
    write(file, index_of({entry("Creatures/Demons/Old Beast", "Old Beast", 10, {listed("00-Body", "a.glb", 900, 3)}),
                          entry("Creatures/Demons/New Beast", "New Beast", 20, {listed("Whole", "b.glb", 500, 9), listed("Sword", "c.glb", 100, 0)}),
                          entry("Environments/Cave", "Cave", 99, {listed("", "", 0, 0), listed("Altar", "", 0, 0)}, true)}));
    const auto list = read_library(file);
    CHECK(list.entries.size() == 3);
    CHECK(list.entries[0].models[0].painted);
    auto green = listed("00-Body@Abyss", "g.glb", 900, 3);
    green["variant"] = "Abyss";
    write(work / "list/variant.json", index_of({entry("Creatures/Demons/Beast", "Beast", 10, {listed("00-Body", "a.glb", 900, 3), green})}));
    const auto looks = read_library(work / "list/variant.json");
    for (const auto* wanted : {"Demons/Beast/Abyss", "Demons/Beast/00-Body@Abyss"}) CHECK(find(looks, wanted).model && find(looks, wanted).model->glb == "g.glb");
    auto props = listed("Props", "s.glb", 36000, 0);
    props["textures"] = json::array();
    props["scene"] = {{{"name", "Altar"}, {"triangles", 12000}, {"vertices", 7000}}, {{"name", "Bell"}, {"triangles", 24000}, {"vertices", 13000}}};
    write(work / "list/scene.json", index_of({entry("Environments/Cave", "Cave", 9, {props, listed("Level", "", 0, 0)}, true)}));
    const auto cave = read_library(work / "list/scene.json").entries[0];
    CHECK(cave.models[0].scene.size() == 2 && cave.models[0].scene[1].name == "Bell" && cave.models[0].scene[1].triangles == 24000 && cave.models[0].scene[1].vertices == 13000);
    CHECK(cave.models[0].painted && cave.models[1].scene.empty());
    CHECK(find(looks, "Demons/Beast").model->variant.empty() && !find(looks, "Demons/Beast/Other").model);
    CHECK(same_mesh("00-Body", "00-Body@Abyss") && same_mesh("00-Body@A", "00-Body@B") && !same_mesh("00-Body", "01-Head@A"));
    const auto names = [&](const std::string& filter, Order order) {
        std::string all;
        for (const auto* e : arrange(list, filter, order)) all += e->name + ';';
        return all;
    };
    CHECK(names("", Order::Newest) == "New Beast;Old Beast;Cave;");   // creatures first, whatever the dates
    CHECK(names("", Order::Name) == "New Beast;Old Beast;Cave;");
    CHECK(names("", Order::Triangles) == "Old Beast;New Beast;Cave;");
    CHECK(names("", Order::Clips) == "New Beast;Old Beast;Cave;");
    CHECK(names("DEMONS old", Order::Newest) == "Old Beast;");
    CHECK(names("altar", Order::Newest) == "Cave;");
    CHECK(names("nothing", Order::Newest).empty());
    CHECK(find(list, "").entry->name == "New Beast");
    CHECK(list.groups.empty() && list.entries[0].group.empty());
    auto grouped = json::parse(index_of({entry("Creatures/Demons/Old Beast", "Old Beast", 10, {listed("00-Body", "a.glb", 900, 3)}), entry("Creatures/Undead/Ghoul", "Ghoul", 30, {listed("00-Body", "d.glb", 700, 1)}),
                                         entry("Creatures/Demons/New Beast", "New Beast", 20, {listed("Whole", "b.glb", 500, 9)}), entry("Environments/Cave", "Cave", 99, {listed("", "", 0, 0)}, true)}));
    grouped["groups"] = {"Abyss", "Graves"};
    for (auto& e : grouped["entries"]) e["group"] = e["name"] == "Ghoul" ? "Graves" : "Abyss";
    write(work / "list/groups.json", grouped.dump());
    const auto groups = read_library(work / "list/groups.json");
    const auto in_groups = [&](const std::string& filter, Order order) {
        std::string all;
        for (const auto* e : arrange(groups, filter, order)) all += e->name + ';';
        return all;
    };
    CHECK(in_groups("", Order::Newest) == "New Beast;Old Beast;Cave;Ghoul;");   // group by group, its maps after its creatures
    CHECK(in_groups("", Order::Triangles) == "Old Beast;New Beast;Cave;Ghoul;");
    CHECK(in_groups("abyss", Order::Name) == "New Beast;Old Beast;Cave;" && in_groups("graves", Order::Name) == "Ghoul;");
    CHECK(find(groups, "").entry->name == "Ghoul");   // the newest creature, whatever its group
    CHECK(arrange(groups, "", Order::Newest, "Creatures").size() == 3 && arrange(groups, "", Order::Newest, "Maps").size() == 1 && arrange(groups, "", Order::Newest, "VFX").empty());
    auto gloves = listed("Gloves", "g.glb", 900, 0), whole = listed("Moon Knight", "", 0, 0);
    gloves["slot"] = "gloves"; gloves["layer"] = "outer"; gloves["set"] = "Moon Knight";
    whole["slot"] = "set"; whole["words"] = "pale steel";
    auto worn = json::parse(index_of({entry("Equipment/Plate/Moon Knight", "Moon Knight", 9, {whole, gloves}), entry("Equipment/Weapons/Axe", "Axe", 99, {listed("Axe", "x.glb", 400, 0)})}));
    for (auto& e : worn["entries"]) e["area"] = "Items", e["group"] = e["name"] == "Axe" ? "Weapons" : "Sets";
    worn["groups"] = {"Sets", "Weapons"};
    const auto items = library_of(worn.dump());   // the tab Items: what each part is, and only the parts for one slot
    const auto in_slot = [&](const char* slot) { return arrange(items, "", Order::Newest, "Items", slot); };
    CHECK(in_slot("").size() == 2 && in_slot("")[0]->name == "Moon Knight" && in_slot("gloves").size() == 1 && in_slot("gloves")[0]->name == "Moon Knight" && in_slot("boots").empty());
    CHECK(items.entries[0].models[0].words == "pale steel" && items.entries[0].models[1].layer == "outer" && items.entries[0].models[1].set == "Moon Knight" && find(items, "Equipment/Plate/Moon Knight/Gloves").model);
    for (auto& e : grouped["entries"]) if (e["name"] == "Ghoul") e["area"] = "Players";   // the list can say the tab itself
    write(work / "list/areas.json", grouped.dump());
    const auto areas = read_library(work / "list/areas.json");
    CHECK(arrange(areas, "", Order::Newest, "Players").size() == 1 && find(areas, "").entry->name == "New Beast");
    CHECK(find(list, "Demons/New Beast/Sword").model->glb == "c.glb");
    CHECK(find(list, "Creatures/Demons/Old Beast").model->piece == "00-Body");
    CHECK(!find(list, "Demons/Nobody").model);
    CHECK(thousands(120000) == "120,000" && thousands(12) == "12" && shortened(57680) == "58k" && shortened(1500) == "1.5k" && ago(0, 7200) == "2 h");
    write(work / "list/broken.json", "{\"format\": \"uz.catalog/1\", ");
    write(work / "list/other.json", "{\"format\": \"something else\"}");
    CHECK(throws([&] { read_library(work / "list/broken.json"); }));
    CHECK(throws([&] { read_library(work / "list/other.json"); }));
    CHECK(throws([&] { read_library(work / "list/none.json"); }));
}

json step(const char* id, const char* state, const std::vector<std::string>& pictures = {}, double start = 0, double end = 0) {
    json shots = json::array();
    for (const auto& p : pictures) shots.push_back({{"name", fs::path(p).stem().string()}, {"path", p}, {"width", 40}, {"height", 20}});
    return {{"id", id}, {"name", std::string("The ") + id}, {"state", state}, {"attempt", 1}, {"start", start}, {"end", end}, {"why", state == std::string("redo") ? "a hole" : ""}, {"live", false}, {"pictures", shots}};
}

void test_steps(const fs::path& work) {
    Listed clay;                                                 // a mesh in clay, its paint not begun or not in the list
    clay.steps.resize(2);
    CHECK(!opens_on_model(clay));                                // still a drawing
    clay.glb = "clay.glb";
    CHECK(opens_on_model(clay));
    auto body = listed("00-Body", "a.glb", 900, 0), green = listed("00-Body@Abyss", "g.glb", 900, 0), sword = listed("01-Sword", "", 0, 0);
    body["process"] = green["process"] = {step("concept", "done", {"front.png", "back.png"}, 100, 9100), step("source", "redo", {}, 9200), step("paint", "waiting")};
    green["variant"] = "Abyss";
    sword["process"] = {step("concept", "done"), step("source", "next")};
    body["lods"] = {"one.glb", "two.glb"};
    write(work / "list/steps.json", index_of({entry("Creatures/Demons/Beast", "Beast", 10, {body, green, sword}), entry("Creatures/Demons/Old", "Old", 5, {listed("00-Body", "o.glb", 9, 0)})}));
    const auto list = read_library(work / "list/steps.json");
    const auto& m = list.entries[0].models[0];
    CHECK(m.steps.size() == 3 && m.lods.size() == 2 && m.lods[1] == "two.glb");
    CHECK(m.steps[0].done() && m.steps[0].pictures.size() == 2 && m.steps[0].pictures[1].name == "back" && m.steps[0].pictures[1].width == 40 && about(static_cast<float>(m.steps[0].end), 9100));
    CHECK(current_step(m) == 1 && m.steps[1].why == "a hole");
    const auto all = progress(list.entries[0]);   // the variant shares the steps of its piece: they count once
    CHECK(all.done == 2 && all.total == 5 && all.now && all.now->id == "source");
    CHECK(progress(list.entries[1]).total == 0 && !progress(list.entries[1]).now && current_step(list.entries[1].models[0]) == -1);
    auto made = list.entries[0];
    CHECK(!finished(made) && !finished(list.entries[1]));   // without steps nothing says that it is finished
    for (auto& s : made.models[0].steps) s.state = "done";
    CHECK(current_step(made.models[0]) == 2 && !finished(made));   // its sword is not
    for (auto& s : made.models[2].steps) s.state = "done";
    CHECK(finished(made));
    auto extra = made.models[0].steps[2];
    extra.id = "cloth";
    extra.state = "working";
    made.models[0].steps.push_back(extra);
    CHECK(!finished(made));
    extra.id = "final";
    extra.state = "done";
    made.models[0].steps.push_back(extra);
    CHECK(finished(made) && progress(made).now && progress(made).now->id == "cloth");   // it is delivered, and a new cloth for it is at work
    made.models[0].steps[1].state = "redo";
    CHECK(!finished(made));
    CHECK(std::string(state_title("redo")) == "being redone" && lasted(20) == "under 1 min" && lasted(9000) == "2 h 30 min" && lasted(7200) == "2 h" && lasted(300) == "5 min");
}

// ---- pictures and models

void test_picture(const fs::path& work) {
    Picture wide_one{40, 20, {}};
    for (int y = 0; y < 20; ++y) for (int x = 0; x < 40; ++x) wide_one.rgba.insert(wide_one.rgba.end(), {static_cast<std::uint8_t>(x < 10 || x >= 30 ? 255 : 0), 100, 7, 255});
    write_png(work / "wide.png", wide_one);
    const auto same = read_picture(work / "wide.png");
    CHECK(same.width == 40 && same.height == 20 && same.rgba == wide_one.rgba);
    const auto small_one = read_picture(work / "wide.png", 8);   // the centre square: the red sides are cut off
    CHECK(small_one.width == 8 && small_one.height == 8 && at(small_one, 1, 4).r < 40 && at(small_one, 4, 4).g == 100);
    const auto whole = read_picture(work / "wide.png", 10, Cut::Whole);   // nothing cut off, and never enlarged
    CHECK(whole.width == 10 && whole.height == 5 && at(whole, 0, 2).r > 200 && at(whole, 9, 2).r > 200 && at(whole, 5, 2).r < 40);
    CHECK(read_picture(work / "wide.png", 100, Cut::Whole).width == 40);
    write(work / "not.png", "text");
    CHECK(throws([&] { read_picture(work / "not.png"); }));
}

void test_model(const fs::path& work) {
    const auto m = load_glb(work / "red.glb");
    CHECK(m.triangles() == 12 && m.bones() == 2 && m.clips.size() == 2 && m.images.size() == 1);
    CHECK(m.clips[0].name == "Attack" && m.clips[m.start_clip()].name == "idle" && about(m.clips[0].duration, 2));
    CHECK(about(m.box.lo.y, 0) && about(m.box.hi.y, 2) && about(m.box.hi.x, .5f));
    CHECK(m.points() == 8 && m.vertices.size() == 24);
    for (const auto& v : m.vertices) {   // made here, the file has none: along U, and the sign says where V goes up
        const float n[] = {v.normal.x, v.normal.y, v.normal.z}, t[] = {v.tangent.x, v.tangent.y, v.tangent.z};
        const int axis = std::abs(n[0]) > .5f ? 0 : std::abs(n[1]) > .5f ? 1 : 2;
        CHECK(about(t[(axis + 1) % 3], 1) && about(v.tangent.w, -n[axis]));
    }
    CHECK(load_glb(work / "red.glb", {}, false).images[0].picture.rgba.empty());   // the maps are not even decoded
    auto level = load_glb(work / "level.glb", {}, false);
    CHECK(level.triangles() == 8);
    const auto mesh = fit_level(std::move(level), m);
    CHECK(mesh.triangles() == 8 && mesh.skins[0].joints == (std::vector<int>{m.skins[0].joints[1], m.skins[0].joints[0]}) && m.materials[mesh.draws[0].material].name == "preview_Body");
    CHECK(throws([&] { fit_level(load_glb(work / "lost.glb", {}, false), m); }));
    const auto moved = pose_box(m, m.start_clip(), .5f);   // the upper half leans to one side, the feet stay
    CHECK(about(moved.lo.x, -.5f) && about(moved.hi.x, 1) && about(moved.hi.y, 2));
    const auto turned = pose_box(m, 0, 2);   // tip turned by 90 degrees about Z: its corners reach from 1.5 to .5 m high
    CHECK(about(turned.hi.y, 1.5f) && about(turned.lo.x, -1));
    const auto swapped = pose_box(m, -1, 0, DirectX::XMMatrixRotationZ(DirectX::XM_PIDIV2));
    CHECK(about(swapped.hi.x - swapped.lo.x, 2) && about(swapped.hi.y - swapped.lo.y, 1));
    const auto scene = load_glb(work / "scene.glb");
    CHECK(scene.objects.size() == 2 && about(scene.objects[0].box.lo.x, -2.5f) && about(scene.objects[1].box.hi.x, 3) && about(scene.objects[1].box.hi.y, 4) && about(scene.box.lo.x, -2.5f));
    CHECK(scene.objects[1].name == "Bell" && scene.objects[1].triangles == 12 && scene.triangles() == 24);
    const auto front = [&](float x, float y, int only = -1) { return hit(scene, DirectX::XMVectorSet(x, y, 9, 1), DirectX::XMVectorSet(0, 0, -1, 0), only); };
    CHECK(front(-2, 1) == 0 && front(2, 3.5f) == 1 && front(0, 1) == -1 && front(-2, 3) == -1 && front(-2, 1, 1) == -1);
    const auto along = [&](float way) { return hit(scene, DirectX::XMVectorSet(-9 * way, 1, 0, 1), DirectX::XMVectorSet(way, 0, 0, 0)); };
    CHECK(along(1) == 0 && along(-1) == 1);   // both in the way: the nearer one
    const auto rooms = load_glb(work / "rooms.glb");   // a mesh in many places: one draw, and the room above it is what is chosen
    CHECK(rooms.objects.size() == 2 && rooms.objects[0].name == "Hall" && rooms.objects[0].triangles == 36 && rooms.triangles() == 48 && rooms.draws.size() == 2 && rooms.palette_size == 4);
    CHECK(about(rooms.objects[0].box.lo.x, -12.5f) && about(rooms.objects[0].box.hi.x, -7.5f) && about(rooms.objects[0].box.hi.y, 4) && about(rooms.objects[1].box.hi.y, 2));
    const auto into = [&](float x, float y, int only = -1) { return hit(rooms, DirectX::XMVectorSet(x, y, 9, 1), DirectX::XMVectorSet(0, 0, -1, 0), only); };
    CHECK(into(-12, 1) == 0 && into(-8, 3.5f) == 0 && into(-12, 3) == -1 && into(-11, 1) == -1 && into(0, 1) == 1 && into(0, 1, 0) == -1);
    auto bell = load_glb(work / "red.glb");   // a file of its own, with bones and clips, in the place the scene has for it: twice as large, 2 m to the right
    stand_in(bell, stands_of(scene), 1);
    CHECK(about(bell.objects[1].box.lo.x, 1) && about(bell.objects[1].box.hi.x, 3) && about(bell.objects[1].box.hi.y, 4) && about(bell.box.lo.x, -2.5f) && bell.clips.empty());
    CHECK(bell.objects.size() == 2 && bell.objects[0].name == "Altar" && bell.objects[1].name == "Bell" && bell.objects[1].triangles == 12 && bell.draws[0].object == 1 && about(pose_box(bell, -1, 0, DirectX::XMMatrixIdentity(), 1).hi.x, 3));
    int polls = 0;
    CHECK(load_glb(work / "red.glb", [&] { return ++polls > 1; }).draws.empty());   // a load that is no longer wanted
    std::ifstream in(work / "red.glb", std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(in)), {});
    write(work / "cut.glb", all.substr(0, all.size() / 2));
    CHECK(throws([&] { load_glb(work / "cut.glb"); }));
    CHECK(throws([&] { load_glb(work / "none.glb"); }));
}

void test_studio(const fs::path& work) {
    Renderer r;
    r.open(load_glb(work / "red.glb"), true);
    CHECK(r.maps() == MapColor);
    View v;
    v.camera.frame(r.model()->box, Side::Front);
    const auto draw = [&] { r.draw(v, 200, 150); return r.read_back(r.drawn()); };
    const auto red = draw();
    CHECK(apart(at(red, 2, 2), kBack) == 0);
    CHECK(at(red, 100, 75).r > 100 && at(red, 100, 75).g < 60);
    CHECK(draw().rgba == red.rgba);   // the same view gives the same picture
    v.maps = MapAll & ~MapColor;
    CHECK(std::abs(at(draw(), 100, 75).r - at(draw(), 100, 75).g) < 3);   // the colour map is off: grey
    v.maps = MapAll;
    v.mode = Mode::Clay;
    CHECK(std::abs(at(draw(), 100, 75).r - at(draw(), 100, 75).g) < 3);
    v.mode = Mode::Wire;
    CHECK(draw().rgba != red.rgba);
    v.mode = Mode::Uv;
    CHECK(apart(at(draw(), 100, 60), kBack) > 20 && apart(at(draw(), 5, 75), kBack) == 0);
    v.mode = Mode::Textured;
    v.clip = r.model()->start_clip();
    v.time = 1;
    CHECK(apart(at(draw(), 140, 40), kBack) > 20 && apart(at(red, 140, 40), kBack) == 0);   // the upper half moved to the right
    v.camera.yaw = 1;
    v.camera.fit(*r.model(), v.clip, v.time);
    const auto close = draw();
    int top = 0;
    for (int x = 0; x < 200; ++x) for (int y = 0; y < 8; ++y) top += apart(at(close, x, y), kBack) > 20;
    CHECK(top > 0 && apart(at(close, 1, 1), kBack) == 0);
    v.backdrop = true;
    CHECK(apart(at(draw(), 1, 1), kBack) > 200);
    v.backdrop = false;
    v.camera.frame(r.model()->box, Side::Front);
    const auto whole = draw();
    r.show_level(load_glb(work / "level.glb", {}, false));   // the same front from fewer triangles: bones, clip and colour are those of the model
    CHECK(r.model()->triangles() == 8 && r.model()->clips.size() == 2 && r.maps() == MapColor);
    const auto fewer = draw();
    for (const auto& [x, y] : {std::pair{140, 40}, {115, 75}, {90, 120}}) CHECK(apart(at(whole, x, y), at(fewer, x, y)) < 6 && at(fewer, x, y).r > 100);
    v.mode = Mode::Uv;
    CHECK(apart(at(draw(), 100, 60), kBack) > 20);
    v.mode = Mode::Textured;
    CHECK(throws([&] { r.show_level(load_glb(work / "lost.glb", {}, false)); }) && r.model()->triangles() == 8);
    r.show_whole();
    CHECK(r.model()->triangles() == 12 && draw().rgba == whole.rgba);
    // drawn smaller and enlarged by FSR: the same size, the same picture but for its edges, and the full one is not touched by it
    v.clip = -1;
    const auto still = draw();
    for (const float scale : {1 / 1.5f, .5f}) {
        r.draw(v, 200, 150, scale);
        const auto large = r.read_back(r.drawn());
        CHECK(large.width == 200 && large.height == 150);
        int off = 0;
        for (int y = 0; y < 150; ++y) for (int x = 0; x < 200; ++x) off += apart(at(large, x, y), at(still, x, y)) > 40;
        CHECK(off < 600 && large.rgba != still.rgba);
        for (const auto& [x, y] : {std::pair{0, 0}, {199, 149}, {100, 75}}) CHECK(apart(at(large, x, y), at(still, x, y)) < 6);
    }
    CHECK(draw().rgba == still.rgba);
    r.open(load_glb(work / "rooms.glb"), true);   // each of the places is drawn
    View whole_rooms;
    whole_rooms.camera.frame(r.model()->box, Side::Front);
    r.draw(whole_rooms, 400, 100);
    const auto places = r.read_back(r.drawn());
    for (const float x : {-12.f, -10.f, -8.f, 0.f}) {
        const auto p = whole_rooms.camera.place({x, 1, .5f}, 4);
        CHECK(at(places, static_cast<int>(p.x * 400), static_cast<int>(p.y * 100)).r > 80);
    }
    const auto between = whole_rooms.camera.place({-4, 1, 0}, 4);
    CHECK(apart(at(places, static_cast<int>(between.x * 400), static_cast<int>(between.y * 100)), kBack) < 12);
    r.open(load_glb(work / "red.glb"), true);
    v.clip = r.model()->start_clip();
    for (int i = 0; i < 200 && r.frame_ms() == 0; ++i) { draw(); Sleep(1); }   // the first picture of a mesh is not counted
    CHECK(r.frame_ms() > 0 && r.frame_ms() < 1000);
    const auto before = r.video_memory();
    for (int i = 0; i < 25; ++i) {
        r.open(load_glb(work / (i % 2 ? "red.glb" : "blue.glb")), true);
        draw();
    }
    CHECK(r.video_memory() <= before + (8u << 20));
    r.close();
    CHECK(!r.model());
    CHECK(apart(at(draw(), 100, 75), kBack) == 0);
}

// Out of doors: a camera with an eye, a picture that gets better until it is done, shadows where the sun does not reach; and the studio as it was, once it is left.
void test_render(const fs::path& work) {
    Renderer r;
    r.open(load_glb(work / "red.glb"), true);
    View v;
    v.camera.frame(r.model()->box, Side::Quarter);
    v.sun_from = v.camera.yaw;
    constexpr int w = 400, h = 300;
    constexpr float aspect = 4.f / 3;
    const auto draw = [&] {
        int pictures = 0;
        do { r.draw(v, w, h); } while (r.unfinished() && ++pictures < 100);
        CHECK(!r.unfinished());
        return r.read_back(r.drawn());
    };
    r.stand(v);
    CHECK(!v.camera.perspective);
    const auto studio = draw();
    const auto lean = r.video_memory();
    const auto flat = v.camera;
    v.mode = Mode::Render;
    r.stand(v);
    CHECK(v.camera.perspective && v.camera.away(aspect) > 2.2f);
    for (const DirectX::XMFLOAT3 p : {DirectX::XMFLOAT3{0, 1, 0}, {.5f, 2, .5f}, {-.5f, 0, -.5f}, {1.5f, .3f, -2}}) {   // the way through the place where a point is seen goes through the point
        const auto seen = v.camera.place(p, aspect);
        DirectX::XMVECTOR from, way;
        v.camera.ray(seen.x, seen.y, aspect, from, way);
        const auto to = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&p), from);
        CHECK(DirectX::XMVectorGetX(DirectX::XMVector3Dot(to, way)) > 1 && DirectX::XMVectorGetX(DirectX::XMVector3Length(DirectX::XMVector3Cross(to, way))) < 1e-3f);
    }
    const auto middle = v.camera.place(v.camera.target, aspect), high = v.camera.place({0, 1.5f, 0}, aspect), level = flat.place({0, 1.5f, 0}, aspect);
    CHECK(about(middle.x, .5f) && about(middle.y, .5f) && about((.5f - high.y) * 1.2f, .5f - level.y, .02f));   // as large as in the studio, but for the room around it

    r.draw(v, w, h);
    CHECK(r.unfinished());
    const auto day = draw();
    CHECK(draw().rgba == day.rgba && !r.unfinished());
    const auto seen = [&](const Picture& p, float x, float y, float z) { const auto q = v.camera.place({x, y, z}, aspect); return at(p, static_cast<int>(q.x * w), static_cast<int>(q.y * h)); };
    const auto light = [](Pixel p) { return p.r + p.g + p.b; };
    CHECK(seen(day, 0, 1, .5f).r > 80 && seen(day, 0, 1, .5f).b < 80 && apart(at(day, 2, 2), kBack) > 150);
    const auto ground = [&](const Picture& p, float turned) {   // a metre from the middle, away from where the sun stands with -70 degrees or from the other side
        const float way = v.sun_from + (110 + turned) * DirectX::XM_PI / 180;
        return light(seen(p, std::sin(way), 0, std::cos(way)));
    };
    CHECK(ground(day, 0) * 10 < ground(day, 180) * 7);
    v.sun += 180;
    const auto turned = draw();
    CHECK(ground(turned, 180) * 10 < ground(turned, 0) * 7);
    v.weather = Weather::Overcast;   // no sun, no shadow with an edge; but darker beside the body than far from it
    const auto grey = draw();
    CHECK(std::abs(ground(grey, 0) - ground(grey, 180)) * 10 < ground(grey, 0) * 2);
    v.weather = Weather::Evening;
    const auto evening = draw();
    CHECK(at(evening, 200, 290).r * 10 > at(evening, 200, 290).b * 15);
    v.weather = Weather::Sun;
    v.sun -= 180;
    CHECK(draw().rgba == day.rgba);   // nothing of the one before is left
    r.draw(v, w, h, .5f);   // what moves is drawn small
    CHECK(r.read_back(r.drawn()).width == w && draw().rgba == day.rgba);
    v.clip = r.model()->start_clip();
    v.time = 1;
    r.draw(v, w, h);
    CHECK(r.unfinished() && apart(seen(draw(), 1.2f, 1.6f, 0), seen(day, 1.2f, 1.6f, 0)) > 60);   // the upper half moved to the right
    v.clip = -1;
    v.time = 0;
    for (int i = 0; i < 8; ++i) {   // the studio: the same pixels as before. The memory is given back; the driver may keep it for the next time, so what counts is that it does not grow
        v.mode = Mode::Render;
        r.stand(v);
        r.draw(v, 1600, 1000);
        CHECK(r.video_memory() < lean + (250u << 20));
        v.mode = Mode::Textured;
        r.stand(v);
        CHECK(draw().rgba == studio.rgba && !r.unfinished());
    }

    r.open(load_glb(work / "scene.glb"), true);   // one of two alone: the ground lies below it, and the other throws no shadow
    v = {};
    v.mode = Mode::Render;
    v.camera.fit(*r.model(), -1, 0);
    r.stand(v);
    CHECK(v.camera.perspective && v.camera.least == 0);
    const auto both = draw();
    v.only = 0;
    v.camera.fit(*r.model(), -1, 0, 0);
    v.camera.zoom = 50;
    r.stand(v);
    CHECK(v.camera.away(aspect) > 2.2f);   // however near: the eye stays outside
    v.camera.zoom = 1;
    CHECK(draw().rgba != both.rgba && seen(draw(), -2, 1, .5f).r > 80);
    r.close();
    draw();
}

// ---- helpers

void test_background(const fs::path& work) {
    CHECK(FolderWatch::matters(L"Demons\\Lasher\\preview.png") && FolderWatch::matters(L"a/T_Body_BaseColor.png") && FolderWatch::matters(L"x\\Low.BLEND"));
    CHECK(FolderWatch::matters(L"Beast\\Concept\\Beast-01-Front.PNG") && FolderWatch::matters(L"Beast/Stages/01-source/a2/review/front.png") && FolderWatch::matters(L"Beast\\Final\\final-manifest.json") && FolderWatch::matters(L"Beast\\Screenshots\\01-roar.png"));
    CHECK(FolderWatch::matters(L"Cave\\Project\\arena\\kit\\SM_Rock_0.npz") && FolderWatch::matters(L"Cave\\catalog.json") && FolderWatch::matters(L"Cave\\Project\\dungeon.json"));
    CHECK(FolderWatch::matters(L"Cave\\Project\\kit\\SM_Prop_Bell.npz") && !FolderWatch::matters(L"Cave\\Temp\\other.npz"));
    CHECK(FolderWatch::matters(L"Farm\\Props\\Well\\Project\\high.npz") && FolderWatch::matters(L"Farm/Props/Well/Project/packed.npz") && FolderWatch::matters(L"Farm\\Props\\Well\\Project\\maps\\bake.json"));   // the steps of a piece of a map
    CHECK(FolderWatch::matters(L"Farm\\Props\\Well\\Project\\look-high.jpg") && FolderWatch::matters(L"Farm\\Project\\local\\looks\\01-high.jpg") && !FolderWatch::matters(L"Farm\\Project\\local\\look-low.jpg"));
    CHECK(FolderWatch::matters(L"Beast\\Docs\\sketch\\sketch.npz") && FolderWatch::matters(L"Beast/Docs/sketch/sketch.glb") && !FolderWatch::matters(L"Farm\\Props\\Well\\Project\\mid.npz"));
    CHECK(!FolderWatch::matters(L"a\\render_0012.png") && !FolderWatch::matters(L"a\\notes.md") && !FolderWatch::matters(L"a\\low.blend1"));
    const auto folder = work / "watched/deep";
    fs::create_directories(folder);
    FolderWatch watch(work / "watched");
    CHECK(WaitForSingleObject(watch.handle(), 0) == WAIT_TIMEOUT);
    const auto told = [&](const char* name) {
        write(folder / name, "x");
        bool found = false;
        while (WaitForSingleObject(watch.handle(), 500) == WAIT_OBJECT_0) found |= watch.changed();
        return found;
    };
    CHECK(told("preview.png") && told("biomes.json"));
    CHECK(!told("notes.txt"));
    // every tab is kept up to date alike: whatever folder an entry of the list lies in is watched, those of the players as those of the creatures
    CHECK(FolderWatch::matters(L"races.json") && FolderWatch::matters(L"Humans\\Male\\Docs\\model.json") && FolderWatch::matters(L"Humans\\Male\\Temp\\live\\next.glb") && FolderWatch::matters(L"Attacks\\Sparks\\sparks.uzvc"));
    {
        const auto root = work / "all-watched";
        fs::remove_all(root);
        const std::vector<std::string> ids{"Creatures/Demons/Beast", "Races/Humans", "Environments/Cave", "VFX/Attacks/Sparks", "Vehicles/Cart"};
        std::vector<json> entries;
        for (const auto& id : ids) {
            fs::create_directories(root / id);
            entries.push_back(entry(id, id.substr(id.rfind('/') + 1), 10, {listed("", "", 0, 0)}));
        }
        entries.push_back(entry("Gone/Nobody", "Nobody", 10, {listed("", "", 0, 0)}));   // a folder that is not there does no harm
        write(root / "Pipeline/panel/cache/catalog.json", index_of(entries));
        App app(root, nullptr, 1);
        app.read_index();
        app.watch_folders();
        CHECK(!app.watches("Gone") && !app.folder_changed());
        for (const auto& id : ids) {
            CHECK(app.watches(id.substr(0, id.find('/'))));
            write(root / id / "model.json", "{}");
            bool found = false;
            for (int i = 0; i < 100 && !found; ++i) { found = app.folder_changed(); if (!found) Sleep(10); }
            if (!found) std::printf("a change in %s was not noticed\n", id.c_str());
            CHECK(found);
            Sleep(50);
            app.folder_changed();
        }
    }
    Child child;
#ifdef _WIN32
    CHECK(child.start(L"cmd /c echo said & exit 3", work, work / "child.log"));
#else
    CHECK(child.start(L"sh -c \"echo said; exit 3\"", work, work / "child.log"));
#endif
    CHECK(!child.start(L"cmd /c exit 0", work, work / "child.log"));   // one at a time
    WaitForSingleObject(child.handle(), 20000);
    const auto code = child.finished();
    CHECK(code && *code == 3 && !child.running());
    std::string line;
    std::getline(std::ifstream(work / "child.log"), line);
    CHECK(line.starts_with("said"));
    CHECK(!child.start(L"no-such-program-anywhere.exe", work, work / "child.log"));

    // what was read beside the drawing takes its place in the order it was asked for, and only as much of it at once as there is time for
    const HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    {
        Worker worker(wake);
        std::string order;
        std::atomic<int> read{0};
        for (int i = 0; i < 5; ++i) worker.post([&order, &read, i]() -> Worker::Apply { ++read; return [&order, i] { order += static_cast<char>('0' + i); Sleep(6); }; });
        worker.post([&read]() -> Worker::Apply { ++read; return {}; });   // nothing comes of it
        while (read < 6) Sleep(1);
        Sleep(20);
        ResetEvent(wake);
        CHECK(worker.run_finished(4) && order == "0" && worker.busy() && WaitForSingleObject(wake, 0) == WAIT_OBJECT_0);   // it asks to be called again
        CHECK(worker.run_finished(0) && order == "01" && WaitForSingleObject(wake, 0) == WAIT_OBJECT_0);   // one at least, or it would never end
        CHECK(worker.run_finished() && order == "01234" && !worker.busy() && !worker.run_finished());
    }
    CloseHandle(wake);
}

void test_stand(const fs::path& work) {   // the window opens again where it stood
    const auto file = work / "stand.json";
    const auto keep = [&](const Stand& s) {
        std::ofstream(file) << json{{"window", {{"frame", {s.frame.left, s.frame.top, s.frame.right, s.frame.bottom}}, {"maximised", s.maximised}}}}.dump();
    };
    fs::remove(file);
    CHECK(!kept_stand(file));
    std::ofstream(file) << R"({"list": true})";
    CHECK(!kept_stand(file));
#ifdef _WIN32
    const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 40, 50, 1000, 600, nullptr, nullptr, nullptr, nullptr);   // never shown
    const auto stood = stand_of(window);
    CHECK(EqualRect(&stood.frame, std::array{RECT{40, 50, 1040, 650}}.data()) && !stood.maximised);
    keep(stood);
    CHECK(kept_stand(file) == stood);
    keep({stood.frame, true});
    CHECK(kept_stand(file) == (Stand{stood.frame, true}));
    WINDOWPLACEMENT before{sizeof before};   // while it covers the whole screen: what it was before that
    GetWindowPlacement(window, &before);
    before.showCmd = SW_SHOWMAXIMIZED;
    SetWindowPos(window, nullptr, 0, 0, 1200, 700, SWP_NOZORDER | SWP_NOACTIVATE);
    const auto framed = stand_of(window, &before);
    CHECK(framed.maximised && framed.frame.right - framed.frame.left == 1000);
    DestroyWindow(window);
#else
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");   // a screen of 1024 x 768 that nobody sees
    CHECK(SDL_Init(SDL_INIT_VIDEO));
    const HWND window = SDL_CreateWindow("", 900, 600, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    SDL_SetWindowPosition(window, 40, 50);
    const auto stood = stand_of(window);
    CHECK(stood == (Stand{{40, 50, 940, 650}, false}));
    keep(stood);
    CHECK(kept_stand(file) == stood);
    keep({stood.frame, true});
    CHECK(kept_stand(file) == (Stand{stood.frame, true}));
    SDL_SetWindowFullscreen(window, true);
    SDL_SyncWindow(window);
    CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) && stand_of(window, {stood.frame, true}) == (Stand{stood.frame, true}));
    SDL_DestroyWindow(window);
#endif
    keep({{90000, 90000, 91000, 90600}, false});   // a screen that is not there any more
    CHECK(!kept_stand(file));
    keep({{40, 50, 40, 50}, false});
    CHECK(!kept_stand(file));
#ifndef _WIN32
    SDL_Quit();
#endif
}

void test_pace() {   // near 60 on every screen, and never more
    for (const auto& [hertz, screens, fps] : {std::tuple{60, 1, 60.}, {59, 1, 59.}, {119, 2, 59.5}, {120, 2, 60.}, {165, 3, 55.}, {240, 4, 60.}, {75, 1, 60.}, {144, 1, 60.}, {360, 1, 60.}, {0, 1, 60.}}) {
        const auto p = pace_of(hertz);
        CHECK(p.screens == screens && std::abs(1 / p.seconds - fps) < .01 && p.even == (hertz != 0 && hertz != 75 && hertz != 144 && hertz != 360));
    }
}

// ---- the program, with a hand on a mouse that does not exist

constexpr int kRow = 37;   // how high a row of controls is, and the name over the side bar

// Every place below is counted as if the side bar (300 wide), the middle and the details (340) lay side by side without a gap, the name over the side bar left out:
// with the blocks at their usual width that is where they are. raw_...: in the window as it is.
struct Hand {
    App& app;
    int width, height;
    gpu::Ref<gpu::Texture> screen;
    gpu::Ref<gpu::View> target;
    explicit Hand(App& a, int w = 1616, int h = 869) : app(a), width(w), height(h) {
        screen = app.renderer().device()->texture({.width = static_cast<std::uint32_t>(width + 66), .height = static_cast<std::uint32_t>(height + 31), .usage = gpu::Usage::RenderTarget});
        target = app.renderer().device()->view(screen, gpu::Usage::RenderTarget);
    }
    ImVec2 place(float x, float y) const {
        if (x < 300) return {x + 51, y + kRow};
        return x < width - 340 ? ImVec2{x + 56, y >= height - kRow ? y + 5 : y} : ImVec2{x + 61, y};
    }
    void frame(float seconds = 0) { app.draw_frame(target, width + 66, height + 31, seconds); }
    void settle() {
        for (int calm = 0, i = 0; calm < 3 && i < 50; ++i) {   // a helper may bring a picture of the list just now
            for (int wait = 0; !app.settled() && wait < 10000; ++wait) { Sleep(1); app.poll(); }
            app.poll();
            frame();
            calm = app.settled() ? calm + 1 : 0;
        }
        CHECK(app.settled());
    }
    void raw_move(float x, float y) { ImGui::GetIO().AddMousePosEvent(x, y); frame(); frame(); }
    void move(float x, float y) { const auto p = place(x, y); raw_move(p.x, p.y); }
    Picture read() {
        const auto all = raw_read();
        Picture out;
        out.width = width;
        out.height = height;
        out.rgba.resize(std::size_t{4} * width * height);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto p = place(static_cast<float>(x), static_cast<float>(y));
                const int from = std::min(static_cast<int>(p.y), all.height - 1);
                std::memcpy(&out.rgba[(std::size_t(y) * width + x) * 4], &all.rgba[(std::size_t(from) * all.width + static_cast<int>(p.x)) * 4], 4);
            }
        return out;
    }
    Picture raw_read() { return app.renderer().read_back(screen); }
    void raw_click(float x, float y) { raw_move(x, y); button(0, true); button(0, false); frame(); }
    void activity(int which) { raw_click(28, which < 5 ? 23.f + 40 * which : 237.f); settle(); }   // 5: what is being made
    std::string tab(int which) { activity(which); return app.area(); }
    void button(int which, bool down) { ImGui::GetIO().AddMouseButtonEvent(which, down); frame(); }
    void click(float x, float y) { move(x, y); button(0, true); button(0, false); frame(); }
    void drag(int which, float x, float y, float to_x, float to_y) { move(x, y); button(which, true); move(to_x, to_y); button(which, false); }
    void wheel(float turns) { ImGui::GetIO().AddMouseWheelEvent(0, turns); frame(); }
    void key(ImGuiKey k) { ImGui::GetIO().AddKeyEvent(k, true); frame(); ImGui::GetIO().AddKeyEvent(k, false); frame(); }
};

void test_program(const fs::path& work) {
    const auto root = work / "project";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    for (const auto& [from, to] : {std::pair{"red", "one"}, {"blue", "two"}}) fs::copy_file(work / (std::string(from) + ".glb"), cache / "glb" / (std::string(to) + ".glb"), fs::copy_options::overwrite_existing);
    write_glb(cache / "glb/three.glb", {20, 200, 20});
    Picture paint{8, 8, std::vector<std::uint8_t>(256, 200)};
    write_png(root / "paint.png", paint);
    fs::create_directories(root / "Environments/Cave");
    write_png(root / "Environments/Cave/preview.png", paint);
    const std::string glb = "Pipeline/panel/cache/glb/";
    auto cave = listed("", "", 0, 0);
    cave["picture"] = "Environments/Cave/preview.png";
    cave["textures"] = json::array();
    const auto list = [&](const std::string& first) {
        return index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", glb + first, 12, 2)}), entry("Creatures/Demons/Second", "Second", 40, {listed("00-Body", glb + "two.glb", 12, 2)}),
                         entry("Creatures/Demons/Third", "Third", 30, {listed("00-Body", "", 0, 0)}), entry("Environments/Cave", "Cave", 20, {cave}, true)});
    };
    write(cache / "catalog.json", list("one.glb"));

    App app(root, nullptr, 1);
    write(cache / "catalog-work.json", index_of({entry("Creatures/Demons/InWork", "InWork", 10, {listed("00-Body", glb + "two.glb", 12, 2)})}));
    App::index_file = "Pipeline/panel/cache/catalog-work.json";   // --list: another list for a run, and the one of the cache when it is not said
    app.read_index();
    app.open("Creatures/Demons/InWork");
    CHECK(app.open_id() == "Creatures/Demons/InWork/00-Body");
    App::index_file.clear();
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    auto& view = app.view();
    const auto* model = app.renderer().model();
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body" && app.status().empty());
    if (!model) throw std::runtime_error("the first model did not open: " + app.status());
    CHECK(model->clips[view.clip].name == "idle");
    const auto seen = [&](float x, float y) { return at(hand.read(), static_cast<int>(x), static_cast<int>(y)); };
    CHECK(seen(788, 434).r > 100 && seen(788, 434).b < 60);

    // the model: drag turns, right drag moves, wheel zooms, the buttons above it
    const auto camera = view.camera;
    hand.drag(0, 788, 434, 888, 454);
    CHECK(!about(view.camera.yaw, camera.yaw) && !about(view.camera.pitch, camera.pitch) && about(view.camera.zoom, camera.zoom));
    const auto target = view.camera.target;
    hand.drag(1, 788, 434, 848, 434);
    CHECK(!about(view.camera.target.x, target.x) && about(view.camera.target.y, target.y));
    hand.move(788, 434);
    hand.wheel(2);
    CHECK(view.camera.zoom > 1.1f);
    hand.click(357, 19);
    CHECK(view.mode == Mode::Clay);
    hand.click(423, 19);
    CHECK(view.mode == Mode::Uv);
    hand.move(788, 434);
    hand.wheel(3);
    CHECK(view.uv_zoom > 1.2f);
    hand.click(456, 19);   // out of doors: a sky behind it, another weather, the sun from elsewhere
    CHECK(view.mode == Mode::Render && app.mode() == Mode::Render && seen(788, 434).r > 80 && seen(788, 434).b * 3 < seen(788, 434).r && apart(seen(320, 60), kBack) > 150);
    hand.click(709, 19);
    CHECK(view.weather == Weather::Evening && seen(320, 60).r > seen(320, 60).b);
    const float sun = view.sun;
    hand.click(850, 19);
    CHECK(view.sun > sun + 20);
    hand.click(489, 19);   // under soft lamps
    CHECK(view.mode == Mode::Cinematic && app.mode() == Mode::Cinematic && apart(seen(320, 60), kBack) > 0 && seen(788, 434).r > seen(788, 434).b);
    hand.click(324, 19);
    CHECK(view.mode == Mode::Textured && apart(seen(320, 60), kBack) == 0);
    hand.click(533, 19);   // front: everything in view again
    CHECK(about(view.camera.yaw, 0) && about(view.camera.zoom, 1));
    hand.click(676, 19);
    CHECK(view.skeleton);
    hand.click(711, 19);
    CHECK(view.grid);

    // the clip bar: play, the time slider, and time that passes only while it plays
    const float still = view.time;
    app.playing = false;
    hand.frame(.1f);
    CHECK(about(view.time, still));
    hand.click(540, 851);
    CHECK(app.playing);
    hand.frame(.1f);
    CHECK(about(view.time, still + .1f));
    hand.click(944, 851);
    CHECK(!app.playing && about(view.time, .5f, .06f));

    // a newer version of the open model: the camera, the clip and the moment stay
    view.camera.yaw = 1.2f;
    view.camera.zoom = 1.7f;
    view.clip = 0;
    view.time = 1.5f;
    write(cache / "catalog.json", list("three.glb"));
    app.read_index();
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body" && app.renderer().model()->clips[view.clip].name == "Attack");
    CHECK(about(view.camera.yaw, 1.2f) && about(view.camera.zoom, 1.7f) && about(view.time, 1.5f) && !app.playing);
    app.show_side(Side::Front);
    view.time = 0;
    hand.frame();
    CHECK(seen(788, 434).g > 80 && seen(788, 434).r < 80);

    // a variant of the open model: other maps, and the camera, the clip and the moment stay; back at the original too
    auto abyss = listed("00-Body@Abyss", glb + "two.glb", 12, 2);
    abyss["variant"] = abyss["name"] = "Abyss";
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", glb + "three.glb", 12, 2), abyss})}));
    app.read_index();
    view.camera.yaw = 0.2f;
    view.camera.zoom = 1.3f;
    view.clip = 0;
    view.time = 0.1f;
    hand.click(150, 175);   // the third row: the entry, the original, the variant
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body@Abyss" && app.renderer().model()->clips[view.clip].name == "Attack");
    CHECK(about(view.camera.yaw, .2f) && about(view.camera.zoom, 1.3f) && about(view.time, .1f) && seen(788, 434).b > 80 && seen(788, 434).g < 80);
    app.open("Demons/First/00-Body");
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body" && about(view.camera.zoom, 1.3f) && seen(788, 434).g > 80);
    write(cache / "catalog.json", list("three.glb"));
    app.read_index();
    app.show_side(Side::Front);
    view.time = 0;

    // a map is opened out of the set that it stands in
    app.open_texture("basecolor", 0, "no such set");
    CHECK(!app.texture_open());

    // a texture in its window; Escape closes it, and a click outside its buttons does not open anything behind it
    app.open_texture("basecolor", 0);
    hand.settle();
    CHECK(app.texture_open() && apart(seen(800, 500), {200, 200, 200}) < 6);
    hand.click(150, 132);
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body");
    hand.key(ImGuiKey_Escape);
    hand.frame();
    CHECK(!app.texture_open());

    // the list: another creature, one without a preview yet, an environment, the filter
    hand.click(150, 132);
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/Second/00-Body" && about(view.time, 0));
    hand.click(150, 195);
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/Third/00-Body" && !app.renderer().model() && !app.status().empty());
    CHECK(hand.tab(2) == "Maps" && app.open_id() == "Environments/Cave" && !app.renderer().model() && app.status().empty());
    CHECK(apart(seen(788, 434), {200, 200, 200}) < 6);

    // the tabs: each goes back to what was open in it; an empty one shows nothing, and nothing plays behind it
    CHECK(hand.tab(0) == "Creatures" && app.open_id() == "Creatures/Demons/Third/00-Body");
    app.open("Demons/First");
    hand.settle();
    app.playing = true;
    CHECK(app.animating());
    CHECK(hand.tab(1) == "Players" && !app.in_area() && !app.animating() && apart(seen(788, 300), kBack) == 0 && apart(seen(1450, 300), kBack) == 0);
    app.read_index();   // a new list does not take the owner out of the tab
    hand.settle();
    CHECK(app.area() == "Players" && app.open_id() == "Creatures/Demons/First/00-Body");
    CHECK(hand.tab(0) == "Creatures" && app.in_area() && app.renderer().model() && app.animating());
    app.playing = false;
    CHECK(hand.tab(4) == "Items" && !app.in_area() && apart(seen(788, 300), kBack) == 0);   // says in a line what will come
    {   // a set with one part made and one ordered; with a slot chosen its row stands there though another entry is open
        auto worn = json::parse(list("three.glb"));
        auto gloves = listed("Gloves", glb + "three.glb", 12, 0), boots = listed("Boots", "", 0, 0), set = listed("Moon Knight", "", 0, 0);
        set["slot"] = "set"; gloves["slot"] = "gloves"; boots["slot"] = "boots"; boots["loading"] = true; set["loading"] = true;
        auto knight = json::parse(index_of({entry("Equipment/Plate/Moon Knight", "Moon Knight", 9, {set, gloves, boots})}))["entries"][0];
        knight["area"] = "Items";
        worn["entries"].push_back(knight);
        write(cache / "catalog.json", worn.dump());
        app.read_index();
        app.show_area("Items");
        hand.settle();
        app.open("Equipment/Plate/Moon Knight");
        hand.settle();
        CHECK(app.in_area() && app.open_id() == "Equipment/Plate/Moon Knight/Moon Knight" && !app.renderer().model());
        app.list_slot("gloves");
        hand.settle();
        hand.click(150, 187);   // below sets and try on, and the combo of the slots: the set, then its only part for the hands
        hand.settle();
        CHECK(app.open_id() == "Equipment/Plate/Moon Knight/Gloves" && app.renderer().model());
        app.list_slot("");
        app.open("Equipment/Plate/Moon Knight/Boots");   // ordered: a row without a model
        hand.settle();
        CHECK(app.open_id() == "Equipment/Plate/Moon Knight/Boots" && !app.renderer().model());
        write(cache / "catalog.json", list("three.glb"));
        app.open("Demons/First");
        app.read_index();
        hand.settle();
    }
    app.open("Environments/Cave");   // what is asked for brings its tab
    hand.settle();
    CHECK(app.area() == "Maps" && hand.tab(0) == "Creatures" && app.open_id() == "Creatures/Demons/First/00-Body");
    hand.click(80, 21);
    ImGui::GetIO().AddInputCharactersUTF8("sec");
    hand.frame();
    hand.frame();
    CHECK(app.filter() == "sec");
    hand.click(150, 69);
    hand.settle();
    CHECK(app.open_id() == "Creatures/Demons/Second/00-Body" && app.renderer().model());

    // a damaged file is said, and the next model still opens
    write(cache / "glb/two.glb", "damaged");
    app.open("Demons/Second");
    hand.settle();
    CHECK(!app.renderer().model() && !app.status().empty());
    app.open("Demons/First");
    hand.settle();
    CHECK(app.renderer().model() && app.status().empty());
    CHECK(throws([&] { app.open("Demons/Nobody"); }));
}

// A live assembly: the camera goes to the part that is being adjusted, waits for the hand of the owner, and stands still when only the file is new.
void test_pointed(const fs::path& work) {   // a session shows the owner something in their open window
    const auto file = work / "show.json", glb = work / "red.glb";
    fs::remove(file);
    CHECK(!read_pointed(file, 100));
    json told{{"format", "uz.show/1"}, {"id", 7}, {"model", glb.string()}, {"mode", "clay"}, {"words", "The hand"}, {"note", "new"}, {"eye", {30, 10, 4, .1, .2, 0}}, {"until", 200}};
    std::ofstream(file) << told.dump();
    const auto shown = read_pointed(file, 100);
    CHECK(shown && shown->id == 7 && shown->words == "The hand" && shown->eye.size() == 6 && shown->time < 0);
    CHECK(!read_pointed(file, 201));   // its time is over
    told["eye"] = {1, 2};
    std::ofstream(file) << told.dump();
    CHECK(!read_pointed(file, 100));
    App app(work, nullptr, 1);
    Hand hand(app);
    app.take_pointed(shown);
    CHECK(!app.pointed_at());   // its model is being read
    hand.settle();
    app.take_pointed(shown);
    CHECK(app.pointed_at() && app.view().mode == Mode::Clay);
    for (int i = 0; i < 40; ++i) hand.frame(.05f);
    const auto& c = app.view().camera;
    CHECK(std::abs(c.yaw - 30 * 3.14159265f / 180) < 1e-3f && std::abs(c.pitch - 10 * 3.14159265f / 180) < 1e-3f);
    app.view().camera.yaw = 0;   // the owner turns it: the same thing is not shown again
    app.take_pointed(shown);
    hand.frame(.05f);
    CHECK(app.view().camera.yaw == 0);
    auto lit = *shown;
    ++lit.id;
    lit.mode = "cinematic";
    app.take_pointed(lit);
    CHECK(app.view().mode == Mode::Cinematic && app.mode() == Mode::Cinematic);
    app.take_pointed({});
    CHECK(!app.pointed_at());
}

void test_control(const fs::path& work) {   // the owner sees when a session has the window in its hands, and that it has let go
    const auto file = work / "hold.json", glb = work / "red.glb";
    fs::remove(file);
    CHECK(!read_hold(file, 100));
    const auto write_hold = [&](long long id, double until, const char* format = "uz.hold/1") { std::ofstream(file) << json{{"format", format}, {"id", id}, {"until", until}}.dump(); };
    write_hold(5, 160);
    const auto hold = read_hold(file, 100);
    CHECK(hold && hold->id == 5 && hold->until == 160);
    CHECK(!read_hold(file, 160));       // its time is over
    CHECK(!read_hold(file, 20));        // too long to be believed
    write_hold(5, 160, "uz.show/1");
    CHECK(!read_hold(file, 100));
    std::ofstream(file) << "{\"format\": \"uz.ho";
    CHECK(!read_hold(file, 100));       // half written

    Control c;
    CHECK(!c.on(100));
    c.moved(100);
    CHECK(c.on(100) && c.on(105.9) && !c.on(106));
    c.moved(104);                       // the next view: from then on
    CHECK(c.on(109.9) && !c.on(110));
    CHECK(!c.on(-1000));                // the clock was set back
    c.end();
    CHECK(!c.on(104));
    c.held(hold);
    CHECK(c.on(120) && !c.on(160));     // nobody renewed it
    c.held(Hold{5, 200});
    CHECK(c.on(160));
    c.end();
    CHECK(c.on(160));                   // between two views
    c.hand();
    c.held(Hold{5, 240});
    CHECK(!c.on(200));                  // the owner took it: going on with the same hold does not bring it back
    c.moved(200);
    CHECK(c.on(201) && !c.on(206));     // but another view is a new taking
    c.held(Hold{6, 240});
    CHECK(c.on(206));
    c.held({});
    CHECK(!c.on(206));

    App app(work, nullptr, 1);
    Hand hand(app);
    hand.settle();
    const auto edge = [&](float x, float y) { const auto p = hand.raw_read(); const auto* at = &p.rgba[(std::size_t(y) * p.width + static_cast<int>(x)) * 4]; return at[0] > 150 && at[0] > at[2] + 60; };   // the warm line
    const auto calm = [&] { for (int i = 0; i < 400 && (i < 8 || app.wants_frame() || app.renderer().unfinished()); ++i) hand.frame(); };
    const auto now = [] { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); };
    Pointed view{1, glb.string(), "textured", "", "The hand", "", {30, 10, 4}};
    app.take_pointed(view);
    CHECK(app.in_control());
    hand.settle();
    app.take_pointed(view);
    CHECK(app.pointed_at() && app.in_control());
    calm();
    CHECK(!app.controlled() && !app.signs() && !edge(1, 400));   // a picture that did not ask for it has no sign
    for (int i = 0; i < 40; ++i) hand.frame(.05f);
    hand.raw_click(700, 400);   // a click, no drag
    CHECK(!app.in_control());
    view.id = 2;
    app.take_pointed(view);
    hand.settle();
    app.take_pointed(view);
    CHECK(app.in_control());
    hand.wheel(1);
    CHECK(!app.in_control() && !app.pointed_at());   // on its way there: it does not go on
    const auto stays = app.view().camera.yaw;
    for (int i = 0; i < 30; ++i) hand.frame(.05f);
    CHECK(app.view().camera.yaw == stays);
    app.take_hold(Hold{9, now() + 60});
    CHECK(app.in_control());
    app.take_pointed({});
    CHECK(app.in_control());
    hand.wheel(1);              // the camera in the owner's hand
    app.take_hold(Hold{9, now() + 90});
    CHECK(!app.in_control());

    calm();
    CHECK(!app.signs() && !app.wants_frame());   // off: nothing is drawn again
    app.pretend_control(true);
    hand.frame(.05f);
    CHECK(app.signs() && app.control_shown() > 0 && app.control_shown() < 1);   // it comes softly
    for (int i = 0; i < 10; ++i) hand.frame(.05f);
    CHECK(app.control_shown() == 1);
    const float wide = hand.width + 66.f, high = hand.height + 31.f;
    for (const auto& [x, y] : {std::pair{1.f, 400.f}, {wide - 2, 400.f}, {800.f, 1.f}, {800.f, high - 2}}) CHECK(edge(x, y));
    CHECK(!edge(1200, 100));   // and the picture stays free
    hand.raw_click(28, 63);     // the sign takes no click: the tab under it is opened
    CHECK(app.area() == kAreas[1]);
    app.pretend_control(false);
    hand.frame(.05f);
    CHECK(app.signs() && app.control_shown() < 1);
    for (int i = 0; i < 10; ++i) hand.frame(.05f);
    calm();
    CHECK(app.control_shown() == 0 && !app.signs() && !app.wants_frame() && !edge(1, 400));
}

void test_pieces(const fs::path& work) {   // each piece of a model is hidden and shown again, by its name
    CHECK(piece_name("preview_HairLocks") == "Hair locks" && piece_name("Mane and tail") == "Mane and tail" && piece_name("Eye_L") == "Eyes" && piece_name("SM_War_Saddle_Low") == "War saddle" && piece_name("Cape.001") == "Cape" && piece_name("Sword_LOD2") == "Sword");
    // the block, a green one 2 m beside it, a leather and an iron half of one saddle on the other side, and what a figure wears under everything
    const auto dressed = [&](const fs::path& to, bool sword = true) {
        write_changed(work / "red.glb", to, [&](json& doc) {
            auto part = doc["meshes"][0]["primitives"][0];
            doc["nodes"][0]["name"] = "Somebody_Low";
            for (const auto& [name, r, g, b] : {std::tuple{"preview_Sword", 0., 1., 0.}, {"Leather", 0., 0., 1.}, {"Iron", 0., 0., .5}, {"Linen", 1., 1., 1.}})
                doc["materials"].push_back({{"name", name}, {"pbrMetallicRoughness", {{"baseColorFactor", {r, g, b, 1.}}, {"metallicFactor", 0}, {"roughnessFactor", .8}}}});
            const auto put = [&](const char* name, double x, std::vector<int> materials) {
                json mesh{{"primitives", json::array()}};
                for (const int m : materials) { part["material"] = m; mesh["primitives"].push_back(part); }
                doc["meshes"].push_back(mesh);
                doc["scenes"][0]["nodes"].push_back(doc["nodes"].size());
                doc["nodes"].push_back({{"name", name}, {"mesh", doc["meshes"].size() - 1}, {"translation", {x, 0, 0}}, {"scale", {.6, .6, .6}}});
            };
            put("Saddle", -2, {2, 3});
            if (sword) put("preview_Sword", 2, {1});
            put("Linen", 0, {4});
        });
    };
    const auto root = work / "pieces";
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    dressed(glb / "one.glb");
    dressed(glb / "two.glb", false);
    dressed(glb / "three.glb");
    const auto list = [&](const std::string& file) {
        write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/" + file, 60, 2)}), entry("Creatures/Demons/Second", "Second", 40, {listed("00-Body", "Pipeline/panel/cache/glb/three.glb", 60, 2)})}));
    };
    list("one.glb");
    {
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Creatures/Demons/First");
    Hand hand(app);
    hand.settle();
    const auto names = [&] { std::string s; for (const auto& p : app.pieces()) s += p.name + (p.always ? "*" : "") + (app.shows_piece(p) ? "+ " : "- "); return s; };
    CHECK(names() == "Body+ Saddle+ Sword+ Linen*+ " && app.has_pieces());
    if (app.pieces().size() != 4) throw std::runtime_error("the pieces are " + names());
    CHECK(app.pieces()[1].draws.size() == 2 && app.pieces()[1].triangles == 24);   // eight materials would be one row as well
    auto& r = app.renderer();
    const auto calm = [&] { for (int i = 0; i < 400 && (i < 8 || app.wants_frame() || r.unfinished()); ++i) hand.frame(); return r.read_back(r.drawn()); };
    const auto count = [&](const Picture& p, int channel) {   // points where it leads
        int n = 0;
        for (int i = 0; i < p.width * p.height; ++i) { const auto* c = &p.rgba[std::size_t(i) * 4]; n += c[channel] > 60 && c[channel] > 2 * c[(channel + 1) % 3] && c[channel] > 2 * c[(channel + 2) % 3]; }
        return n;
    };
    const auto press = [&](int row, int times = 1) { const auto at = app.piece_at(row); hand.raw_move(at.x, at.y); for (int i = 0; i < times; ++i) { hand.button(0, true); hand.button(0, false); } for (int i = 0; i < 30; ++i) hand.frame(); };   // half a second later the next click is a new one

    app.playing = false;
    app.view().clip = -1;
    app.show_side(Side::Front);
    const auto whole = calm();
    CHECK(count(whole, 0) > 1000 && count(whole, 1) > 1000 && count(whole, 2) > 1000);
    press(1);
    CHECK(names() == "Body+ Saddle- Sword+ Linen*+ ");
    const auto without = calm();
    CHECK(count(without, 2) < 20 && count(without, 1) == count(whole, 1));
    press(1);
    CHECK(names() == "Body+ Saddle+ Sword+ Linen*+ " && calm().rgba == whole.rgba);
    press(2, 2);   // it alone, but for what is worn under everything
    CHECK(names() == "Body- Saddle- Sword+ Linen*+ " && count(calm(), 0) < 20);
    press(2, 2);
    CHECK(names() == "Body+ Saddle+ Sword+ Linen*+ ");
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, true);
    press(0);
    CHECK(names() == "Body+ Saddle- Sword- Linen*+ ");
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Alt, false);
    press(2);   // from what is seen now
    CHECK(names() == "Body+ Saddle- Sword+ Linen*+ ");
    press(3);   // it has no switch
    CHECK(names() == "Body+ Saddle- Sword+ Linen*+ ");
    press(99);   // show all
    CHECK(names() == "Body+ Saddle+ Sword+ Linen*+ ");

    // in every way to see it: nothing of the hidden one stays, neither its shadow nor an older picture
    for (const auto mode : {Mode::Textured, Mode::Clay, Mode::Wire, Mode::Uv, Mode::Render, Mode::Cinematic}) {
        app.show_mode(mode);
        app.hide_pieces({});
        const auto before = calm();
        app.hide_pieces({"sword"});
        const auto after = calm();
        app.view().camera.yaw += .5f;   // elsewhere and back: made anew
        calm();
        app.view().camera.yaw -= .5f;
        const auto anew = calm();
        int left = 0, gone = 0;
        for (int i = 0; i < after.width * after.height; ++i) {
            const auto of = [&](const Picture& p) { const auto* c = &p.rgba[std::size_t(i) * 4]; return Pixel{c[0], c[1], c[2]}; };
            left += apart(of(after), of(anew)) > 12;
            gone += apart(of(after), of(before)) > 12;
        }
        std::printf("mode %d: %d points of the piece, %d that stayed\n", static_cast<int>(mode), gone, left);
        CHECK(left < 30 && (gone > 300 || mode == Mode::Uv));   // the maps of all blocks lie on each other
        if (mode != Mode::Uv && mode != Mode::Clay && mode != Mode::Wire) CHECK(count(after, 1) < count(before, 1) / 10 + 50 || mode == Mode::Render);   // out of doors there is grass
    }
    app.show_mode(Mode::Textured);

    // a clip goes on
    app.view().clip = 0;
    app.playing = true;
    const float then = app.view().time;
    for (int i = 0; i < 10; ++i) hand.frame(.03f);
    CHECK(app.view().time != then && names() == "Body+ Saddle+ Sword- Linen*+ " && count(r.read_back(r.drawn()), 1) < 20);

    // a newer file of the same model, one that has lost the piece, another model, and back
    app.hide_pieces({"Saddle", "Sword"});
    list("two.glb");
    app.read_index();
    hand.settle();
    CHECK(names() == "Body+ Saddle- Linen*+ " && count(calm(), 2) < 20);
    list("one.glb");
    app.read_index();
    hand.settle();
    CHECK(names() == "Body+ Saddle- Sword- Linen*+ ");
    app.open("Creatures/Demons/Second");
    hand.settle();
    CHECK(names() == "Body+ Saddle+ Sword+ Linen*+ ");
    app.open("Creatures/Demons/First");
    hand.settle();
    CHECK(names() == "Body+ Saddle- Sword- Linen*+ ");

    // names from the table beside the model, and what a session shows
    write(root / "Creatures/Demons/First/Docs/pieces.json", R"({"pieces": {"Tack": ["Iron", "Leather"], "Gear": ["preview_Sword"]}, "always": ["Gear"]})");
    CHECK(app.hide_pieces({"tack"}).empty() && names() == "Body+ Tack- Gear*+ Linen*+ ");
    CHECK(!app.hide_pieces({"Linen"}).empty() && !app.hide_pieces({"Hat"}).empty() && names() == "Body+ Tack+ Gear*+ Linen*+ ");
    write(root / "show.json", json{{"format", "uz.show/1"}, {"id", 8}, {"model", "Creatures/Demons/First"}, {"words", "bare"}, {"only", "Body"}, {"until", 200}}.dump());
    const auto pointed = read_pointed(root / "show.json", 100);
    CHECK(pointed && pointed->only == "Body" && pointed->hide.empty());
    app.take_pointed(pointed);
    hand.settle();
    app.take_pointed(pointed);
    CHECK(names() == "Body+ Tack- Gear*+ Linen*+ ");
    }
    App next(root, nullptr, 1);   // a new start shows everything
    next.read_index();
    next.open("Creatures/Demons/First");
    Hand other(next);
    other.settle();
    CHECK(next.pieces().size() == 4 && std::all_of(next.pieces().begin(), next.pieces().end(), [&](const Piece& p) { return next.shows_piece(p); }));
}

// The tab Items, "try on": pieces out of files of their own, put on the body that is shown, by the names of its bones.
void test_try_on(const fs::path& work) {
    const auto root = work / "try-on";
    fs::create_directories(root / "live");
    const auto pinned = [&](const std::string& name, double r, double g, double b, double y) {   // a small block without weights, that hangs on the bone "tip"
        write_changed(work / "red.glb", root / "live" / name, [&](json& doc) {
            doc["nodes"] = {{{"name", "root"}, {"children", {1}}}, {{"name", "tip"}, {"translation", {0, 1, 0}}, {"children", {2}}}, {{"name", "Pin"}, {"mesh", 0}, {"translation", {0, y, 0}}, {"scale", {.4, .4, .4}}}};
            doc["scenes"][0]["nodes"] = {0};
            doc.erase("skins");
            doc.erase("animations");
            doc["materials"][0]["pbrMetallicRoughness"] = {{"baseColorFactor", {r, g, b, 1.}}, {"metallicFactor", 0}, {"roughnessFactor", .8}};
        });
    };
    pinned("helmet.glb", 0, 1, 0, 1.2);
    pinned("hood.glb", 0, 0, 1, 1.2);
    write_glb(root / "live/tunic.glb", {20, 200, 20}, false, Made::Level);   // its bones in the other order
    write_glb(root / "live/lost.glb", {20, 200, 20}, false, Made::Lost);
    for (const char* body : {"man.glb", "woman.glb"}) fs::copy_file(work / "red.glb", root / "live" / body, fs::copy_options::overwrite_existing);

    auto body = load_glb(work / "red.glb");
    const auto alone = body;
    put_on(body, load_glb(root / "live/tunic.glb"), "Tunic");
    put_on(body, load_glb(root / "live/helmet.glb"), "Helmet");
    measure(body);
    CHECK(body.objects.size() == 3 && body.objects[1].name == "Tunic" && body.objects[2].name == "Helmet" && body.triangles() > alone.triangles());
    CHECK(about(body.box.hi.y, 3) && about(alone.box.hi.y, 2));
    const auto rest = pose_box(body, -1, 0, DirectX::XMMatrixIdentity(), 2);
    CHECK(about(rest.lo.y, 2.2f) && about(rest.hi.y, 3));
    float farthest = 0;
    for (int clip = 0; clip < static_cast<int>(body.clips.size()); ++clip)
        for (const float time : {.25f, .5f, .75f}) {
            const auto of = [&](int object) { return pose_box(body, clip, time, DirectX::XMMatrixIdentity(), object); };
            const auto was = pose_box(alone, clip, time), under = of(0), tunic = of(1), helmet = of(2);
            CHECK(about(under.hi.x, was.hi.x) && about(under.lo.y, was.lo.y));                                             // the body moves as before
            CHECK(about(tunic.lo.x, was.lo.x) && about(tunic.hi.x, was.hi.x) && about(tunic.hi.y, was.hi.y) && about(tunic.hi.z, was.hi.z));   // and the tunic, of the same form, with it
            farthest = std::max(farthest, std::abs(helmet.hi.x - rest.hi.x));
        }
    CHECK(body.clips.size() == 2 && farthest > .2f);   // what has no weights goes with its bone
    const auto nodes = body.nodes.size(), draws = body.draws.size(), points = body.vertices.size();
    CHECK(throws([&] { put_on(body, load_glb(root / "live/lost.glb"), "Lost"); }));
    CHECK(body.nodes.size() == nodes && body.draws.size() == draws && body.vertices.size() == points && body.objects.size() == 3);

    const auto piece = [&](const std::string& name, const std::string& set, const std::string& slot, const std::map<std::string, std::string>& wear) {
        auto made = listed(name, "", 0, 0);
        made["slot"] = slot;
        made["set"] = set;
        for (const auto& [who, file] : wear) made["wear"][who] = "live/" + file;
        return made;
    };
    const std::string knight = "Equipment/Plate/Knight", robe = "Equipment/Cloth/Robe", wolf = "Equipment/Skins/Wolf";
    const auto list_with = [&](bool pieces) {
        auto doc = json::parse(index_of({entry(kMannequins, "Mannequins", 50, {listed("Male", "live/man.glb", 60, 2), listed("Female", "live/woman.glb", 60, 2)}),
            entry(knight, "Knight", 40, {piece("Knight", "Knight", "set", {}), piece("Helmet", "Knight", "helmet", {{"Male", "helmet.glb"}, {"Female", "helmet.glb"}}), piece("Chest", "Knight", "chest", {{"Male", "tunic.glb"}})}),
            entry(robe, "Robe", 30, {piece("Hood", "Robe", "helmet", {{"Male", "hood.glb"}, {"Female", "hood.glb"}}), piece("Lid", "Robe", "shield", {{"Male", "lost.glb"}, {"Female", "lost.glb"}})}),
            entry(wolf, "Wolf", 20, {piece("Wolf", "Wolf", "skin", {{"Male", "tunic.glb"}, {"Female", "tunic.glb"}})})}));
        for (auto& e : doc["entries"]) {
            e["area"] = e["id"] == kMannequins ? "Players" : "Items";
            if (!pieces) for (auto& m : e["models"]) m.erase("wear");
        }
        write(root / "Pipeline/panel/cache/catalog.json", doc.dump());
    };
    list_with(true);
    const auto library = read_library(root / "Pipeline/panel/cache/catalog.json");
    CHECK(wearables(library).size() == 5 && wearables(library, "helmet").size() == 2);
    Outfit outfit;
    CHECK(change(outfit, library, "woman,set=Knight").empty() && outfit.body == "Female" && outfit.worn.size() == 2 && set_worn(outfit, library) == knight);
    CHECK(dressing(outfit, library).files.size() == 1 && dressing(outfit, library).notes == std::vector<std::string>{"Chest, Knight: not made for the woman yet."});
    CHECK(change(outfit, library, "man,helmet=" + robe + "/Hood").empty() && set_worn(outfit, library).empty() && dressing(outfit, library).files.size() == 2);   // a mixture of two sets
    CHECK(change(outfit, library, "skin=" + wolf + "/Wolf,shield=" + robe + "/Lid").empty() && taken(outfit, library, "chest") && !taken(outfit, library, "shield"));
    CHECK(dressing(outfit, library).files.size() == 2 && outfit.worn.size() == 4);   // the skin and the shield; what lies under the skin is not forgotten
    CHECK(change(outfit, library, "set=").empty() && outfit.worn.empty() && outfit.body == "Male");
    for (const char* wrong : {"child", "set=Nobody", "tail=x", "helmet=x"}) CHECK(!change(outfit, library, wrong).empty() && outfit.worn.empty());

    {
        App app(root, nullptr, 1);
        app.remember(root / "view.json", true);
        app.read_index();
        app.open("Races/Mannequins/Male");
        Hand hand(app);
        hand.settle();
        auto& r = app.renderer();
        const auto parts = [&] { return r.model() ? r.model()->objects.size() : 0; };
        const auto calm = [&] { for (int i = 0; i < 400 && (i < 8 || app.wants_frame() || r.unfinished()); ++i) hand.frame(); return r.read_back(r.drawn()); };
        const auto green = [&](const Picture& p) { int n = 0; for (int i = 0; i < p.width * p.height; ++i) { const auto* c = &p.rgba[std::size_t(i) * 4]; n += c[1] > 60 && c[1] > 2 * c[0] && c[1] > 2 * c[2]; } return n; };
        CHECK(app.try_on("man,set=Knight").empty());
        hand.settle();
        CHECK(app.in_try() && app.area() == "Items" && parts() == 3 && app.try_notes().empty());
        app.playing = false;
        app.view().clip = -1;
        app.show_side(Side::Front);
        CHECK(green(calm()) > 500);
        app.view().clip = 1;
        app.view().time = .5f;
        CHECK(app.try_on("woman").empty());   // the choice is kept, and the clip
        hand.settle();
        CHECK(parts() == 2 && app.try_notes().size() == 1 && app.outfit().worn.size() == 2 && app.view().clip == 1 && about(app.view().time, .5f));
        CHECK(app.try_on("man,helmet=").empty());
        hand.settle();
        CHECK(parts() == 2 && app.try_notes().empty());
        CHECK(app.try_on("set=Robe").empty());   // one that cannot be put on says so, and the other is worn
        hand.settle();
        CHECK(parts() == 2 && app.try_notes().size() == 1 && app.try_notes()[0].find("Lid, Robe could not be put on: its bone tail is not in the body") == 0);
        CHECK(app.try_on("set=Knight").empty());
        hand.settle();
        const auto blue = [&] { return std::any_of(r.model()->materials.begin(), r.model()->materials.end(), [](const auto& m) { return m.color.z > .9f && m.color.y < .1f; }); };
        const auto* before = r.model()->nodes.data();
        list_with(true);   // a new list that changes nothing here
        app.read_index();
        hand.settle();
        CHECK(r.model()->nodes.data() == before && parts() == 3 && !blue());
        write(root / "live/helmet.glb", [&] { std::ifstream in(root / "live/hood.glb", std::ios::binary); return std::string((std::istreambuf_iterator<char>(in)), {}); }());
        list_with(true);   // one of its files is new
        app.read_index();
        hand.settle();
        CHECK(blue() && parts() == 3 && app.in_try());
        app.show_area("Players");
        hand.settle();
        CHECK(!app.in_try() && app.open_id() == "Races/Mannequins/Male" && parts() == 1);
        app.show_area("Items");
        hand.settle();
        CHECK(app.in_try() && parts() == 3);   // as it was left
        list_with(false);
        app.read_index();
        hand.settle();
        CHECK(app.in_try() && parts() == 1 && app.outfit().worn.size() == 2);   // nothing can be worn: the bare mannequin
        app.show_try(false);
        hand.settle();
        CHECK(!app.in_try() && app.area() == "Items" && app.open_id().find(kTryOn) == std::string::npos);
        app.show_try(true);
        hand.settle();
        CHECK(app.in_try() && parts() == 1);
    }
    App again(root, nullptr, 1);
    again.remember(root / "view.json", true);
    CHECK(again.outfit().worn.size() == 2 && again.outfit().body == "Male");
}

void test_choices(const fs::path& work) {   // of several saddles in one file one is worn, chosen on tiles with their pictures
    const auto dressed = [&](const fs::path& to, bool choice = true) {
        write_changed(work / "red.glb", to, [&](json& doc) {
            auto part = doc["meshes"][0]["primitives"][0];
            doc["nodes"][0]["name"] = "Somebody_Low";
            const auto put = [&](const char* name, double x, double r, double g, double b, json extras) {
                doc["materials"].push_back({{"name", name}, {"pbrMetallicRoughness", {{"baseColorFactor", {r, g, b, 1.}}, {"metallicFactor", 0}, {"roughnessFactor", .8}}}});
                part["material"] = doc["materials"].size() - 1;
                doc["meshes"].push_back({{"primitives", json::array({part})}});
                doc["scenes"][0]["nodes"].push_back(doc["nodes"].size());
                json node{{"name", name}, {"mesh", doc["meshes"].size() - 1}, {"translation", {x, 0, 0}}, {"scale", {.6, .6, .6}}};
                if (!extras.is_null()) node["extras"] = extras;
                doc["nodes"].push_back(node);
            };
            put("Belt", 0, 1, 1, 1, nullptr);
            if (!choice) return;
            put("Saddle Pack", 2, 0, 1, 0, {{"choice", "saddle"}, {"label", "Pack"}, {"picture", "pack.png"}});
            put("Saddle", 2, 0, 0, 1, {{"choice", "saddle"}, {"label", "War"}, {"default", true}});
            put("Saddle Far", 40, 0, 0, 1, {{"choice", "saddle"}, {"label", "Far"}});
        });
    };
    const auto root = work / "choices";
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    dressed(glb / "one.glb");
    dressed(glb / "two.glb");
    dressed(glb / "plain.glb", false);
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2), listed("00-Body@Bay", "Pipeline/panel/cache/glb/two.glb", 60, 2)}),
                                                                entry("Creatures/Demons/Second", "Second", 40, {listed("00-Body", "Pipeline/panel/cache/glb/plain.glb", 60, 2)})}));
    {
    App app(root, nullptr, 1);
    app.remember(root / "view.json", true);
    app.read_index();
    app.open("Creatures/Demons/First/00-Body");
    Hand hand(app);
    hand.settle();
    auto& r = app.renderer();
    const auto calm = [&] { for (int i = 0; i < 400 && (i < 8 || app.wants_frame() || r.unfinished()); ++i) hand.frame(); return r.read_back(r.drawn()); };
    const auto count = [&](const Picture& p, int channel) {
        int n = 0;
        for (int i = 0; i < p.width * p.height; ++i) { const auto* c = &p.rgba[std::size_t(i) * 4]; n += c[channel] > 60 && c[channel] > 2 * c[(channel + 1) % 3] && c[channel] > 2 * c[(channel + 2) % 3]; }
        return n;
    };
    const auto names = [&] { std::string s; for (const auto& p : app.pieces()) s += p.name + " "; return s; };
    const auto press = [&](std::size_t i) { const auto [lo, hi] = app.tiles().at(i); hand.raw_move((lo.x + hi.x) / 2, (lo.y + hi.y) / 2); hand.button(0, true); hand.button(0, false); hand.frame(); };

    CHECK(names() == "Body Belt " && app.wardrobe().size() == 1 && app.wardrobe()[0].name == "saddle" && app.wardrobe()[0].options.size() == 3);
    CHECK(app.worn("saddle") == "War" && app.tiles().size() == 4);   // the default, and one tile more for none
    if (app.tiles().size() != 4) throw std::runtime_error("there are " + std::to_string(app.tiles().size()) + " tiles");
    app.playing = false;
    app.view().clip = -1;
    app.show_side(Side::Front);
    const auto war = calm();
    CHECK(count(war, 2) > 1000 && count(war, 1) < 20);   // only the one that is worn
    CHECK(r.model()->triangles() == 36 && r.model()->box.hi.x < 10);   // the others are neither counted nor framed

    // a click is another picture of the same model: neither loaded nor framed anew, and the clip goes on
    app.view().clip = 0;
    app.playing = true;
    const auto then = app.view().camera;
    const float time = app.view().time;
    const auto* same = r.model();
    press(0);
    CHECK(app.worn("saddle") == "Pack" && r.model() == same && app.view().clip == 0 && app.playing && app.view().time == time);
    CHECK(app.view().camera.yaw == then.yaw && app.view().camera.pitch == then.pitch && app.view().camera.zoom == then.zoom && app.view().camera.half_width == then.half_width);
    app.playing = false;
    app.view().clip = -1;
    const auto pack = calm();
    CHECK(count(pack, 1) > 1000 && count(pack, 2) < 20 && count(pack, 0) > 1000);
    press(3);   // none
    CHECK(app.worn("saddle").empty() && count(calm(), 1) < 20 && count(calm(), 2) < 20 && r.model()->triangles() == 24);
    press(3);   // again: it stays off
    CHECK(app.worn("saddle").empty());
    press(1);
    CHECK(app.worn("saddle") == "War" && calm().rgba == war.rgba);
    CHECK(!app.wear("saddle", "Ox").empty() && !app.wear("hat", "War").empty() && app.worn("saddle") == "War");

    // in every way to see it nothing of the one before stays
    for (const auto mode : {Mode::Textured, Mode::Clay, Mode::Wire, Mode::Render, Mode::Cinematic}) {
        app.show_mode(mode);
        CHECK(app.wear("saddle", "Pack").empty());
        calm();
        CHECK(app.wear("saddle", "War").empty());
        const auto after = calm();
        app.view().camera.yaw += .5f;   // elsewhere and back: made anew
        calm();
        app.view().camera.yaw -= .5f;
        const auto anew = calm();
        int left = 0;
        for (int i = 0; i < after.width * after.height; ++i) {
            const auto of = [&](const Picture& p) { const auto* c = &p.rgba[std::size_t(i) * 4]; return Pixel{c[0], c[1], c[2]}; };
            left += apart(of(after), of(anew)) > 12;
        }
        std::printf("mode %d: %d points that stayed\n", static_cast<int>(mode), left);
        CHECK(left < 30);
    }
    app.show_mode(Mode::Textured);

    // the other coat wears the same, a model without a choice has no tiles
    CHECK(app.wear("saddle", "pack").empty());
    app.open("Creatures/Demons/First/00-Body@Bay");
    hand.settle();
    CHECK(app.worn("saddle") == "Pack" && app.tiles().size() == 4 && count(calm(), 1) > 1000);
    app.open("Creatures/Demons/Second");
    hand.settle();
    CHECK(app.wardrobe().empty() && app.tiles().empty() && names() == "Body Belt ");

    // side by side at the foot; one under the other in a narrow window, and inside of it
    app.open("Creatures/Demons/First/00-Body");
    hand.settle();
    CHECK(app.tiles()[0].first.y == app.tiles()[3].first.y && app.tiles()[0].first.x < app.tiles()[1].first.x);
    Hand narrow(app, 720, 669);
    for (int i = 0; i < 4; ++i) narrow.frame();
    CHECK(app.tiles().size() == 4 && app.tiles()[3].first.y > app.tiles()[0].first.y);
    for (const auto& [lo, hi] : app.tiles()) CHECK(lo.x >= 0 && hi.x <= 720 + 66 - 200 && lo.y > 0 && hi.y < 700 - 60);   // before the panel, above the time line
    }
    App again(root, nullptr, 1);   // it is kept
    again.remember(root / "view.json", true);
    again.read_index();
    again.open("Creatures/Demons/First/00-Body");
    Hand hand(again);
    hand.settle();
    CHECK(again.worn("saddle") == "Pack");
}

void test_icons(const fs::path& work) {   // every one stays on its grid at every scaling, none is empty, no two are alike; icons.png shows them all with their names
    constexpr int kAll = static_cast<int>(Icon::Count), kAcross = 8, kWide = 190, kHigh = 150, kRows = (kAll + kAcross - 1) / kAcross;
    constexpr ImU32 ground = IM_COL32(0x36, 0x37, 0x3a, 255), ink = IM_COL32(255, 255, 255, 255);
    App app(work, nullptr, 1);
    auto& device = *app.renderer().device();
    auto* context = app.renderer().context();
    UiDraw ui(device);
    const auto drawn = [&](int width, int height, const std::function<void(ImDrawList*)>& what) {
        const auto screen = device.texture({.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .usage = gpu::Usage::RenderTarget});
        const auto target = device.view(screen, gpu::Usage::RenderTarget);
        auto& io = ImGui::GetIO();
        io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
        io.DeltaTime = 1 / 60.f;
        ImGui::NewFrame();
        auto* draw = ImGui::GetBackgroundDrawList();
        draw->AddRectFilled({0, 0}, io.DisplaySize, ground);
        what(draw);
        ImGui::Render();
        const float black[4] = {0, 0, 0, 1};
        context->clear(target, black);
        context->targets(target);
        ui.draw(ImGui::GetDrawData());
        context->no_targets();
        return app.renderer().read_back(screen);
    };
    for (const float scale : {1.f, 1.25f, 1.5f, 2.f}) {
        const int side = static_cast<int>(20 * scale), cell = side + 8;
        const auto all = drawn(cell * kAll, cell, [&](ImDrawList* draw) { for (int i = 0; i < kAll; ++i) draw_icon(draw, static_cast<Icon>(i), {static_cast<float>(i * cell + 4), 4}, scale, ink); });
        const auto light = [&](int i, int x, int y) { return at(all, i * cell + x, y).g - 0x37; };
        for (int i = 0; i < kAll; ++i) {
            int in = 0, out = 0;
            for (int y = 0; y < cell; ++y)
                for (int x = 0; x < cell; ++x) (x >= 4 && x < side + 4 && y >= 4 && y < side + 4 ? in : out) += light(i, x, y) > 12;
            if (in < side * side / 12 || out) std::printf("the icon %s at %.2f: %d pixels, %d beside its place\n", name_of(static_cast<Icon>(i)), scale, in, out);
            CHECK(in >= side * side / 12 && out == 0);
            for (int j = 0; j < i; ++j) {
                int other = 0;
                for (int y = 0; y < cell; ++y) for (int x = 0; x < cell; ++x) other += std::abs(light(i, x, y) - light(j, x, y)) > 60;
                if (other <= side) std::printf("the icons %s and %s at %.2f: only %d pixels apart\n", name_of(static_cast<Icon>(i)), name_of(static_cast<Icon>(j)), scale, other);
                CHECK(other > side);
            }
        }
    }
    write_png(work / "icons.png", drawn(kAcross * kWide, kRows * kHigh, [&](ImDrawList* draw) {
        for (int i = 0; i < kAll; ++i) {
            const auto icon = static_cast<Icon>(i);
            const float x = static_cast<float>(i % kAcross * kWide), y = static_cast<float>(i / kAcross * kHigh);
            draw_icon(draw, icon, {x + 24, y + 16}, 4, IM_COL32(0xc6, 0xc6, 0xc3, 255));
            draw_icon(draw, icon, {x + 128, y + 46}, 1, IM_COL32(0xc6, 0xc6, 0xc3, 255));
            draw->AddText({x + 24, y + 110}, IM_COL32(0xe5, 0xe4, 0xe0, 255), name_of(icon));
        }
    }));
}

// Beside the row nothing of the thing is covered, over its whole turn, and it keeps nine tenths of its size.
void test_clear() {
    struct Form { const char* name; float wide, tall, neck; };   // parts of the height of the view: half its width, its height, and half the width of its upper third
    for (const auto& f : {Form{"tall", .22f, .86f, .16f}, {"wide", .42f, .80f, .33f}, {"small", .15f, .5f, .15f}, {"head", .33f, .86f, .2f}})
        for (const auto& [w, h] : {ImVec2{1334, 960}, {1660, 960}, {760, 700}, {900, 1300}, {2500, 1300}}) {
            const float right = w - 18, foot = h * .92f;
            const Corner c{.width = w, .right = right, .top = 16, .left = right - std::clamp(w * .62f, 300.f, 980.f), .large_x = std::min(380.f, w * .34f), .large_y = std::min(214.f, h * .28f),
                           .small_x = 150, .small_y = 84, .gap = 10, .told_x = 230, .told_y = 44, .margin = 14};
            std::vector<Seen2> seen;
            for (int i = 0; i <= 60; ++i) seen.push_back({std::min((i > 40 ? f.neck : f.wide) * h, w * .48f), foot - f.tall * h * i / 60});
            const auto b = clear_of(seen, foot, 0, c);
            const auto covers = [&](float left, float bottom) {
                for (const auto& p : seen) if (foot + (p.y - foot) * b.scale < bottom && w / 2 - b.shift + p.x * b.scale > left) return true;
                return false;
            };
            const float x = c.large_x * b.picture, bottom = c.top + c.large_y * b.picture;
            const bool good = b.free && b.scale >= Clear::kLeast - .001f && !covers(right - x, bottom) && !covers(right - std::max(x, c.told_x), bottom + c.told_y) &&
                              !covers(b.limit(0), c.top + c.small_y) && !covers(b.limit(1), bottom) && w / 2 - b.shift - std::min(f.wide * h, w * .48f) * b.scale >= 0;
            if (!good) std::printf("clear: %s in %.0f x %.0f: shift %.0f, scale %.2f, picture %.2f\n", f.name, w, h, b.shift, b.scale, b.picture);
            CHECK(good);
        }
}

// What is being made: its file, its hologram, the row of its newest pictures, and the camera when the next version has another form.
void test_making(const fs::path& work) {
    const Box was{{-.5f, 0, -1}, {.5f, 2, 1}};
    CHECK(!App::another_form(was, was));
    CHECK(!App::another_form(was, {{-.55f, 0, -1.1f}, {.55f, 2.1f, 1.1f}}));      // a better version of the same
    CHECK(App::another_form(was, {{-.5f, 0, -1}, {.5f, 1.2f, 1}}));               // it lies now
    CHECK(App::another_form(was, {{.5f, 0, -1}, {1.5f, 2, 1}}));                  // it stands beside its place
    CHECK(!App::another_form({{0, 0, 0}, {1, 1, 0}}, {{0, 0, 0}, {1, 1, .01f}}));   // a sheet that got a little thickness

    const auto root = work / "being-made";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    write_glb(cache / "glb/first.glb", {200, 20, 20});
    const auto tall = [&](const char* to, double wide) {
        write_changed(cache / "glb/first.glb", cache / "glb" / to, [&](json& doc) { for (auto& n : doc["nodes"]) { n.erase("matrix"); n["scale"] = {wide, 1, 1}; } });
    };
    tall("near.glb", 1.1);
    tall("wide.glb", 3);
    for (const auto* name : {"new", "old"}) write_png(root / (std::string(name) + ".png"), Picture{64, 48, std::vector<std::uint8_t>(64 * 48 * 4, name[0] == 'n' ? 220 : 90)});

    const std::string id = "Creatures/Mounts/Beast";
    const auto now = static_cast<double>(std::time(nullptr));
    const auto file = making_file(cache, id);
    CHECK(file.filename() == "Creatures__Mounts__Beast.json");
    CHECK(!read_making(file));
    const auto told = [&](const char* holo, double at) {
        fs::create_directories(file.parent_path());
        json doc{{"id", id}, {"at", at}, {"step", "high"}, {"line", "making its body"}, {"line_at", at}, {"sure", true}};
        doc["pictures"] = {{{"path", "new.png"}, {"name", "new"}, {"t", at}, {"step", "high"}, {"w", 64}, {"h", 48}}, {{"path", "old.png"}, {"name", "old"}, {"t", at - 60}, {"step", "high"}, {"w", 64}, {"h", 48}}};
        doc["holo"] = {{"glb", glb_of(holo)}, {"key", holo}, {"step", "high"}, {"t", at}, {"from", "high"}};
        write(file, doc.dump());
    };
    told("first", now);
    const auto read = read_making(file);
    CHECK(read && read->sure && read->step == "high" && read->line == "making its body" && read->pictures.size() == 2);
    CHECK(read && read->pictures[0].path == "new.png" && read->pictures[0].width == 64 && read->holo == glb_of("first") && read->holo_key == "first");
    write(file, "{ \"id\": ");
    CHECK(!read_making(file));   // it is written this moment
    told("first", now);

    const auto shape = read_hologram(cache / "glb/first.glb");
    CHECK(!shape->feet.empty() && shape->feet.size() <= 8);
    float least = 9;
    for (const auto& v : shape->body) least = std::min(least, v.at[1]);
    CHECK(about(least, 0));   // it stands on the disc
    CHECK(!shape->round.empty());
    for (const auto& v : shape->body) {   // none of it is outside of its outline
        const bool in = std::ranges::any_of(shape->round, [&](const auto& ring) { return ring[0] > std::hypot(v.at[0], v.at[2]) - .001f && ring[1] > v.at[1] - .001f && ring[1] < v.at[1] + shape->high / 90; });
        if (!in) { CHECK(in); break; }
    }

    auto ordered = listed("Tack", "", 0, 0);
    ordered["loading"] = true;
    ordered["stats"]["size"] = {61.5, 80.2, 44.9};   // of a saddle that is shown on its creature
    ordered["textures"] = json::array();
    auto body = listed("00-Body", "", 0, 0);
    body["textures"] = json::array();
    write(cache / "catalog.json", index_of({entry(id, "Beast", 50, {body, ordered})}));
    const auto list = read_library(cache / "catalog.json");
    CHECK(list.entries[0].models[1].loading && !list.entries[0].models[0].loading);
    CHECK(about(list.entries[0].models[1].size[0], 61.5f) && about(list.entries[0].models[1].size[2], 44.9f) && list.entries[0].models[0].size[0] == 0);

    {   // switched off, as the program is delivered: none comes by itself, and none can be called; the pictures stay
        App plain(root, nullptr, 1);
        plain.read_index();
        plain.open(id);
        Hand hand(plain);
        hand.settle();
        CHECK(!plain.in_hologram() && !plain.has_hologram());
    }
    const bool as_delivered = std::exchange(App::holograms, true);
    App app(root, nullptr, 1);
    app.read_index();
    app.open(id);
    Hand hand(app);
    hand.settle();
    CHECK(app.in_hologram());   // by itself, for there is no model
    // the newest picture stands at the lower right, clear of the buttons above, and a click opens it large
    const auto seen = hand.read();
    int bright = 0, above = 0;
    ImVec2 middle{};
    for (int y = 40; y < seen.height - 10; y += 2)
        for (int x = 700; x < seen.width - 340; x += 2) {
            const auto* p = &seen.rgba[(static_cast<std::size_t>(y) * seen.width + x) * 4];
            if (std::abs(p[0] - 220) < 12 && std::abs(p[1] - 220) < 12 && std::abs(p[2] - 220) < 12) ++bright, middle.x += x, middle.y += y, above += y < seen.height / 2;
        }
    CHECK(bright > 500 && !above);
    hand.click(middle.x / std::max(1, bright), middle.y / std::max(1, bright));
    hand.settle();
    CHECK(app.texture_open());
    hand.key(ImGuiKey_Escape);
    CHECK(!app.texture_open());

    // there is a model: it is shown, with the row over it while that is new
    const auto model = [&](const char* glb) {
        auto made = listed("00-Body", glb_of(glb), 12, 0);
        write(cache / "catalog.json", index_of({entry(id, "Beast", 60, {made, ordered})}));
        app.read_index();
        hand.settle();
    };
    model("first");
    CHECK(!app.in_hologram() && app.renderer().model());
    if (const auto* m = app.renderer().model()) {   // its outline reaches as far as its box
        Box all{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
        for (const auto& p : m->outline) all.lo.y = std::min(all.lo.y, p.y), all.hi.y = std::max(all.hi.y, p.y), all.lo.x = std::min(all.lo.x, p.x), all.hi.x = std::max(all.hi.x, p.x);
        CHECK(!m->outline.empty() && about(all.lo.x, m->box.lo.x) && about(all.hi.x, m->box.hi.x) && about(all.lo.y, m->box.lo.y) && about(all.hi.y, m->box.hi.y));
    }
    CHECK(app.reel_shown());
    auto& c = app.view().camera;
    c.yaw += .7f;
    c.zoom = 1.6f;
    const float yaw = c.yaw;
    model("near");
    CHECK(about(c.zoom, 1.6f) && about(c.yaw, yaw));   // nearly the same: it stays where the person has put it
    model("wide");
    CHECK(about(c.zoom, 1) && about(c.yaw, yaw));      // another form: seen whole, from the same side

    // what is ready has no hologram, also without a model and with the note of a job; the piece that is only ordered beside it keeps its own
    const auto changes = [&](int frames) {
        int count = 0;
        for (bool was = app.in_hologram(); frames > 0; --frames) {
            hand.frame(.02f);
            count += app.in_hologram() != was;
            was = app.in_hologram();
        }
        return count;
    };
    auto whole = listed("00-Body", glb_of("first"), 12, 0), hair = listed("00-Body@Hair", "", 0, 0), saddle = listed("00-Body@Saddle", "", 0, 0);
    whole["process"] = hair["process"] = {step("concept", "done"), step("paint", "done"), step("final", "done")};
    saddle["process"] = {step("concept", "done"), step("source", "next")};
    hair["variant"] = "Hair", saddle["variant"] = "Saddle";
    hair["loading"] = saddle["loading"] = true;
    const auto lists = [&] {
        write(cache / "catalog.json", index_of({entry(id, "Beast", 70, {whole, hair, saddle})}));
        app.read_index();
    };
    lists();
    told("first", now + 1);
    app.open(id + "/00-Body@Hair");
    CHECK(changes(120) == 0 && !app.in_hologram() && !app.has_hologram());
    app.call_hologram(true);   // nor when it is asked for
    CHECK(changes(20) == 0 && !app.in_hologram());
    app.open(id + "/00-Body");
    hand.settle();
    CHECK(changes(60) == 0 && !app.in_hologram() && !app.has_hologram());   // a job of the engine stands on it, and there is a hologram of it
    app.open(id + "/00-Body@Saddle");
    hand.settle();
    CHECK(changes(60) == 0 && app.in_hologram() && app.has_hologram());
    // it gets ready while its hologram is looked at: the view goes to the model, once
    app.call_hologram(true);
    saddle["process"] = whole["process"];
    saddle["glb"] = glb_of("near");
    saddle.erase("loading");
    lists();
    CHECK(changes(60) <= 1 && !app.in_hologram() && !app.has_hologram());
    hand.settle();   // its model is read
    CHECK(!app.in_process());
    CHECK(app.renderer().model());
    App::holograms = as_delivered;
}

void test_follow(const fs::path& work) {
    Model m;   // what is visited, and in what order
    m.box = {{-1, 0, -1}, {1, 2, 1}};
    const auto part = [&](const char* name, float x, const char* state, const char* time) { m.objects.push_back({name, {{x, 0, 0}, {x + .3f, .3f, .3f}}, 0, state, "", time}); };
    part("Boot", 0, "adjusting", "2026-12-25T10:00:00");
    part("Leg", .3f, "adjusting", "2026-12-25T12:00:00");
    part("Wing", -1, "adjusting", "2026-12-25T11:00:00");
    part("Head", .4f, "fitted", "2026-12-25T13:00:00");
    part("Wing, mirrored", .7f, "adjusting", "2026-12-25T11:00:00");
    const auto visited = [&] { std::string all; for (const auto& s : work::stops(m)) all += s.name + (s.parts.size() == 2 ? "*;" : ";"); return all; };
    CHECK(visited() == "Boot + Leg*;Wing;");   // two small ones that touch are one; of a mirrored part one side only
    CHECK((work::stops(m)[1].parts == std::vector<int>{2}));
    m.objects[1].box.hi.y = 1;
    CHECK(visited() == "Boot;Leg;Wing;");   // a large one is seen alone
    m.objects[1].box = {{.5f, 0, 0}, {.8f, .3f, .3f}};
    CHECK(visited() == "Boot;Leg;Wing;");   // so is what stands apart

    const auto root = work / "following";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    int turn = 0;
    const auto publish = [&](const char* altar, const char* bell, float rise = 0, int less = 0) {   // the altar stands behind the bell
        const auto name = "v" + std::to_string(++turn);
        write_changed(work / "scene.glb", cache / "glb" / (name + ".glb"), [&](json& doc) {
            for (auto& n : doc["nodes"]) {
                const bool first = n.value("name", "") == "Altar";
                if (!first && n.value("name", "") != "Bell") continue;
                n.erase("matrix");
                n["translation"] = first ? json{0, 1 + rise, -2} : json{0, 0, 0};
                n["extras"] = {{"state", first ? altar : bell}, {"note", "first form of it"}, {"time", first ? "2026-12-25T10:00:00" : "2026-12-25T09:00:00"}};
                if (first && less) {   // a new mesh
                    json mesh = doc["meshes"][n["mesh"].get<int>()];   // its own: the bell may have the same one
                    json corners = doc["accessors"][mesh["primitives"][0]["indices"].get<int>()];
                    corners["count"] = corners["count"].get<int>() - 3 * less;
                    mesh["primitives"][0]["indices"] = doc["accessors"].size();
                    doc["accessors"].push_back(corners);
                    n["mesh"] = doc["meshes"].size();
                    doc["meshes"].push_back(mesh);
                }
            }
        });
        auto listing = listed("00-Body", glb_of(name.c_str()), 24, 0);
        listing["sketch"] = true;
        write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {listing})}));
    };
    publish("adjusting", "waiting");
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    const auto& c = app.view().camera;
    const auto on = [&](const char* name) {
        for (const auto& o : app.renderer().model()->objects)
            if (o.name == name) return about(c.target.x, (o.box.lo.x + o.box.hi.x) / 2) && about(c.target.y, (o.box.lo.y + o.box.hi.y) / 2) && about(c.target.z, (o.box.lo.z + o.box.hi.z) / 2);
        return false;
    };
    const auto glide = [&] { for (int i = 0; i < 25; ++i) hand.frame(.05f); };
    CHECK(app.live_work() && app.follows_work() && on("Altar") && std::cos(c.yaw) < -.5f);   // there at once, from behind

    // another part: on the way after a moment, there after a second, from the front; then nothing more to draw
    const Camera before = c;
    publish("fitted", "adjusting");
    app.read_index();
    hand.settle();
    CHECK(c == before);
    hand.frame(.05f);
    CHECK(!(c == before) && !on("Bell"));
    glide();
    CHECK(on("Bell") && std::cos(c.yaw) > .5f);   // a square column: most of it shows from its front corner
    for (int i = 0; i < 5; ++i) hand.frame(.05f);
    CHECK(!app.wants_frame());

    // the same part in a new file: the picture stands still
    const Camera there = c;
    publish("fitted", "adjusting", .01f);
    app.read_index();
    hand.settle();
    glide();
    CHECK(c == there);

    // the hand wins; after the rest the camera goes back
    App::work_rest = 60'000;
    hand.drag(0, 788, 434, 900, 434);
    const Camera turned = c;
    CHECK(!(turned == there) && !app.follows_work());
    publish("adjusting", "fitted");
    app.read_index();
    hand.settle();
    glide();
    CHECK(c == turned);
    App::work_rest = 1;
    hand.wheel(1);
    Sleep(40);
    app.poll();
    glide();
    App::work_rest = 30'000;
    CHECK(app.follows_work() && on("Altar"));

    // both are being adjusted: one after the other, each for its time, and nothing is drawn while it stands at one
    const auto wait = [&] { App::work_turn = 1; app.follow_work(true); Sleep(40); App::work_turn = 60'000; app.poll(); glide(); };   // the time of this one is over
    App::work_turn = 60'000;
    publish("adjusting", "adjusting");
    app.read_index();
    hand.settle();
    glide();
    CHECK(on("Altar"));
    for (int i = 0; i < 5; ++i) { app.poll(); hand.frame(.05f); }
    CHECK(!app.wants_frame() && app.next_deadline() <= 60'000);
    wait();
    CHECK(on("Bell"));
    for (int i = 0; i < 5; ++i) hand.frame(.05f);
    CHECK(!app.wants_frame());
    wait();
    CHECK(on("Altar"));
    publish("adjusting", "adjusting", 0, 1);   // this one gets a new mesh: it is seen once more
    app.read_index();
    hand.settle();
    glide();
    CHECK(on("Altar"));
    wait();
    CHECK(on("Altar"));
    wait();
    CHECK(on("Bell"));
    hand.wheel(1);   // the hand holds: no turn
    const Camera held = c;
    app.poll();
    glide();
    CHECK(c == held && !app.follows_work());
    app.follow_work(true);
    glide();
    CHECK(on("Bell"));

    // its file is gone before it could be read: the old picture stays, and the next list brings the newer one
    publish("fitted", "adjusting");
    fs::remove(cache / "glb" / ("v" + std::to_string(turn) + ".glb"));
    app.read_index();
    hand.settle();
    glide();
    CHECK(app.renderer().model() && app.status().empty() && on("Bell"));
    publish("adjusting", "fitted");
    app.read_index();
    hand.settle();
    glide();
    CHECK(app.status().empty() && on("Altar"));
    App::work_turn = 12'000;

    // nothing is being adjusted: the whole figure
    publish("fitted", "fitted");
    app.read_index();
    hand.settle();
    glide();
    const auto& whole = app.renderer().model()->box;
    CHECK(about(c.target.y, (whole.lo.y + whole.hi.y) / 2) && c.half_height > (whole.hi.y - whole.lo.y) / 2);

    // switched off it stays where it is
    app.follow_work(false);
    const Camera off = c;
    publish("adjusting", "fitted");
    app.read_index();
    hand.settle();
    glide();
    CHECK(c == off);
}

// A model that is being made: its list row, its steps, their pictures, and the change to the model once it is painted.
void test_process(const fs::path& work) {
    const auto root = work / "making";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::create_directories(root / "Creatures/Demons/Beast/Concept");
    fs::copy_file(work / "red.glb", cache / "glb/one.glb");
    fs::copy_file(work / "level.glb", cache / "glb/level.glb");
    fs::copy_file(work / "lost.glb", cache / "glb/lost.glb");
    const auto flat = [&](const char* name, std::uint8_t r, std::uint8_t g) {
        Picture p{40, 20, {}};
        for (int i = 0; i < 800; ++i) p.rgba.insert(p.rgba.end(), {r, g, 0, 255});
        write_png(root / name, p);
        return std::string(name);
    };
    const auto front = flat("Creatures/Demons/Beast/Concept/front.png", 250, 0), back = flat("Creatures/Demons/Beast/Concept/back.png", 0, 250), high = flat("high.png", 250, 250), uv = flat("uv.png", 90, 90);
    const auto list = [&](const json& glb, std::vector<json> steps, bool painted) {
        auto m = listed("00-Body", "", 0, 0);
        m["glb"] = glb;
        m["picture"] = front;
        m["process"] = steps;
        if (!painted) m["textures"] = json::array();
        else m["lods"] = {"Pipeline/panel/cache/glb/level.glb", "Pipeline/panel/cache/glb/lost.glb"};
        write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {m})}));
    };
    list(nullptr, {step("concept", "done", {front, back}, 100, 4000), step("source", "working", {high}, 4100), step("paint", "waiting")}, false);
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    const auto seen = [&](float x, float y) { return at(hand.read(), static_cast<int>(x), static_cast<int>(y)); };
    CHECK(app.in_process() && app.shown().steps[app.step()].id == "source" && app.status().empty());   // opened on the step it is in
    CHECK(apart(seen(788, 434), {250, 250, 0}) < 6);
    const auto bar = [&](int piece) { return seen(74.f + 212 * (piece + .5f) / 3, 101); };
    CHECK(apart(bar(0), {238, 238, 238}) < 12 && apart(bar(1), {229, 229, 229}) < 12 && apart(bar(2), {74, 74, 74}) < 12);

    // another step: both pictures in view; a click opens one at its full size, Escape goes back
    hand.click(1450, 105);
    hand.settle();
    CHECK(app.shown().steps[app.step()].id == "concept");
    int red = 0, green = 0;
    const auto screen = hand.read();
    float red_x = 0, red_y = 0;
    for (int y = 40; y < hand.height; y += 8) for (int x = 304; x < 1272; x += 8) {
        const auto c = at(screen, x, y);
        if (apart(c, {250, 0, 0}) < 6) { ++red; red_x = static_cast<float>(x); red_y = static_cast<float>(y); }
        green += apart(c, {0, 250, 0}) < 6;
    }
    CHECK(red > 500 && std::abs(red - green) < red / 10);
    hand.click(red_x, red_y);
    hand.settle();
    CHECK(app.texture_open() && apart(seen(800, 500), {250, 0, 0}) < 6);
    hand.key(ImGuiKey_Escape);
    hand.frame();
    CHECK(!app.texture_open() && app.shown().steps[app.step()].id == "concept");

    // the work goes on while an older step is looked at: it stays; looked at the current one, the view goes along
    list(glb_of("one"), {step("concept", "done", {front, back}), step("source", "done", {high}), step("paint", "working", {uv})}, false);
    app.read_index();
    hand.settle();
    CHECK(app.shown().steps[app.step()].id == "concept" && app.in_process() && app.renderer().model());
    app.show_step(2);
    list(glb_of("one"), {step("concept", "done", {front, back}), step("source", "redo", {high}), step("paint", "waiting")}, false);
    app.read_index();
    CHECK(app.shown().steps[app.step()].id == "source");
    list(glb_of("one"), {step("concept", "done", {front, back}), step("source", "done", {high}), step("paint", "working", {uv})}, false);
    app.read_index();
    hand.settle();
    CHECK(app.shown().steps[app.step()].id == "paint" && app.on_model() && seen(788, 434).r > 80 && seen(788, 434).b < 60);   // the model itself, not the pictures

    // the paint goes on: its materials are named, the model has the new maps, and the step stays in front
    auto paint = step("paint", "working", {uv});
    paint["materials"] = {{{"name", "Skin"}, {"state", "done"}}, {{"name", "Horn"}, {"state", "now"}}, {{"name", "Iron"}, {"state", "waiting"}}};
    fs::copy_file(work / "red.glb", cache / "glb/two.glb");
    list(glb_of("two"), {step("concept", "done", {front, back}), step("source", "done", {high}), paint}, true);
    app.read_index();
    hand.settle();
    CHECK(app.on_model() && app.shown().steps[2].materials.size() == 3 && app.shown().steps[2].materials[1].state == "now");
    CHECK(seen(788, 434).r > 80 && seen(788, 434).b < 60);
    app.show_step(0);
    CHECK(app.in_process() && !app.on_model());   // the pictures of the concept, not the model
    app.show_step(2);

    list(glb_of("one"), {step("concept", "done", {front}), step("source", "next"), step("paint", "waiting")}, false);
    app.read_index();
    hand.settle();
    CHECK(app.shown().steps[app.step()].id == "source" && apart(seen(788, 434), {250, 0, 0}) < 6);   // nothing made yet: what came before it
    app.show_step(2);
    hand.settle();
    CHECK(apart(seen(788, 300), kBack) == 0);   // a step that waits is empty

    // only its pre-high: the sketch itself is seen, in its own colours, while the high is not there
    auto sketched = listed("00-Body", "", 0, 0);
    sketched["glb"] = glb_of("one");
    sketched["textures"] = json::array();
    sketched["sketch"] = true;
    sketched["process"] = {step("concept", "done", {front}), step("sketch", "done"), step("source", "next"), step("paint", "waiting")};
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {sketched})}));
    app.show_step(1);   // the step the work is in
    app.read_index();
    hand.settle();
    CHECK(app.shown().sketch && !app.shown().painted && app.in_process() && app.shown().steps[app.step()].id == "source" && app.on_model() && seen(788, 434).r > 80 && seen(788, 434).b < 60);
    app.show_step(1);
    CHECK(app.on_model());
    app.show_step(0);
    hand.settle();
    CHECK(!app.on_model() && apart(seen(788, 434), {250, 0, 0}) < 6);
    list(glb_of("one"), {step("concept", "done", {front}), step("source", "next"), step("paint", "waiting")}, false);
    app.read_index();
    app.show_step(2);
    hand.settle();

    // both tabs, once there is something in 3D
    CHECK(!app.animating());
    hand.click(338, 19);
    hand.settle();
    CHECK(!app.in_process() && seen(788, 434).r > 80 && seen(788, 434).b < 60);
    hand.click(396, 19);
    CHECK(app.in_process());

    // painted: the model comes to the front, and its levels of detail are there to choose
    list(glb_of("one"), {step("concept", "done", {front, back}), step("source", "done", {high}), step("paint", "done", {uv})}, true);
    app.read_index();
    hand.settle();
    CHECK(!app.in_process() && app.level() == 0 && app.renderer().model()->triangles() == 12);
    app.view().camera.yaw = .7f;
    const auto camera = app.view().camera;
    app.playing = false;

    // finished, in a biome with a map: a third tab with its photographs, which is there before the first one is taken
    app.show_tab(Tab::Screenshots);
    CHECK(!app.in_screenshots() && !app.in_process());   // not offered yet
    app.show_tab(Tab::Model);
    const auto photographed = [&](const std::vector<std::string>& files) {
        auto m = listed("00-Body", "", 0, 0);
        m["glb"] = glb_of("one");
        m["process"] = {step("concept", "done", {front, back}), step("source", "done", {high}), step("paint", "done", {uv})};
        m["lods"] = {"Pipeline/panel/cache/glb/level.glb", "Pipeline/panel/cache/glb/lost.glb"};
        m["screenshots"] = json::array();
        for (const auto& f : files) m["screenshots"].push_back({{"name", "Lair"}, {"path", f}, {"width", 40}, {"height", 20}});
        write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {m})}));
        app.read_index();
        hand.settle();
    };
    photographed({});
    CHECK(!app.in_screenshots());
    hand.click(460, 19);
    hand.settle();
    CHECK(app.in_screenshots() && !app.in_process() && apart(seen(788, 300), kBack) == 0);
    photographed({front});
    CHECK(app.in_screenshots() && apart(seen(788, 434), {250, 0, 0}) < 6);
    hand.click(788, 434);
    hand.settle();
    CHECK(app.texture_open());
    hand.key(ImGuiKey_Escape);
    hand.frame();
    app.show_tab(Tab::Model);
    hand.settle();
    hand.click(1190, 60);
    hand.settle();
    CHECK(app.level() == 1 && app.renderer().model()->triangles() == 8 && app.status().empty());
    CHECK(app.view().camera == camera && app.renderer().model()->clips.size() == 2);   // the button took the click, not the model behind it
    app.show_level(2);   // not a level of this model: said, and the whole model is back
    hand.settle();
    CHECK(app.level() == 0 && app.renderer().model()->triangles() == 12 && !app.status().empty());
    app.show_level(3);
    CHECK(app.level() == 0);
    app.show_level(1);
    app.open("Demons/Beast");   // opened again: always the whole one
    hand.settle();
    CHECK(app.level() == 0 && app.renderer().model()->triangles() == 12);
}

Picture side_of(const fs::path& file, Mode mode, float zoom, float sun = 0, Weather weather = Weather::Sun, float turn = 0) {   // the front of a model, 200 x 200; turned: from the side and from above
    Renderer r;
    r.open(load_glb(file), true);
    View v;
    v.camera.frame(r.model()->box, Side::Front);
    v.sun_from = v.camera.yaw;
    v.camera.zoom *= zoom;
    v.camera.yaw += turn;
    v.camera.pitch += turn;
    v.mode = mode;
    v.sun = sun;
    v.weather = weather;
    r.stand(v);
    int pictures = 0;
    do { r.draw(v, 200, 200); } while (r.unfinished() && ++pictures < 100);
    return r.read_back(r.drawn());
}

json stone_told() { return {{"colour", 1}, {"normal", 1}, {"orm", 1}, {"repeat", .5}, {"fine", .25}, {"normalStrength", 0}, {"fineStrength", 0}}; }   // ground that repeats, of stone.glb

void test_told(const fs::path& work) {   // what the maker of a file says of it: the height of the ground, bare skin, a stone that repeats
    write_told(work / "scene.glb", work / "sunk.glb", {{"ground", .5}, {"other", "words"}}, nullptr);
    const auto plain = load_glb(work / "scene.glb"), sunk = load_glb(work / "sunk.glb");
    CHECK(!plain.ground && about(plain.stands_on(plain.box), 0) && !plain.materials[0].skin);
    CHECK(sunk.ground && about(sunk.stands_on(sunk.box), .5f) && !sunk.materials[0].skin);
    write_told(work / "scene.glb", work / "field.glb", {{"meadow", 1}}, nullptr);
    CHECK(!plain.meadow && !sunk.meadow && load_glb(work / "field.glb").meadow);
    CHECK(about(sunk.stands_on({{0, 1, 0}, {1, 2, 1}}), 1) && about(sunk.stands_on({{0, -2, 0}, {1, -1, 1}}), -2));   // a thing above it, a thing below it: each stands as it is
    auto altar = load_glb(work / "red.glb");
    stand_in(altar, stands_of(sunk), 0);
    CHECK(altar.ground && about(altar.stands_on(altar.objects[0].box), .5f));

    write_told(work / "bare.glb", work / "skin.glb", nullptr, {{"skin", 1}});
    write_told(work / "blue.glb", work / "cloth.glb", nullptr, {{"skin", 1}});
    const auto front = [](const fs::path& file, Mode mode, float sun, Weather weather) { return at(side_of(file, mode, 1, sun, weather), 100, 100); };   // the light on the side that is looked at
    const auto light = [](Pixel p) { return p.r + p.g + p.b; };
    const auto middle = [&](const char* name, float sun, Weather weather) {   // the mean of its middle: the shade is grainy, and one point of it is a little brighter or darker on another card
        const auto seen = side_of(work / name, Mode::Render, 1, sun, weather);
        double sum = 0;
        for (int y = 90; y <= 110; ++y) for (int x = 90; x <= 110; ++x) sum += light(at(seen, x, y));
        return sum / (21 * 21);
    };
    const double lit = middle("skin.glb", 0, Weather::Sun), shade = middle("skin.glb", 180, Weather::Sun), grey = middle("skin.glb", 0, Weather::Overcast);
    const double hard = middle("bare.glb", 0, Weather::Sun), hidden = middle("bare.glb", 180, Weather::Sun);
    const auto black = front(work / "bare.glb", Mode::Render, 180, Weather::Sun);
    CHECK(lit < hard && lit > shade && (lit - shade) * 3 < (hard - hidden) * 2);   // sun and shade are closer than on a wall of the same colour
    CHECK(std::abs(lit - grey) < 70);
    CHECK(apart(front(work / "cloth.glb", Mode::Render, 0, Weather::Sun), front(work / "blue.glb", Mode::Render, 0, Weather::Sun)) == 0);   // what is not of the colour of skin stays as it was
    const auto lamp = [&](const char* name) { return front(work / name, Mode::Textured, 0, Weather::Sun); };
    CHECK(apart(lamp("skin.glb"), lamp("bare.glb")) == 0);   // the studio does not know of skin that is found by its colour
    write_told(work / "blue.glb", work / "mauve.glb", nullptr, {{"skin", 2}});   // all of it is skin, whatever its colour is: that has its own light there too
    CHECK(load_glb(work / "mauve.glb").materials[0].all_skin && !load_glb(work / "skin.glb").materials[0].all_skin);
    CHECK(apart(lamp("mauve.glb"), lamp("blue.glb")) > 0);
    const auto whole = [&](const char* name) { return side_of(work / name, Mode::Textured, 1, 0, Weather::Sun, .5f); };   // light spreads in it
    const auto wide = whole("mauve.glb");
    Renderer::skin_spreads = false;
    const auto brief = whole("mauve.glb"), blue = whole("blue.glb");
    Renderer::skin_spreads = true;
    CHECK(wide.rgba != brief.rgba && whole("blue.glb").rgba == blue.rgba && whole("skin.glb").rgba == whole("bare.glb").rgba);   // in skin alone, and not in skin that is found by its colour
    int beyond = 0, dark = 0;
    for (int i = 0; i < 200 * 200; ++i) {
        const auto w = at(wide, i % 200, i / 200), b = at(brief, i % 200, i / 200);
        beyond += apart(b, kBack) == 0 && apart(w, kBack) > 0;                      // nothing of it lies on the background
        dark += apart(b, kBack) > 0 && light(w) * 2 < light(b);                      // and no black rim at the outline
    }
    CHECK(beyond == 0 && dark == 0);
    Renderer::skin_of_all = true;
    CHECK(whole("skin.glb").rgba != whole("bare.glb").rgba);
    Renderer::skin_of_all = false;
    Renderer::skin_in_studio = false;
    CHECK(apart(lamp("mauve.glb"), lamp("blue.glb")) == 0);
    Renderer::skin_in_studio = true;
    write_told(work / "bare.glb", work / "pores.glb", nullptr, {{"skin", 2}, {"fine", {{"normal", 0}, {"repeats", 12}, {"strength", .5}, {"parts", 0}, {"cavity", .4}}}});
    const auto pores = load_glb(work / "pores.glb").materials[0].fine;
    CHECK(pores.normal >= 0 && about(pores.repeats, 12) && about(pores.strength, .5f) && pores.parts >= 0 && about(pores.cavity, .4f));
    write_changed(work / "bare.glb", work / "apart.glb", [&](json& doc) {   // pictures that nothing but the fine relief uses are read as well
        for (int i = 0; i < 2; ++i) {
            doc["images"].push_back(json(doc["images"][0]));
            doc["textures"].push_back({{"source", doc["images"].size() - 1}});
        }
        const int last = static_cast<int>(doc["textures"].size()) - 1;
        doc["materials"][0]["extras"] = {{"skin", 2}, {"fine", {{"normal", last - 1}, {"repeats", 12}, {"strength", .5}, {"parts", last}, {"cavity", .4}}}};
    });
    const auto other = load_glb(work / "apart.glb");
    CHECK(!other.images[other.materials[0].fine.normal].picture.rgba.empty() && !other.images[other.materials[0].fine.parts].picture.rgba.empty());
    write_told(work / "bare.glb", work / "half.glb", nullptr, {{"skin", 2}, {"fine", {{"normal", 0}}}});   // how often it repeats is missing
    CHECK(throws([&] { load_glb(work / "half.glb"); }));

    write_told(work / "bare.glb", work / "strand.glb", nullptr, {{"hair", 1}});   // the hair and the eyes of a player
    write_told(work / "bare.glb", work / "eye.glb", nullptr, {{"eye", .026}});
    write_told(work / "bare.glb", work / "strand2.glb", nullptr, {{"hair", 2}, {"hairLook", {1, 1, .5, .3}}});   // hair of the second kind
    write_told(work / "bare.glb", work / "strand3.glb", nullptr, {{"hair", 2}, {"hairLook", {1, 1}}});
    const auto second = load_glb(work / "strand2.glb").materials[0];
    CHECK(second.hair && second.strand && about(second.hair_look[2], .5f) && throws([&] { load_glb(work / "strand3.glb"); }));
    write_told(work / "bare.glb", work / "neither.glb", nullptr, {{"hair", 0}, {"eye", 0}});
    const auto strand = load_glb(work / "strand.glb").materials[0], eye = load_glb(work / "eye.glb").materials[0], none = load_glb(work / "bare.glb").materials[0];
    CHECK(strand.hair && !strand.strand && strand.eye == 0 && !eye.hair && about(eye.eye, .026f) && !none.hair && none.eye == 0);
    for (const auto mode : {Mode::Render, Mode::Textured}) {
        const auto seen = [&](const char* name) { return front(work / name, mode, 0, Weather::Sun); };
        CHECK(apart(seen("strand.glb"), seen("bare.glb")) > 0 && apart(seen("eye.glb"), seen("bare.glb")) > 0 && light(seen("strand.glb")) > 0 && light(seen("eye.glb")) > 0);
        CHECK(apart(seen("neither.glb"), seen("bare.glb")) == 0);
    }
    {   // a card of hair has the normal of the lock on both its faces: seen from behind it is as light under the open sky as from the front, and does not look for its sky inside the body
        std::vector<std::uint16_t> turned;
        for (int first = 0; first < 24; first += 4)
            for (const int k : first % 8 ? std::array{0, 2, 1, 1, 2, 3} : std::array{0, 1, 2, 2, 1, 3}) turned.push_back(static_cast<std::uint16_t>(first + k));
        write_changed(work / "strand.glb", work / "face.glb", [](json& doc) { doc["materials"][0]["doubleSided"] = true; });
        write_changed(work / "face.glb", work / "behind.glb", [](json& doc) {
            doc["accessors"][doc["meshes"][0]["primitives"][0]["indices"].get<std::size_t>()]["bufferView"] = doc["bufferViews"].size() - 1;
        }, std::string(reinterpret_cast<const char*>(turned.data()), turned.size() * sizeof(turned[0])));
        for (const auto weather : {Weather::Overcast, Weather::Sun})
            for (const float sun : {0.f, 180.f}) {
                const double face = middle("face.glb", sun, weather), behind = middle("behind.glb", sun, weather);
                if (std::abs(behind - face) > .03 * face) std::printf("hair from behind %.1f, from the front %.1f\n", behind, face);
                CHECK(face > 30 && std::abs(behind - face) <= .03 * face);
            }
    }

    // a scene that is lit like a photograph, and leaves that light goes through
    json shot{{"from", json::array({0, 1, 0, 30, 5, 8})}, {"sun", json::array({12, -60})}, {"air", .01}, {"lens", .01}};
    write_told(work / "scene.glb", work / "photo.glb", {{"photo", shot}}, nullptr);
    const auto photo = load_glb(work / "photo.glb").photo;
    CHECK(photo && photo->from == (std::array{0.f, 1.f, 0.f, 30.f, 5.f, 8.f}) && about(photo->sun_height, 12) && about(photo->sun_turn, -60) && about(photo->air, .01f));
    CHECK(about(photo->lens, .01f) && photo->sky == Photo{}.sky && photo->corners == Photo{}.corners && !plain.photo);   // what is not said is as ever
    const std::pair<const char*, json> wrong[] = {{"from", json::array({0, 1, 0, 30, 5})}, {"from", json::array({0, 1, 0, 30, 5, 0})}, {"sun", json::array({12, "low"})}, {"sun", 12}, {"exposure", 0}, {"views", 3},
                                                  {"views", json::array({{{"name", "nowhere"}}})}, {"views", json::array({{{"from", json::array({0, 1, 0, 30, 5, 8})}}})},
                                                  {"views", json::array({{{"name", "blind"}, {"from", json::array({0, 1, 0, 30, 5, 8})}, {"stop", 0}}})}};
    for (const auto& [name, value] : wrong) {
        auto torn = shot;
        torn[name] = value;
        write_told(work / "scene.glb", work / "torn.glb", {{"photo", torn}}, nullptr);
        CHECK(throws([&] { load_glb(work / "torn.glb"); }));
    }
    const auto alone = load_glb(work / "photo.glb");   // its views: one at least, and each has the numbers of the scene where it says nothing else
    CHECK(alone.views.size() == 1 && alone.views[0].photo == *alone.photo && alone.views[0].picture.empty() && plain.views.empty());
    shot["pictures"] = "shots";
    shot["room"] = 9;
    shot["views"] = json::array({{{"name", "Near"}, {"from", json::array({1, 1, 0, 0, 5, 3})}, {"sun", json::array({30, 10})}, {"mm", 85}, {"stop", 2}, {"picture", "near.png"}, {"weather", "evening"}}, {{"name", "Far"}, {"from", json::array({0, 1, 0, 0, 5, 9})}}});
    write_told(work / "scene.glb", work / "views.glb", {{"photo", shot}}, nullptr);
    const auto many = load_glb(work / "views.glb");
    CHECK(many.pictures == "shots" && about(many.room, 9) && many.views.size() == 2 && many.views[0].name == "Near" && many.views[0].picture == "near.png" && many.views[0].weather == "evening");
    CHECK(about(many.views[0].mm, 85) && about(many.views[0].stop, 2) && about(many.views[0].photo.sun_height, 30) && about(many.views[0].photo.from[5], 3) && about(many.views[0].photo.air, .01f));
    CHECK(about(many.views[1].photo.sun_height, 12) && about(many.views[1].photo.from[5], 9) && many.views[1].weather == "sun");

    // the ground of a scene: what is wide and flat, and how high it lies
    const std::vector<DirectX::XMFLOAT3> slope{{0, 0, 0}, {10, 0, 0}, {0, 5, 10}, {0, 9, 0}, {1, 9, 0}, {0, 9, 1}};
    CHECK(about(height_at(slope, 1, 4).value_or(-1), 2) && about(height_at(slope, .2f, .2f).value_or(-1), 9) && !height_at(slope, 9, 9));   // the higher one, where two lie over each other
    CHECK(walked_on(plain).empty());   // two blocks

    write_told(work / "bare.glb", work / "thick.glb", nullptr, {{"leaf", 0}});
    CHECK(load_glb(work / "leaf.glb").materials[0].leaf == 1 && load_glb(work / "thick.glb").materials[0].leaf == 0 && load_glb(work / "bare.glb").materials[0].leaf == 0);
    CHECK(light(front(work / "leaf.glb", Mode::Render, 180, Weather::Sun)) > light(black) + 30);   // the sun behind it shines through
    CHECK(apart(front(work / "thick.glb", Mode::Render, 180, Weather::Sun), black) == 0);
    CHECK(apart(front(work / "leaf.glb", Mode::Textured, 0, Weather::Sun), front(work / "bare.glb", Mode::Textured, 0, Weather::Sun)) == 0);

    json stone = stone_told();
    const auto told = load_glb(work / "stone.glb").materials[0].tiling;
    CHECK(told.repeat == .5f && told.fine == .25f && told.colour >= 0 && load_glb(work / "flat.glb").materials[0].tiling.repeat == 0);
    stone["orm"] = 7;
    write_told(work / "flat.glb", work / "torn.glb", nullptr, {{"tiling", stone}});
    CHECK(throws([&] { load_glb(work / "torn.glb"); }));
    stone.erase("orm");
    write_told(work / "flat.glb", work / "torn.glb", nullptr, {{"tiling", stone}});
    CHECK(throws([&] { load_glb(work / "torn.glb"); }));
    const auto spread = [&](const fs::path& file, Mode mode, float zoom) {   // the darkest and the brightest of the middle of the side, and their mean
        const auto p = side_of(file, mode, zoom);
        int least = 999, most = 0, sum = 0;
        for (int y = 90; y < 110; ++y) for (int x = 90; x < 110; ++x) { const int v = light(at(p, x, y)); least = std::min(least, v); most = std::max(most, v); sum += v; }
        return std::array{most - least, sum / 400};
    };
    for (const auto mode : {Mode::Textured, Mode::Render}) {
        const auto bare = spread(work / "flat.glb", mode, 4), laid = spread(work / "stone.glb", mode, 4);
        CHECK(bare[0] < 12 && laid[0] > 60);   // the squares of the stone on a sheet of one colour
        CHECK(std::abs(bare[1] - laid[1]) < 40);
    }
}

void test_photo(const fs::path& work) {   // a scene that is lit like a photograph: what its file brings with it, and its picture
    const auto from = work / "scene.glb";
    const auto last = [](const json& doc) { return doc["bufferViews"].size() - 1; };

    // the film: a cube of colours in a block of the file
    std::string cube;
    for (int i = 0; i < 8; ++i) for (const std::uint16_t c : {std::uint16_t(200 * 257), std::uint16_t(40 * 257), std::uint16_t(90 * 257), std::uint16_t(65535)}) cube.append(reinterpret_cast<const char*>(&c), 2);
    const auto film = [&](const fs::path& to, const char* name, json value) {
        write_changed(from, to, [&](json& doc) {
            json f{{"view", last(doc)}, {"side", 2}, {"low", -10}, {"span", 16}};
            if (name) f[name] = value;
            doc["asset"]["extras"] = {{"photo", {{"film", f}, {"corners", 0}}}};
        }, cube);
    };
    film(work / "film.glb", nullptr, {});
    const auto one = load_glb(work / "film.glb");
    CHECK(one.photo && one.film.side == 2 && about(one.film.low, -10) && about(one.film.span, 16) && one.film.cells.size() == 32 && one.film.cells[0] == 200 * 257);
    const std::pair<const char*, json> wrong[] = {{"side", 1}, {"side", 3}, {"side", 999}, {"view", 999}, {"view", -1}, {"view", "x"}, {"span", 0}};
    for (const auto& [name, value] : wrong) {
        film(work / "torn.glb", name, value);
        CHECK(throws([&] { load_glb(work / "torn.glb"); }));
    }
    const auto taken = side_of(work / "film.glb", Mode::Render, 1);   // whatever the light is, this film knows one colour
    for (const int x : {10, 60, 100, 140, 190}) CHECK(apart(at(taken, x, 100), {200, 40, 90}) <= 6);

    // the light that has gone through a leaf has a colour of its own; ground whose stones stand up keeps its height where its mesh ends
    write_told(from, work / "through.glb", nullptr, {{"leaf", 1}, {"through", json::array({0, 1.25})}, {"earth", .04}});
    const auto leaf = load_glb(work / "through.glb");
    CHECK(leaf.materials[0].through == leaf.materials[0].base && leaf.materials[0].base >= 0 && about(leaf.materials[0].through_by, 1.25f) && about(leaf.materials[0].earth, .04f));
    for (const json& value : {json::array({9, 1}), json::array({"x", 1}), json::array({0}), json(3)}) {
        write_told(from, work / "torn.glb", nullptr, {{"through", value}});
        CHECK(throws([&] { load_glb(work / "torn.glb"); }));
    }
    const auto open = [](const Model& m) { return std::ranges::count_if(m.vertices, [](const Vertex& v) { return v.joints[3] == 1; }); };
    CHECK(open(load_glb(from)) == 0 && open(leaf) == 0);   // a block has no edge that only one of its sides has
    write_changed(from, work / "lid.glb", [](json& doc) {   // the same without its last side
        doc["materials"][0]["extras"] = {{"earth", .04}};
        auto& sides = doc["accessors"][doc["meshes"][0]["primitives"][0]["indices"].get<int>()]["count"];
        sides = sides.get<int>() - 6;
    });
    CHECK(open(load_glb(work / "lid.glb")) == 16);   // of each of the two blocks four corners, each in two of the sides that are left

    // its picture: a light of its own out of doors, for a scene in which nothing has bones; in the studio it is as ever
    const auto farthest = [&](const char* a, const char* b, Mode mode) {
        const auto one_ = side_of(work / a, mode, 1), other = side_of(work / b, mode, 1);
        int most = 0;
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 200; ++x) most = std::max(most, apart(at(one_, x, y), at(other, x, y)));
        return most;
    };
    CHECK(farthest("lit.glb", "scene.glb", Mode::Render) > 60 && farthest("lit.glb", "scene.glb", Mode::Textured) == 0 && farthest("alive.glb", "bare.glb", Mode::Render) == 0);

    // it comes to an end, it is the same the next time, and nothing in it is without a number
    Renderer r;
    r.open(load_glb(work / "lit.glb"), true);
    View v;
    v.camera.frame(r.model()->box, Side::Front);
    v.mode = Mode::Render;
    r.stand(v);
    const auto rest = [&] { int n = 0; do r.draw(v, 200, 200); while (r.unfinished() && ++n < 300); return n; };
    const int pictures = rest();
    CHECK(pictures > 8 && pictures < 300);
    const auto first = r.read_back(r.drawn());
    CHECK(rest() == 0);   // nothing has changed: nothing more is drawn
    v.camera.yaw += .5f;
    r.draw(v, 200, 200);
    CHECK(r.unfinished());
    v.camera.yaw -= .5f;
    rest();
    const auto again = r.read_back(r.drawn());
    int most = 0;
    for (std::size_t i = 0; i < first.rgba.size(); ++i) most = std::max(most, std::abs(first.rgba[i] - again.rgba[i]));
    CHECK(most <= 12);

    // another such scene in its place, the view as it was: nothing that stood in the first is looked for in it. On 2026-12-25 the window fell here, with materials the second did not have
    auto rich = load_glb(work / "lit.glb");
    rich.materials.resize(4000, rich.materials[0]);
    for (auto& d : rich.draws) d.material = 3999;
    r.leave_day();
    r.open(std::move(rich), true);
    r.set_ground({}, false);   // as the program does it
    rest();
    r.open(load_glb(work / "lit.glb"), true);
    r.set_ground({}, false);
    rest();
    const auto third = r.read_back(r.drawn());
    most = 0;
    for (std::size_t i = 0; i < first.rgba.size(); ++i) most = std::max(most, std::abs(first.rgba[i] - third.rgba[i]));
    CHECK(most <= 12);

    write_changed(work / "lit.glb", work / "folded.glb", [&](json& doc) { doc["accessors"][doc["meshes"][0]["primitives"][0]["attributes"]["NORMAL"].get<int>()]["bufferView"] = last(doc); }, std::string(24 * 12, '\0'));
    CHECK(farthest("lit.glb", "folded.glb", Mode::Render) <= 30);   // cloth that lies flat upon itself has corners without a normal: that of the face stands in, which is the same on a block
}

void test_over(const fs::path& work) {   // a material that is blended lies over what is opaque; and the studio of a portrait
    const auto shell = [&](const char* name, const char* mode, float alpha) {   // the cube once more in the same place, black
        write_changed(work / "blue.glb", work / name, [&](json& doc) {
            doc["materials"].push_back({{"name", "preview_Shade"}, {"alphaMode", mode}, {"pbrMetallicRoughness", {{"baseColorFactor", {0, 0, 0, alpha}}, {"metallicFactor", 0}, {"roughnessFactor", 1}}}});
            auto again = doc["meshes"][0]["primitives"][0];
            again["material"] = 1;
            doc["meshes"][0]["primitives"].push_back(again);
        });
    };
    shell("half.glb", "BLEND", .5f);
    shell("clear.glb", "BLEND", 0);
    shell("solid.glb", "OPAQUE", .5f);
    CHECK(load_glb(work / "half.glb").materials[1].blended && !load_glb(work / "half.glb").materials[0].blended && !load_glb(work / "solid.glb").materials[1].blended);
    const auto linear = [](int v) { return std::pow((v / 255.f + .055f) / 1.055f, 2.4f); };
    const auto whole = [&](const char* name, Mode mode) { return side_of(work / name, mode, 1, 0, Weather::Sun, .5f); };
    const auto plain = whole("blue.glb", Mode::Textured), half = whole("half.glb", Mode::Textured);
    const float share = linear(at(half, 100, 100).b) / linear(at(plain, 100, 100).b);
    CHECK(share > .45f && share < .6f);   // half of its light goes: alpha is told for linear light
    CHECK(at(whole("solid.glb", Mode::Textured), 100, 100).b < at(half, 100, 100).b);
    CHECK(whole("clear.glb", Mode::Textured).rgba == plain.rgba);
    int beyond = 0;
    for (int i = 0; i < 200 * 200; ++i) beyond += apart(at(plain, i % 200, i / 200), kBack) == 0 && apart(at(half, i % 200, i / 200), kBack) > 0;
    CHECK(beyond == 0);
    CHECK(whole("half.glb", Mode::Clay).rgba == whole("blue.glb", Mode::Clay).rgba);   // it has no body of its own
    CHECK(whole("half.glb", Mode::Render).rgba == whole("blue.glb", Mode::Render).rgba);

    Studio studio;
    studio.lamps = {{false, {.3f, .5f, .8f}, {20, 20}, 3, {1, 1, 1}, 4}};
    studio.rounds = 8;
    const auto portrait = [&](const char* name, int step) {
        Renderer r;   // it is gone at the end, and its pictures before its card
        r.open(load_glb(work / name), true);
        View v;
        v.camera.frame(r.model()->box, Side::Front);
        const auto draw = [&] { r.draw(v, 200, 200); return r.read_back(r.drawn()); };
        const auto before = draw();
        v.mode = Mode::Cinematic;
        r.studio = studio;
        r.studio_step = step;
        const auto first = draw();
        CHECK(first.rgba != before.rgba && r.unfinished() == (step > 0));
        for (int i = 0; step && i < studio.rounds; ++i) draw();
        CHECK(!r.unfinished());
        const auto done = draw();
        CHECK(std::abs(at(first, 100, 100).b - at(done, 100, 100).b) < 12);   // a round is as bright as all of them
        r.studio_moves = true;   // something moves: one picture has all lamps
        const auto moving = draw();
        CHECK(r.unfinished() && std::abs(at(moving, 100, 100).b - at(done, 100, 100).b) < 16 && apart(at(moving, 2, 2), at(done, 2, 2)) <= 1);
        r.draw_done(v, 200, 200);   // for a file it is done all the same, and ends
        CHECK(!r.unfinished() && r.studio_moves && r.read_back(r.drawn()).rgba == done.rgba);
        draw();
        r.studio_moves = false;   // and at rest it goes over into the same picture as before
        draw();
        CHECK(r.unfinished() == (step > 0));
        for (int i = 0; i < studio.rounds; ++i) draw();
        CHECK(draw().rgba == done.rgba);
        r.studio.reset();
        v.mode = Mode::Textured;
        CHECK(draw().rgba == before.rgba);                                    // and the every-day studio knows nothing of it
        return done;
    };
    const auto once = portrait("blue.glb", 0), added = portrait("blue.glb", 1), shaded = portrait("half.glb", 0);
    CHECK(once.rgba == added.rgba);
    CHECK(at(shaded, 100, 100).b < at(once, 100, 100).b && at(shaded, 100, 100).b > at(once, 100, 100).b / 3);
    CHECK(apart(at(shaded, 2, 2), at(once, 2, 2)) == 0);
    write(work / "none.json", "{\"lamps\": []}");
    CHECK(throws([&] { read_studio(work / "none.json"); }));

    // in the window: Mode::Cinematic is there for every model, with the lamps of its portrait.json or with the usual ones; the others know nothing of it; it is remembered
    const auto root = work / "portraits", cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "blue.glb", cache / "glb/one.glb", fs::copy_options::overwrite_existing);
    write(root / "Creatures/Demons/Fair/portrait.json", R"({"rounds": 12, "lamps": [{"at": [0.3, 0.5, 0.8], "half": [20, 20], "power": 3, "count": 2}]})");
    write(root / "Creatures/Demons/Torn/portrait.json", "{\"lamps\": [");
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Fair", "Fair", 50, {listed("00-Body", glb_of("one"), 12, 2)}), entry("Creatures/Demons/Plain", "Plain", 40, {listed("00-Body", glb_of("one"), 12, 2)}),
                                            entry("Creatures/Demons/Torn", "Torn", 30, {listed("00-Body", glb_of("one"), 12, 2)})}));
    const auto rest = [](App& app, Hand& hand) { int n = 0; while (app.wants_frame() && ++n < 200) hand.frame(); CHECK(n < 200 && !app.renderer().unfinished()); };
    const auto middle = [](App& app) { const auto p = app.renderer().read_back(app.renderer().drawn()); return at(p, p.width / 2, p.height / 2); };
    {
        App app(root, nullptr, 1);
        app.remember(cache / "view.json");
        app.read_index();
        app.open("Demons/Plain");
        Hand hand(app);
        const auto now = [&](const char* name, Mode mode) {
            app.open(name);
            app.show_mode(mode);
            hand.settle();
            CHECK(app.mode() == mode && app.status().empty());
            rest(app, hand);
            return middle(app);
        };
        const auto usual = now("Demons/Plain", Mode::Textured), standard = now("Demons/Plain", Mode::Cinematic);
        CHECK(apart(standard, usual) > 0);
        CHECK(apart(now("Demons/Fair", Mode::Textured), usual) == 0);   // its own lamps are of the cinematic mode alone
        const auto soft = now("Demons/Fair", Mode::Cinematic);
        CHECK(apart(soft, usual) > 0 && apart(soft, standard) > 0);
        hand.move(700, 400);
        hand.button(0, true);
        hand.move(760, 400);
        CHECK(app.renderer().unfinished());   // one round while it is turned
        hand.move(700, 400);
        hand.button(0, false);
        rest(app, hand);
        CHECK(apart(middle(app), soft) <= 1);   // back where it was, and as soft as before
        const auto clay = now("Demons/Fair", Mode::Clay);
        CHECK(apart(now("Demons/Plain", Mode::Clay), clay) == 0 && !app.renderer().unfinished());
        CHECK(apart(now("Demons/Torn", Mode::Cinematic), standard) == 0);   // a file that is wrong: the usual lamps
    }
    const auto started = [&](Mode mode) {
        App again(root, nullptr, 1);
        again.remember(cache / "view.json");
        again.read_index();
        again.open("Demons/Fair");
        Hand hand(again);
        hand.settle();
        CHECK(again.mode() == mode);
        again.show_mode(Mode::Textured);
    };
    started(Mode::Cinematic);
    started(Mode::Textured);
}

void test_pulled(const fs::path& work) {   // a scale of its own for each axis: the light falls on the piece as on one that was made that wide
    write_glb(work / "pulled.glb", {200, 200, 200}, false, Made::Pulled);
    write_glb(work / "broad.glb", {200, 200, 200}, false, Made::Broad);
    for (const auto mode : {Mode::Textured, Mode::Render}) {
        const auto pulled = side_of(work / "pulled.glb", mode, 1, 0, Weather::Sun, .7f), broad = side_of(work / "broad.glb", mode, 1, 0, Weather::Sun, .7f);
        int most = 0;
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 200; ++x) most = std::max(most, apart(at(pulled, x, y), at(broad, x, y)));
        CHECK(most <= 12);
    }
}

// An environment: one scene with every prop, one of them alone by a click in the picture or in the list, and back again.
void test_scene(const fs::path& work) {
    const auto root = work / "scenery";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "scene.glb", cache / "glb/scene.glb");
    fs::copy_file(work / "red.glb", cache / "glb/one.glb");
    write_png(root / "level.png", {8, 8, std::vector<std::uint8_t>(256, 200)});
    auto props = listed("Props", glb_of("scene"), 36000, 0), level = listed("Level", "", 0, 0);
    props["name"] = "All props";
    props["textures"] = level["textures"] = json::array();
    props["scene"] = {{{"name", "Altar"}, {"triangles", 12000}, {"vertices", 7000}}, {{"name", "Bell"}, {"triangles", 24000}, {"vertices", 13000}}};
    level["picture"] = "level.png";
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {listed("00-Body", glb_of("one"), 12, 2)}), entry("Environments/Cave", "Cave", 9, {props, level}, true)}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    app.view().mode = Mode::Uv;
    CHECK(!app.in_scene());
    app.show_object(0);
    CHECK(app.object() == -1);   // a creature has no objects to choose
    hand.tab(2);
    CHECK(app.open_id() == "Environments/Cave/Props" && app.in_scene() && app.object() == -1 && app.view().mode == Mode::Textured && app.status().empty());
    CHECK(app.find_object("Bell") == 1 && app.find_object("Nothing") == -1);
    const auto whole = app.view().camera;
    const auto place = [&](float x, float y, float z) { const auto p = app.view().camera.place({x, y, z}, 976.f / 831); return ImVec2{300 + p.x * 976, 38 + p.y * 831}; };
    const auto seen = [&](ImVec2 p) { return at(hand.read(), static_cast<int>(p.x), static_cast<int>(p.y)); };
    const auto altar = place(-2, 1, .5f), bell = place(2, 2, 1);
    CHECK(seen(altar).r > 80 && seen(bell).r > 80);

    const auto signs = [&] {   // pixels of the accent colour in the picture: the name and the frame of what is pointed at
        const auto screen = hand.read();
        int found = 0;
        for (int y = 100; y < hand.height; ++y) for (int x = 304; x < 1272; ++x) found += apart(at(screen, x, y), {238, 238, 238}) < 6;
        return found;
    };
    hand.move(320, 840);
    CHECK(signs() == 0);
    hand.move(altar.x, altar.y);
    CHECK(signs() > 100);

    hand.drag(0, altar.x, altar.y, altar.x + 80, altar.y);   // a drag turns, it chooses nothing
    CHECK(app.object() == -1 && !about(app.view().camera.yaw, whole.yaw));
    app.view().camera = whole;
    hand.click(altar.x, altar.y);
    CHECK(app.object() == 0);
    const auto other = place(2, 2, 1);
    CHECK(seen(place(-2, 1, 0)).r > 80 && (other.x > 1270 || apart(seen(other), kBack) < 12));   // the bell is not drawn any more
    hand.click(320, 840);   // beside it: everything again, seen as before
    CHECK(app.object() == -1 && app.view().camera == whole);
    hand.click(bell.x, bell.y);
    CHECK(app.object() == 1);
    hand.key(ImGuiKey_Escape);
    CHECK(app.object() == -1 && app.view().camera == whole);
    float row = 0;   // the list on the right, by name, from below: its title would close it
    for (float y = 420; y > 120 && !row; y -= 6) {
        hand.click(1450, y);
        if (app.object() == 1) row = y;
        else CHECK(app.object() == -1);
    }
    CHECK(row > 0);
    for (float y = row; y > row - 60 && app.object() == 1; y -= 6) hand.click(1450, y);
    CHECK(app.object() == 0);
    app.show_object(-1);

    // a new version of the scene keeps the object that is looked at
    app.show_object(1);
    app.view().camera.zoom = 1.4f;
    fs::copy_file(work / "scene.glb", cache / "glb/newer.glb");
    props["glb"] = glb_of("newer");
    write(cache / "catalog.json", index_of({entry("Environments/Cave", "Cave", 9, {props, level}, true)}));
    app.read_index();
    hand.settle();
    CHECK(app.object() == 1 && about(app.view().camera.zoom, 1.4f));
    app.open("Environments/Cave/Level");
    hand.settle();
    CHECK(!app.in_scene() && !app.renderer().model() && apart(seen({788, 434}), {200, 200, 200}) < 6);
    app.open("Environments/Cave");
    hand.settle();
    CHECK(app.in_scene() && app.object() == -1);

    // a level: its rooms, seen as its file says, and the picture taken of a room in the game below its name
    fs::copy_file(work / "rooms.glb", cache / "glb/rooms.glb");
    Picture blue{16, 9, std::vector<std::uint8_t>(16 * 9 * 4, 255)};
    for (std::size_t i = 0; i < blue.rgba.size(); i += 4) blue.rgba[i] = blue.rgba[i + 1] = 10;
    write_png(root / "hall.png", blue);
    level["glb"] = glb_of("rooms");
    level["unit"] = "rooms";
    level["view"] = {90, 30};
    level["scene"] = {{{"name", "Hall"}, {"triangles", 3600}, {"vertices", 24}, {"photo", {{"name", "Hall"}, {"path", "hall.png"}, {"width", 16}, {"height", 9}}}}, {{"name", "Cell"}, {"triangles", 12}, {"vertices", 8}}};
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {listed("00-Body", glb_of("one"), 12, 2)}), entry("Environments/Cave", "Cave", 9, {level, props}, true)}));
    app.read_index();
    app.open("Environments/Cave/Level");
    hand.settle();
    CHECK(app.in_scene() && app.shown().unit == "rooms" && about(app.view().camera.yaw, DirectX::XM_PIDIV2) && about(app.view().camera.pitch, DirectX::XM_PI / 6));
    const auto photo = [&] {
        hand.settle();
        const auto screen = hand.read();
        int found = 0;
        for (int y = 40; y < hand.height; ++y) for (int x = 1280; x < hand.width; ++x) found += apart(at(screen, x, y), {10, 10, 255}) < 6;
        return found;
    };
    CHECK(photo() == 0);
    app.show_object(app.find_object("Hall"));
    CHECK(photo() > 20000);
    app.show_object(app.find_object("Cell"));
    CHECK(photo() == 0);

    // a scene that is lit like a photograph: a tab of its own, which it opens on; the rest of the program keeps its camera, its sun and its mode
    fs::create_directories(root / "shots");
    write_png(root / "shots/bell.png", blue);
    json lit{{"from", json::array({0, 1, 0, 30, 5, 8})}, {"sun", json::array({40, 25})}, {"pictures", "shots"}, {"room", 12}};
    lit["views"] = json::array({{{"name", "Bell"}, {"from", json::array({2, 1, 0, 0, 0, 8})}, {"sun", json::array({40, 25})}, {"mm", 28}, {"stop", 2.8}, {"picture", "bell.png"}}, {{"name", "Both"}, {"from", json::array({0, 1, 0, 30, 5, 10})}, {"sun", json::array({20, 65})}, {"mm", 50}}});
    write_told(work / "scene.glb", cache / "glb/taken.glb", {{"photo", lit}}, nullptr);
    fs::copy_file(cache / "glb/taken.glb", cache / "glb/brother.glb");
    auto taken = props, brother = props;
    taken["glb"] = glb_of("taken");
    brother["glb"] = glb_of("brother");
    brother["piece"] = brother["name"] = "Brother";
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {listed("00-Body", glb_of("one"), 12, 2)}), entry("Environments/Cave", "Cave", 9, {level, taken, brother}, true)}));
    app.read_index();
    app.show_mode(Mode::Textured);
    app.open("Environments/Cave/Props");
    hand.settle();
    app.view().sun = -40;
    const auto usual = app.view();
    CHECK(app.in_render() && app.views().size() == 2 && app.looking_from() == 0 && app.view().mode == Mode::Textured && !app.can_render() && app.status().empty());
    const auto taken_from = app.scene_view(16 / 9.f);
    CHECK(taken_from.mode == Mode::Render && about(taken_from.camera.away(16 / 9.f), 8) && about(taken_from.camera.field, 18.f / 28 * 9 / 16) && about(taken_from.camera.target.x, 2) && about(taken_from.camera.target.y, 1) && about(taken_from.camera.yaw, 0));
    CHECK(about(taken_from.sun, 25) && taken_from.sun_from == 0 && taken_from.photo && about(taken_from.photo->sun_height, 40) && about(taken_from.photo->lens, .005f));
    CHECK(about(app.scene_view(1).camera.field, 18.f / 28));   // in a narrow window there is more above and below, never less at the sides
    const auto arrived = [&] { for (int i = 0; i < 80; ++i) hand.frame(); };
    const auto lens = [&]() -> Lens& { return app.lens(); };
    const auto same = [](const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) < 1e-3f; };
    hand.move(320, 840);
    CHECK(signs() < 200 && seen({788, 460}).r > 60);   // the bell in the middle, and no name on it

    // the camera: turned round what is in focus, looked about with, walked with, and never under the ground
    const auto stood = lens();
    hand.drag(0, 788, 500, 868, 500);
    CHECK(!same(lens().at, stood.at) && same(lens().target, stood.target) && about(lens().distance(), 8));
    app.look_from(0);
    app.arrive();
    hand.drag(1, 788, 500, 868, 480);
    CHECK(same(lens().at, stood.at) && !same(lens().target, stood.target));
    app.look_from(0);
    app.arrive();
    const auto walk = [&](ImGuiKey k, int frames) { ImGui::GetIO().AddKeyEvent(k, true); for (int i = 0; i < frames; ++i) hand.frame(); ImGui::GetIO().AddKeyEvent(k, false); hand.frame(); };
    walk(ImGuiKey_W, 60);
    CHECK(lens().at.y > stood.at.y + 1 && lens().at.y < stood.at.y + 4 && about(lens().at.x, stood.at.x) && about(lens().at.z, stood.at.z) && about(lens().distance(), 8));
    walk(ImGuiKey_Q, 200);
    CHECK(about(lens().at.z, lens().low));
    for (int i = 0; i < 4; ++i) hand.drag(0, 788, 700, 788, 100);
    CHECK(lens().at.z >= lens().low - 1e-4f);
    for (int i = 0; i < 20; ++i) {
        const auto from = lens().at;
        walk(ImGuiKey_S, 60);
        if (same(lens().at, from)) break;   // as far as it goes
    }
    CHECK(std::hypot(lens().at.x, lens().at.y) <= 12.01f);

    // a click on a photograph flies there, and its sun comes with it; a click in the picture sets the focus, and the camera stays
    hand.click(1360, 120);
    CHECK(app.looking_from() == 0);
    arrived();
    CHECK(same(lens().at, stood.at) && about(app.light().sun_turn, 25));
    hand.click(1520, 120);
    CHECK(app.looking_from() == 1 && !about(app.light().sun_turn, 65));
    arrived();
    CHECK(about(app.light().sun_turn, 65) && about(app.light().sun_height, 20) && about(lens().mm, 50) && about(lens().focus, 10));
    app.look_from(0);
    app.arrive();
    hand.settle();
    const float front_of_it = 8 - app.renderer().model()->objects[app.find_object("Bell")].box.hi.z;
    hand.click(788, 454);
    arrived();
    CHECK(std::abs(lens().focus - front_of_it) < .05f && same(lens().at, stood.at) && std::abs(lens().distance() - front_of_it) < .05f);

    // "compare", held down: the photograph lies over the picture, which comes back when it is let go
    app.look_from(0);
    app.arrive();
    hand.settle();
    const auto live = seen({788, 460});
    hand.move(1459, 217);
    hand.button(0, true);
    hand.settle();
    hand.frame();
    const auto laid_over = seen({788, 460});
    hand.button(0, false);
    hand.settle();
    CHECK(apart(laid_over, live) > 60 && apart(laid_over, at(blue, 8, 4)) < 12 && apart(seen({788, 460}), live) < 12);

    // the controls away with one key, the whole screen with another
    const auto edge = [&] { return seen({1590, 700}); };
    const auto of_the_panel = edge();
    CHECK(app.panel() && of_the_panel.r < 60 && std::abs(of_the_panel.r - of_the_panel.b) < 12);
    hand.key(ImGuiKey_H);
    CHECK(!app.panel() && apart(edge(), of_the_panel) > 60);
    hand.key(ImGuiKey_H);
    hand.key(ImGuiKey_F);
    hand.frame();
    CHECK(app.in_full() && apart(seen({100, 400}), of_the_panel) > 60);
    hand.key(ImGuiKey_Escape);
    hand.frame();
    CHECK(!app.in_full() && app.panel() && apart(edge(), of_the_panel) < 12);

    app.look_from(0);
    app.arrive();
    app.light().sun_turn = -33;   // what the command line does: another sun, then another place
    app.stand_at({2, 1, 0, 0, 0, 6});
    CHECK(about(app.light().sun_turn, -33) && about(lens().at.y, -6) && about(lens().focus, 6));
    app.look_from(0);
    app.arrive();

    // a picture is kept beside the photographs, in 4K, and is one of the views from then on
    app.weather() = Weather::Evening;
    app.keep_picture();
    hand.settle();
    CHECK(app.status().empty() && app.views().size() == 3 && app.looking_from() == 2 && fs::exists(root / "shots" / app.views()[2].picture));
    const auto four = read_picture(root / "shots" / app.views()[2].picture);
    CHECK(four.width == 3840 && four.height == 2160 && at(four, 1920, 1080).r > 60);
    const auto place_kept = lens();

    // the other tabs and scenes are as they were
    app.show_tab(Tab::Model);
    hand.settle();
    CHECK(!app.in_render() && app.view().camera == usual.camera && app.view().sun == -40 && app.view().mode == Mode::Textured && app.mode() == Mode::Textured);
    hand.move(320, 840);
    CHECK(signs() == 0);
    app.open("Environments/Cave/Brother");
    hand.settle();
    CHECK(!app.in_render() && app.photographed());   // the owner has just been on another tab
    app.show_mode(Mode::Render);   // it is a tab here
    CHECK(app.in_render() && app.view().mode == Mode::Textured && app.views().size() == 2);
    app.open("Environments/Cave/Props");
    hand.settle();
    CHECK(app.in_render() && app.views().size() == 3 && app.looking_from() == 0);
    app.look_from(app.find_view("My view 1"));
    app.arrive();
    CHECK(same(lens().at, place_kept.at) && std::abs(lens().focus - place_kept.focus) < .01f && app.weather() == Weather::Evening);
    app.show_tab(Tab::Model);
    app.open("Demons/Beast");
    hand.settle();
    CHECK(!app.in_render() && !app.photographed() && app.view().sun == -40 && app.can_render());
    app.open("Environments/Cave/Props");
    hand.settle();
    CHECK(app.in_render());
    app.open("Environments/Cave/Level");
    hand.settle();
    CHECK(!app.in_render() && app.view().sun == -40);

    // small and enlarged only while it moves: what stands still was drawn in full
    CHECK(app.upscale() == 1 && !app.upscaled());
    hand.move(700, 400);
    hand.button(0, true);
    hand.move(760, 400);
    CHECK(app.upscaled());
    hand.button(0, false);
    hand.settle();
    CHECK(!app.upscaled() && !app.wants_frame());
    app.set_upscale(0);
    hand.drag(0, 700, 400, 760, 400);
    CHECK(!app.upscaled());
    app.set_upscale(1);
    app.open("Creatures/Demons/Beast");   // a clip that plays is drawn small, and asks for no picture beside its own; paused, it is drawn in full
    hand.settle();
    app.playing = true;
    for (int i = 0; i < 12; ++i) hand.frame(.03f);
    CHECK(app.animating() && app.upscaled() && !app.wants_frame());
    app.playing = false;
    hand.frame();
    CHECK(!app.upscaled());
}

// A map that is being made: its steps from each of its scenes, a step that is partly done, how far each piece is, its pictures, and the small picture of a scene that was made again.
void test_map(const fs::path& work) {
    const auto root = work / "map";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::create_directories(cache / "tiles");
    for (const auto* name : {"scene", "newer"}) fs::copy_file(work / "scene.glb", cache / "glb" / (std::string(name) + ".glb"));
    fs::copy_file(work / "rooms.glb", cache / "glb/rooms.glb");
    const auto flat = [&](const fs::path& file, Pixel c) {
        Picture p{40, 20, {}};
        for (int i = 0; i < 800; ++i) p.rgba.insert(p.rgba.end(), {static_cast<std::uint8_t>(c.r), static_cast<std::uint8_t>(c.g), static_cast<std::uint8_t>(c.b), 255});
        write_png(file, p);
    };
    const Pixel concept_{250, 0, 0}, look{10, 10, 250}, old_face{0, 250, 0}, new_face{250, 0, 250};
    flat(root / "front.png", concept_);
    flat(root / "high.png", look);
    flat(cache / "tiles/rooms.png", {90, 90, 90});
    flat(cache / "tiles/scene.png", old_face);
    auto level = listed("Level", glb_of("rooms"), 3612, 0), pieces = listed("Props", glb_of("scene"), 36000, 0);
    level["textures"] = pieces["textures"] = json::array();
    level["scene"] = {{{"name", "Hall"}, {"triangles", 3600}, {"vertices", 24}}, {{"name", "Cell"}, {"triangles", 12}, {"vertices", 8}}};
    pieces["scene"] = {{{"name", "Altar"}, {"triangles", 12000}, {"vertices", 7000}, {"state", "High"}, {"share", .5}, {"pictures", {{{"name", "high"}, {"path", "high.png"}, {"width", 40}, {"height", 20}}}}},
                       {{"name", "Bell"}, {"triangles", 24000}, {"vertices", 13000}, {"state", "Finished"}, {"share", 1}}};
    pieces["stale"] = true;
    pieces["after"] = 5000;
    auto high = step("high", "working");
    high["share"] = .5;
    level["process"] = {step("concept", "done", {"front.png"}), high, step("paint", "waiting")};
    const auto list = [&] { write(cache / "catalog.json", index_of({entry("Environments/Cave", "Cave", 9, {level, pieces}, true)})); };
    list();
    const auto cave = read_library(cache / "catalog.json").entries[0];
    CHECK(about(cave.models[0].steps[1].share, .5f) && cave.models[0].steps[0].share == 0 && cave.models[1].steps.empty() && cave.models[1].after == 5000 && cave.models[0].after == 0);
    const auto& rows = cave.models[1].scene;
    CHECK(rows[0].state == "High" && about(rows[0].share, .5f) && rows[0].pictures.size() == 1 && rows[0].pictures[0].path == "high.png" && rows[1].share == 1 && rows[1].pictures.empty() && cave.models[0].scene[0].state.empty());

    App app(root, nullptr, 1);
    app.read_index();
    app.open("Environments/Cave/Props");
    Hand hand(app);
    hand.settle();
    const auto count = [&](Pixel c, int from, int to) {
        hand.settle();
        const auto screen = hand.read();
        int found = 0;
        for (int y = 40; y < hand.height; ++y) for (int x = from; x < to; ++x) found += apart(at(screen, x, y), c) < 6;
        return found;
    };
    app.show_tab(Tab::Process);
    hand.settle();
    CHECK(app.in_process() && app.shown().steps.size() == 3 && app.shown().steps[app.step()].id == "high" && app.on_model() && app.in_scene());   // the scene itself, while the step has no picture
    app.show_step(0);
    CHECK(!app.on_model() && count(concept_, 300, 1276) > 5000);
    app.show_tab(Tab::Model);
    const auto bar = [&](float piece) { return at(hand.read(), static_cast<int>(74 + 212 * piece / 3), 101); };
    hand.settle();
    CHECK(apart(bar(.5f), {238, 238, 238}) < 12 && apart(bar(1.25f), {238, 238, 238}) < 12 && apart(bar(1.75f), {74, 74, 74}) < 12 && apart(bar(2.5f), {74, 74, 74}) < 12);   // half of the second

    CHECK(count(look, 1280, 1600) == 0);
    app.show_object(app.find_object("Altar"));
    CHECK(count(look, 1280, 1600) > 5000);   // the pictures of a piece, below its name
    app.show_object(app.find_object("Bell"));
    CHECK(count(look, 1280, 1600) == 0);
    app.show_object(-1);

    CHECK(count(old_face, 0, 298) > 300);
    pieces["glb"] = glb_of("newer");
    list();
    app.read_index();
    CHECK(count(old_face, 0, 298) > 300);   // the scene was made again and its small picture was not drawn yet
    flat(cache / "tiles/newer.png", new_face);
    app.read_index();
    CHECK(count(old_face, 0, 298) == 0 && count(new_face, 0, 298) > 300);

    const Pixel own_face{40, 90, 200};
    flat(cache / "tiles/sketch.png", old_face);   // what the sketch of another one has left there: they all have that name
    flat(cache / "tiles/Environments-The Cave-Docs-sketch-sketch.png", own_face);
    pieces["glb"] = "Environments/The Cave/Docs/sketch/sketch.glb";
    list();
    app.read_index();
    CHECK(count(old_face, 0, 298) == 0 && count(own_face, 0, 298) > 300);
}

// A piece of a map that is looked at alone: a file of its own takes the place of its copy in the scene, once it is made, and the scene comes back when the piece is left.
void test_look(const fs::path& work) {
    const auto root = work / "look";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::create_directories(cache / "pieces");
    fs::create_directories(root / "Creatures");
    fs::create_directories(root / "Environments");
    for (const auto* name : {"scene", "newer"}) fs::copy_file(work / "scene.glb", cache / "glb" / (std::string(name) + ".glb"));
    write(root / "Pipeline/panel/portal.py", "");
    write(root / "Pipeline/panel/piece_look.py", R"(import pathlib, shutil, sys, time
cache = pathlib.Path(__file__).parent / 'cache'
with open(cache / 'asked.txt', 'a') as log:
    log.write(' '.join(sys.argv[1:]) + ';')
while not (cache / 'go.txt').is_file():
    time.sleep(.02)
if 'Bell' in sys.argv[1]:
    sys.exit(1)
shutil.copy(cache.parents[3] / 'blue.glb', cache / 'pieces/altar-high.glb')
)");
    auto pieces = listed("Props", glb_of("scene"), 36000, 0);
    pieces["textures"] = json::array();
    const auto look = [](const char* name, const std::string& file) { return json{{"name", name}, {"glb", "Pipeline/panel/cache/pieces/" + file + ".glb"}}; };
    const auto list = [&](const json& altar, const char* first, const json& bell) {
        pieces["scene"] = {{{"name", "Altar"}, {"triangles", 12000}, {"vertices", 7000}, {"state", "High"}, {"folder", "Environments/The Cave/Props/Altar"}, {"looks", altar}, {"look", first}},
                           {{"name", "Bell"}, {"triangles", 24000}, {"vertices", 13000}, {"state", "High"}, {"folder", "Environments/The Cave/Props/Bell"}, {"looks", bell}, {"look", "High"}}};
        write(cache / "catalog.json", index_of({entry("Environments/The Cave", "The Cave", 9, {pieces}, true)}));
    };
    list(json::array({look("High", "altar-high")}), "High", json::array({look("High", "bell-high")}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Environments/The Cave/Props");
    app.start_helpers();
    Hand hand(app);
    const auto until = [&](auto&& done) {
        for (const auto end = GetTickCount64() + 30000; !done() && GetTickCount64() < end;) {
            const auto handles = app.handles();
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, std::min<DWORD>(app.next_deadline(), 1000));
            app.poll();
            hand.frame();
        }
        return done();
    };
    CHECK(until([&] { return app.in_scene() && !app.helping(); }));
    const auto whole = app.view().camera;
    const auto middle = [&] { hand.frame(); hand.frame(); return at(hand.read(), 788, 434); };
    const auto red = [](Pixel p) { return p.r > p.b + 40; };
    const auto blue = [](Pixel p) { return p.b > p.r + 40; };
    CHECK(app.look() == nullptr && !app.bringing());
    app.show_object(0);
    CHECK(app.object() == 0 && app.look() && app.look()->name == "High" && !app.on_own_file());
    CHECK(app.bringing() && app.turning());
    CHECK(app.next_deadline() <= 1000);
    const auto near_ = app.view().camera;
    CHECK(red(middle()));   // the copy of the scene, while the file is made
    write(cache / "go.txt", "");
    CHECK(until([&] { return app.on_own_file(); }) && app.view().camera == near_ && app.object() == 0 && !app.bringing() && app.status().empty());
    CHECK(blue(middle()) && app.renderer().model()->triangles() == 12 && app.renderer().model()->objects[1].name == "Bell" && app.view().camera == near_);

    fs::copy_file(work / "level.glb", cache / "pieces/altar-low.glb");   // it gets its low: that one is shown now, from the same place; the scene is a newer file too, and waits
    const json two = json::array({look("High", "altar-high"), look("Low", "altar-low")});
    pieces["glb"] = glb_of("newer");
    list(two, "Low", json::array({look("High", "bell-high")}));
    app.read_index();
    hand.settle();
    CHECK(app.on_own_file() && app.look()->name == "Low" && app.renderer().model()->triangles() == 8 && app.view().camera == near_ && !blue(middle()) && !red(middle()));
    float button = 0;   // the buttons beside "all props": High is the first
    for (float x = 330; x < 700 && !button; x += 6) {
        hand.click(x, 60);
        if (app.object() < 0) app.show_object(0);
        else if (app.look()->name == "High") button = x;
        hand.settle();
    }
    CHECK(button > 0 && app.object() == 0 && app.on_own_file() && app.renderer().model()->triangles() == 12);
    const auto turned = app.view().camera;
    list(json::array({look("High", "altar-high"), look("Low", "altar-lower")}), "Low", json::array({look("High", "bell-high")}));
    app.read_index();
    hand.settle();
    CHECK(app.look()->name == "High" && app.renderer().model()->triangles() == 12 && app.view().camera == turned);   // the one that was picked stays
    list(two, "Low", json::array({look("High", "bell-high")}));
    app.read_index();
    app.show_look("Low");
    hand.settle();
    CHECK(app.renderer().model()->triangles() == 8);

    app.show_object(-1);
    CHECK(app.object() == -1 && app.view().camera == whole && app.bringing());   // back at once; the others come
    hand.settle();
    CHECK(!app.on_own_file() && !app.bringing() && app.renderer().model()->triangles() == 24 && app.object() == -1 && app.view().camera == whole);

    for (const int wait : {0, 1, 4, 16}) {   // a piece and at once back to all of them, however far its file has come: the scene is there again
        app.show_object(0);
        for (int i = 0; i < wait && !app.on_own_file(); ++i) { Sleep(4); app.poll(); }
        app.show_object(-1);
        hand.settle();
        CHECK(!app.renderer().away() && !app.on_own_file() && !app.bringing() && app.renderer().model()->triangles() == 24 && app.object() == -1);
    }

    app.show_object(0);
    hand.settle();
    app.show_object(1);   // from one to another whose file cannot be made: the scene shows it
    CHECK(app.object() == 0 && app.on_own_file());
    CHECK(until([&] { return !app.on_own_file() && !app.bringing(); }) && app.object() == 1 && !app.status().empty() && red(middle()));
    std::string asked;
    std::getline(std::ifstream(cache / "asked.txt"), asked);
    CHECK(asked == "Environments/The Cave/Props/Altar High;Environments/The Cave/Props/Bell High;");
    fs::copy_file(work / "blue.glb", cache / "pieces/bell-newer.glb");   // it is made again: another file
    list(two, "Low", json::array({look("High", "bell-newer")}));
    app.read_index();
    hand.settle();
    CHECK(app.on_own_file() && app.object() == 1 && about(app.renderer().model()->objects[1].box.hi.x, 3) && about(app.renderer().model()->objects[1].box.hi.y, 4) && blue(middle()));
    app.show_object(0);   // to another that has its file: this one stays until it can be drawn
    CHECK(app.object() == 1 && app.bringing());
    hand.settle();
    CHECK(app.object() == 0 && app.renderer().model()->triangles() == 8 && about(app.renderer().model()->objects[0].box.lo.x, -2.5f));
    write(cache / "pieces/altar-broken.glb", "half a file");
    list(json::array({look("High", "altar-broken")}), "High", json::array({look("High", "bell-newer")}));
    app.read_index();
    hand.settle();
    CHECK(!app.on_own_file() && !app.bringing() && app.object() == 0 && !app.status().empty() && red(middle()));
    app.show_object(-1);
    CHECK(app.view().camera == whole);

    // Render: the painted one out of doors. Not there while it is not painted, and High, Low and Painted belong to the studio
    fs::copy_file(work / "blue.glb", cache / "pieces/altar-painted.glb");
    const auto sky = [&] { hand.settle(); return apart(at(hand.read(), 320, 200), kBack) > 100; };
    app.show_object(1);
    app.show_mode(Mode::Render);
    CHECK(!app.can_render() && app.mode() == Mode::Textured && !sky());
    app.show_mode(Mode::Textured);
    app.show_object(0);
    list(json::array({look("High", "altar-high"), look("Low", "altar-low"), look("Painted", "altar-painted")}), "Low", json::array({look("High", "bell-newer")}));
    app.read_index();
    app.show_look("High");
    hand.settle();
    CHECK(app.can_render() && app.look()->name == "High" && !sky());
    float last = 706;   // the button on the right of the four
    while (last > 330 && app.mode() != Mode::Render) {
        hand.click(last -= 6, 60);
        if (app.object() < 0) app.show_object(0);
    }
    app.show_look("High");
    hand.click(last, 60);
    CHECK(app.mode() == Mode::Render && app.look()->name == "Painted" && sky() && app.on_own_file() && blue(middle()));
    app.show_mode(Mode::Textured);   // back to the studio: the look that was picked before
    CHECK(app.look()->name == "High" && !sky());
    app.show_look("Render");
    CHECK(sky() && app.look()->name == "Painted");
    app.show_look("Cinematic");
    hand.settle();
    CHECK(app.mode() == Mode::Cinematic && app.look()->name == "Painted" && app.on_own_file());
    app.show_look("Low");
    CHECK(app.mode() == Mode::Textured && app.look()->name == "Low" && !sky());
    app.show_mode(Mode::Cinematic);
    app.show_object(-1);
    CHECK(!app.can_film() && app.mode() == Mode::Textured);   // a whole place has no soft lamps round it
    app.show_mode(Mode::Render);   // the whole scene: a click takes what is seen there
    CHECK(sky() && app.can_render() && app.object() == -1);
    const auto altar = app.view().camera.place({-2, 1, .5f}, 976.f / 831);
    CHECK(app.view().camera.perspective);
    hand.click(300 + altar.x * 976, 38 + altar.y * 831);
    CHECK(app.object() == 0);
    app.show_mode(Mode::Textured);
    hand.frame();
    app.show_object(-1);
    hand.frame();
    CHECK(app.view().camera == whole);
    app.show_object(1);
    hand.settle();
    app.open("Environments/The Cave/Props");   // the row of the list on the left, pressed again
    hand.settle();
    CHECK(app.on_own_file() && app.object() == 1);
}

// The biomes in the list: their titles close and open them, a filter looks into all of them, and the closed ones are kept.
void test_groups(const fs::path& work) {
    const auto root = work / "biomes";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    std::vector<json> entries;
    for (const auto* name : {"First", "Second", "Third"}) {
        fs::copy_file(work / "red.glb", cache / "glb" / (std::string(name) + ".glb"));
        entries.push_back(entry(std::string("Creatures/Demons/") + name, name, 50 - static_cast<double>(entries.size()), {listed("00-Body", glb_of(name), 12, 2)}));
        entries.back()["group"] = entries.size() < 3 ? "Abyss" : "Graves";
    }
    write_png(root / "level.png", {8, 8, std::vector<std::uint8_t>(256, 200)});
    auto level = listed("", "", 0, 0);
    level["picture"] = "level.png";
    entries.push_back(entry("Environments/Cave", "Cave", 9, {level}, true));
    entries.back()["group"] = "Abyss";
    auto list = json::parse(index_of(entries));
    list["groups"] = {"Abyss", "Graves"};
    write(cache / "catalog.json", list.dump());
    {
        App app(root, nullptr, 1);
        app.remember(cache / "view.json");   // not there yet: every group is open
        app.read_index();
        app.open("");
        Hand hand(app);
        hand.settle();
        CHECK(app.open_id() == "Creatures/Demons/First/00-Body" && !app.folded("Creatures/Abyss") && !app.folded("Creatures/Graves"));
        const auto at_row = [&](float y) { hand.click(150, y); hand.settle(); return app.open_id(); };
        CHECK(at_row(160) == "Creatures/Demons/Second/00-Body");   // below the title of the first group: its creatures
        hand.click(150, 60);
        CHECK(app.folded("Creatures/Abyss") && app.open_id() == "Creatures/Demons/Second/00-Body");   // closed; the open model stays
        CHECK(at_row(130) == "Creatures/Demons/Third/00-Body");   // the rows of the second group moved up
        app.list_as("abyss", Order::Newest);
        CHECK(at_row(100) == "Creatures/Demons/First/00-Body" && !app.folded("Creatures/Abyss"));   // found by the filter in a closed group, which opens
        app.list_as("", Order::Newest);
        hand.click(150, 60);
        CHECK(app.folded("Creatures/Abyss") && hand.tab(2) == "Maps" && app.open_id() == "Environments/Cave" && !app.folded("Maps/Abyss"));   // each tab closes its own
        app.set_upscale(3);
    }
    App again(root, nullptr, 1);
    again.remember(cache / "view.json");
    CHECK(again.upscale() == 3);
    again.read_index();
    again.open("");
    CHECK(again.folded("Creatures/Abyss") && !again.folded("Creatures/Graves"));   // the model of the start opens no group, one that is asked for does
    again.show_area("Maps");
    again.show_area("Creatures");
    CHECK(again.folded("Creatures/Abyss"));
    again.open("Demons/Second");
    CHECK(!again.folded("Creatures/Abyss"));
}

// A picture that is let go of while a frame is put together stays until that frame is drawn: the draw list has only its address. A list with one piece twice, each with its own picture, let go of one in every frame, and the program fell.
void test_twice(const fs::path& work) {
    const auto root = work / "twice";
    const std::string file = "Pipeline/panel/cache/glb/one.glb", said = "Pipeline/panel/cache/twice.json";
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / file, fs::copy_options::overwrite_existing);
    for (const auto* name : {"first.png", "second.png", "third.png"}) write_png(root / name, {8, 8, std::vector<std::uint8_t>(256, 200)});
    const auto list = [&](const char* a, const char* b) {
        std::vector<json> rows{listed("00-Body", file, 12, 2), listed("00-Body", file, 12, 2)};
        rows[0]["picture"] = a;
        rows[1]["picture"] = b;
        write(root / said, index_of({entry("Creatures/Demons/First", "First", 50, rows)}));
    };
    list("first.png", "second.png");
    App::index_file = said;   // --list
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body");
    for (const int frames : {2, 60, 0}) CHECK(picture_of(app, 1200, 700, frames).width == 1200);
    list("third.png", "third.png");   // and a row that gets another picture
    app.read_index();
    CHECK(picture_of(app, 1200, 700, 30).width == 1200 && picture_of(app, 1200, 700, 0).width == 1200);
    App::index_file.clear();
}

// The two columns close to a strip and open again, by their button and by their keys, in every tab; what is looked at stays as it was. And a model that is written again under its own name is read again.
void test_sides(const fs::path& work) {
    const auto root = work / "sides";
    const auto cache = root / "Pipeline/panel/cache";
    const std::string file = "Creatures/Demons/First/Docs/sketch/sketch.glb";
    fs::create_directories((root / file).parent_path());
    fs::create_directories(root / "Environments");
    fs::copy_file(work / "red.glb", root / file);
    const auto list = [&](double time) {
        auto one = entry("Creatures/Demons/First", "First", time, {listed("00-Body", file, 12, 2)});
        one["models"][0]["time"] = time;
        write(cache / "catalog.json", index_of({one}));
    };
    list(50);
    for (const auto& [width, height] : {std::pair{1616, 869}, {944, 484}}) {   // the second: the inside of the smallest window
        fs::remove(cache / "view.json");
        float wide = 0;
        {
            App app(root, nullptr, 1);
            app.remember(cache / "view.json");
            app.read_index();
            app.open("");
            Hand hand(app, width, height);
            hand.settle();
            const float w = width + 66.f, middle = height / 2.f;
            const auto open = [&](const char* name) { const auto* b = ImGui::FindWindowByName(name); return b && b->Active; };
            const auto chord = [&](ImGuiKey k, bool alt = false) {
                auto& io = ImGui::GetIO();
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                if (alt) io.AddKeyEvent(ImGuiMod_Alt, true);
                hand.key(k);
                io.AddKeyEvent(ImGuiMod_Ctrl, false);
                io.AddKeyEvent(ImGuiMod_Alt, false);
                hand.frame();
            };
            const auto camera = [&] { const auto& c = app.view().camera; return std::array{c.yaw, c.pitch, c.zoom, c.target.x, c.target.y, c.target.z}; };
            CHECK(app.list_open() && app.panel() && open("list") && open("data"));
            hand.raw_move(w / 2, middle);
            hand.button(0, true);
            hand.raw_move(w / 2 + 40, middle + 20);
            hand.button(0, false);
            const auto stood = camera();
            hand.activity(0);   // pressed again: it closes
            CHECK(!app.list_open() && app.panel() && !open("list"));
            hand.activity(5);
            CHECK(app.work_shown() && open("work") && !open("list") && app.area() == "Creatures");
            hand.activity(0);
            CHECK(app.list_open() && !app.work_shown() && open("list"));
            chord(ImGuiKey_B);
            CHECK(!app.list_open() && app.panel());
            chord(ImGuiKey_B);
            chord(ImGuiKey_B, true);
            CHECK(app.list_open() && !app.panel() && !open("data"));
            chord(ImGuiKey_B, true);
            CHECK(app.panel() && open("data") && app.below_open());
            chord(ImGuiKey_J);
            CHECK(!app.below_open());
            chord(ImGuiKey_J);
            CHECK(app.below_open());
            hand.key(ImGuiKey_F2);
            CHECK(!app.list_open() && app.panel());
            hand.key(ImGuiKey_F4);   // one is open: both close
            CHECK(!app.list_open() && !app.panel() && !open("list") && !open("data"));
            CHECK(camera() == stood);
            hand.key(ImGuiKey_F4);
            CHECK(app.list_open() && app.panel());
            hand.key(ImGuiKey_F3);
            CHECK(app.list_open() && !app.panel() && camera() == stood);
            hand.key(ImGuiKey_F3);
            hand.settle();
            for (const bool of_list : {true, false}) {   // by its arrow: the small one closes it, and the whole strip opens it
                const auto shown = [&] { return of_list ? app.list_open() : app.panel(); };
                const auto press = [&](bool foot) {
                    const auto f = frame_of({w, height + 31.f}, 1, app.sides(), kRow, 2, true);
                    const auto& grip = of_list ? f.list_grip : f.panel_grip;
                    hand.raw_move(grip.at.x + grip.size.x / 2, foot ? grip.end().y - 20 : grip.at.y + grip.size.y / 2);
                    hand.button(0, true);
                    hand.button(0, false);
                    hand.raw_move(w / 2, middle);
                    hand.settle();
                };
                press(false);
                CHECK(!shown() && (of_list ? app.panel() : app.list_open()) && !open(of_list ? "list" : "data") && open(of_list ? "grip of the list" : "grip of the data") && camera() == stood);
                press(true);
                CHECK(shown() && open(of_list ? "list" : "data") && camera() == stood);
                hand.key(of_list ? ImGuiKey_F2 : ImGuiKey_F3);   // the keys and the arrows are of one state
                hand.settle();
                press(true);
                CHECK(app.list_open() && app.panel());
            }
            hand.key(ImGuiKey_F3);
            hand.settle();
            for (const auto* area : {"Players", "Maps", "VFX", "Items", "Creatures"}) {   // also where there is nothing to open
                app.show_area(area);
                hand.key(ImGuiKey_F2);
                hand.settle();
                CHECK(!app.list_open());
                hand.key(ImGuiKey_F2);
                hand.settle();
                CHECK(app.list_open());
            }
            app.show_area("Players");
            app.show_moves(true);
            hand.settle();
            hand.key(ImGuiKey_F4);
            hand.settle();
            CHECK(!app.list_open() && !app.panel());
            app.show_moves(false);
            app.show_area("Creatures");
            hand.settle();
            const Sides all;   // an edge is pulled: the block follows the mouse, and stays so wide
            const auto f = frame_of({w, height + 31.f}, 1, all, kRow, true, true);
            app.show_sides(true, true);
            hand.settle();
            hand.raw_move(f.list.end().x + 2, middle);
            hand.button(0, true);
            hand.raw_move(f.list.end().x + 42, middle);
            hand.button(0, false);
            wide = app.sides().list_wide;
            const auto pulled = frame_of({w, height + 31.f}, 1, app.sides(), kRow, true, true);   // also where the window is too narrow for both sides
            CHECK(std::abs(pulled.list.size.x - f.list.size.x - 40) < 3 && app.sides().panel_wide == kPanelWide);
            app.show_sides(false, false);
        }
        App again(root, nullptr, 1);
        again.remember(cache / "view.json");
        CHECK(!again.list_open() && !again.panel() && std::abs(again.sides().list_wide - wide) < 1 && wide > 338);
    }
    for (const float scale : {1.f, 1.25f, 1.5f, 2.f})   // the blocks lie side by side, with the gap of the engine between them, in whole pixels
        for (const ImVec2 size : {ImVec2{960, 540}, {1920, 1040}, {2560, 1400}, {3840, 2080}})
            for (int which = 0; which < 8; ++which) {
                const Sides sides{(which & 1) != 0, (which & 2) != 0, (which & 4) != 0};
                const float gap = std::round(kGap * scale);
                const auto f = frame_of(size, scale, sides, std::round(kRow * scale), true, true);
                CHECK(f.list.there() == sides.list && f.below.there() == sides.below && f.panel.there() == sides.panel && f.model.size.x >= 120 * scale && f.model.size.y > 200);
                CHECK(f.model.at.x == (sides.list ? f.list.end().x : f.list_grip.end().x) + gap && (sides.list || f.list_grip.at.x == f.activity.end().x) && (!sides.list || f.list.at.x == f.activity.end().x));
                CHECK(!sides.panel || f.model.size.x == 120 * scale || (f.panel.at.x == f.model.end().x + gap && f.panel.end().x == size.x - gap));
                CHECK(!sides.below || (f.below.at.y == f.model.end().y + gap && f.below.end().y == f.status.at.y && f.below.size.x == f.model.size.x));
                CHECK(f.status.end().y == size.y);
                for (const auto& [grip, open] : {std::pair{&f.list_grip, sides.list}, {&f.panel_grip, sides.panel}}) {   // the arrows of the sides
                    CHECK(grip->size.x == std::round(kGrip * scale) && grip->size.y == (open ? std::round(kGripHigh * scale) : f.status.at.y));
                    CHECK(!open || (grip->at.x >= f.model.at.x && grip->end().x <= f.model.end().x && grip->at.y > std::round(kRow * scale) && grip->end().y < f.model.end().y));
                }
                for (const auto* b : {&f.activity, &f.list, &f.model, &f.below, &f.panel, &f.status}) CHECK(b->at.x == std::floor(b->at.x) && b->size.y == std::floor(b->size.y));
            }

    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    hand.drag(0, 700, 300, 760, 320);
    hand.settle();
    const auto yaw = app.view().camera.yaw;
    const auto seen = [&] { return at(hand.read(), 788, 435); };
    const auto before = seen();
    fs::copy_file(work / "blue.glb", root / file, fs::copy_options::overwrite_existing);
    app.read_index();
    hand.settle();
    CHECK(apart(seen(), before) < 6);   // the list says nothing new of it
    list(60);
    app.read_index();
    hand.settle();
    const auto after = seen();
    CHECK(before.r > before.b + 60 && after.b > after.r + 60 && app.view().camera.yaw == yaw);
}

// What is being made now: the notes of now.py that count, how they are said, and where their signs are and lead to.
void test_one_row(const fs::path& work) {   // what was open as a live state of its own stays open when that has gone into the row of its model: the selection, the camera and the area
    const auto root = work / "one-row";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    for (const char* name : {"red", "blue"}) fs::copy_file(work / (std::string(name) + ".glb"), cache / "glb" / (std::string(name) + ".glb"), fs::copy_options::overwrite_existing);
    auto live = listed("Male@live", glb_of("blue"), 12, 0);
    live["variant"] = "live";
    const auto list = [&](const std::vector<json>& models) {
        auto human = entry("Races/Humans", "Human", 10, models);
        human["area"] = "Players";
        write(cache / "catalog.json", index_of({entry("Creatures/Demons/First", "First", 20, {listed("00-Body", glb_of("red"), 12, 0)}), human}));
    };
    list({listed("Female", glb_of("red"), 12, 0), listed("Male", glb_of("red"), 12, 0), live});
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Races/Humans/Male@live");
    Hand hand(app);
    hand.settle();
    CHECK(app.open_id() == "Races/Humans/Male@live" && app.renderer().model());
    app.view().camera.yaw = .7f;
    list({listed("Female", glb_of("red"), 12, 0), listed("Male", glb_of("blue"), 12, 0)});
    app.read_index();
    hand.settle();
    CHECK(app.open_id() == "Races/Humans/Male" && app.area() == "Players" && app.renderer().model() && about(app.view().camera.yaw, .7f));
    CHECK(find(app.library(), "Races/Humans/Male@live").model->piece == "Male" && !find(app.library(), "Races/Nobody/@live").model && find(app.library(), "Demons/First/@live").model->piece == "00-Body");
}

void test_aside(const fs::path& work) {   // while a high is generated the card is the generator's; afterwards everything is as it was
    const auto root = work / "aside", cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/red.glb", fs::copy_options::overwrite_existing);
    fs::copy_file(work / "blue.glb", cache / "glb/blue.glb", fs::copy_options::overwrite_existing);
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/First", "First", 9, {listed("00-Body", glb_of("red"), 12, 0)}), entry("Creatures/Demons/Second", "Second", 8, {listed("00-Body", glb_of("blue"), 12, 0)})}));
    const auto clock = static_cast<double>(std::time(nullptr));
    const Job high{"Creatures/Demons/Second", "high", "the high is generated from its picture", {"Shoulder-Plate"}, 850, clock - 312, false, {}};
    {
        App app(root, nullptr, 1);
        app.read_index();
        app.open("Demons/First");
        Hand hand(app);
        hand.settle();
        app.playing = false;
        app.view().camera.yaw += .4f;
        app.view().camera.zoom = 1.3f;
        hand.settle();
        const auto works = [&](std::vector<Job> jobs) { app.pretend(jobs); for (int i = 0; i < 300 && app.jobs().size() != jobs.size(); ++i) { Sleep(5); app.poll(); } hand.settle(); };
        const auto camera = app.view().camera;
        const auto open = app.open_id();
        const auto middle = [&] {   // the model without the lines of what is at work round it
            const auto all = hand.read();
            std::vector<std::uint8_t> out;
            for (int y = all.height * 2 / 5; y < all.height * 3 / 5; ++y) out.insert(out.end(), all.rgba.begin() + (std::ptrdiff_t(y) * all.width + all.width * 2 / 5) * 4, all.rgba.begin() + (std::ptrdiff_t(y) * all.width + all.width * 3 / 5) * 4);
            return out;
        };
        const auto before = middle();
        works({high});
        CHECK(!app.aside() && app.renderer().drawn());   // a run without a window, for a picture: never by itself
        app.allow_aside(true);
        auto other = high;
        other.step = "bake", other.what = "the maps are baked";
        works({other});
        CHECK(!app.aside());
        other = high;
        other.waiting = true;
        works({other});
        CHECK(!app.aside());
        other = high;
        other.what = "its hands are being repaired";
        works({other});
        CHECK(!app.aside() && !app.renderer().away());

        works({high});
        CHECK(app.aside() && app.renderer().away() && !app.animating() && !app.signs());
        CHECK(middle() != before && app.open_id() == open);
        app.write_aside();
        auto said = json::parse(std::ifstream(cache / "aside.json"));
        CHECK(said["format"] == "uz.aside/1" && said["aside"] == true && said["pid"] == GetCurrentProcessId() && std::abs(said["time"].get<double>() - clock) < 600);
        works({});
        CHECK(!app.aside() && !app.renderer().away() && app.renderer().model() && app.open_id() == open && app.view().camera == camera);
        CHECK(middle() == before);
        app.write_aside();
        said = json::parse(std::ifstream(cache / "aside.json"));
        CHECK(said["aside"] == false);

        works({high});   // the owner needs it now: it is theirs, also when the note is read again
        CHECK(app.aside());
        app.use_now();
        hand.settle();
        works({high, other});
        CHECK(!app.aside() && !app.renderer().away() && middle() == before);
        app.let_aside(false);
        CHECK(!app.steps_aside());
    }

    App second(root, nullptr, 1);   // what is clicked in the list comes by itself
    second.read_index();
    second.open("Demons/First");
    second.allow_aside(true);
    Hand on(second);
    on.settle();
    const auto open = second.open_id();
    second.let_aside(true);
    second.pretend({high});
    for (int i = 0; i < 300 && !second.aside(); ++i) { Sleep(5); second.poll(); }
    on.settle();
    CHECK(second.aside());
    second.open("Demons/Second");
    on.settle();
    CHECK(!second.aside() && !second.renderer().away() && second.open_id() != open);
}

void test_foot(const fs::path& work) {   // every message of the window is in the line at its foot; nothing lies on anything else, however narrow the window is
    for (int room = 0; room < 1400; room += 7) {
        std::vector<Cell> cells;
        for (const auto& [rank, whole, least] : {std::tuple{0, 90.f, 0.f}, {2, 700.f, 180.f}, {4, 300.f, 110.f}, {3, 80.f, 0.f}, {8, 200.f, 110.f}, {12, 120.f, 0.f}}) {
            cells.push_back({.rank = rank, .least = least});
            cells.back().whole = whole;
        }
        share_foot(cells, static_cast<float>(room), 20);
        float used = 0;
        for (const auto& c : cells) {
            CHECK(c.wide == 0 || (c.wide >= (c.least > 0 ? c.least : c.whole) && c.wide <= c.whole));
            if (c.wide > 0) used += c.wide + (used > 0 ? 20 : 0);
        }
        CHECK(used <= static_cast<float>(room) && (room < 90 || cells[0].wide == 90) && (room < 290 || cells[1].wide >= 180));
    }
    const auto root = work / "foot";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/red.glb", fs::copy_options::overwrite_existing);
    auto human = entry("Races/Humans", "Human", 8, {listed("Male", glb_of("red"), 12, 0)});
    human["area"] = "Players";
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/First", "First", 9, {listed("00-Body", glb_of("red"), 12, 0)}), human}));
    const auto clock = static_cast<double>(std::time(nullptr));
    const std::string words = "The right hand was made again and now holds the whip", note = "new: the hand, the grip and the belt; still old: the legs, the feet and the bust, which are being made again now";
    for (const int width : {1000, 1920}) {
        App app(root, nullptr, 1);
        app.read_index();
        app.open("Demons/First");
        Hand hand(app, width - 66, 640);
        hand.settle();
        app.playing = false;
        const auto cell = [&](const std::string& name) { for (const auto& c : app.foot()) if (c.name == name && c.wide > 0) return c; return Cell{}; };
        const auto apart_ = [&] {   // from the left to the right, none on another one, none outside
            std::vector<Cell> seen;
            for (const auto& c : app.foot()) if (c.wide > 0) seen.push_back(c);
            std::sort(seen.begin(), seen.end(), [](const Cell& a, const Cell& b) { return a.at.x < b.at.x; });
            bool good = !seen.empty() && seen.front().at.x >= 0 && seen.back().at.x + seen.back().wide <= width;
            for (std::size_t i = 1; i < seen.size(); ++i) good &= seen[i - 1].at.x + seen[i - 1].wide + 8 < seen[i].at.x;
            return good;
        };
        hand.frame();
        CHECK(cell("work").text == "nothing at work now" && cell("message").text.empty() && cell("job").text.empty() && apart_());
        app.pretend({{"Races/Humans", "high", "his hands are being repaired", {}, 100, clock - 50, false, {}}, {"Creatures/Demons/First", "paint", "the paint is made", {}, 0, clock - 5, false, {}}});
        for (int i = 0; i < 300 && app.jobs().size() < 2; ++i) { Sleep(5); app.poll(); }
        hand.settle();
        CHECK(cell("work").text == "2 at work" && cell("job").text.starts_with("Human: his hands are being repaired") && cell("job").share > .4f && apart_());
        Pointed shown{7, app.open_id(), "textured", "", words, note};
        shown.time = -1;
        app.take_pointed(shown);
        hand.settle();
        app.take_pointed(shown);
        hand.frame();
        const auto told = cell("message");
        CHECK(told.text.starts_with(words) && told.text.ends_with(note) && apart_());
        CHECK(width > 1500 ? told.wide > 600 : told.drawn.ends_with("\xe2\x80\xa6") && told.drawn.size() < told.text.size());   // cut, the whole of it is in its tip
        const auto before = hand.raw_read();
        hand.raw_move(told.at.x + 40, before.height - 10.f);
        for (int i = 0; i < 40; ++i) hand.frame(.05f);
        const auto after = hand.raw_read();
        int changed = 0;   // over the line: the tip
        for (int y = before.height - 160; y < before.height - 30; ++y) for (int x = 60; x < std::min(width, 700); ++x) changed += apart(at(before, x, y), at(after, x, y)) > 60;
        CHECK(width > 1500 || changed > 200);   // what is there whole needs none
        const auto job = cell("job");
        CHECK(job.wide > 0);
        hand.raw_click(job.at.x + 10, before.height - 10.f);   // it goes there
        hand.settle();
        CHECK(app.open_id() == "Races/Humans/Male" && app.area() == "Players");
    }
}

// "Para ver": the items of Pipeline/panel/to_see.py, laid and answered while the window is open, by the mouse, with the time running and the saving on.
void test_to_see(const fs::path& work) {
    const auto root = work / "to-see";
    fs::remove_all(root);
    const auto cache = root / "Pipeline/panel/cache", folder = cache / "to_see";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/red.glb");
    auto beast = listed("00-Body", glb_of("red"), 12, 0), mule = beast;
    beast["process"] = mule["process"] = {step("concept", "done"), step("source", "next")};
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 9, {beast}), entry("Creatures/Demons/Mule", "Mule", 8, {mule})}));
    write_png(root / "paint.png", Picture{8, 4, std::vector<std::uint8_t>(128, 200)});
    const auto clock = static_cast<double>(std::time(nullptr));
    const auto lay = [&](const std::string& key, long long version, const std::string& model, const std::string& tab, double ago) {
        write(folder / (key + ".json"), json{{"format", "uz.to_see/1"}, {"version", version}, {"title", "Pintura de " + key}, {"model", model}, {"piece", ""}, {"tab", tab}, {"picture", "paint.png"}, {"ready", clock - ago}, {"look", "O peito e as mãos."}}.dump());
    };
    CHECK(read_to_see(folder).empty());

    App app(root, nullptr, 1);
    app.remember(root / "layout.json");
    app.read_index();
    app.open("Demons/Beast");
    Hand hand(app);
    hand.settle();
    app.playing = false;
    const auto run = [&](int frames) { for (int i = 0; i < frames; ++i) { app.poll(); hand.frame(1 / 60.f); } };
    const auto press = [&](float x, float y) {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y);
        run(3);
        io.AddMouseButtonEvent(0, true);
        run(4);
        io.AddMouseButtonEvent(0, false);
        run(3);
        hand.settle();
    };
    const auto look = [&] { Sleep(1100); run(2); hand.settle(); run(2); };   // the window looks once a second
    const auto on = [&](const std::string& key, const std::string& what) {
        for (const auto& p : app.to_see_presses()) if (p.key == key && p.what == what) return press((p.lo.x + p.hi.x) / 2, (p.lo.y + p.hi.y) / 2);
        throw std::runtime_error("no " + what + " on " + key);
    };
    const auto keys = [&] { std::string all; for (const auto& i : app.to_see()) all += i.key + ' '; return all; };
    const auto answered = [&](const std::string& name) { std::ifstream in(folder / "answers" / (name + ".json"), std::ios::binary); return in ? json::parse(in) : json(); };

    press(28, 277);
    CHECK(app.to_see_shown() && !app.work_shown() && app.to_see().empty() && app.to_see_presses().empty());   // one line says that nothing waits
    lay("beast", 5, "Creatures/Demons/Beast", "model", 90);
    lay("mule", 6, "Creatures/Demons/Mule", "process", 30);
    lay("lost", 7, "Creatures/Demons/Lost", "model", 900);
    write(folder / "half.json", "{\"format\": \"uz.to_see/1\", \"ver");
    look();
    CHECK(keys() == "mule beast lost " && app.to_see_presses().size() == 9);   // without a restart, the newest first
    on("lost", "open");
    CHECK(app.open_id() == "Creatures/Demons/Beast/00-Body" && app.to_see().size() == 3);   // what is not in the list opens nothing and breaks nothing
    on("mule", "open");
    CHECK(app.open_id() == "Creatures/Demons/Mule/00-Body" && app.in_process() && app.to_see_shown() && app.to_see().size() == 3);   // to see it is no answer

    on("mule", "aceito");
    CHECK(keys() == "beast lost ");
    auto said = answered("mule-6");
    CHECK(said["format"] == "uz.seen/1" && said["answer"] == "aceito" && said["why"] == "" && said["key"] == "mule" && said["version"] == 6 && said["time"].get<double>() >= clock);
    look();
    CHECK(keys() == "beast lost ");   // its file still lies there

    on("beast", "refazer");
    CHECK(app.to_see().size() == 2 && app.to_see_presses().size() == 8);   // the field and its button
    on("beast", "enviar");
    CHECK(app.to_see().size() == 2 && !fs::exists(folder / "answers/beast-5.json"));   // not without a word
    on("beast", "refazer");
    CHECK(app.to_see_presses().size() == 6);   // changed their mind
    on("beast", "refazer");
    ImGui::GetIO().AddInputCharactersUTF8("a mão está lisa");
    run(3);
    on("beast", "enviar");
    said = answered("beast-5");
    CHECK(keys() == "lost " && said["answer"] == "refazer" && said["why"] == "a mão está lisa" && said["title"] == "Pintura de beast");

    lay("beast", 8, "Creatures/Demons/Beast", "model", 1);   // made again
    look();
    CHECK(keys() == "beast lost ");
    on("beast", "refazer");
    ImGui::GetIO().AddInputCharactersUTF8("ainda lisa");
    run(3);
    lay("beast", 9, "Creatures/Demons/Beast", "model", 0);   // a newer one comes while the reason is written: it was about the older
    look();
    CHECK(app.to_see().size() == 2 && app.to_see_presses().size() == 6 && !fs::exists(folder / "answers/beast-8.json"));
    on("beast", "refazer");
    ImGui::GetIO().AddInputCharactersUTF8("o olho");
    run(3);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
    run(2);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
    run(2);
    CHECK(keys() == "lost " && answered("beast-9")["why"] == "o olho" && fs::exists(cache / "glb/red.glb") && read_to_see(folder).size() == 1);
    on("lost", "aceito");
    look();
    CHECK(app.to_see().empty() && app.to_see_presses().empty() && app.to_see_shown());
    press(28, 277);
    CHECK(!app.to_see_shown());   // pressed again it closes
}

void test_now(const fs::path& work) {
    const auto root = work / "now";
    const auto cache = root / "Pipeline/panel/cache";
    const auto clock = static_cast<double>(std::time(nullptr));
    const auto note = [&](const char* name, const std::string& item, const char* step, const char* what, const std::vector<std::string>& pieces, double since, bool waiting = false, json about = nullptr, double left = 600, int pid = 0) {
        write(cache / "now" / name, json{{"format", "uz.now/1"}, {"item", item}, {"step", step}, {"what", what}, {"pieces", pieces}, {"about", about}, {"waiting", waiting}, {"since", clock - since}, {"until", clock + left}, {"pid", pid}}.dump());
    };
    const std::string cave = "Environments/Cave";
    CHECK(read_jobs(cache / "now", clock).empty() && count_of({}) == "nothing at work now");
    note("queue.json", cave, "high", "in the queue", {"BeamA", "Bell", "BeamB", "Altar"}, 300, true);
    note("card.json", cave, "high", "waits for the card", {"BeamB"}, 20, true);
    note("high.json", cave, "high", "the high is made", {"Altar"}, 72, false, 144, 600, static_cast<int>(GetCurrentProcessId()));
    note("other.json", "", "low_uv", "the low is made", {"slab"}, 3700);
    note("over.json", cave, "paint", "over long ago", {}, 900, false, nullptr, -1);
    note("dead.json", cave, "paint", "its program was stopped", {}, 9, false, nullptr, 600, 0x7ffffffe);
    write(cache / "now/half.json", "{\"format\": \"uz.now/1\", \"it");
    write(cache / "now/high.json.7.part", "{}");
    const auto jobs = read_jobs(cache / "now", clock);
    CHECK(jobs.size() == 4 && jobs[0].pieces[0] == "slab" && jobs[1].what == "the high is made" && !jobs[1].waiting && jobs[2].what == "waits for the card" && jobs[3].waiting);
    CHECK(jobs[3].pieces == std::vector<std::string>({"BeamA", "Bell"}));   // the others are worked on, or wait by themselves
    CHECK(count_of(jobs) == "2 at work, 3 in the queue" && count_of({jobs[3]}) == "2 in the queue" && count_of({jobs[0]}) == "1 at work");
    CHECK(line_of(jobs[1], clock) == "High: Altar, 1:12" && line_of(jobs[0], clock) == "Low: slab, 1:01:40" && line_of(jobs[2], clock) == "BeamB: waits for the card, 0:20" && line_of(jobs[3], clock) == "2 in the queue, 5:00");
    CHECK(about(share_of(jobs[1], clock), .5f) && about(share_of(jobs[1], clock + 1000), .95f) && share_of(jobs[0], clock) == 0 && share_of(jobs[3], clock) == 0);   // no share where nobody knows the time
    CHECK(makes(jobs[3], "Beam A") && !makes(jobs[3], "Beam B") && pieces_of({"", "", "", {"A", "B", "C", "D"}}) == "A, B +2");

    fs::create_directories(cache / "glb");
    fs::copy_file(work / "scene.glb", cache / "glb/scene.glb");
    fs::copy_file(work / "red.glb", cache / "glb/red.glb");
    auto level = listed("Level", glb_of("scene"), 24, 0), pieces = listed("Props", glb_of("scene"), 24, 0), body = listed("00-Body", glb_of("red"), 12, 0);
    level["process"] = {step("concept", "done"), step("high", "working"), step("low_uv", "waiting"), step("level", "waiting")};
    pieces["scene"] = {{{"name", "Altar"}, {"triangles", 12}, {"vertices", 24}, {"state", "Pre-high"}, {"share", .1}}, {{"name", "Bell"}, {"triangles", 12}, {"vertices", 24}, {"state", "Pre-high"}, {"share", .1}}};
    auto paint = step("paint", "working");
    paint["materials"] = {{{"name", "Hide"}, {"state", "done"}}, {{"name", "Horn"}, {"state", "now"}, {"since", clock - 30}}};
    body["process"] = {step("concept", "done"), step("source", "done"), paint};
    const auto list = [&] {
        auto all = json::parse(index_of({entry("Creatures/Demons/Beast", "Beast", 9, {body}), entry(cave, "Cave", 8, {level, pieces}, true)}));
        all["groups"] = {"Abyss"};
        for (auto& e : all["entries"]) e["group"] = "Abyss";
        write(cache / "catalog.json", all.dump());
    };
    list();
    const auto before = read_library(cache / "catalog.json");
    CHECK(step_of(before.entries[0].models[0], "high") == 1 && step_of(before.entries[1].models[0], "engine") == 3 && step_of(before.entries[1].models[0], "rig") == -1);
    const auto paints = paints_of(before, clock);
    CHECK(paints.size() == 1 && paints[0].item == "Creatures/Demons/Beast" && line_of(paints[0], clock) == "painting Horn, 0:30" && paints_of(before, clock + 900).empty());

    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Beast");
    Hand hand(app);
    hand.settle();
    CHECK(app.jobs().size() == 5 && app.turning() && app.signs() && app.changes().empty() && app.next_deadline() <= 1000);
    app.playing = false;
    for (int i = 0; i < 3; ++i) hand.frame();
    CHECK(!app.wants_frame() && !app.animating() && app.signs());   // only the signs ask for the next picture
    const auto cell = [&](const std::string& name) { for (const auto& c : app.foot()) if (c.name == name && c.wide > 0) return c; return Cell{}; };
    CHECK(cell("work").text == count_of(app.jobs()) && cell("work").sign == 1 && !cell("job").text.empty() && cell("job").share >= 0 && cell("version").text.starts_with("UzCatalog "));
    const auto top = [&] {   // the sign in the line at the foot, as it is now
        const auto all = app.renderer().read_back(hand.screen);
        std::vector<std::uint8_t> out;
        for (int y = all.height - 26; y < all.height; ++y) for (int x = 8; x < 30; ++x) out.push_back(all.rgba[(std::size_t(y) * all.width + x) * 4]);
        return out;
    };
    std::set<std::vector<std::uint8_t>> stages;
    const auto* model_picture = app.renderer().drawn();
    for (int i = 0; i < 12; ++i) { hand.frame(1 / 60.f); stages.insert(top()); }
    CHECK(stages.size() == 12 && app.renderer().drawn() == model_picture);   // each picture shows it a little further on, not five of them a second
    app.open_shot({"Paint", "paint.png", 4, 4});   // over the whole window
    CHECK(app.turning() && !app.signs());
    hand.settle();
    hand.key(ImGuiKey_Escape);
    CHECK(app.signs());
    const auto first_card = [&] { hand.activity(5); hand.click(150, 50); hand.settle(); return app.open_id(); };
    fs::remove(cache / "now/other.json");   // it would come first and leads nowhere
    Sleep(1100);
    app.poll();
    hand.settle();
    CHECK(app.jobs().size() == 4 && first_card() == cave + "/Props" && app.area() == "Maps" && !app.in_process());   // to the scene that has the piece

    pieces["scene"][0].update({{"state", "High"}, {"share", .3}});
    level["process"][1]["state"] = "done";
    list();
    app.read_index();
    CHECK(app.changes().size() == 2 && std::any_of(app.changes().begin(), app.changes().end(), [](const Change& c) { return c.piece == "Altar" && c.text == "high ready"; }));
    CHECK(std::any_of(app.changes().begin(), app.changes().end(), [](const Change& c) { return c.piece.empty() && c.text == "high ready"; }));
    app.read_index();
    CHECK(app.changes().size() == 2);   // said once
    hand.settle();
    const auto label = [&] {   // the light green one below the piece that has just passed a step
        hand.settle();
        const auto screen = hand.read();
        int found = 0;
        for (int y = 40; y < hand.height; ++y) for (int x = 300; x < 1276; ++x) found += apart(at(screen, x, y), {134, 200, 142}) < 6;
        return found;
    };
    CHECK(label() > 300);
    const auto sign = [&] {   // the bright part of a sign at the right end of the first title
        hand.settle();
        const auto screen = hand.read();
        int found = 0;
        for (int y = 46; y < 74; ++y) for (int x = 200; x < 290; ++x) found += apart(at(screen, x, y), {137, 185, 239}) < 30;
        return found;
    };
    hand.activity(2);
    CHECK(!app.work_shown() && sign() == 0);
    hand.click(150, 60);
    CHECK(app.folded("Maps/Abyss") && sign() > 5);   // seen on the closed group too

    fs::remove_all(cache / "now");
    write(cache / "now/late.json", "{}");
    body["process"][2]["materials"] = json::array();
    list();
    app.read_index();
    CHECK(app.jobs().empty() && !app.turning() && !app.signs() && sign() == 0);   // nothing turns any more
}

// The list, its small pictures and the pictures of a step are read beside the drawing: what was there stays until the next is there, and a picture without a window waits for all of it.
void test_beside(const fs::path& work) {
    const auto root = work / "beside";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/red.glb");
    const auto colour = [](std::uint8_t r, std::uint8_t g, std::uint8_t b, int side) {
        Picture p{side, side, {}};
        for (int i = 0; i < side * side; ++i) p.rgba.insert(p.rgba.end(), {r, g, b, 255});
        return p;
    };
    constexpr int kBeasts = 9, kPictures = 14;
    for (int i = 0; i < kBeasts; ++i) fs::create_directories(root / ("Creatures/Demons/Beast " + std::to_string(i)) / "review");
    json shots = json::array();
    for (int i = 0; i < kPictures; ++i) {
        const auto name = "Creatures/Demons/Beast 0/review/" + std::to_string(i) + ".png";
        write_png(root / name, colour(250, 0, 250, 1500));
        shots.push_back({{"name", std::to_string(i)}, {"path", name}, {"width", 1500}, {"height", 1500}});
    }
    const auto list = [&](const std::string& state, const std::string& last) {
        std::vector<json> all;
        for (int i = 0; i < kBeasts; ++i) {
            auto body = listed("00-Body", glb_of("red"), 12, 0);
            body["picture"] = "Creatures/Demons/Beast " + std::to_string(i) + "/preview.png";
            body["process"] = {step("concept", "done"), step("source", state.c_str())};
            if (!i) body["process"][0]["pictures"] = shots;
            all.push_back(entry("Creatures/Demons/Beast " + std::to_string(i), i == kBeasts - 1 ? last : "Beast " + std::to_string(i), 50 - i, {body}));
        }
        write(cache / "catalog.json", index_of(all));
    };
    for (int i = 0; i < kBeasts; ++i) write_png(root / ("Creatures/Demons/Beast " + std::to_string(i) + "/preview.png"), colour(0, 250, 250, 900));
    list("working", "Beast 8");

    const auto count = [](const Picture& p, Pixel of) {
        int found = 0;
        for (int y = 0; y < p.height; y += 3) for (int x = 0; x < p.width; x += 3) found += apart(at(p, x, y), of) < 9;
        return found;
    };
    const Pixel tiny{0, 250, 250}, large{250, 0, 250};
    int whole = 0;
    for (int round = 0; round < 3; ++round) {   // the same picture each time, however long the reading takes
        App app(root, nullptr, 1);
        app.read_index();
        app.open("Demons/Beast 0");
        app.show_tab(Tab::Process);
        app.show_step(0);
        const auto p = picture_of(app, 1600, 900);
        const int here = count(p, large);
        CHECK(app.settled() && count(p, tiny) > kBeasts * 200 && here > 40000 && (!round || here == whole));
        whole = here;
    }

    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Beast 0");
    Hand hand(app);
    hand.settle();
    app.show_tab(Tab::Process);
    app.show_step(0);
    hand.settle();
    const auto before = count(hand.read(), tiny);
    const auto* old = &app.library();
    const auto kept = app.library().entries.back().name;
    list("done", "Changed");
    app.read_index(true);
    CHECK(!app.settled() && app.helping() && &app.library() == old && app.library().entries.back().name == kept && app.changes().empty());   // it is only being read
    list("done", "Changed twice");
    app.read_index(true);   // and once more, before the first one has taken its place
    hand.settle();
    CHECK(app.library().entries.back().name == "Changed twice" && app.changes().size() == kBeasts);   // each change is said once
    CHECK(app.open_id() == "Creatures/Demons/Beast 0/00-Body" && app.in_process() && app.step() == 0);
    const auto* shown = &app.library();
    list("done", "Changed twice");
    app.read_index(true);   // written again as it was: nothing takes its place
    settle(app);
    CHECK(&app.library() == shown && app.changes().size() == kBeasts);
    write(cache / "catalog.json", "{\"format\"");   // it is being written
    app.read_index(true);
    hand.settle();
    CHECK(app.library().entries.size() == kBeasts && app.status().empty());

    list("done", "Changed");
    write_png(root / "Creatures/Demons/Beast 1/preview.png", colour(250, 250, 0, 900));
    fs::last_write_time(root / "Creatures/Demons/Beast 1/preview.png", fs::file_time_type::clock::now() + std::chrono::seconds(5));
    app.read_index(true);
    const auto steady = count(hand.read(), tiny);
    int least = steady;
    for (int i = 0; i < 400 && !count(hand.read(), {250, 250, 0}); ++i) {   // the old picture stays until the new one is there
        app.poll();
        hand.frame();
        const auto now = hand.read();
        least = std::min(least, count(now, tiny) + count(now, {250, 250, 0}));
        Sleep(1);
    }
    CHECK(count(hand.read(), {250, 250, 0}) > 100 && least > steady - 20);

    // the rows and the numbers of the tabs are those of the filter and the order of now
    app.list_as("changed", Order::Name);
    hand.settle();
    CHECK(count(hand.read(), tiny) < before / 4);
    app.list_as("", Order::Newest);
    hand.settle();
    CHECK(count(hand.read(), tiny) > before / 2);
}

// A heavy model waits until the open one has left the card: all that is done with models and scenes goes as with light ones, and the last picture stays until the new one is there.
void test_heavy(const fs::path& all) {
    const auto work = all / "heavy", root = work / "two", cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    for (const auto& f : fs::directory_iterator(all)) if (f.path().extension() == ".glb") fs::copy_file(f.path(), work / f.path().filename());
    const auto light = std::exchange(App::light_model, 0);
    for (const auto& run : {test_program, test_scene, test_map, test_look, test_beside}) run(work);

    for (const char* name : {"red", "blue"}) fs::copy_file(work / (std::string(name) + ".glb"), cache / "glb" / (std::string(name) + ".glb"));
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Red", "Red", 50, {listed("00-Body", glb_of("red"), 12, 0)}), entry("Creatures/Demons/Blue", "Blue", 40, {listed("00-Body", glb_of("blue"), 12, 0)})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Red");
    Hand hand(app);
    hand.settle();
    const auto middle = [&] {
        const auto screen = hand.read();
        std::vector<Pixel> out;
        for (int y = 200; y < 700; y += 5) for (int x = 400; x < 1200; x += 5) out.push_back(at(screen, x, y));
        return out;
    };
    const auto differ = [](const std::vector<Pixel>& a, const std::vector<Pixel>& b) { int n = 0; for (std::size_t i = 0; i < a.size(); ++i) n += apart(a[i], b[i]) > 3; return n; };
    const auto red = middle();
    const auto leaves = [&] { for (int i = 0; i < 5000 && !app.renderer().away(); ++i) { Sleep(1); app.poll(); } return app.renderer().away(); };
    const auto after = std::exchange(App::loading_after, 60000);
    app.open("Demons/Blue");
    CHECK(leaves() && app.renderer().model() && !app.arriving());
    hand.frame();
    CHECK(differ(middle(), red) == 0);   // still seen
    App::loading_after = 0;              // it takes long: the last model is not shown under the name of the next one
    CHECK(app.arriving());
    hand.frame();
    CHECK(app.wants_frame() && differ(middle(), red) > 1000);   // the sign turns by itself
    App::loading_after = after;
    app.open("Demons/Red");              // and wanted again, before the other one was there
    hand.settle();
    CHECK(!app.renderer().away() && app.open_id() == "Creatures/Demons/Red/00-Body" && differ(middle(), red) == 0);
    app.open("Demons/Blue");
    hand.settle();
    CHECK(!app.renderer().away() && differ(middle(), red) > 1000);
    App::light_model = light;
}

// The first start on a project without a list: a stand-in for portal.py lists a model that has no preview and one whose preview
// is outdated, then builds them: the one without a preview first, the other although it is never opened. A third may not be built again before its time.
void test_helpers(const fs::path& work) {
    const auto root = work / "first start";
    write(root / "Pipeline/panel/portal.py", R"(import json, pathlib, shutil, sys, time
root = pathlib.Path(__file__).parents[2]
cache = root / 'Pipeline/panel/cache'
turn = cache / 'turn.txt'
if not turn.is_file():
    turn.write_text(str(time.time() + 5))
def entry(name, made, before, after=0):
    glb = cache / 'glb' / (name + '.glb')
    if sys.argv[1:] == ['--build', f'Creatures/Demons/{name}/00-Body']:
        for _ in range(200):   # as long as a real one: not over before the window had time to say it
            if name != 'Fresh Beast' or (cache / 'told.txt').is_file():
                break
            time.sleep(.1)
        glb.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(root.parent / 'red.glb', glb)
        with open(cache / 'built.txt', 'a') as log:
            log.write(name + (';' if time.time() >= after else ' too early;'))
    done = glb.is_file()
    model = {'piece': '00-Body', 'name': 'Body', 'label': '', 'glb': f'Pipeline/panel/cache/glb/{name}.glb' if done else before, 'key': name, 'stale': not done, 'time': made, 'after': after}
    return {'id': f'Creatures/Demons/{name}', 'name': name, 'family': 'Demons', 'section': 'creatures', 'time': made, 'models': [model]}
entries = [entry('Later Beast', 2, 'Pipeline/panel/cache/glb/old.glb', float(turn.read_text())), entry('Changed Beast', 1, 'Pipeline/panel/cache/glb/old.glb'), entry('Fresh Beast', 5, None)]
if sys.argv[1] == '--index':
    (cache / 'catalog.json').write_text(json.dumps({'format': 'uz.catalog/1', 'entries': entries, 'problems': []}))
)");
    write(root / "Pipeline/panel/cache/glb/old.glb", "the version before the change");
    fs::create_directories(root / "Pipeline/panel/cache");
    fs::create_directories(root / "Creatures/Demons/Fresh Beast");
    fs::create_directories(root / "Environments");
    App app(root, nullptr, 1);
    app.read_index();
    CHECK(app.library().entries.empty() && !app.status().empty());
    app.start_helpers();
    Hand hand(app);
    bool told = false;
    const auto until = [&](auto&& done) {   // waits the way the window does: for a handle or for the next thing due
        for (const auto end = GetTickCount64() + 30000; !done() && GetTickCount64() < end;) {
            const auto handles = app.handles();
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, std::min<DWORD>(app.next_deadline(), 1000));
            app.poll();
            hand.frame();
            const bool before = told;
            for (const auto& j : app.jobs()) told = told || (j.what == "the preview of Body is being built" && j.item == "Creatures/Demons/Fresh Beast" && app.turning());
            if (told && !before) write(root / "Pipeline/panel/cache/told.txt", "seen");
        }
        return done();
    };
    CHECK(until([&] { return app.renderer().model() != nullptr; }) && told);   // what this program builds itself is at work too
    CHECK(app.open_id() == "Creatures/Demons/Fresh Beast/00-Body" && app.status().empty());
    CHECK(until([&] { return !app.helping() && app.idle(); }));   // nothing left to do
    CHECK(app.open_id() == "Creatures/Demons/Fresh Beast/00-Body" && !find(app.library(), "Demons/Changed Beast").model->stale);
    std::string built;
    std::getline(std::ifstream(root / "Pipeline/panel/cache/built.txt"), built);
    CHECK(built == "Fresh Beast;Changed Beast;Later Beast;");
    CHECK(app.jobs().empty() && app.next_deadline() <= 1000);   // only the notes of what is being made are looked for, once a second
    write(root / "Creatures/Demons/Fresh Beast/preview.png", "new");
    CHECK(until([&] { return !app.idle(); }));   // the list will be read again
}

// The set of a photograph: a red wall 4 m wide at y = 0 with a white light on it, seen by its camera from 3 m in front.
void write_set(const fs::path& file, std::uint8_t red) {
    std::string bytes;
    json blocks;
    const auto block = [&](const char* name, const void* data, std::size_t size) {
        blocks[name] = {bytes.size(), size};
        bytes.append(static_cast<const char*>(data), size);
        bytes.resize((bytes.size() + 15) / 16 * 16);
    };
    std::string v;
    for (int k = 0; k < 4; ++k) {
        const float at[3] = {k == 1 || k == 2 ? 2.f : -2.f, 0, k >= 2 ? 2.f : 0.f};
        const std::int16_t normal[4] = {0, -32767, 0, 0};
        const std::uint16_t uv[2] = {0, 0}, light[4] = {0x3c00, 0x3c00, 0x3c00, 0};   // 1, 1, 1 on part 0
        const std::uint8_t a[4] = {red, 0, 0, 255}, b[4] = {0, 255, 0, 0};
        v.append(reinterpret_cast<const char*>(at), 12).append(reinterpret_cast<const char*>(normal), 8).append(reinterpret_cast<const char*>(uv), 4);
        v.append(reinterpret_cast<const char*>(light), 8).append(reinterpret_cast<const char*>(a), 4).append(reinterpret_cast<const char*>(b), 4);
    }
    block("vertices", v.data(), v.size());
    const std::uint32_t index[6] = {0, 1, 2, 0, 2, 3};
    block("indices", index, sizeof index);
    const float part[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0};
    block("parts", part, sizeof part);
    std::vector<std::uint16_t> cube;   // each colour by its own light, in stops
    for (int i = 0; i < 8; ++i) for (const int on : {i & 1, i >> 1 & 1, i >> 2 & 1, 1}) cube.push_back(on ? 65535 : 0);
    block("cube", cube.data(), cube.size() * 2);
    const std::vector<std::uint16_t> dark((8 * 4 + 4 * 2 + 2) * 4, 0);
    block("round", dark.data(), dark.size() * 2);
    json matt = json::array();
    for (int i = 0; i < 9; ++i) matt.push_back({i ? 0. : 1., i ? 0. : 1., i ? 0. : 1.});
    std::string head = json{{"format", "uz.set/2"}, {"name", file.stem().string()}, {"title", "Wall"}, {"room", 5}, {"camera", {{"at", {0, -3, 1}}, {"target", {0, 0, 1}}, {"lens", 50}, {"stop", 8}, {"focus", {0, 0, 1}}}},
        {"finish", {{"exposure", 0}, {"saturation", 1}, {"vignette", 0}, {"bloom", 0}, {"fog", 0}, {"fog_colour", {0, 0, 0}}}}, {"matt", matt}, {"round", {{8, 4, 0}, {4, 2, .5}, {2, 1, 1}}},
        {"cube", {{"side", 2}, {"low", -10}, {"span", 16}}}, {"steep", {{"stone", 1}, {"crust", 1}, {"grain", 0}}}, {"melt", {{"near", 0}, {"far", 0}, {"glow", 0}, {"level", -.05}}}, {"grain", 1},
        {"textures", {{{"file", "melt.png"}, {"kind", "color"}}, {{"file", "grain.png"}, {"kind", "data"}}}}, {"draws", {{{"kind", "standin"}, {"first", 0}, {"count", 6}, {"maps", json::array()}}}}, {"blocks", blocks}}.dump();
    const auto size = static_cast<std::uint32_t>(head.size());
    write(file, "UZSET002" + std::string(reinterpret_cast<const char*>(&size), 4) + head + bytes);
}

void test_set(const fs::path& work) {
    // the camera: it turns round what it looks at, stays in the room and above the ground, and flies without a jump
    Lens l;
    const float reach = l.distance();
    l.turn(1, .2f);
    CHECK(about(l.distance(), reach) && about(l.target.z, 0) && !about(l.at.x, 0));
    l.turn(0, -9);
    CHECK(l.at.z >= .049f);
    l = Lens();
    l.closer(.5f);
    CHECK(about(l.distance(), reach / 2) && about(l.focus, 3 - reach / 2));
    l.move(1, 0);
    CHECK(l.target.x > .1f && about(l.at.x, l.target.x) && about(l.distance(), reach / 2));
    for (int i = 0; i < 200; ++i) l.closer(1.3f);
    CHECK(std::hypot(l.at.x, l.at.y) <= 7.501f);
    Lens there;
    there.at = {3, 0, 1};
    there.mm = 90;
    CHECK(between(Lens(), there, 0) == Lens() || about(between(Lens(), there, 0).at.y, -3));
    CHECK(between(Lens(), there, 1) == there && about(between(Lens(), there, .5f).distance(), there.distance(), .01f));

    // the file
    const auto root = work / "stage";
    const auto cache = root / "Pipeline/panel/cache";
    const auto sets = cache / "sets/Demons/Beast";
    write_set(sets / "01-lair.uzset", 250);
    write_set(sets / "02-hall.uzset", 0);
    std::ifstream in(sets / "01-lair.uzset", std::ios::binary);
    const std::string whole{std::istreambuf_iterator<char>(in), {}};
    write(work / "short.uzset", whole.substr(0, whole.size() - 200));
    write(work / "other.uzset", "something else entirely");
    CHECK(throws([&] { read_set(work / "short.uzset"); }) && throws([&] { read_set(work / "other.uzset"); }) && throws([&] { read_set(work / "none.uzset"); }));
    CHECK(about(read_set(sets / "01-lair.uzset").lens.focus, 3));
    write_png(root / "melt.png", {4, 4, std::vector<std::uint8_t>(64, 0)});
    write_png(root / "grain.png", {4, 4, std::vector<std::uint8_t>(64, 128)});

    // the tab: the set of the first photograph, the camera in the hand, a click on another photograph, one taken here
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/one.glb");
    write_png(root / "paint.png", {4, 4, std::vector<std::uint8_t>(64, 200)});
    const std::string folder = "Creatures/Demons/Beast/Screenshots/";
    fs::create_directories(root / folder);
    auto m = listed("00-Body", glb_of("one"), 12, 2);
    m["process"] = json::array({step("concept", "done")});
    m["screenshots"] = json::array();
    for (const auto* name : {"01-lair", "02-hall"}) {
        write_png(root / (folder + name + ".png"), {16, 9, std::vector<std::uint8_t>(16 * 9 * 4, 99)});
        m["screenshots"].push_back({{"name", name}, {"path", folder + name + ".png"}, {"width", 16}, {"height", 9}, {"set", std::string("Pipeline/panel/cache/sets/Demons/Beast/") + name + ".uzset"}});
    }
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {m})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Beast");
    Hand hand(app);
    hand.settle();
    app.show_tab(Tab::Screenshots);
    hand.frame();
    hand.settle();
    CHECK(app.in_set() && app.photograph() == 0 && app.stage()->set().name == "01-lair" && app.status().empty());
    if (!app.in_set()) throw std::runtime_error("the set did not open: " + app.status());
    const auto seen = [&](float x, float y) { return at(hand.read(), static_cast<int>(x), static_cast<int>(y)); };
    const auto lit = seen(788, 434);
    CHECK(lit.r > lit.g + 40 && about(app.lens().distance(), 3));
    CHECK(about(app.stage()->distance_at(.5f, .5f).value_or(0), 3, .02f) && !app.stage()->distance_at(.5f, 1.5f));
    app.lens().light = -2;
    hand.frame();
    CHECK(seen(788, 434).r + 10 < lit.r);
    app.lens().light = 0;
    const Lens was = app.lens();
    hand.drag(0, 788, 434, 838, 424);
    CHECK(app.lens().at.x < was.at.x - .1f && about(app.lens().distance(), 3, .01f));
    hand.drag(1, 788, 434, 838, 434);
    CHECK(app.lens().target.x < was.target.x - .05f);
    hand.wheel(3);
    CHECK(app.lens().distance() < 2.5f);
    const Lens near_ = app.lens();
    for (int i = 0; i < 40; ++i) app.lens().closer(1.3f);
    CHECK(about(std::hypot(app.lens().at.x, app.lens().at.y), 5, .01f));   // as far as this room goes
    app.lens() = near_;
    app.take_photograph();
    CHECK(app.status().empty() && app.shown().photographs.size() == 3 && app.photograph() == 2 && app.shown().photographs[2].own);
    const auto kept = json::parse(std::ifstream(root / folder / "views.json"));
    CHECK(kept["views"].size() == 1 && kept["views"][0]["set"] == "01-lair" && kept["views"][0]["state"] == "waiting" && fs::exists(root / app.shown().photographs[2].path));
    const Lens mine = app.lens();
    app.go_to(1);
    hand.settle();
    app.arrive();
    hand.frame();
    CHECK(app.stage()->set().name == "02-hall" && about(app.lens().at.x, 0) && seen(788, 434).r < 60);
    app.go_to(2);   // back to one's own view: its set and its camera
    hand.settle();
    for (int i = 0; i < 80; ++i) hand.frame(.016f);
    CHECK(app.stage()->set().name == "01-lair" && about(app.lens().at.x, mine.at.x) && about(app.lens().focus, mine.focus) && about(app.lens().room, 5));
    app.show_tab(Tab::Model);
    hand.settle();
    CHECK(!app.stage() && app.renderer().model() && seen(788, 434).r > 80);   // its memory is given back, the model is as it was
}

// A set that is lit here: a white floor of 8 x 8 m, a lamp of 100 W 3 m over (1, 0) that shines straight down, a plate of .8 m
// halfway in its light, which is a piece, and the block of red.glb as the creature.
void write_live(const fs::path& file, const json& more = json::object()) {
    std::string bytes;
    json blocks;
    const auto block = [&](const char* name, const void* data, std::size_t size) {
        blocks[name] = {bytes.size(), size};
        bytes.append(static_cast<const char*>(data), size);
        bytes.resize((bytes.size() + 15) / 16 * 16);
    };
    const auto sheet = [&](const char* v_name, const char* i_name, float half, int cells) {
        std::vector<SetVertex> v;
        std::vector<std::uint32_t> i;
        for (int y = 0; y <= cells; ++y)
            for (int x = 0; x <= cells; ++x) v.push_back({{-half + 2 * half * x / cells, -half + 2 * half * y / cells, 0}, {0, 0, 32767, 0}, {}, {}, {255, 255, 255, 255}, {0, 255, 0, 0}});
        for (int y = 0; y < cells; ++y)
            for (int x = 0; x < cells; ++x) {
                const auto k = static_cast<std::uint32_t>(y * (cells + 1) + x), up = static_cast<std::uint32_t>(cells + 1);
                for (const auto n : {k, k + 1, k + up + 1, k, k + up + 1, k + up}) i.push_back(n);
            }
        block(v_name, v.data(), v.size() * sizeof v[0]);
        block(i_name, i.data(), i.size() * 4);
    };
    sheet("v0", "i0", 4, 16);
    sheet("v1", "i1", .4f, 2);
    const float parts[2][16] = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0}, {1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 1.5f, 1, 1, 0, 0}};
    block("parts", parts, sizeof parts);
    const std::int32_t of[4] = {0, -1, 1, 0};
    block("of", of, sizeof of);
    const float height[4] = {};
    block("height", height, sizeof height);
    std::vector<std::uint16_t> cube;
    for (int i = 0; i < 8; ++i) for (const int on : {i & 1, i >> 1 & 1, i >> 2 & 1, 1}) cube.push_back(on ? 65535 : 0);
    block("cube", cube.data(), cube.size() * 2);
    const json none = json::array(), nothing = json::object();
    const auto mesh = [&](const char* v, const char* i) { return json{{"name", v}, {"kind", "standin"}, {"maps", none}, {"vertices", v}, {"indices", i}}; };
    json top = json{{"format", "uz.set/3"}, {"name", file.stem().string()}, {"title", "Lamp"}, {"plan", "scene.json"}, {"room", 5}, {"camera", {{"at", {0, -3, 2.5}}, {"target", {0, 0, 0}}, {"lens", 24}, {"stop", 22}}},
        {"finish", {{"exposure", 0}, {"saturation", 1}, {"vignette", 0}, {"bloom", 0}, {"fog", 0}}}, {"mood", {{"key", .5}}}, {"reach", 2}, {"haze", 0}, {"sky", {0, 0, 0}},
        {"cube", {{"side", 2}, {"low", -10}, {"span", 16}}}, {"steep", {{"stone", 1}, {"crust", 1}, {"grain", 0}}}, {"melt", {{"near", -1}, {"far", -1}, {"glow", 0}, {"level", -60}}}, {"grain", 0},
        {"textures", {{{"file", "grain.png"}, {"kind", "data"}}}}, {"model", {{"maps", {-1, -1, -1, -1}}, {"tools", nothing}, {"skin_from", 0}}},
        {"creatures", {{{"clip", "idle"}, {"frame", 0}, {"at", {-1.5, 1}}, {"turn", 0}, {"scale", .5}}}}, {"lift", 0}, {"pitch", 0}, {"floor", true}, {"line", {-4, 4}},
        {"lamps", {{{"name", "Lamp"}, {"kind", "lamps"}, {"piece", nullptr}, {"at", {1, 0, 3}}, {"to", {1, 0, 0}}, {"size", .1}, {"power", 100}, {"colour", {1, 1, 1}}, {"spread", 180}, {"haze", 0}}}},
        {"lights", {{"key", {-48, 46, 6, 1.6, 0, {1, 1, 1}}}}}, {"footlights", {{-34, 3.4, .45, 0, {1, .6, .3}}}}, {"pieces", {{{"name", "plate"}, {"group", "Plates"}, {"own", false}, {"at", {1, 0}}, {"turn", 0}, {"scale", 1}, {"what", "Plate"}}}}, {"props", {"Plate"}},
        {"meshes", {mesh("v0", "i0"), mesh("v1", "i1")}}, {"blocks", blocks}};
    if (!more.is_null()) top.update(more);
    const std::string head = top.dump();
    const auto size = static_cast<std::uint32_t>(head.size());
    write(file, "UZSET003" + std::string(reinterpret_cast<const char*>(&size), 4) + head + bytes);
}

void test_day(const fs::path& work) {   // a set under the open sky, hair that is cut out by its alpha, and what an actor wears
    Renderer r;
    const auto open = [&](Stage& stage, const char* name, const json& more, const char* model = "red.glb") {
        const auto file = work / "day" / name;
        write_live(file, more);
        std::map<std::string, Picture> pictures;
        pictures["grain.png"] = {4, 4, std::vector<std::uint8_t>(64, 128)};
        stage.open(read_set(file, work, work / model), std::move(pictures));
        stage.refine(Stage::kRounds);
    };
    constexpr int w = 640, h = 360;
    const auto where = [&](const Lens& lens, float x, float y, float z) {
        using namespace DirectX;
        const XMVECTOR eye = XMLoadFloat3(&lens.at), ahead = XMVector3Normalize(XMLoadFloat3(&lens.target) - eye), right = XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0)));
        const XMVECTOR p = XMVectorSet(x, y, z, 0) - eye;
        const float k = lens.mm / 36 / XMVectorGetX(XMVector3Dot(p, ahead));
        return std::array{.5f + XMVectorGetX(XMVector3Dot(p, right)) * k, .5f - XMVectorGetX(XMVector3Dot(p, XMVector3Cross(right, ahead))) * k * w / h};
    };
    const auto bright = [&](Stage& stage, float x, float y) {
        const auto p = where(stage.set().lens, x, y, 0);
        stage.draw(stage.set().lens, w, h);
        return static_cast<int>(at(r.read_back(stage.drawn()), static_cast<int>(p[0] * w), static_cast<int>(p[1] * h)).g);
    };
    const auto day = [](float sky, float sun) {
        const json even{sky, sky, sky};
        return json{{"lamps", json::array()}, {"daylight", {{"zenith", even}, {"horizon", even}, {"ground", {0, 0, 0}}, {"returns", {0, 0, 0}}, {"sun", {0, 90, 1, sun, {1, 1, 1}}}}}};
    };
    {   // the sun overhead: light 1 on a white floor is white, 159 of 255 through this cube, and the plate stands in it
        Stage stage(r);
        open(stage, "01-sun.uzset", day(0, 1));
        CHECK(stage.live()->day && about(stage.live()->sun_way().z, 1));
        CHECK(about(static_cast<float>(bright(stage, 1, -1.5f)), 159, 5));
        CHECK(bright(stage, 1, 0) < bright(stage, 1, -1.5f) - 40);
    }
    {   // the sky alone, the same from everywhere: the floor is as bright as it, and so is what lies behind the set
        Stage stage(r);
        open(stage, "02-sky.uzset", day(.5f, 0));
        CHECK(about(static_cast<float>(bright(stage, 0, -1.5f)), 143, 6));
        auto up = stage.set().lens;
        up.target.z = 4;
        stage.draw(up, w, h);
        CHECK(about(static_cast<float>(at(r.read_back(stage.drawn()), w / 2, 8).g), 143, 4));
    }
    {   // a set without a day has none of it
        Stage stage(r);
        open(stage, "03-dark.uzset", {});
        CHECK(!stage.live()->day);
        auto up = stage.set().lens;
        up.target.z = 4;
        stage.draw(up, w, h);
        CHECK(at(r.read_back(stage.drawn()), w / 2, 8).g < 20);
    }
    for (const bool holes : {true, false}) {   // the alpha of its colour is .5 everywhere: under .6 it is nothing but hole, over .4 none
        Stage stage(r);
        json more = day(0, 1);
        more["creatures"] = {{{"clip", "idle"}, {"frame", 0}, {"at", {0, -1}}, {"turn", 0}, {"scale", .5}}};
        more["model"] = {{"maps", {0, -1, -1, -1}}, {"tools", json::object()}, {"skin_from", 0}};
        open(stage, holes ? "04-hole.uzset" : "05-whole.uzset", more);
        for (auto& b : stage.live()->batches) if (!b.kind) b.cutoff = holes ? .6f : .4f;
        stage.changed();
        stage.refine(Stage::kRounds);
        const auto p = where(stage.set().lens, 0, -1, .5f);
        CHECK(stage.piece_at(stage.set().lens, p[0], p[1], w, h) == (holes ? -1 : -2));
        CHECK((bright(stage, 0, -1) > 140) == holes);
    }
    {   // a creature on a piece stands where its file says, whatever the ground is; moved, it takes that place along
        Stage stage(r);
        json more = day(0, 1);
        more["creatures"] = {{{"clip", "idle"}, {"frame", 0}, {"at", {0, -1}}, {"turn", 0}, {"scale", .5}, {"stands", {{1, 0, 0, 0}, {0, 1, 0, -1}, {0, 0, 1, 1}}}}};
        open(stage, "06-perched.uzset", more);
        const auto there = [&](float x, float z) { const auto p = where(stage.set().lens, x, -1, z); return stage.piece_at(stage.set().lens, p[0], p[1], w, h) == -2; };
        CHECK(there(0, 1.5f) && !there(0, .5f));
        stage.live()->actors[0].x = -.8f;
        stage.live()->place_actor(0);
        stage.changed();
        CHECK(there(-.8f, 1.5f) && !there(0, 1.5f));
        more["creatures"][0]["stands"] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        CHECK(throws([&] { open(stage, "07-short.uzset", more); }));
    }
    {   // light goes through the flesh of a creature whose material lets it: every corner gathers it from others, of each colour the whole, the red from farther
        const json stands{{"clip", "idle"}, {"frame", 0}, {"at", {0, -1}}, {"turn", 0}, {"scale", .5}};
        Stage stage(r);
        json more = day(0, 1);
        more["creatures"] = {stands, stands};
        open(stage, "08-hard.uzset", more);
        CHECK(stage.live()->soaks.empty() && stage.live()->flesh.empty());
        more["model"] = {{"maps", {-1, -1, -1, -1}}, {"tools", json::object()}, {"skin_from", 0}, {"flesh", .3}, {"inside", .5}};
        open(stage, "09-flesh.uzset", more);
        const auto& live = *stage.live();
        CHECK(live.flesh.size() == 2 && !live.soaks.empty());
        if (live.flesh.size() == 2 && !live.soaks.empty()) {
            const auto& f = live.flesh[0];
            CHECK(f.soaks == live.flesh[1].soaks && f.first != live.flesh[1].first && about(f.much, .3f));   // they stand alike: one table
            CHECK(live.soaks.size() == f.count * std::size_t{kSoaks});
            bool whole = true, wider = true;
            for (std::uint32_t i = 0; i < f.count; ++i) {
                const Soak* o = &live.soaks[i * std::size_t{kSoaks}];
                for (int c = 0; c < 3; ++c) {
                    float all = 0;
                    for (std::uint32_t k = 0; k < kSoaks; ++k) {
                        all += o[k].much[c];
                        whole = whole && o[k].from < f.count;
                    }
                    whole = whole && std::abs(all - 1) < 1e-3f;
                }
                wider = wider && o[0].much[0] <= o[0].much[2] + 1e-4f;   // o[0]: the nearest
            }
            CHECK(whole);
            CHECK(wider);
        }
    }
    {   // of the saddles the one that the picture names is worn, else the first; a material may have maps of its own, and hair tells how rough it is
        write_changed(work / "red.glb", work / "worn.glb", [&](json& doc) {
            auto part = doc["meshes"][0]["primitives"][0];
            const auto skin = doc["nodes"][0].value("skin", -1);
            for (const auto* name : {"War", "Noble"}) {
                doc["materials"].push_back({{"name", std::string("Cloth ") + name}, {"alphaMode", "MASK"}, {"alphaCutoff", .4}});
                part["material"] = doc["materials"].size() - 1;
                doc["meshes"].push_back({{"primitives", json::array({part})}});
                doc["scenes"][0]["nodes"].push_back(doc["nodes"].size());
                json node{{"name", std::string("Saddle ") + name}, {"mesh", doc["meshes"].size() - 1}, {"extras", {{"choice", "saddle"}, {"label", name}, {"default", std::string(name) == "War"}}}};
                if (skin >= 0) node["skin"] = skin;
                doc["nodes"].push_back(node);
            }
        });
        const json bare{-1, -1, -1, -1}, own{0, -1, -1, -1};
        json more{{"model", {{"maps", bare}, {"tools", {{"Saddle Noble", bare}, {"Saddle Noble/Cloth Noble", own}, {"Saddle War", bare}}}, {"skin_from", 0}, {"strands", {{"Saddle War", .9}}}}}};
        const json stands{{"clip", "idle"}, {"frame", 0}, {"at", {0, 0}}, {"turn", 0}, {"scale", .5}};
        auto noble = stands;
        noble["wear"] = {{"saddle", "Noble"}};
        more["creatures"] = {stands, noble};
        Stage stage(r);
        open(stage, "06-worn.uzset", more, "worn.glb");
        std::vector<const Live::Batch*> live;
        for (const auto& b : stage.live()->batches) if (b.kind == 0 || b.kind == kStrand) live.push_back(&b);
        CHECK(live.size() == 4);
        if (live.size() == 4) {
            CHECK(live[1]->kind == kStrand && about(live[1]->even, .9f) && live[1]->cutoff == 0);   // no colour, nothing to cut by
            CHECK(live[3]->kind == 0 && live[3]->maps[0] == 0 && about(live[3]->cutoff, .4f));
        }
    }
}

void test_live(const fs::path& work) {
    const auto file = work / "live/01-lamp.uzset";
    write_live(file);
    CHECK(throws([&] { read_set(file, work, work / "none.glb"); }));
    Renderer r;
    Stage stage(r);
    std::map<std::string, Picture> pictures;
    pictures["grain.png"] = {4, 4, std::vector<std::uint8_t>(64, 128)};
    stage.open(read_set(file, work, work / "red.glb"), std::move(pictures));
    const Lens lens = stage.set().lens;
    constexpr int w = 640, h = 360;
    const auto where = [&](float x, float y, float z) {   // of a point, in the picture
        using namespace DirectX;
        const XMVECTOR eye = XMLoadFloat3(&lens.at), ahead = XMVector3Normalize(XMLoadFloat3(&lens.target) - eye), right = XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0)));
        const XMVECTOR p = XMVectorSet(x, y, z, 0) - eye;
        const float k = lens.mm / 36 / XMVectorGetX(XMVector3Dot(p, ahead));
        return std::array{.5f + XMVectorGetX(XMVector3Dot(p, right)) * k, .5f - XMVectorGetX(XMVector3Dot(p, XMVector3Cross(right, ahead))) * k * w / h};
    };
    const auto bright = [&](float x, float y) {   // of the floor there: 100 W at 3 m come to 1.13, which is 162 of 255 through this cube
        const auto at_ = where(x, y, 0);
        stage.draw(lens, w, h);
        return static_cast<int>(at(r.read_back(stage.drawn()), static_cast<int>(at_[0] * w), static_cast<int>(at_[1] * h)).g);
    };
    CHECK(stage.live() && stage.refining() && stage.live()->pieces.size() == 1 && stage.live()->actors.size() == 1 && stage.live()->lamps().size() == 1);
    CHECK(bright(1, 0) < bright(1, -1.5f) - 40);                 // there at once, with its shadow
    stage.refine(Stage::kRounds);
    CHECK(!stage.refining());
    const int shade = bright(1, 0), open = bright(1, -1.5f);
    CHECK(shade < open - 40);
    const auto what = [&](float x, float y, float z) { const auto p = where(x, y, z); return stage.piece_at(lens, p[0], p[1], w, h); };
    CHECK(what(1, 0, 1.5f) == 0 && what(1, 0, 0) == -1 && what(-1.5f, 1, .5f) == -2);

    // the plate goes away: its shadow with it, and the light is that of the lamp
    stage.live()->pieces[0].x = -1.5f;
    stage.live()->pieces[0].up = -.25f;
    stage.live()->place_piece(0);
    stage.changed();
    CHECK(stage.refining() && what(-1.5f, 0, 1.25f) == 0 && what(1, 0, 1.5f) == -1);
    stage.refine(Stage::kRounds);
    CHECK(about(static_cast<float>(bright(1, 0)), 164, 5));
    stage.live()->actors[0].x = 1;                               // the creature into the light
    stage.live()->actors[0].y = 0;
    stage.live()->place_actor(0);
    stage.changed();
    stage.refine(Stage::kRounds);
    CHECK(what(1, 0, .5f) == -2 && what(-1.5f, 1, .5f) == -1 && bright(1, .5f) < 150);

    // the rig is counted from the camera of the picture, in the units of the scene file
    stage.live()->rig.push_back({"key", 90, 0, 2, 1, 100, {1, 1, 1}, 70});
    const auto key = stage.live()->lamps().back();
    CHECK(about(key.at.x, 4) && about(key.at.y, 0) && about(key.size, 2) && about(key.power, 100 * 4 * .22f * .5f));
    stage.close();
    CHECK(!stage.is_open() && !stage.refining());
}

// The same set in the tab, changed there: the mouse, what is written for the scene file, and what is there again later.
void test_edit(const fs::path& work) {
    const auto root = work / "edit";
    const auto cache = root / "Pipeline/panel/cache";
    const std::string sets = "Pipeline/panel/cache/sets/Demons/Beast/", folder = "Creatures/Demons/Beast/Screenshots/";
    auto m = listed("00-Body", glb_of("one"), 12, 2);
    m["process"] = json::array({step("concept", "done")});
    m["screenshots"] = json::array();
    for (const auto* name : {"01-lamp", "02-lamp"}) {
        write_live(root / (sets + name + ".uzset"));
        m["screenshots"].push_back({{"name", name}, {"path", folder + name + ".png"}, {"width", 16}, {"height", 9}, {"set", sets + name + ".uzset"}});
    }
    fs::create_directories(cache / "glb");
    fs::copy_file(work / "red.glb", cache / "glb/one.glb");
    write_png(root / "paint.png", {4, 4, std::vector<std::uint8_t>(64, 200)});
    write_png(root / "grain.png", {4, 4, std::vector<std::uint8_t>(64, 128)});
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Beast", "Beast", 50, {m})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Beast");
    Hand hand(app);
    hand.settle();
    app.show_tab(Tab::Screenshots);
    hand.frame();
    hand.settle();
    if (!app.in_set() || !app.stage()->live()) throw std::runtime_error("the set did not open: " + app.status());
    const auto live = [&]() -> Live& { return *app.stage()->live(); };
    const auto where = [&](float x, float y, float z) {   // of a point of the set, under the mouse
        using namespace DirectX;
        const Lens& l = app.lens();
        const XMVECTOR eye = XMLoadFloat3(&l.at), ahead = XMVector3Normalize(XMLoadFloat3(&l.target) - eye), right = XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0))), p = XMVectorSet(x, y, z, 0) - eye;
        const float k = l.mm / 36 / XMVectorGetX(XMVector3Dot(p, ahead)) * 956;
        return ImVec2{788 + XMVectorGetX(XMVector3Dot(p, right)) * k, 434 - XMVectorGetX(XMVector3Dot(p, XMVector3Cross(right, ahead))) * k};
    };
    const auto click = [&](ImVec2 p) { hand.click(p.x, p.y); return app.chosen(); };
    const Lens was = app.lens();
    CHECK(click(where(1, 0, 1.5f)) == -1 && app.scene_change().empty());   // only looking
    app.edit_scene(true);
    CHECK(click(where(-1.5f, 1, .5f)) == -2 && click(where(1, 0, 1.5f)) == 0 && app.lens() == was);
    CHECK(app.find_piece("plate") == 0 && app.find_piece("creature 1") == -2 && app.find_piece("creature 2") == -1 && app.find_piece("spoon") == -1);

    // it goes where the mouse takes it, on the ground; the rest turns the camera
    const auto from = where(1, 0, 1.5f), foot = where(1, 0, 0), to = where(.4f, -.5f, 0);
    hand.drag(0, from.x, from.y, from.x + to.x - foot.x, from.y + to.y - foot.y);
    CHECK(about(live().pieces[0].x, .4f, .03f) && about(live().pieces[0].y, -.5f, .03f) && app.lens() == was && app.chosen() == 0);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    hand.wheel(2);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    hand.frame();
    CHECK(about(live().pieces[0].turn, 10) && app.lens() == was);
    auto change = app.scene_change();
    CHECK(change.size() == 1 && about(change["pieces"]["plate"]["at"][0], .4f, .03f) && about(change["pieces"]["plate"]["turn"], 10) && !change["pieces"]["plate"].contains("candles"));
    hand.key(ImGuiKey_Delete);
    CHECK(app.scene_change()["pieces"]["plate"].is_null());
    hand.key(ImGuiKey_Escape);
    CHECK(app.chosen() == -1);
    const auto floor = where(0, -1, 0);
    hand.drag(0, floor.x, floor.y, floor.x + 40, floor.y);
    CHECK(!(app.lens() == was) && app.scene_change().size() == 1);

    // the creature and the lamps; it is all there again after another set and another tab
    live().actors[0].frame = 7;
    live().rig[0].power = 500;
    live().footlights[0].turn = 20;
    live().footlights.push_back({10, 3, .4f, 9, {1, 0, 0}});
    live().fixed[0].colour = {1, 0, 0};
    app.scene_changed();
    const auto all = app.scene_change();
    CHECK(all.size() == 5 && all["creatures"][0]["frame"] == 7 && all["creatures"][0]["from"] == 0 && all["lights"]["key"][4] == 500 && all["lights"]["key"][5].is_null());
    CHECK(all["footlights"].size() == 2 && all["footlights"][0][0] == 0 && all["footlights"][0][5].is_null() && all["footlights"][1][0] == -1 && all["footlights"][1][5][0] == 1);
    CHECK(all["lamps"]["Lamp"].size() == 1 && all["lamps"]["Lamp"]["colour"][1] == 0);
    app.go_to(1);
    hand.settle();
    CHECK(app.stage()->set().name == "02-lamp" && app.scene_change().empty());
    app.go_to(0);
    hand.settle();
    CHECK(app.stage()->set().name == "01-lamp" && app.scene_change() == all);
    app.show_tab(Tab::Model);
    hand.settle();
    CHECK(!app.stage());
    app.show_tab(Tab::Screenshots);
    hand.frame();
    hand.settle();
    CHECK(app.in_set() && app.scene_change() == all);

    // what the program that lays the set out is given
    app.keep_scene({{"back", {"spoon", "fork"}}});
    const auto note = json::parse(std::ifstream(root / (sets + "01-lamp.change.json")));
    CHECK(note["format"] == "uz.scene-change/1" && note["picture"] == "01-lamp" && note["back"].size() == 2 && note["pieces"]["plate"].is_null() && note["lights"] == all["lights"]);
}

// ---- the sounds of the clips

void write_wave(const fs::path& file, float seconds, int channels = 2, std::uint16_t bits = 16) {
    const auto word = [](std::uint32_t n, int bytes) { return std::string(reinterpret_cast<const char*>(&n), bytes); };
    const std::uint32_t size = static_cast<std::uint32_t>(seconds * 48000) * channels * (bits / 8);
    write(file, "RIFF" + word(36 + size, 4) + "WAVEfmt " + word(16, 4) + word(1, 2) + word(channels, 2) + word(48000, 4) + word(48000 * channels * bits / 8, 4) + word(channels * bits / 8, 2) + word(bits, 2) +
                    "LIST" + word(3, 4) + std::string("odd\0", 4) + "data" + word(size, 4) + std::string(size, '\1'));
}

void test_sound(const fs::path& work) {
    const auto folder = work / "sounding/Creatures/Demons/First";
    const auto take = [](const char* file, double start) { return json{{"file", file}, {"start", start}}; };
    const json steps{{"sound", "step"}, {"loop", false}, {"takes", {take("step-1.wav", .2), take("step-2.wav", .3)}}}, later{{"sound", "step"}, {"loop", false}, {"takes", {take("step-1.wav", .25), take("step-2.wav", .35)}}},
        breath{{"sound", "breath"}, {"loop", true}, {"takes", {take("breath-1.wav", 0)}}}, blow{{"sound", "blow"}, {"takes", {take("blow-1.wav", 1.5)}}};
    const auto cues = folder / "Audios/sounds.json";
    write(cues, json{{"files", json::object()}, {"clips", {{"idle", {steps, later, breath}}, {"Attack", {blow}}}}}.dump());
    for (const auto* name : {"step-1.wav", "step-2.wav", "blow-1.wav"}) write_wave(folder / "Audios" / name, .1f);
    write_wave(folder / "Audios/breath-1.wav", 1, 1);

    const auto wave = read_wave(folder / "Audios/breath-1.wav");
    CHECK(wave.rate == 48000 && wave.channels == 1 && wave.samples.size() == 48000 && wave.samples[7] == 0x0101);
    write_wave(work / "sounding/deep.wav", .1f, 2, 24);
    write(work / "sounding/no.wav", "RIFF");
    CHECK(throws([&] { read_wave(work / "sounding/deep.wav"); }) && throws([&] { read_wave(work / "sounding/no.wav"); }) && throws([&] { read_wave(work / "sounding/lost.wav"); }));

    Sounds sounds;
    sounds.without_device();
    sounds.open(folder);
    CHECK(!sounds.empty() && sounds.problem().empty() && sounds.of("idle").size() == 3 && sounds.of("run").empty());
    // round after round of a second: each step is heard once, neighbours with different files, the breath from the first frame on and never again
    const auto round = [&] { for (int i = 0; i < 20; ++i) sounds.play("idle", i * .05f, i == 19 ? 0 : (i + 1) * .05f, i == 19, 1); };
    round();
    const std::vector<std::string> one{"breath-1.wav", "step-2.wav", "step-1.wav"}, other{"breath-1.wav", "step-1.wav", "step-2.wav"};
    auto first = sounds.started();
    CHECK(first.size() == 3 && first[0] == "breath-1.wav" && std::is_permutation(first.begin(), first.end(), one.begin()));
    round();
    round();
    const auto& all = sounds.started();
    CHECK(all.size() == 7 && std::count(all.begin(), all.end(), "breath-1.wav") == 1 && std::count(all.begin(), all.end(), "step-1.wav") == 3 && std::count(all.begin(), all.end(), "step-2.wav") == 3);
    sounds.play("Attack", 1.4f, 1.6f, false, 1);
    CHECK(sounds.started() == std::vector<std::string>{"blow-1.wav"});
    sounds.hush();
    CHECK(sounds.started().empty());
    sounds.open(work / "sounding");   // a creature without sounds
    CHECK(sounds.empty() && sounds.problem().empty());
    write(work / "sounding/Audios/sounds.json", "{\"clips\": {\"idle\": [{\"takes\": []}]}}");
    sounds.refresh();
    CHECK(sounds.empty() && !sounds.problem().empty());

    Sounds real;   // the sound card itself, at volume 0
    real.set_volume(0);
    real.open(folder);
    real.play("idle", 0, .25f, false, 1);
    if (real.problem().empty()) {
        for (int wait = 0; real.heard() == 0 && wait < 200; ++wait) Sleep(5);
        CHECK(real.heard() > 0);
        real.hush();
        CHECK(real.heard() == 0);
    } else std::printf("     %s\n", real.problem().c_str());

    // in the program: with the clip that runs, silent when it stands still; the volume is kept
    const auto root = work / "sounding";
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / glb_of("one"), fs::copy_options::overwrite_existing);
    write_png(root / "paint.png", Picture{8, 8, std::vector<std::uint8_t>(256, 200)});
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", glb_of("one"), 12, 2)})}));
    App app(root, nullptr, 1);
    app.remember(root / "view.json");
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    CHECK(app.sounds().of("idle").size() == 3 && app.sounds().started().empty());
    app.playing = true;
    for (int i = 0; i < 9; ++i) hand.frame(.05f);
    CHECK(app.sounds().started().size() == 3);
    app.playing = false;
    hand.frame();
    CHECK(app.sounds().started().empty());
    const float bar = 869 - 19;   // the row under the model
    const float volume = app.sounds().volume();
    hand.click(745, bar);
    CHECK(app.sounds().volume() == 0 && json::parse(std::ifstream(root / "view.json"))["volume"] == 0);
    hand.click(745, bar);
    CHECK(app.sounds().volume() == volume);
}

// A body of 25 bones and two clips made here: it stands (frames 0 to 199), it walks ahead at 1.2 m/s (200 to 399).
Skeleton small_body() {
    Skeleton s;
    const auto bone = [&](const std::string& name, const std::string& on, Vec3 place) {
        const int p = on.empty() ? -1 : s.bone(on);
        s.names.push_back(name);
        s.parent.push_back(p);
        s.place.push_back(place);
        s.turn.push_back({});
        s.rest_place.push_back(p < 0 ? place : s.rest_place[p] + place);
        s.rest_turn.push_back({});
        s.moving_at.push_back(static_cast<int>(s.names.size()) - 2);
        if (s.moving_at.back() >= 0) s.moving.at(s.moving_at.back()) = static_cast<int>(s.names.size()) - 1;
    };
    bone("root", "", {});
    bone("pelvis", "root", {0, .93f, 0});
    std::string last = "pelvis";
    for (const char* name : {"spine_01", "spine_02", "spine_03", "spine_04", "spine_05", "neck_01", "neck_02", "head"}) { bone(name, last, {0, .09f, 0}); last = name; }
    for (const std::string side : {"_l", "_r"}) {
        const float x = side == "_l" ? 1.f : -1.f;
        bone("clavicle" + side, "spine_05", {.05f * x, 0, 0});
        bone("upperarm" + side, "clavicle" + side, {.12f * x, 0, 0});
        bone("lowerarm" + side, "upperarm" + side, {0, -.28f, 0});
        bone("hand" + side, "lowerarm" + side, {0, -.26f, 0});
        bone("thigh" + side, "pelvis", {.1f * x, -.02f, 0});
        bone("calf" + side, "thigh" + side, {0, -.42f, .02f});
        bone("foot" + side, "calf" + side, {0, -.41f, -.02f});
        bone("ball" + side, "foot" + side, {0, -.06f, .13f});
    }
    return s;
}

Moves small_moves(const Skeleton& s) {
    Moves m;
    m.frames = 400;
    for (int f = 0; f < m.frames; ++f) {
        const bool walks = f >= 200;
        m.head_.push_back({0, walks ? (f - 200) * 1.2f / kMotionRate : 0, 0, {0, walks ? .90f : .93f, 0}, 3, {walks ? .6f : .1f, 0}});
        Moves::Turns t{};
        for (auto& q : t.q) q[3] = 32767;
        m.turns_.push_back(t);
    }
    for (const int first : {0, 200}) {
        ClipInfo c;
        c.id = c.title = c.take = first ? "walk" : "idle";
        c.path = {"Locomotion"};
        c.loop = true;
        c.first = first;
        c.frames = 200;
        m.clips.push_back(c);
        m.spans.push_back({"all", c.id, first, 200});
    }
    m.prepare(s);
    return m;
}

// A file of clips as the pack has them, every clip 20 frames long.
void write_pack(const fs::path& file, const std::vector<std::string>& ids, std::size_t cut = 0, const json& more = json::object()) {
    json clips = json::array();
    for (std::size_t i = 0; i < ids.size(); ++i)
        clips.push_back({{"id", ids[i]}, {"title", ids[i]}, {"take", "t"}, {"source", "own"}, {"path", ids.size() == 1 ? json("Riding") : json::array({"Riding"})}, {"loop", true}, {"first", i * 20}, {"frames", 20},
                         {"speed", 0}, {"way", 0}, {"turn", 0}, {"slip_cm_s", 0}, {"marks", {{"hit", .1}}}});
    for (auto& c : clips) if (const auto it = more.find(c.at("id").get<std::string>()); it != more.end()) c.update(*it);
    const auto text = json{{"clips", clips}, {"credit", "ours"}}.dump();   // a category and a credit may be one word
    const auto frames = static_cast<std::uint32_t>(ids.size() * 20);
    const std::uint32_t head[3] = {2, static_cast<std::uint32_t>(text.size()), frames};
    std::string b = "UZMV" + std::string(reinterpret_cast<const char*>(head), 12) + text;
    b.resize(b.size() + frames * (sizeof(Moves::Head) + sizeof(Moves::Turns)));
    b.resize(b.size() - cut);
    write(file, b);
}

void test_moves(const fs::path& work) {
    // springs and turns
    float x = 0, v = 0;
    for (int i = 0; i < 120; ++i) { const float was = x; follow(x, v, 1, .1f, 1 / 60.f); CHECK(x >= was - 1e-6f && x <= 1 + 1e-5f); }
    CHECK(about(x, 1));
    float one = 0, one_v = 0, many = 0, many_v = 0;   // as long as the time is the same, its parts do not matter
    follow(one, one_v, 1, .2f, .1f);
    for (int i = 0; i < 10; ++i) follow(many, many_v, 1, .2f, .01f);
    CHECK(about(one, many, 1e-4f) && about(one_v, many_v, 1e-3f));
    const Vec3 way = as_vector(from_vector({.3f, -.8f, .5f}));
    CHECK(about(way.x, .3f) && about(way.y, -.8f) && about(way.z, .5f));
    CHECK(about((looking(1.5707963f) * Vec3{0, 0, 1}).x, 1));   // a look that grows goes to the left

    // the ground
    Blockout w;
    w.blocks.push_back({Block::Kind::Box, {0, 0, 5}, {4, .3f, 2}});
    w.blocks.push_back({Block::Kind::Box, {0, 0, 9}, {4, 2, 2}});
    w.blocks.push_back({Block::Kind::Ramp, {10, 0, 0}, {2, 1, 4}});
    CHECK(w.ground(0, 0, 5) == 0 && about(w.ground(0, 5, 5), .3f) && about(w.ground(0, 9, 5), 2) && w.ground(0, 9, 1) == 0);
    Vec3 up;
    CHECK(about(w.ground(10, 0, 5, &up), .5f) && up.y > .9f && up.z < 0 && w.ground(10, -1.5f, 5) < w.ground(10, 1.5f, 5));
    const auto go = [&](Vec3 at, int ticks) { bool blocked = false; for (int i = 0; i < ticks; ++i) { const auto m = w.move(at, {0, 0, .05f}, .3f, 1.8f, .36f); at = m.at; blocked |= m.blocked; } return std::pair(at, blocked); };
    CHECK(go({0, 0, 3}, 40).first.z > 4.9f && !go({0, 0, 3}, 40).second);             // up a low step
    const auto [stopped, blocked] = go({0, 0, 6.5f}, 60);
    CHECK(blocked && stopped.z < 7.75f && stopped.z > 7.6f);                         // not through a wall

    // a leg to every place, also farther than it reaches: the knee never jumps
    const auto s = small_body();
    const auto m = small_moves(s);
    const int hip = s.bone("thigh_l"), knee = s.bone("calf_l"), ankle = s.bone("foot_l");
    Joints places;
    Turned turns;
    Vec3 last{};
    for (int i = 0; i <= 700; ++i) {
        const float a = i / 700.f;
        stand_body(s, {}, {}, m.pose(0), places, turns);
        const Vec3 goal{.1f + .1f * a, .02f + .3f * std::abs(a - .5f), .6f * (a - .5f)};
        bend_leg(s, 0, goal, turns[ankle], places, turns);
        CHECK(about(length(places[knee] - places[hip]), length(s.place[knee])) && about(length(places[ankle] - places[knee]), length(s.place[ankle])));
        if (length(goal - places[hip]) < .8f) CHECK(length(places[ankle] - goal) < 1e-3f);
        const Vec3 line = unit(places[ankle] - places[hip]), off = places[knee] - places[hip];
        CHECK((off - line * dot(off, line)).z > 0);   // to the front
        if (i) CHECK(length(places[knee] - last) < .012f);
        last = places[knee];
    }

    // a finger hangs, closes with its hand, and stays with it when a leg is moved
    auto held = s;
    const int hand = held.bone("hand_l"), finger = static_cast<int>(held.names.size());
    held.names.push_back("index_01_l"); held.parent.push_back(hand); held.moving_at.push_back(-1);
    held.place.push_back({0, -.1f, 0}); held.rest_place.push_back(held.rest_place[hand] + Vec3{0, -.1f, 0});
    held.turn.push_back({}); held.rest_turn.push_back({});
    held.fingers.push_back({finger, 0, catalog::about({1, 0, 0}, .2f), catalog::about({1, 0, 0}, 1.2f)});
    BodyPose fist = m.pose(0);
    for (const auto& [amount, angle] : {std::pair(0.f, .2f), std::pair(1.f, 1.2f), std::pair(5.f, 1.2f)}) {
        fist.curl = {amount, 0};
        stand_body(held, {}, {}, fist, places, turns);
        CHECK(about(as_vector(turns[finger]).x, angle) && about(places[finger].y, places[hand].y - .1f));
        bend_leg(held, 0, {.1f, .1f, .1f}, turns[ankle], places, turns);
        dress(held, places, turns);
        CHECK(about(as_vector(turns[finger]).x, angle));
    }

    // the search, and the way from one clip into the next
    Moves::Wanted wanted;
    m.traits(20, wanted.features);
    wanted.group = {{"all", 0.f}};
    wanted.weight = {1, 1, .2f, .2f, .2f};   // with two clips only, the feet would outvote the way
    const auto asks = [&](float speed, int now) {
        auto want = wanted;
        std::array<float, kFeatures> ahead_of{};
        for (int k = 0; k < 3; ++k) { ahead_of[k * 2 + 1] = speed * kAhead[k] / kMotionRate; ahead_of[6 + k * 2 + 1] = 1; }
        m.scale(ahead_of);
        std::copy_n(ahead_of.begin(), 12, want.features.begin());
        return m.search(want, now, .01f).frame;
    };
    CHECK(asks(1.2f, 20) >= 200 && asks(0, 220) < 200);
    CHECK(asks(0, 20) == 20);   // what plays stays when nothing is better
    Animator a(m);
    a.play(0, 200, true, 10, .1f);
    a.step(1 / 60.f, 1);
    const float before = a.pose().hip.y;
    a.play(200, 200, true, 30, .1f);
    CHECK(about(a.pose().hip.y, before, 1e-4f) && about(a.pose().curl[0], .1f));
    float gone = 0, lowest = 9;
    for (int i = 0; i < 60; ++i) { const float was = a.pose().hip.y; gone += a.step(1 / 60.f, 1).z; lowest = std::min(lowest, a.pose().hip.y); CHECK(std::abs(a.pose().hip.y - was) < .006f); }
    CHECK(about(gone, 1.2f - .08f, .02f) && about(a.pose().hip.y, .90f) && lowest > .895f);   // he stood: the way sets in as the pose does, without a push
    for (int i = 0; i < 240; ++i) gone += a.step(1 / 60.f, 1).z;   // round the end of the loop
    CHECK(about(a.pose().hip.y, .90f) && about(a.pose().curl[0], .6f));

    // a window that opens on a clip asks for it before it was read
    Renderer card;
    MovesRoom room(card, work / "no such folder", nullptr);
    room.start_with("run_f");
    CHECK(!room.ready());

    // the script: it leads, it is read again when it was saved, and a mistake in it stops nothing
    const auto play = work / "play";
    auto saved = fs::file_time_type::clock::now();
    const auto save = [&](const char* name, const std::string& text) { write(play / name, text); fs::last_write_time(play / name, saved += std::chrono::seconds(2)); };
    const std::string script = R"(
tune("Speed", "walk", "Walk", 1.5, 0, 3)
choose("Speed", "looks", "Looks", {"way", "camera"})
local x, z = 0, 0
function start(a, b, c, d) x, z = a, c; anim.play("idle", {blend = .1}) end
function update(dt)
  if pressed "x" then set("walk", 2) end
  if key "w" then z = z + T.walk * dt end
  body.place(x, world.ground(x, z), z, 0)
  camera(0, 1, z - 3, 0, 1, z)
  fact("z", z)
  fact("shut", tostring(io == nil and os == nil and require == nil and dofile == nil and load == nil and debug == nil))
end)";
    save("world.lua", "edge(20) box{x = 0, z = 3, w = 2, d = 1, h = .2}");
    save("player.lua", script);
    Game g(s, m, play, play / "tuning.json");
    CHECK(g.error().empty() && g.world().blocks.size() == 1 && g.tunables().size() == 2);
    Input keys;
    keys.down = {"w"};
    for (int i = 0; i < 60; ++i) g.tick(keys, 1 / 60.f);
    CHECK(about(g.at().z, 1.5f, .01f) && g.facts().size() == 2 && g.facts()[1].second == "true");
    CHECK(!g.refresh());
    save("player.lua", "function update( oops");
    CHECK(!g.refresh() && g.error().find("player.lua:1") != std::string::npos);
    for (int i = 0; i < 60; ++i) g.tick(keys, 1 / 60.f);
    CHECK(about(g.at().z, 3, .01f) && about(g.at().y, .2f));   // the last good one goes on, up the block
    g.tunables()[0].value = 1;
    CHECK(g.changed());
    g.keep();
    CHECK(!g.changed() && json::parse(std::ifstream(play / "tuning.json"))["walk"] == 1);
    save("player.lua", script + "\n-- saved again");
    CHECK(g.refresh() && g.error().empty() && about(g.at().z, 3, .01f) && g.tunables()[0].value == 1);
    keys.down = {"x"};
    g.tick(keys, 1 / 60.f);
    CHECK(g.tunables()[0].value == 2);
    save("player.lua", script + "\nfunction update() while true do end end");
    CHECK(g.refresh());
    g.tick(keys, 1 / 60.f);
    CHECK(!g.error().empty());   // a script that never ends is stopped
    g.tick(keys, 1 / 60.f);
    save("player.lua", script);
    CHECK(g.refresh() && g.error().empty());

    // a script of new actions: a clip on the whole body with its marks, one from the waist up, files of its own and another ground
    save("sword.lua", "swing = {clip = 'walk', at = .5}");
    save("world_field.lua", "edge(40) box{x = 5, z = 5, w = 1, d = 1, h = 1}");
    save("player.lua", R"(
use("sword")
local pairs_of = data("pairs.json")
local hits, over, clock = 0, 0, 0
function start(a, b, c, d) anim.play("idle") end
function update(dt)
  clock = clock + dt
  if pressed "f" then anim.play(swing.clip, {blend = .1, speed = 2}) end
  if pressed "u" then anim.play("walk", {part = "upper"}) end
  if pressed "v" then anim.stop("upper", .1) end
  anim.step(dt)
  if anim.passed("hit") then hits = hits + 1 end
  if anim.now("upper").clip then over = over + 1 end
  body.place(0, 0, 0, 0)
  camera(0, 1, -3, 0, 1, 0)
  local w = anim.weapon() fact("held", (w.weapon or "none") .. " " .. w.hands .. " " .. #w.clips)
  fact("hits", hits) fact("over", over) fact("ground", GROUND) fact("data", pairs_of and pairs_of.pairs[1].horse or "none") fact("clip", anim.now().clip) fact("has", tostring(anim.has("roll")))
end)");
    CHECK(g.refresh() && g.error().empty());
    const auto fact = [&](const char* name) { for (const auto& [k, v] : g.facts()) if (k == name) return v; return std::string("?"); };
    auto more = small_moves(s);                      // the same with one clip more, which stands first
    more.clips[1].marks = {{"hit", .5f}};
    more.clips.insert(more.clips.begin(), more.clips[1]);
    more.clips.front().id = "roll"; more.clips.front().first = 250; more.clips.front().frames = 50;
    keys.down = {};
    g.tick(keys, 1 / 60.f);
    CHECK(fact("has") == "false" && fact("data") == "none" && fact("ground") == "world" && fact("clip") == "idle");
    keys.down = {"f"};
    g.tick(keys, 1 / 60.f);
    g.adopt(s, more);                                // while the walk plays
    CHECK(g.error().empty());
    for (int i = 0; i < 40; ++i) g.tick(keys, 1 / 60.f);
    CHECK(fact("has") == "true" && fact("clip") == "walk" && fact("hits") == "1");   // twice as fast: past .5 s once
    keys.down = {"u"};
    for (int i = 0; i < 20; ++i) g.tick(keys, 1 / 60.f);
    CHECK(std::stof(fact("over")) >= 19 && fact("clip") == "walk");
    keys.down = {"v"};
    for (int i = 0; i < 20; ++i) g.tick(keys, 1 / 60.f);
    const auto over = fact("over");
    g.tick(keys, 1 / 60.f);
    CHECK(fact("over") == over);                     // it went out
    CHECK(g.grounds().size() == 2 && g.ground() == "world");
    write(work / "pairs.json", R"({"pairs": [{"horse": "trot"}]})");
    CHECK(g.refresh());
    g.set_ground("world_field");
    g.tick(keys, 1 / 60.f);
    CHECK(g.ground() == "world_field" && g.world().blocks[0].at.x == 5 && fact("ground") == "world_field" && fact("data") == "trot");
    write(work / "pairs.json", "{ half");
    CHECK(!g.refresh() && !g.error().empty());
    g.set_ground("world");
    CHECK(g.ground() == "world_field" && !g.error().empty() && !g.refresh() && !g.error().empty());
    fs::remove(work / "pairs.json");
    save("player.lua", script);
    CHECK(g.refresh() && g.error().empty());

    // the files of clips: one after the other, a new one beside the pack comes in by itself; a broken one says why
    const auto packs = work / "packs";
    write_pack(packs / "Pack/moves.bin", {"idle", "walk"});
    write_pack(packs / "Riding/riding.bin", {"mount"});
    write_pack(packs / "Temp/half.bin", {"idle"});
    write(packs / "Pack/body.bin", "UZBD");
    write(packs / "Riding/irons.bin", "floats of something else");   // other data beside the clips is no set of animations
    const auto files = move_files(packs);
    CHECK(files.size() == 2 && files[0].filename() == "moves.bin" && files[1].filename() == "riding.bin");
    Moves read;
    for (const auto& file : files) read_moves(file, read);
    CHECK(read.clips.size() == 3 && read.frames == 60 && read.clip("mount")->first == 40 && read.head_.size() == 60 && read.turns_.size() == 60);
    CHECK(read.clip("walk")->marks.size() == 1 && read.clip("walk")->path.size() == 2);
    const auto refused = [&](std::size_t cut, const std::vector<std::string>& ids) {
        write_pack(packs / "Riding/riding.bin", ids, cut);
        Moves all;
        try { for (const auto& file : files) read_moves(file, all); } catch (const std::exception& e) { return std::string(e.what()).find("riding.bin") != std::string::npos; }
        return false;
    };
    CHECK(refused(100, {"mount"}) && refused(0, {"mount", "walk"}) && refused(3000, {"mount"}) && !refused(0, {"mount"}));

    CHECK(Game(s, m, work / "no such folder", play / "none.json").error().find("cannot be read") != std::string::npos);
}

// ---- cloth

// A sheet of 5 x 9 points, 10 cm apart, that hangs in front of the block (z = .56) from 1.8 m down to 1 m on the bone "tip"; its first row is sewn on.
Sheet hanging() {
    Sheet s;
    s.draw = 0;
    for (int y = 0; y < 9; ++y) for (int x = 0; x < 5; ++x) {
        s.points.push_back({x * .1f - .2f, 1.8f - y * .1f, .56f});
        s.joints.push_back({1, 0, 0, 0});
        s.weights.push_back({1, 0, 0, 0});
        s.max_distance.push_back(y ? 5.f : 0.f);
        s.backstop_distance.push_back(0);
        s.backstop_radius.push_back(0);
        if (const auto i = static_cast<std::uint32_t>(y * 5 + x); y < 8 && x < 4) for (const auto k : {i, i + 5, i + 6, i, i + 6, i + 1}) s.triangles.push_back(k);
    }
    return s;
}
// The pose of a sheet that nothing moves, with the sheet laid flat towards the front if it is asked for.
Cloth::Pose standing(const Cloth& c, const Sheet& s, bool flat = false) {
    Cloth::Pose p;
    for (const auto& q : s.points) p.at.push_back(flat ? Mass{q.x, 1.8f, .56f + (1.8f - q.y), 0} : Mass{q.x, q.y, q.z, 0});
    for (const auto& k : s.capsules) { p.from.push_back(k.from); p.to.push_back(k.to); }
    c.posed(p);
    return p;
}
float between(const Mass& a, const Mass& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }
bool sound(Cloth& c) { return std::all_of(c.points().begin(), c.points().begin() + c.count(), [](const Mass& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }); }

// The block with that sheet in the extras of its material: its corners hang on the first and on the last triangle of the sheet.
void write_cloth(const fs::path& from, const fs::path& to, const Sheet& s, const std::function<void(json&)>& change = [](json&) {}) {
    std::string block;
    json accessors = json::array();
    const auto add = [&](const auto& data, int component, const char* type, std::size_t count) {
        accessors.push_back({{"byteOffset", block.size()}, {"componentType", component}, {"type", type}, {"count", count}});
        block.append(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(data[0]));
        while (block.size() % 4) block += '\0';
        return accessors.size() - 1;
    };
    const auto block_mesh = load_glb(from);
    std::vector<std::uint32_t> on;
    std::vector<float> share, off;
    for (const auto& v : block_mesh.vertices) {   // the edges of these triangles go down and to the side: along -Y, across +X, normal +Z
        const std::size_t t = v.position.y > 1 ? 0 : s.triangles.size() - 6;
        const auto& p = s.points[s.triangles[t]];
        for (int k = 0; k < 3; ++k) { on.push_back(s.triangles[t + k]); share.push_back(k == 0); }
        off.insert(off.end(), {p.y - v.position.y, v.position.x - p.x, v.position.z - p.z});
    }
    const std::size_t n = s.points.size(), corners = block_mesh.vertices.size();
    json sim{{"co", add(s.points, 5126, "VEC3", n)}, {"tri", add(s.triangles, 5125, "SCALAR", s.triangles.size())}, {"joints", add(s.joints, 5123, "VEC4", n)}, {"weights", add(s.weights, 5126, "VEC4", n)},
             {"max_distance", add(s.max_distance, 5126, "SCALAR", n)}, {"backstop_distance", add(s.backstop_distance, 5126, "SCALAR", n)}, {"backstop_radius", add(s.backstop_radius, 5126, "SCALAR", n)}};
    json bind{{"tri", add(on, 5125, "VEC3", corners)}, {"w", add(share, 5126, "VEC3", corners)}, {"off", add(off, 5126, "VEC3", corners)}};
    json capsules = json::array();
    for (const auto& c : s.capsules) capsules.push_back({{"joint", c.joint}, {"from", {c.from.x, c.from.y, c.from.z}}, {"to", {c.to.x, c.to.y, c.to.z}}, {"radius", c.radius}});
    write_changed(from, to, [&](json& doc) {
        const auto first = doc["accessors"].size(), view = doc["bufferViews"].size() - 1;
        for (auto* part : {&sim, &bind}) for (auto& at : *part) at = at.get<std::size_t>() + first;
        for (auto& a : accessors) { a["bufferView"] = view; doc["accessors"].push_back(a); }
        json cloth{{"version", 1}, {"sim", sim}, {"bind", bind}, {"material", {{"stretch", s.stretch}, {"friction", s.friction}}}, {"solver", {{"rate", s.rate}}}, {"forces", {{"drag", s.drag}, {"gravity", {0, -9.81, 0}}}}, {"colliders", capsules}};
        change(cloth);
        doc["materials"][0]["extras"]["cloth"] = cloth;
    }, block);
}

void test_cloth(const fs::path& work) {
    constexpr float step = 1 / 60.f;
    const DirectX::XMFLOAT3 calm{0, 0, 0};
    {   // laid flat it falls, swings and hangs straight down, as long as it is
        const auto s = hanging();
        Cloth c(s);
        const auto pose = standing(c, s, true);
        c.reset(pose);
        CHECK(c.count() == 45 && c.speed() == 0);
        float longest = 0;
        for (int i = 0; i < 1200; ++i) {
            c.step(pose, pose, calm, 0, i * step, i > 600 ? .1f : 0);
            for (int k = 0; k < 5; ++k) longest = std::max(longest, between(c.points()[40 + k], c.points()[k]));
        }
        CHECK(sound(c) && c.speed() < .05f && longest < .82f);
        for (int k = 0; k < 5; ++k) CHECK(about(c.points()[40 + k].y, 1, .02f) && about(c.points()[40 + k].z, .56f, .03f) && about(c.points()[k].y, 1.8f, 1e-5f));
        for (int i = 0; i < 240; ++i) c.step(pose, pose, {0, 0, 8}, 0, i * step, .02f);   // a wind from behind lifts it to the front
        CHECK(sound(c) && c.points()[42].z > .7f);
    }
    {   // no further from the clip than it may, and never into the ball behind it
        auto s = hanging();
        for (std::size_t i = 5; i < s.points.size(); ++i) { s.max_distance[i] = .1f; s.backstop_radius[i] = .4f; s.backstop_distance[i] = .02f; }
        Cloth c(s);
        const auto pose = standing(c, s);
        c.reset(pose);
        float widest = 0, deep = 0;
        for (int i = 0; i < 300; ++i) {
            c.step(pose, pose, {3, 0, i < 150 ? 30.f : -30.f}, .8f, i * step, 0);
            for (std::size_t k = 5; k < 45; ++k) {
                widest = std::max(widest, between(c.points()[k], pose.at[k]));
                deep = std::max(deep, .4f - between(c.points()[k], {pose.at[k].x, pose.at[k].y, pose.at[k].z - .42f, 0}));
            }
        }
        CHECK(widest < .1001f && widest > .05f && deep < 1e-4f);
        CHECK(c.points()[42].z < .56f && c.points()[42].z > .5f);
    }
    {   // a leg that swings through it takes it along
        auto s = hanging();
        s.capsules.push_back({0, {-.5f, 1.2f, .3f}, {.5f, 1.2f, .3f}, .1f});
        Cloth c(s);
        auto from = standing(c, s);
        c.reset(from);
        float deep = 0, front = 0;
        for (int i = 0; i < 240; ++i) {
            auto to = from;
            const float z = .56f - .26f * std::cos(i * step * 2 * DirectX::XM_PI);   // from .3 to .82 and back, once a second
            to.from[0].z = to.to[0].z = z;
            c.step(from, to, calm, 0, i * step, 0);
            for (std::size_t k = 5; k < 45; ++k) deep = std::max(deep, .1f + s.thickness - std::hypot(c.points()[k].y - 1.2f, c.points()[k].z - z));
            front = std::max(front, c.points()[32].z);
            from = to;
        }
        CHECK(sound(c) && deep < .004f && front > .85f);
    }
    {   // a floor, and points that have failed
        auto s = hanging();
        Cloth c(s);
        c.floor = 1.3f;
        const auto pose = standing(c, s, true);
        c.reset(pose);
        for (int i = 0; i < 300; ++i) {
            if (i == 100) { c.points()[20].x = std::nanf(""); c.points()[31].y = INFINITY; c.points()[44] = {1e30f, 0, 0, c.points()[44].w}; }
            c.step(pose, pose, calm, 0, i * step, 0);
            CHECK(sound(c));
        }
        CHECK(std::all_of(c.points().begin(), c.points().begin() + 45, [](const Mass& p) { return p.y > 1.2999f && p.y < 1.81f && std::abs(p.z) < 2; }));
    }

    for (const float ground : {1.05f, 1.3f}) {   // a clip that lies under the ground, by less than a point may leave it and by more: up as far as it may, from the first step, and at rest there
        auto s = hanging();
        for (std::size_t i = 5; i < s.points.size(); ++i) s.max_distance[i] = .1f;
        for (std::size_t t = 0; t < s.triangles.size(); t += 3) {   // a thread off the middle of every triangle
            s.bind.push_back({s.triangles[t], s.triangles[t + 1], s.triangles[t + 2]});
            s.bind_weight.push_back({1 / 3.f, 1 / 3.f, 1 / 3.f});
            s.bind_off.push_back({.02f, -.1f, .02f});
        }
        Cloth c(s);
        c.floor = ground;
        const auto pose = standing(c, s);
        const auto right = [&] {
            for (std::size_t k = 5; k < 45; ++k) if (c.points()[k].y < std::min(ground, pose.at[k].y + .1f) - 1e-4f || between(c.points()[k], pose.at[k]) > .1001f) return false;
            return sound(c);
        };
        c.reset(pose);
        CHECK(pose.at[42].y < ground - .04f);
        for (int i = 0; i < 300; ++i) {
            c.step(pose, pose, {i < 150 ? 0.f : 12.f, 0, 0}, .8f, i * step, 0);
            CHECK(right());
            if (i == 140) CHECK(c.speed() < .05f);
        }
        std::vector<Vertex> rest(s.bind.size()), drawn(s.bind.size());
        std::vector<Mass> points;
        c.shown(pose, 1, points);
        points[42].y = ground - .2f;   // and nothing that is drawn, also where a point could not come up
        c.dress(points, rest.data(), drawn.data());
        CHECK(!drawn.empty() && std::all_of(drawn.begin(), drawn.end(), [&](const Vertex& v) { return v.position.y > ground; }));
    }

    // out of a file, with the clips
    auto s = hanging();
    s.rate = 90;
    s.drag = .9f;
    s.capsules.push_back({1, {-.3f, 1.2f, .3f}, {.3f, 1.2f, .3f}, .15f});
    const auto file = work / "worn.glb";
    write_cloth(work / "red.glb", file, s);
    const auto m = load_glb(file);
    CHECK(load_glb(work / "red.glb").sheets.empty() && m.sheets.size() == 1 && m.draws[0].sheet == 0);
    if (m.sheets.empty()) return;
    const auto& read = m.sheets[0];
    CHECK(read.points.size() == 45 && read.triangles == s.triangles && read.max_distance == s.max_distance && read.rate == 90 && about(read.drag, .9f) && read.capsules.size() == 1 && about(read.capsules[0].radius, .15f) && read.bind.size() == m.vertices.size());
    for (const auto& change : std::vector<std::function<void(json&)>>{[](json& c) { c["sim"].erase("co"); }, [](json& c) { c["sim"]["max_distance"] = c["sim"]["tri"]; }, [](json& c) { c["bind"]["tri"] = 0; }, [](json& c) { c["sim"]["weights"] = 99999; },
                                                                     [](json& c) { c["colliders"][0]["joint"] = 2; }, [](json& c) { c["colliders"][0]["radius"] = 0; }, [](json& c) { c["forces"]["gravity"] = {0, 1}; }}) {
        write_cloth(work / "red.glb", work / "torn-cloth.glb", s, change);
        CHECK(throws([&] { load_glb(work / "torn-cloth.glb"); }));
    }
    Wardrobe w(m);
    const auto clip = [&](const char* name) { return static_cast<int>(std::find_if(m.clips.begin(), m.clips.end(), [&](const Clip& c) { return c.name == name; }) - m.clips.begin()); };
    const auto dressed = [&] { std::vector<Vertex> v(w.vertices()); w.dress(v.data()); return v; };
    const auto farthest = [&](const std::vector<Vertex>& v, const std::vector<Vertex>& other) {
        float widest = 0;
        for (std::size_t i = 0; i < v.size(); ++i) widest = std::max(widest, std::hypot(v[i].position.x - other[i].position.x, v[i].position.y - other[i].position.y, v[i].position.z - other[i].position.z));
        return widest;   // NaN fails every comparison below
    };
    CHECK(w.points() == 45 && w.vertices() == m.vertices.size() && !w.at(-1, 0));
    w.begin(-1, 0, 0);
    CHECK(w.at(-1, 0) && farthest(dressed(), m.vertices) < .02f);   // at rest it hangs as it was made
    for (const auto& v : dressed()) CHECK(about(std::hypot(v.normal.x, v.normal.y, v.normal.z), 1) && about(std::hypot(v.tangent.x, v.tangent.y, v.tangent.z), 1) && v.weights[0] == 65535 && v.joints[0] == 0);
    w.begin(clip("Attack"), 1.3f, 0);
    const auto once = dressed();
    w.follow(clip("idle"), .4f, .02f, 1, 5);
    w.begin(clip("Attack"), 1.3f, 0);
    CHECK(std::memcmp(once.data(), dressed().data(), once.size() * sizeof(Vertex)) == 0);   // always the same
    float time = 1.3f;
    std::vector<Vertex> before = once;
    float jump = 0;
    for (int i = 0; i < 30; ++i) {   // played on, picture by picture: no jump between two of them
        time += .02f;
        CHECK(w.follow(clip("Attack"), time, .02f, 1, 0));
        const auto now = dressed();
        jump = std::max(jump, farthest(now, before));
        before = now;
    }
    CHECK(jump < .15f && jump > 1e-4f);
    CHECK(w.follow(clip("Attack"), 0, .02f, 1, 0) && farthest(dressed(), m.vertices) < .05f);   // it starts again, another clip comes, somebody pulls the slider: from the pose
    CHECK(w.follow(clip("idle"), 0, .02f, 1, 0));
    for (time = 0; time < .9f; time += step) w.follow(clip("idle"), time, step, 1, 0);
    int pictures = 0;
    while (w.follow(clip("idle"), .9f, step, 0, 0) && pictures < 2000) ++pictures;
    CHECK(w.at(clip("idle"), .9f) && pictures > 20 && pictures < 600);   // the clip stops: it swings out and comes to rest
    const auto steps = w.steps();
    CHECK(!w.follow(clip("idle"), .9f, step, 0, 0) && w.steps() == steps);
    CHECK(w.follow(clip("idle"), .9f, step, 0, 6) && w.steps() > steps);   // until a wind comes up
    for (int i = 0; i < 700; ++i) w.follow(clip("idle"), .9f, step, 0, 6);
    CHECK(w.follow(clip("idle"), .9f, step, 0, 6) && w.steps() > steps + 900);

    // on the card
    Renderer r;
    View v;
    const auto draw = [&] { r.draw(v, 200, 150); return r.read_back(r.drawn()); };
    r.open(load_glb(work / "red.glb"), true);
    v.camera.frame(r.model()->box, Side::Quarter);
    v.clip = clip("Attack");
    v.time = 1;
    CHECK(!r.cloth() && !r.move_cloth(v, .02f, 1) && v.cloth_state == 0);
    const auto bones = draw();
    r.open(load_glb(file), true);
    CHECK(r.cloth() && draw().rgba == bones.rgba);   // nobody asked for its moment yet: on its bones
    r.settle_cloth(v);
    const auto moved = draw();
    CHECK(v.cloth_state && moved.rgba != bones.rgba && draw().rgba == moved.rgba);
    const auto same = v;
    CHECK(r.move_cloth(v, .02f, 1) && v == same);   // no time went by: nothing to draw
    v.time = 1.1f;
    CHECK(r.move_cloth(v, .1f, 1) && !(v == same));
    v.time = 1;
    r.settle_cloth(v);
    CHECK(draw().rgba == moved.rgba);
    v.cloth = false;
    CHECK(!r.move_cloth(v, .02f, 1) && v.cloth_state == 0 && draw().rgba == bones.rgba);
    v.mode = Mode::Render;   // out of doors a view at rest gets better: with cloth that moves it begins anew
    v.cloth = true;
    r.settle_cloth(v);
    r.stand(v);
    for (int i = 0; i < 100 && (i == 0 || r.unfinished()); ++i) r.draw(v, 200, 150);
    CHECK(!r.unfinished());
    v.time = 1.05f;
    r.move_cloth(v, .05f, 1);
    r.draw(v, 200, 150);
    CHECK(r.unfinished());
    r.close();
    CHECK(!r.cloth());

    // in the program: a clip that stands is drawn until the cloth has come to rest, then nothing is drawn any more
    const auto root = work / "dressed";
    const auto cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    fs::copy_file(file, cache / "glb/one.glb", fs::copy_options::overwrite_existing);
    write_png(root / "paint.png", Picture{8, 8, std::vector<std::uint8_t>(256, 200)});
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", glb_of("one"), 12, 2)})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    app.playing = true;
    CHECK(app.renderer().cloth() && app.view().cloth && app.animating());
    for (int i = 0; i < 20; ++i) hand.frame(step);
    const auto count = [&] { return app.renderer().cloth()->steps(); };
    app.playing = false;
    app.wake();
    int frames = 0;
    for (; app.wants_frame() && frames < 2000; ++frames) hand.frame(step);
    CHECK(frames > 5 && frames < 700);
    const auto rested = count();
    for (int i = 0; i < 5; ++i) hand.frame(step);
    CHECK(count() == rested && !app.wants_frame());
    app.view().wind = 6;
    app.wake();
    for (int i = 0; i < 30; ++i) hand.frame(step);
    CHECK(count() > rested + 20 && app.wants_frame());
    app.view().cloth = false;
    for (int i = 0; i < 5; ++i) hand.frame(step);
    CHECK(!app.wants_frame());
}

// A folder like Races/Animations: a small body, two clips and the scripts of two grounds with a horse in one of them.
const char* const kRider = R"(
local horse = HORSE and figure("horse")
local x, y, z, look, yaw, sat = 0, 0, 0, 0, 0, false
function kept() return yaw end
function start(a, b, c, d, e)
  x, y, z, look, yaw = a, b, c, d, e or .5
  sat = false
  if horse then
    local hx, _, hz, hl = horse.where()
    if not hx then horse.place(HORSE.x, 0, HORSE.z, 0)
    elseif (hx - x) ^ 2 + (hz - z) ^ 2 < .01 then sat = true end
  end
  anim.play("idle", {blend = .1})
end
function update(dt)
  if pressed "e" and horse then x, _, z, look = horse.where() sat = true end
  if key "w" then z = z + 3 * dt end
  if key "d" then x = x + 3 * dt end
  if key "a" then look = look + dt; yaw = yaw + dt end
  if sat then horse.place(x, 0, z, look) end
  body.place(x, 0, z, look)
  camera(0, 1.5, -6, 0, 1, 0)
  fact("sat", tostring(sat))
  fact("saddle", tostring(horse and horse.worn("saddle")))
  fact("yaw", string.format("%.3f", yaw))
end)";

void write_body(const fs::path& folder, float side = .1f) {   // more than the usual side: blue
    const auto s = small_body();
    json j{{"bones", s.names}, {"parent", s.parent}, {"animated", s.moving}, {"twist", json::array()}, {"follow", json::array()}, {"fingers", json::array()},
           {"maps", {{"colour", side > .1f ? "Body/blue.png" : "Body/grey.png"}, {"normal", "Body/grey.png"}, {"orm", "Body/grey.png"}}}};
    for (const auto& p : s.place) j["place"].push_back({p.x, p.y, p.z}), j["turn"].push_back({0, 0, 0, 1});
    const auto text = j.dump();
    const std::uint32_t head[7] = {2, static_cast<std::uint32_t>(text.size()), 3, 3, 0, 0, 0};
    struct { float place[3]; std::int16_t normal[4]; float uv[2]; std::uint8_t bones[4], weights[4]; } v[3]{};   // of the file, not of the program
    for (int i = 0; i < 3; ++i) { v[i].place[0] = i == 1 ? side : 0; v[i].place[1] = i == 2 ? side : 0; v[i].normal[2] = 32767; v[i].weights[0] = 255; }
    const std::uint32_t corners[3] = {0, 1, 2};
    write(folder / "Pack/body.bin", "UZBD" + std::string(reinterpret_cast<const char*>(head), 28) + text + std::string(reinterpret_cast<const char*>(v), sizeof v) + std::string(reinterpret_cast<const char*>(corners), 12));
    Picture grey{8, 8, std::vector<std::uint8_t>(8 * 8 * 4, 128)};
    fs::create_directories(folder / "Body");
    write_png(folder / "Body/grey.png", grey);
    write_pack(folder / "Pack/moves.bin", {"idle", "walk"});
}

void test_mounts(const fs::path& work) {   // the mount of the riding ground: which, its colour, its saddle; and every ground as it was left
    const auto root = work / "mounts", animations = root / "Races/Animations", play = animations / "Play";
    auto saved = fs::file_time_type::clock::now();
    const auto save = [&](const fs::path& file, const std::string& text) { write(file, text); fs::last_write_time(file, saved += std::chrono::seconds(2)); };
    const auto beast = [&](const std::string& name, double size) {
        write_changed(work / "red.glb", play / (name + ".glb"), [&](json& doc) {
            auto part = doc["meshes"][0]["primitives"][0];
            doc["materials"][0]["name"] = "Body";
            const auto put = [&](const char* label, double r, double g, double b, bool first) {
                doc["materials"].push_back({{"name", label}, {"pbrMetallicRoughness", {{"baseColorFactor", {r, g, b, 1.}}, {"metallicFactor", 0}, {"roughnessFactor", .8}}}});
                part["material"] = doc["materials"].size() - 1;
                doc["meshes"].push_back({{"primitives", json::array({part})}});
                doc["scenes"][0]["nodes"].push_back(doc["nodes"].size());
                doc["nodes"].push_back({{"name", label}, {"mesh", doc["meshes"].size() - 1}, {"translation", {2, 0, 0}}, {"scale", {size, size, size}},
                                        {"extras", {{"choice", "saddle"}, {"label", label}, {"default", first}}}});
            };
            put("War", 0, 0, 1, true);
            put("Pack", 0, 1, 0, false);
            if (name != "ox") return;
            put("Armour", 0, 1, 0, false);   // a full skin that brings its own saddle
            doc["nodes"].back()["extras"] = {{"choice", "skin"}, {"label", "Armour"}, {"locks", json::array({"saddle"})}};
        });
        write(play / (name + ".json"), R"({"format": "uz.figure/1", "clips": {}})");
    };
    fs::create_directories(play / "mounts");
    beast("horse", .6);
    beast("ox", .9);
    {   // more bones than a byte counts
        constexpr std::uint16_t kMore = 300;
        const auto points = json::parse([&] { std::ifstream in(work / "red.glb", std::ios::binary); std::string all((std::istreambuf_iterator<char>(in)), {}); std::uint32_t size = 0; std::memcpy(&size, &all[12], 4); return all.substr(20, size); }());
        const std::size_t count = points["accessors"][points["meshes"][0]["primitives"][0]["attributes"]["POSITION"].get<int>()]["count"], had = points["skins"][0]["joints"].size();
        const auto last = static_cast<std::uint16_t>(had + kMore - 1);
        const std::vector<std::uint16_t> to_last(count * 4, last);
        std::vector<float> stands((had + kMore) * 16);
        for (std::size_t i = 0; i < stands.size(); i += 16) stands[i] = stands[i + 5] = stands[i + 10] = stands[i + 15] = 1;
        const std::string block = std::string(reinterpret_cast<const char*>(stands.data()), stands.size() * 4) + std::string(reinterpret_cast<const char*>(to_last.data()), to_last.size() * 2);
        write_changed(work / "red.glb", work / "many_bones.glb", [&](json& doc) {
            const auto view = doc["bufferViews"].size() - 1;
            doc["accessors"].push_back({{"bufferView", view}, {"componentType", 5126}, {"count", had + kMore}, {"type", "MAT4"}});
            doc["skins"][0]["inverseBindMatrices"] = doc["accessors"].size() - 1;
            doc["accessors"].push_back({{"bufferView", view}, {"byteOffset", stands.size() * 4}, {"componentType", 5123}, {"count", count}, {"type", "VEC4"}});
            doc["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = doc["accessors"].size() - 1;
            for (int i = 0; i < kMore; ++i) {
                doc["skins"][0]["joints"].push_back(doc["nodes"].size());
                doc["scenes"][0]["nodes"].push_back(doc["nodes"].size());
                doc["nodes"].push_back({{"name", "more_" + std::to_string(i)}});
            }
        }, block);
        write(work / "many_bones.json", R"({"format": "uz.figure/1", "clips": {}})");
        const auto many = load_figure(work / "many_bones.glb");
        bool named = !many.mesh.vertices.empty();
        for (const auto& v : many.mesh.vertices) for (int k = 0; k < 4; ++k) named &= !v.weights[k] || v.bones[k] == last;
        CHECK(named && many.model->bones.size() > 256);
    }
    write_body(animations);
    save(play / "player.lua", kRider);
    save(play / "world.lua", "edge(60)");
    save(play / "world_riding.lua", "edge(60)\nHORSE = {x = 0, z = 4}");
    for (const auto& [name, r, g, b] : {std::tuple{"green", 10, 200, 10}, {"blue", 10, 10, 200}}) {
        Picture flat{8, 8, {}};
        for (int i = 0; i < 64; ++i) flat.rgba.insert(flat.rgba.end(), {std::uint8_t(r), std::uint8_t(g), std::uint8_t(b), 255});
        write_png(play / "mounts" / (std::string(name) + ".png"), flat);
    }

    // ---- to the other ground and back, twice: each as it was left, he sits where he sat
    {
        const auto s = small_body();
        const auto m = small_moves(s);
        Game g(s, m, play, play / "tuning.json");
        const auto horse = load_figure(play / "horse.glb").model;
        horse->name = "horse";
        const auto run = [&](std::set<std::string> down, float seconds) {
            Input keys;
            keys.down = std::move(down);
            for (int i = 0; i < static_cast<int>(seconds * 60); ++i) g.tick(keys, 1 / 60.f);
        };
        const auto fact = [&](const char* name) { for (const auto& [a, b] : g.facts()) if (a == name) return b; return std::string("none"); };
        g.set_ground("world_riding");
        g.set_figure(horse);
        g.set_ground("world");
        g.set_ground("world_riding");   // the figure came late: the script starts with it
        run({}, .1f);
        CHECK(g.error().empty() && fact("sat") == "false" && fact("saddle") == "nil");
        run({"e"}, .05f);
        run({"w", "a"}, 1);
        run({"d"}, 1);
        for (const char* now : {"Pack", "War", ""}) {   // told while he rides: the scripts know it at once, and go on
            g.figures().at("horse").worn["saddle"] = now;
            run({}, .02f);
            CHECK(g.error().empty() && fact("saddle") == (*now ? now : "nil") && fact("sat") == "true");
        }
        const auto rides = g.at();
        const float looks = g.look();
        const auto eye = fact("yaw");
        const auto stands = g.figures().at("horse").at();
        CHECK(fact("sat") == "true" && about(rides.z, 7, .1f) && about(rides.x, 3, .1f) && about(looks, 1, .05f) && about(stands.x, rides.x, .01f) && about(stands.z, rides.z, .01f));
        Vec3 walked{};
        for (int time = 0; time < 2; ++time) {
            g.set_ground("world");
            run({}, .1f);
            CHECK(g.error().empty() && fact("sat") == "false" && !g.asked().contains("horse"));
            if (time) CHECK(about(g.at().x, walked.x, .01f) && about(g.at().z, walked.z, .01f));
            else CHECK(about(g.at().x, 0, .01f) && about(g.at().z, 0, .01f));   // nobody was moved by the ride
            run({"d"}, 1);
            walked = g.at();
            g.set_ground("world_riding");
            run({}, .5f);   // no key: he sits and stands still
            CHECK(g.error().empty() && fact("sat") == "true" && fact("yaw") == eye);
            CHECK(about(g.at().x, rides.x, .001f) && about(g.at().z, rides.z, .001f) && about(g.look(), looks, .001f));
            const auto now = g.figures().at("horse").at();
            CHECK(about(now.x, stands.x, .001f) && about(now.z, stands.z, .001f));
        }
        // meanwhile something was built where he was: he starts anew
        g.set_ground("world");
        save(play / "world_riding.lua", "edge(60)\nHORSE = {x = 0, z = 4}\nbox{x = 3, z = 7, w = 4, d = 4, h = 5}");
        g.set_ground("world_riding");
        run({}, .1f);
        CHECK(g.error().empty() && fact("sat") == "false" && about(g.at().x, 0, .01f) && about(g.at().z, 0, .01f));
        save(play / "world_riding.lua", "edge(60)\nHORSE = {x = 0, z = 4}");
    }

    // ---- the tiles
    const json full{{"name", "Green"}, {"maps", {{"Body", {{"colour", "mounts/green.png"}}}}}}, brown{{"name", "Red"}}, blue{{"name", "Skin"}, {"saddle", "Pack"}, {"maps", {{"Body", {{"colour", "mounts/blue.png"}}}}}};
    const auto table = [&](bool ox, bool bare = false) {
        json all{{"format", "uz.mounts/1"}, {"mounts", {{{"name", "Horse"}, {"figure", "horse"}, {"coats", {brown, full, blue}}}}}};
        if (bare) all["mounts"][0]["bare"] = true;
        if (ox) all["mounts"].push_back({{"name", "Ox"}, {"figure", "ox"}, {"coats", {brown}}});
        save(play / "mounts.json", all.dump());
    };
    table(false);
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / "Pipeline/panel/cache/glb/one.glb", fs::copy_options::overwrite_existing);
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2)})}));
    const auto open = [&](App& app, Hand& hand) {
        app.show_area("Players");
        app.show_moves(true);
        app.moves().start_with("game");
        for (int i = 0; i < 600 && !app.moves().ready(); ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        if (!app.moves().ready()) throw std::runtime_error("the room is not read: " + app.moves().status());
        app.moves().set_ground("world_riding");
    };
    const auto until = [](App& app, Hand& hand, const std::function<bool()>& there) {
        for (int i = 0; i < 1000 && !there(); ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        for (int i = 0; i < 10; ++i) hand.frame();
        return there();
    };
    {
    App app(root, nullptr, 1);
    app.remember(root / "view.json", true);
    app.read_index();
    Hand hand(app);
    hand.settle();
    open(app, hand);
    auto& room = app.moves();
    const auto count = [&](int channel) {
        hand.frame();
        const auto p = hand.raw_read();
        int n = 0;
        for (int i = 0; i < p.width * p.height; ++i) { const auto* c = &p.rgba[std::size_t(i) * 4]; n += c[channel] > 60 && c[channel] > 2 * c[(channel + 1) % 3] && c[channel] > 2 * c[(channel + 2) % 3]; }
        return n;
    };
    const auto press = [&](std::size_t i) { const auto [lo, hi] = app.tiles().at(i); hand.raw_move((lo.x + hi.x) / 2, (lo.y + hi.y) / 2); hand.button(0, true); hand.button(0, false); hand.frame(); };
    const auto rides_on = [&](const std::string& saddle) {   // what the scripts are told: the same as the tiles
        for (int i = 0; i < 3; ++i) hand.frame(1 / 60.f);
        for (const auto& [a, b] : room.game().facts()) if (a == "saddle") return b == saddle;
        return false;
    };
    const auto told = [&] { std::string s; for (const auto& row : room.rows()) { s += row.name + "=" + row.now + "("; for (const auto& o : *row.options) s += o.label + " "; s += ") "; } return s; };
    CHECK(until(app, hand, [&] { return room.rows().size() == 3 && !room.changing(); }));
    std::printf("%s\n", told().c_str());
    CHECK(told() == "Mount=Horse(Horse ) Colour=Red(Red Green Skin ) saddle=War(War Pack ) " || told() == "Mount=Horse(Horse ) Colour=Red(Red Green Skin ) Saddle=War(War Pack ) ");
    CHECK(app.tiles().size() == 6 && rides_on("War"));
    if (app.tiles().size() != 6) throw std::runtime_error("there are " + std::to_string(app.tiles().size()) + " tiles");
    CHECK(app.tiles()[0].first.x == app.tiles()[1].first.x && app.tiles()[0].first.y < app.tiles()[1].first.y);   // one row for each choice
    int red = count(0), green = count(1), blues = count(2);
    std::printf("red with the blue saddle: %d %d %d\n", red, green, blues);
    CHECK(red > 500 && blues > 200 && green < 50);
    press(5);   // the saddle for the pack
    CHECK(until(app, hand, [&] { return !room.changing(); }) && room.ride().worn.at("saddle") == "Pack" && rides_on("Pack"));
    red = count(0), green = count(1), blues = count(2);
    std::printf("red with the green saddle: %d %d %d\n", red, green, blues);
    CHECK(red > 500 && green > 200 && blues < 50);
    press(4);
    press(2);   // the green coat: no red is left, the saddle stays
    CHECK(until(app, hand, [&] { return !room.changing(); }) && room.ride().coat == "Green" && room.ride().worn.at("saddle") == "War" && rides_on("War"));
    red = count(0), green = count(1), blues = count(2);
    std::printf("green with the blue saddle: %d %d %d\n", red, green, blues);
    CHECK(red < 50 && green > 500 && blues > 200);
    press(3);   // a full skin with a saddle of its own: there is no other to choose
    CHECK(until(app, hand, [&] { return !room.changing(); }) && app.tiles().size() == 5 && room.rows()[2].now == "Pack" && rides_on("Pack"));
    red = count(0), green = count(1), blues = count(2);
    std::printf("the full skin: %d %d %d\n", red, green, blues);
    CHECK(red < 50 && green > 200 && blues > 500);
    press(2);
    CHECK(until(app, hand, [&] { return !room.changing(); }) && app.tiles().size() == 6 && room.rows()[2].now == "War");   // and the own choice is back

    table(false, true);   // the same mount may be ridden bare: one tile more, for no saddle at all
    CHECK(until(app, hand, [&] { return app.tiles().size() == 7; }) && room.rows()[2].now == "War" && rides_on("War"));
    press(6);
    CHECK(until(app, hand, [&] { return !room.changing(); }) && room.rows()[2].now.empty() && room.ride().coat == "Green" && rides_on("nil"));
    red = count(0), green = count(1), blues = count(2);
    std::printf("green and bare: %d %d %d\n", red, green, blues);
    CHECK(red < 50 && green > 500 && blues < 50);
    press(4);
    CHECK(until(app, hand, [&] { return !room.changing(); }) && room.rows()[2].now == "War" && count(2) > 200 && rides_on("War"));
    press(3);   // the skin with a saddle of its own is not worn bare
    CHECK(until(app, hand, [&] { return !room.changing(); }) && app.tiles().size() == 5 && room.rows()[2].now == "Pack");
    press(2);
    table(false);   // and without the word there is no such tile
    CHECK(until(app, hand, [&] { return !room.changing() && app.tiles().size() == 6; }) && room.rows()[2].now == "War");

    table(true);   // a new mount is ready: it is there without a start
    CHECK(until(app, hand, [&] { return room.rows().size() == 3 && room.rows()[0].options->size() == 2; }) && app.tiles().size() == 7);
    press(1);
    CHECK(until(app, hand, [&] { return !room.changing() && room.rows()[1].options->size() == 1; }) && room.ride().mount == "Ox" && room.rows()[1].now == "Red" && count(0) > 500);
    CHECK(room.rows().size() == 4 && app.tiles().size() == 7 && !room.rows()[2].locked && room.rows()[3].now.empty() && count(1) < 50 && count(2) > 200);
    press(5);   // the skin is worn: no saddle beside it, and none can be chosen
    CHECK(room.rows()[3].now == "Armour" && room.rows()[2].locked && room.rows()[2].now.empty() && app.tiles().size() == 7 && count(1) > 200 && count(2) < 50 && rides_on("nil"));
    press(4);
    CHECK(room.rows()[2].now.empty() && count(2) < 50);
    press(6);   // without the skin the saddle from before is back
    CHECK(!room.rows()[2].locked && room.rows()[2].now == "War" && count(1) < 50 && count(2) > 200);
    save(play / "mounts.json", "{ half");   // a broken table: the last good one goes on
    const auto later = GetTickCount64() + 2500;
    until(app, hand, [&] { return GetTickCount64() > later; });
    CHECK(room.rows().size() == 4 && room.rows()[0].options->size() == 2);
    table(true);
    room.set_ground("world");
    hand.frame();
    CHECK(room.rows().empty() && app.tiles().empty() && count(0) < 50);   // no horse and no tiles on the other ground
    }
    App again(root, nullptr, 1);   // it is kept
    again.remember(root / "view.json", true);
    again.read_index();
    Hand hand(again);
    hand.settle();
    open(again, hand);
    CHECK(until(again, hand, [&] { return again.moves().rows().size() == 4 && !again.moves().changing(); }) && again.moves().ride().mount == "Ox" && again.moves().rows()[0].now == "Ox");
}

}  // namespace

// ---- falling, in a process of its own

std::string text_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

int fallen(const std::string& kind, const fs::path& root) {
    fall::here("drawing");
    fall::watch(root, "window", true);
    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Red");
    picture_of(app, 640, 400);
#ifdef _WIN32
    if (kind == "gone") {   // as when Windows ends it at once
        fall::note("the last word");
        TerminateProcess(GetCurrentProcess(), 9);
    }
#endif
    if (kind != "caught") app.crash_test(kind);
    try { app.crash_test("throw"); } catch (const std::exception& e) { return fall::caught(e.what()) ? 5 : 6; }
    return 7;
}

void test_fall(const fs::path& work) {
    constexpr std::uint64_t gb = 1ull << 30, below = 0 - 4 * gb;   // a use below zero, as the driver gave it once
    CHECK(fall::card_line(24 * gb, 18 * gb, 6 * gb) == "Card:     6.0 of 24.0 GB in use by all programs, a moment later\n");
    CHECK(fall::card_line(24 * gb, 20 * gb, below) == "Card:     4.0 of 24.0 GB in use by all programs, a moment later\n");
    for (const auto free : {28 * gb, below}) CHECK(fall::card_line(24 * gb, free, below) == "Card:     it gave no number for its memory, a moment later\n");
    CHECK(fall::card_line(0, 0, 0) == "Card:     it gave no number for its memory, a moment later\n");
    const auto root = work / "fall", cache = root / "Pipeline/panel/cache", crash = cache / "crash";
    fs::create_directories(cache / "glb");
    fs::create_directories(crash);
    fs::copy_file(work / "red.glb", cache / "glb/red.glb");
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Red", "Red", 50, {listed("00-Body", glb_of("red"), 12, 2)})}));
    const auto self = own_path().wstring();
    const auto logs = [&] {
        std::set<fs::path> out;
        for (const auto& f : fs::directory_iterator(crash)) if (f.path().extension() == ".txt") out.insert(f.path());
        return out;
    };
    for (const char* day : {"01", "02", "03", "04"}) write(crash / (std::string("2020-01-") + day + "-120000-window-1.txt"), "UzCatalog fell long ago\n");
    write(crash / "2020-01-01-120000-window-1.dmp", "MDMP");

    struct Kind { const char* name; DWORD code; std::vector<const char*> says; };
#ifdef _WIN32
    constexpr bool dumps = true;
    const Kind kinds[] = {{"memory", EXCEPTION_ACCESS_VIOLATION, {"What:     memory that is not there (access violation), it was written at 0000000000000008", "Where:    catalog::fall::test  fall.cpp:", ", drawing\n", "catalog::App::crash_test  app.cpp:"}},
                          {"worker", 3, {"What:     std::terminate", "Words:    a test of the crash log", "App::crash_test", "app.cpp:", ", loads\n", "catalog::Worker::loop  background.cpp:"}},
                          {"terminate", 3, {"What:     std::terminate", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"throw", 0xE06D7363, {"What:     an exception that nobody caught", "Words:    a test of the crash log", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"caught", 5, {"What:     an exception ended the program", "Words:    a test of the crash log", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"purecall", 3, {"What:     a virtual function that has no body", "catalog::fall::test  fall.cpp:"}},
                          {"parameter", 3, {"What:     a wrong parameter", "catalog::fall::test  fall.cpp:"}},
                          {"stack", EXCEPTION_STACK_OVERFLOW, {"What:     the stack is full", "deeper  fall.cpp:"}},
                          {"card", 0, {"went on after a fault", "What:     the video card was lost", "the card says that nothing is wrong with it (887a0005, a test)", "catalog::fall::test  fall.cpp:"}}};
#else   // 128 and the signal that ended it
    constexpr bool dumps = false;   // the system has its own place for them
    const Kind kinds[] = {{"memory", 128 + SIGSEGV, {"What:     memory that is not there (access violation), it was written at 0000000000000008", "Where:    catalog::fall::test  fall.cpp:", ", drawing\n", "catalog::App::crash_test  app.cpp:"}},
                          {"worker", 128 + SIGABRT, {"What:     an exception that nobody caught", "Words:    a test of the crash log", "App::crash_test", "app.cpp:", ", loads\n", "catalog::Worker::loop  background.cpp:"}},
                          {"terminate", 128 + SIGABRT, {"What:     std::terminate", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"throw", 128 + SIGABRT, {"What:     an exception that nobody caught", "Words:    a test of the crash log", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"caught", 5, {"What:     an exception ended the program", "Words:    a test of the crash log", "Where:    catalog::fall::test  fall.cpp:"}},
                          {"purecall", 128 + SIGABRT, {"What:     a virtual function that has no body", "catalog::fall::test  fall.cpp:"}},
                          {"heap", 128 + SIGABRT, {"What:     std::terminate or abort", "catalog::fall::test  fall.cpp:"}},
                          {"stack", 128 + SIGSEGV, {"What:     the stack is full", "deeper  fall.cpp:"}},
                          {"card", 0, {"went on after a fault", "What:     the video card was lost", "the card says that nothing is wrong with it (fffffffc, a test)", "catalog::fall::test  fall.cpp:"}}};
#endif
    const auto until = [](auto&& done) { for (int i = 0; i < 3000 && !done(); ++i) Sleep(10); return done(); };
    std::vector<std::unique_ptr<Child>> children;   // until the end: with one of them the process that reads its fall would be ended too
    for (const auto& k : kinds) {
        const auto before = logs();
        auto& child = *children.emplace_back(std::make_unique<Child>());
        CHECK(child.start(L"\"" + self + L"\" --crash-test " + wide(k.name).wstring() + L" \"" + root.wstring() + L"\"", root, work / "fall.txt"));
        std::optional<DWORD> code;
        CHECK(until([&] { return code || (code = child.finished()); }) && *code == k.code);
        fs::path log;
        CHECK(until([&] {   // the names come a moment later
            for (const auto& f : logs()) if (!before.contains(f)) log = f;
            return !log.empty() && text_of(log).find("not read yet") == std::string::npos && text_of(log).size() > 500;
        }));
        const auto text = text_of(log);
        bool good = text.starts_with("UzCatalog ") && text.find("UTC)\n") != text.npos && text.find("\nVersion:  Toolbox ") != text.npos && text.find("\nOpen:     Creatures/Demons/Red/00-Body, tab model; Creatures, mode textured") != text.npos &&
                    text.find(", clip idle at ") != text.npos && text.find("\nMachine:  ") != text.npos && text.find("on the card: 12 triangles") != text.npos && text.find("a test of the crash log") != text.npos;
        for (const char* s : k.says) good = good && text.find(s) != text.npos;
        const bool goes_on = !std::strcmp(k.name, "card");
        good = good && log.filename().string().find(goes_on ? "-card-lost-" : "-window-") != std::string::npos && text_of(fs::path(log).replace_extension(".dmp")).starts_with("MDMP") == (dumps && !goes_on);
        if (!good) std::printf("%s:\n%s\n", k.name, text.c_str());
        CHECK(good);
    }
    CHECK(until([&] { return logs().size() == 10 && !fs::exists(crash / "2020-01-01-120000-window-1.dmp"); }) && fs::exists(crash / "2020-01-04-120000-window-1.txt"));   // the newest ten

    // the window is opened again, but not in a circle; what fell is told until it was read
    const auto all = logs();
    CHECK(fall::opens_again(*std::next(all.begin())));   // the first of those that fell now
    write(crash / "2020-02-01-120000-window-7.txt", "UzCatalog fell\n\nWhat:     this\nWords:    that\nWhere:    here  a.cpp:1\n");
    write(crash / "2020-02-01-120059-window-8.txt", "UzCatalog fell\n");
    write(crash / "2020-02-01-120159-window-9.txt", "UzCatalog fell\n");
    write(crash / "2020-02-01-120200-screenshot-9.txt", "UzCatalog fell\n");
    CHECK(!fall::opens_again(crash / "2020-02-01-120059-window-8.txt") && fall::opens_again(crash / "2020-02-01-120159-window-9.txt"));
    const auto that = fall::told(crash / "2020-02-01-120000-window-7.txt");
    CHECK(that.when == "01 Feb, 12:00:00" && that.what == "that" && that.where == "here  a.cpp:1");
    const auto last = fall::untold(crash);
    CHECK(last && last->log.filename().string().find("-window-") != std::string::npos && !last->when.empty() && !last->what.empty());

    App app(root, nullptr, 1);
    app.read_index();
    app.open("Demons/Red");
    Hand hand(app);
    hand.settle();
    const auto told = [&] { for (const auto& c : app.foot()) if (c.name == "message" && c.wide > 0) return c; return Cell{}; };   // at the foot of the window
    CHECK(!told().text.starts_with("The catalogue fell"));
    app.tell_fall(last);
    hand.settle();
    const auto line = told();
    CHECK(line.text.starts_with("The catalogue fell on " + last->when) && line.buttons.size() == 2 && line.buttons[1].first == "ok");
    write_png(work / "fell.png", app.renderer().read_back(hand.screen));
    hand.raw_click(line.at.x + line.wide - 10, hand.height + 31 - kStatusHigh / 2);
    hand.frame();
    CHECK(!told().text.starts_with("The catalogue fell") && !fall::untold(crash));

#ifdef _WIN32
    // ended by Windows, without a word of its own: what it did last is in window.run, the rest in the dump of Windows
    Child child;
    CHECK(child.start(L"\"" + self + L"\" --crash-test gone \"" + root.wstring() + L"\"", root, work / "fall.txt"));
    WaitForSingleObject(child.handle(), 30000);
    const auto left = text_of(crash / "window.run");
    DWORD process = 0;
    if (left.size() > sizeof process) std::memcpy(&process, left.data(), sizeof process);
    const std::wstring local_data = _wgetenv(L"LOCALAPPDATA") ? _wgetenv(L"LOCALAPPDATA") : L"";
    _wputenv_s(L"LOCALAPPDATA", (work / "local").c_str());
    write(work / "local/CrashDumps" / (fs::path(self).filename().string() + "." + std::to_string(process) + ".dmp"), "MDMP");
    fall::after_a_hard_end(crash);
    _wputenv_s(L"LOCALAPPDATA", local_data.c_str());
    const auto hard = fall::untold(crash);
    CHECK(process && hard && text_of(hard->log).find("Windows ended it at once") != std::string::npos && text_of(hard->log).find("the last word") != std::string::npos &&
          text_of(hard->log).find("\nOpen:     Creatures/Demons/Red/00-Body") != std::string::npos && !fs::exists(crash / "window.run"));
#endif
}

// Someone without patience, while the list and the files change under them.
void test_restless(const fs::path& work) {
    const auto root = work / "restless", cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    const char* const files[] = {"red", "blue", "scene", "rooms", "lit", "alive", "stone", "leaf"};
    for (const char* f : files) fs::copy_file(work / (std::string(f) + ".glb"), cache / "glb" / (std::string(f) + ".glb"));
    fs::copy_file(work / "level.glb", cache / "glb/level.glb");
    write_told(work / "rooms.glb", cache / "glb/dusk.glb", {{"photo", json::object()}}, nullptr);
    std::mt19937 chance(5);
    const auto list = [&] {
        const auto map = [&](const char* piece, const char* glb, const std::vector<const char*>& names) {
            auto one = listed(piece, glb_of(glb), 24, 0);
            one["scene"] = json::array();
            for (const char* n : names) one["scene"].push_back({{"name", n}, {"triangles", 12}});
            return one;
        };
        auto body = listed("00-Body", glb_of(files[chance() % 2]), 12, 2);   // another version of it now and then
        body["lods"] = {glb_of("level")};
        body["process"] = {step("concept", "done"), step("low", chance() % 2 ? "done" : "working")};
        std::vector<json> all{entry("Creatures/Demons/Red", "Red", chance() % 90, {body}), entry("Creatures/Demons/Blue", "Blue", 40, {listed("00-Body", glb_of("blue"), 12, 2)}), entry("Creatures/Demons/None", "None", 30, {listed("00-Body", "", 0, 0)}),
                              entry("Environments/Farm", "Farm", 20, {map("lit", chance() % 3 ? "lit" : "dusk", {"Altar", "Bell"}), map("dusk", "dusk", {"Hall", "Cell"}), map("plain", "scene", {"Altar", "Bell"})}, true)};
        if (chance() % 3 == 0) all.erase(all.begin() + chance() % all.size());   // it is gone from the list
        write(cache / "catalog.json", index_of(all));
    };
    list();
    App app(root, nullptr, 1);
    app.read_index();
    app.open("");
    const auto change = [&](int) {
        if (chance() % 6 == 0) list();
        if (chance() % 6 == 0) {   // a file that is written again, or half of it, or gone, while it may be read
            const std::string name = files[chance() % std::size(files)];
            const auto to = cache / "glb" / (name + ".glb");
            std::error_code none;
            const int what = chance() % 4;
            if (what == 0) fs::remove(to, none);
            else if (what == 1) { if (std::ofstream out(to, std::ios::binary); out) out << text_of(work / (name + ".glb")).substr(0, 900); }
            else fs::copy_file(work / (name + ".glb"), to, fs::copy_options::overwrite_existing, none);
        }
    };
    for (const auto light : {App::light_model, std::uint64_t{0}}) {   // as light models, and as heavy ones that wait for the open one to leave
        const auto kept = std::exchange(App::light_model, light);
        const auto r = be_restless(app, 400, light ? 11 : 12, change);
        App::light_model = kept;
        CHECK(app.settled() && r.opened > 60 && r.lists > 5 && r.pictures > 400);
        if (r.opened <= 60) std::printf("%d opened, %d lists, %d pictures, %d refused\n", r.opened, r.lists, r.pictures, r.refused);
    }
}

#include "hues_test.inl"
#include "paint_test.inl"
#include "relief_test.inl"
#include "dots_test.inl"
#include "arms_test.inl"
#include "person_test.inl"
#include "carried_test.inl"
#include "carry_test.inl"
#include "wardrobe_test.inl"
#include "garment_test.inl"
#include "adjust_test.inl"
#include "film_test.inl"
#include "agent/panel.h"
#include "agent_test.inl"

int main(int count, char** list) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // what was found before a crash is worth reading
    if (fall::reader()) return 0;   // one of its own processes has fallen
    std::string without;   // tests that are left out, with commas
    if (count > 3 && !std::strcmp(list[count - 2], "--without")) {
        without = ',' + std::string(list[count - 1]) + ',';
        count -= 2;
    }
    int part = 0, parts = 1;   // one of so many shares of the tests, for machines that work side by side
    if (count > 3 && !std::strcmp(list[count - 2], "--part")) {
        if (std::sscanf(list[count - 1], "%d/%d", &part, &parts) != 2 || part < 1 || part > parts) { std::printf("--part wants 1/4, 2/4 ...\n"); return 2; }
        --part;
        count -= 2;
    }
    const bool software = count > 2 && !std::strcmp(list[count - 1], "--software");   // as on a machine without a card
    count -= software;
    if (count > 3 && !std::strcmp(list[count - 2], "--backend")) {
        const std::string name = list[count - 1];
        Renderer::wanted = {.backend = name == "vulkan" ? uz::RHIBackend::Vulkan : name == "d3d12" ? uz::RHIBackend::DX12 : uz::RHIBackend::DX11, .debug = true};
        count -= 2;
    }
    Renderer::wanted.software = software;
    if (count == 4 && !std::strcmp(list[1], "--crash-test")) return fallen(list[2], list[3]);
    if (count < 2 || count > 3) { std::printf("usage: catalog_tests FOLDER [TEST] [--backend d3d11|d3d12|vulkan] [--software] [--part 1/4] [--without TEST,TEST]\n"); return 2; }   // a test starts this program as its own helper, with more words: that is refused
    const auto work = fs::absolute(list[1]);
    fs::remove_all(work);
    fs::create_directories(work);
    if (std::getenv("CATALOG_TESTS_FALL")) fall::watch(work, "tests", false);   // where a test falls: the log is in Pipeline/panel/cache/crash of the folder of the tests
    write_glb(work / "red.glb", {200, 20, 20});
    write_glb(work / "blue.glb", {20, 20, 200});
    write_glb(work / "level.glb", {9, 9, 9}, false, Made::Level);
    write_glb(work / "lost.glb", {9, 9, 9}, false, Made::Lost);
    write_glb(work / "scene.glb", {200, 20, 20}, false, Made::Scene);
    write_glb(work / "rooms.glb", {200, 20, 20}, false, Made::Rooms);
    write_glb(work / "bare.glb", {196, 148, 122}, false);
    write_glb(work / "flat.glb", {120, 110, 100}, false, Made::Stone);
    // what more than one test opens is written here: each test runs alone, and in any share
    write_told(work / "bare.glb", work / "leaf.glb", nullptr, {{"leaf", 1}});
    write_told(work / "flat.glb", work / "stone.glb", nullptr, {{"tiling", stone_told()}});
    write_told(work / "scene.glb", work / "lit.glb", {{"photo", json::object()}}, nullptr);
    write_told(work / "bare.glb", work / "alive.glb", {{"photo", json::object()}}, nullptr);
    const std::pair<const char*, void (*)(const fs::path&)> tests[] = {{"list", test_list}, {"twice", test_twice}, {"steps", test_steps}, {"picture", test_picture}, {"model", test_model}, {"studio", test_studio}, {"render", test_render}, {"told", test_told}, {"over", test_over}, {"photo", test_photo}, {"pulled", test_pulled},
                                                                      {"background", test_background}, {"carry", test_carry}, {"pace", [](const fs::path&) { test_pace(); }}, {"stand", test_stand}, {"pointed", test_pointed}, {"control", test_control}, {"pieces", test_pieces}, {"choices", test_choices}, {"try-on", test_try_on}, {"mounts", test_mounts}, {"film", test_film}, {"agent", test_agent}, {"icons", test_icons}, {"program", test_program}, {"process", test_process}, {"making", test_making}, {"clear", [](const fs::path&) { test_clear(); }}, {"follow", test_follow}, {"scene", test_scene}, {"map", test_map}, {"look", test_look}, {"set", test_set}, {"live", test_live}, {"day", test_day}, {"edit", test_edit}, {"sound", test_sound}, {"groups", test_groups}, {"sides", test_sides}, {"one-row", test_one_row}, {"foot", test_foot}, {"aside", test_aside}, {"now", test_now}, {"to-see", test_to_see}, {"beside", test_beside}, {"heavy", test_heavy}, {"helpers", test_helpers}, {"moves", test_moves}, {"cloth", test_cloth}, {"fall", test_fall}, {"restless", test_restless}, {"hues", test_hues}, {"paint", test_paint}, {"relief", test_relief}, {"dots", test_dots}, {"arms", test_arms}, {"person", test_person}, {"carried", test_carried}, {"stand_in", test_stand_in}, {"wardrobe", test_wardrobe}, {"garment", [](const fs::path&) { test_garment(); }}, {"adjust", test_adjust}};
    int place = 0;
    for (const auto& [name, run] : tests) {
        if (count > 2 && std::string(list[2]) != name) continue;
        if (without.find(',' + std::string(name) + ',') != without.npos) { std::printf("left %s\n", name); continue; }
        if (place++ % parts != part) continue;
        const int before = failures;
        const auto began = std::chrono::steady_clock::now();
        try { run(work); } catch (const std::exception& e) { ++failures; std::printf("%s: %s\n", name, e.what()); }
        std::printf("%s %s %.1f s\n", failures == before ? "ok  " : "FAIL", name, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
    }
    return failures ? 1 : 0;
}
