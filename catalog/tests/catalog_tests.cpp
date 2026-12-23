// Windowless checks of UzCatalog: the list, a skinned GLB made here, the studio, the helpers and the interface driven by
// simulated input. Everything is written below the folder given on the command line.
#include "app.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <stdexcept>

using namespace catalog;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

int failures = 0;
#define CHECK(what) do { if (!(what)) { ++failures; std::printf("%s(%d): %s\n", "catalog_tests.cpp", __LINE__, #what); } } while (false)
bool about(float a, float b, float within = 1e-3f) { return std::abs(a - b) <= within; }
bool throws(const std::function<void()>& run) { try { run(); } catch (const std::runtime_error&) { return true; } return false; }
void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

// A block 1 x 2 x 1 m standing on the floor: its lower corners follow the bone "root", its upper ones "tip" (1 m up).
// Clips: "Attack" turns tip by 90 degrees in 2 s, "idle" moves tip 1 m along X in 1 s (absent without clips).
void write_glb(const fs::path& file, std::array<std::uint8_t, 3> paint, bool clips = true) {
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
    for (int axis = 0; axis < 3; ++axis)
        for (const float side : {-1.f, 1.f}) {
            const auto first = static_cast<std::uint16_t>(position.size() / 3);
            for (int corner = 0; corner < 4; ++corner) {
                const float a = corner & 1 ? 1.f : -1.f, b = corner & 2 ? 1.f : -1.f;
                float p[3];
                p[axis] = side; p[(axis + 1) % 3] = a; p[(axis + 2) % 3] = b;
                position.insert(position.end(), {p[0] / 2, p[1] + 1, p[2] / 2});
                for (int k = 0; k < 3; ++k) normal.push_back(k == axis ? side : 0.f);
                uv.insert(uv.end(), {(a + 1) / 2, (b + 1) / 2});
                joint.insert(joint.end(), {static_cast<std::uint8_t>(p[1] > 0), 0, 0, 0});
                weight.insert(weight.end(), {1, 0, 0, 0});
            }
            for (const int k : side > 0 ? std::array{0, 1, 2, 2, 1, 3} : std::array{0, 2, 1, 1, 2, 3}) index.push_back(static_cast<std::uint16_t>(first + k));
        }
    json attributes{{"POSITION", accessor(position, 5126, "VEC3", 24, {{"min", {-.5, 0, -.5}}, {"max", {.5, 2, .5}}})}, {"NORMAL", accessor(normal, 5126, "VEC3", 24)},
                    {"TEXCOORD_0", accessor(uv, 5126, "VEC2", 24)}, {"JOINTS_0", accessor(joint, 5121, "VEC4", 24)}, {"WEIGHTS_0", accessor(weight, 5126, "VEC4", 24)}};
    const auto indices = accessor(index, 5123, "SCALAR", index.size());
    const std::vector<float> bind{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1};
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

// ---- pictures and models

void test_picture(const fs::path& work) {
    Picture wide_one{40, 20, {}};
    for (int y = 0; y < 20; ++y) for (int x = 0; x < 40; ++x) wide_one.rgba.insert(wide_one.rgba.end(), {static_cast<std::uint8_t>(x < 10 || x >= 30 ? 255 : 0), 100, 7, 255});
    write_png(work / "wide.png", wide_one);
    const auto same = read_picture(work / "wide.png");
    CHECK(same.width == 40 && same.height == 20 && same.rgba == wide_one.rgba);
    const auto small_one = read_picture(work / "wide.png", 8);   // the centre square: the red sides are cut off
    CHECK(small_one.width == 8 && small_one.height == 8 && at(small_one, 1, 4).r < 40 && at(small_one, 4, 4).g == 100);
    write(work / "not.png", "text");
    CHECK(throws([&] { read_picture(work / "not.png"); }));
}

void test_model(const fs::path& work) {
    const auto m = load_glb(work / "red.glb");
    CHECK(m.triangles() == 12 && m.bones() == 2 && m.clips.size() == 2 && m.images.size() == 1);
    CHECK(m.clips[0].name == "Attack" && m.clips[m.start_clip()].name == "idle" && about(m.clips[0].duration, 2));
    CHECK(about(m.box.lo.y, 0) && about(m.box.hi.y, 2) && about(m.box.hi.x, .5f));
    const auto moved = pose_box(m, m.start_clip(), .5f);   // the upper half leans to one side, the feet stay
    CHECK(about(moved.lo.x, -.5f) && about(moved.hi.x, 1) && about(moved.hi.y, 2));
    const auto turned = pose_box(m, 0, 2);   // tip turned by 90 degrees about Z: its corners reach from 1.5 to .5 m high
    CHECK(about(turned.hi.y, 1.5f) && about(turned.lo.x, -1));
    const auto swapped = pose_box(m, -1, 0, DirectX::XMMatrixRotationZ(DirectX::XM_PIDIV2));
    CHECK(about(swapped.hi.x - swapped.lo.x, 2) && about(swapped.hi.y - swapped.lo.y, 1));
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
    const auto before = r.video_memory();
    for (int i = 0; i < 25; ++i) {
        r.open(load_glb(work / (i % 2 ? "red.glb" : "blue.glb")), true);
        draw();
    }
    CHECK(r.video_memory() <= before + (8u << 20));
    r.close();
    CHECK(!r.model());
    v.backdrop = false;
    CHECK(apart(at(draw(), 100, 75), kBack) == 0);
}

// ---- helpers

void test_background(const fs::path& work) {
    CHECK(FolderWatch::matters(L"Demons\\Lasher\\preview.png") && FolderWatch::matters(L"a/T_Body_BaseColor.png") && FolderWatch::matters(L"x\\Low.BLEND"));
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
    CHECK(told("preview.png"));
    CHECK(!told("notes.txt"));
    Child child;
    CHECK(child.start(L"cmd /c echo said & exit 3", work, work / "child.log"));
    CHECK(!child.start(L"cmd /c exit 0", work, work / "child.log"));   // one at a time
    WaitForSingleObject(child.handle(), 20000);
    const auto code = child.finished();
    CHECK(code && *code == 3 && !child.running());
    std::string line;
    std::getline(std::ifstream(work / "child.log"), line);
    CHECK(line.starts_with("said"));
    CHECK(!child.start(L"no-such-program-anywhere.exe", work, work / "child.log"));
}

// ---- the program, with a hand on a mouse that does not exist

struct Hand {
    App& app;
    int width = 1616, height = 869;
    Com<ID3D11Texture2D> screen;
    Com<ID3D11RenderTargetView> target;
    explicit Hand(App& a) : app(a) {
        const CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1, D3D11_BIND_RENDER_TARGET);
        if (FAILED(app.renderer().device()->CreateTexture2D(&d, nullptr, &screen)) || FAILED(app.renderer().device()->CreateRenderTargetView(screen.Get(), nullptr, &target)))
            throw std::runtime_error("no picture to draw into");
    }
    void frame(float seconds = 0) { app.draw_frame(target.Get(), width, height, seconds); }
    void settle() {
        for (int i = 0; i < 3; ++i) {
            for (int wait = 0; !app.settled() && wait < 10000; ++wait) { Sleep(1); app.poll(); }
            app.poll();
            frame();
        }
        CHECK(app.settled());
    }
    void move(float x, float y) { ImGui::GetIO().AddMousePosEvent(x, y); frame(); frame(); }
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
    app.read_index();
    app.open("");
    Hand hand(app);
    hand.settle();
    auto& view = app.view();
    const auto* model = app.renderer().model();
    CHECK(app.open_id() == "Creatures/Demons/First/00-Body" && app.status().empty());
    if (!model) throw std::runtime_error("the first model did not open: " + app.status());
    CHECK(model->clips[view.clip].name == "idle");
    const auto seen = [&](float x, float y) { return at(app.renderer().read_back(hand.screen.Get()), static_cast<int>(x), static_cast<int>(y)); };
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
    hand.click(390, 19);
    CHECK(view.mode == Mode::Clay);
    hand.click(462, 19);
    CHECK(view.mode == Mode::Uv);
    hand.move(788, 434);
    hand.wheel(3);
    CHECK(view.uv_zoom > 1.2f);
    hand.click(338, 19);
    CHECK(view.mode == Mode::Textured);
    hand.click(512, 19);   // front: everything in view again
    CHECK(about(view.camera.yaw, 0) && about(view.camera.zoom, 1));
    hand.click(669, 19);
    CHECK(view.skeleton);
    hand.click(760, 19);
    CHECK(view.grid);

    // the clip bar: play, the time slider, and time that passes only while it plays
    const float still = view.time;
    app.playing = false;
    hand.frame(.1f);
    CHECK(about(view.time, still));
    hand.click(554, 851);
    CHECK(app.playing);
    hand.frame(.1f);
    CHECK(about(view.time, still + .1f));
    hand.click(962, 851);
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
    hand.click(150, 285);
    hand.settle();
    CHECK(app.open_id() == "Environments/Cave" && !app.renderer().model() && app.status().empty());
    CHECK(apart(seen(788, 434), {200, 200, 200}) < 6);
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

// The first start on a project without a list: a stand-in for portal.py lists a model that has no preview, then builds it.
void test_helpers(const fs::path& work) {
    const auto root = work / "first start";
    write(root / "Pipeline/panel/portal.py", R"(import json, pathlib, shutil, sys
root = pathlib.Path(__file__).parents[2]
cache = root / 'Pipeline/panel/cache'
glb = cache / 'glb/new.glb'
if sys.argv[1] == '--build':
    assert sys.argv[2] == 'Creatures/Demons/Fresh Beast/00-Body'
    glb.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy(root.parent / 'red.glb', glb)
else:
    done = glb.is_file()
    model = {'piece': '00-Body', 'name': 'Body', 'label': '', 'glb': 'Pipeline/panel/cache/glb/new.glb' if done else None, 'key': 'new', 'stale': not done, 'time': 5}
    entry = {'id': 'Creatures/Demons/Fresh Beast', 'name': 'Fresh Beast', 'family': 'Demons', 'section': 'creatures', 'time': 5, 'models': [model]}
    (cache / 'catalog.json').write_text(json.dumps({'format': 'uz.catalog/1', 'entries': [entry], 'problems': []}))
)");
    fs::create_directories(root / "Pipeline/panel/cache");
    fs::create_directories(root / "Creatures/Demons/Fresh Beast");
    fs::create_directories(root / "Environments");
    App app(root, nullptr, 1);
    app.read_index();
    CHECK(app.library().entries.empty() && !app.status().empty());
    app.start_helpers();
    Hand hand(app);
    const auto until = [&](auto&& done) {   // waits the way the window does: for a handle or for the next thing due
        for (const auto end = GetTickCount64() + 30000; !done() && GetTickCount64() < end;) {
            const auto handles = app.handles();
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, std::min<DWORD>(app.next_deadline(), 1000));
            app.poll();
            hand.frame();
        }
        return done();
    };
    CHECK(until([&] { return app.renderer().model() != nullptr; }));
    CHECK(app.open_id() == "Creatures/Demons/Fresh Beast/00-Body" && app.status().empty());
    CHECK(until([&] { return !app.helping(); }));
    CHECK(app.next_deadline() == INFINITE);   // nothing left to do: the program sleeps
    write(root / "Creatures/Demons/Fresh Beast/preview.png", "new");
    CHECK(until([&] { return app.next_deadline() != INFINITE; }) && app.next_deadline() <= 20000);   // the list will be read again
}

}  // namespace

int main(int count, char** list) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // what was found before a crash is worth reading
    if (count != 2) { std::printf("usage: catalog_tests FOLDER\n"); return 2; }
    const auto work = fs::absolute(list[1]);
    fs::remove_all(work);
    fs::create_directories(work);
    write_glb(work / "red.glb", {200, 20, 20});
    write_glb(work / "blue.glb", {20, 20, 200});
    const std::pair<const char*, void (*)(const fs::path&)> tests[] = {{"list", test_list}, {"picture", test_picture}, {"model", test_model}, {"studio", test_studio},
                                                                      {"background", test_background}, {"program", test_program}, {"helpers", test_helpers}};
    for (const auto& [name, run] : tests) {
        const int before = failures;
        try { run(work); } catch (const std::exception& e) { ++failures; std::printf("%s: %s\n", name, e.what()); }
        std::printf("%s %s\n", failures == before ? "ok  " : "FAIL", name);
    }
    return failures ? 1 : 0;
}
