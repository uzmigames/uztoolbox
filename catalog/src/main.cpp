// UzCatalog: every creature and prop of the project as a 3D model, in a native window.
//   UzCatalog                                            the window, on the newest creature
//   UzCatalog --model "Demons/Abyssal Lasher" [--tab T]   the window, on that model
//   UzCatalog --moves game|CLIP                          the window, in the game or on that clip of the players
//   UzCatalog --screenshot out.png [--model ID|FILE.glb] [--size 1200x900] [--ui] [--mode textured|clay|wire|uv|render]
//             [--light sun|evening|overcast] [--sun DEGREES round the model]    of the mode render
//             [--side front|quarter|side|back] [--clip NAME] [--time S] [--off colour,normal,orm,ao,glow] [--skeleton]
//             [--grid] [--backdrop] [--cloth off] [--wind METRES A SECOND] [--film N [--every S]: N pictures of the clip side by side] [--area Creatures|Players|Maps|VFX] [--filter WORDS] [--order newest|name|animations|triangles]
//             [--texture KIND[:r|g|b]] [--lod N] [--tab model|process|screenshots|render] [--step ID] [--object NAME [--look High|Low|Painted|Render]]
//             [--shot NAME: the camera of a photograph; without --ui only its set, or its scene] [--edit PIECE: its controls, with that piece chosen]
//             [--upscale off|quality|balanced|performance]    no window: one picture (the upscale: as it looks while it moves)
//   UzCatalog --screenshot out.png --moves CLIP [--time S] [--root-motion] [--skeleton] [--eye yaw,pitch,metres] [--size]    the animations of the players: the program with that clip
//   UzCatalog --screenshot out.png --moves game [--keys "w 1.5, w+d 1 90, - 1"] [--set stay=.1,looks=1] [--film N] [--size of one picture]   the game plays these keys (seconds; degrees a second of
//                                                        the mouse): N pictures side by side, and what was measured; without --film the program as it looks at the end
//   UzCatalog --check                                    no window: opens every model of the list
//   UzCatalog --switches N --report out.json [--older DIR] [--hold S]    no window: video memory and time per switch; waits S
//                                                        seconds on the first model and again on it at the end
//   UzCatalog --hidden-run S --report out.json [--tour]  the window loop without showing it: frames, CPU and what held up the drawing, playing/idle/minimised;
//                                                        the tour goes on with a sign that turns, a list that is read again, other models and the pictures of their steps
//   UzCatalog --bench N --report out.json [as for a picture]     no window: what a picture of that view costs on the processor and on the card, over N of them while the camera turns
//   UzCatalog --restless N [--seed S] [--filter WORDS]   no window: N steps through whatever there is, in any order
//   UzCatalog --crash-test memory|worker|terminate|throw|purecall|parameter|stack|heap|card [--hidden-run 1]    falls on purpose: its log is in Pipeline/panel/cache/crash
//   any of them with --backend d3d11|d3d12     how it talks to the video card (d3d12 when not said); with [--card-debug | --card-validate]: what the debug layer of Direct3D finds goes to stderr, and without a window the program ends with 3
// Whoever falls starts the program again with --fell LOG and what belongs to it (fall.hpp); --again opens the window too.
#include "app.hpp"
#include "bench.hpp"
#include "fall.hpp"

#include <nlohmann/json.hpp>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

using namespace catalog;

namespace {

struct Arguments {
    std::map<std::string, std::string> values;
    bool has(const std::string& name) const { return values.contains(name); }
    std::string get(const std::string& name, const std::string& otherwise = "") const {
        const auto at = values.find(name);
        return at == values.end() ? otherwise : at->second;
    }
};

std::string narrow(const wchar_t* text) {
    const auto s = std::filesystem::path(text).u8string();
    return {s.begin(), s.end()};
}

Arguments parse() {
    static const std::set<std::string> valued{"root", "from", "model", "screenshot", "size", "mode", "side", "clip", "time", "off", "texture", "filter", "order", "switches", "report", "older", "hold", "hidden-run", "lod", "tab", "step", "object", "area", "upscale", "shot", "edit", "look", "light", "sun", "eye", "moves", "keys", "film", "set", "cloth", "wind", "every", "restless", "seed", "crash-test", "fell", "process", "thread", "pointers", "bench", "backend"},
        plain{"again", "ui", "skeleton", "grid", "backdrop", "check", "root-motion", "tour", "card-debug", "card-validate"};
    int count = 0;
    LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count);
    Arguments out;
    for (int i = 1; i < count; ++i) {
        std::string name = narrow(list[i]);
        if (!name.starts_with("--")) throw std::runtime_error("unexpected argument " + name);
        name.erase(0, 2);
        if (plain.contains(name)) out.values[name] = "1";
        else if (valued.contains(name) && i + 1 < count) out.values[name] = narrow(list[++i]);
        else throw std::runtime_error("unknown or incomplete option --" + name);
    }
    LocalFree(list);
    return out;
}

std::filesystem::path find_root(const Arguments& a) {
    const auto good = [](const std::filesystem::path& p) { std::error_code none; return std::filesystem::exists(p / "Pipeline/panel/portal.py", none); };
    if (a.has("root")) {
        const auto root = std::filesystem::absolute(wide(a.get("root")));
        if (!good(root)) throw std::runtime_error("--root is not the project folder");
        return root;
    }
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    for (auto p = std::filesystem::path(self).parent_path();; p = p.parent_path()) {
        if (good(p)) return p;
        if (p == p.parent_path()) break;
    }
    if (good(std::filesystem::current_path())) return std::filesystem::current_path();
    throw std::runtime_error("The project folder was not found. Keep UzCatalog.exe inside the Assets3D folder.");
}

template <class T> T choose(const std::string& value, const std::vector<std::pair<const char*, T>>& all) {
    for (const auto& [name, v] : all) if (value == name) return v;
    throw std::runtime_error("unknown value " + value);
}

Tab tab_of(const Arguments& a) { return choose<Tab>(a.get("tab"), {{"model", Tab::Model}, {"process", Tab::Process}, {"screenshots", Tab::Screenshots}, {"render", Tab::Render}}); }

double milliseconds(LONGLONG from) {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(now.QuadPart - from) * 1000 / frequency.QuadPart;
}
LONGLONG ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

double opened_ms = 0;   // from the order to open a model until its first picture was on the card

int bench_of(App& app, const Arguments& a, int width, int height, bool clocked, const std::function<void(int)>& draw);

int moves_picture(App& app, const Arguments& a, int width, int height) {
    app.show_area(kAreas[1]);
    app.show_moves(true);
    settle(app);
    auto& room = app.moves();
    if (!room.ready()) throw std::runtime_error(room.status());
    room.show_bones(a.has("skeleton"));
    if (a.get("moves") == "game") {
        std::string report;
        std::istringstream values(a.get("set"));
        for (std::string one; std::getline(values, one, ',');) {
            const auto at = one.find('=');
            if (at == std::string::npos) throw std::runtime_error("--set takes name=value,name=value");
            room.set_value(one.substr(0, at), std::stod(one.substr(at + 1)));
        }
        const int count = a.has("film") ? std::stoi(a.get("film")) : 1;
        const auto film = room.film(a.get("keys", "- 0.5"), count, a.has("film") ? width : 64, a.has("film") ? height : 64, report);
        std::printf("%s\n", report.c_str());
        if (a.has("film")) { write_png(wide(a.get("screenshot")), film); return 0; }
    } else room.show_clip(a.get("moves"), std::stof(a.get("time", "0")), a.has("root-motion"));
    if (a.has("eye")) {
        float yaw, pitch, away;
        if (std::sscanf(a.get("eye").c_str(), "%f,%f,%f", &yaw, &pitch, &away) != 3) throw std::runtime_error("--eye takes yaw,pitch,metres");
        room.turn_eye(yaw / 57.29578f, pitch / 57.29578f, away);
    }
    if (a.has("bench")) return bench_of(app, a, width, height, false, [&](int) { room.draw_clip(width, height); });
    write_png(wide(a.get("screenshot")), picture_of(app, width, height));
    return 0;
}

int bench_of(App& app, const Arguments& a, int width, int height, bool clocked, const std::function<void(int)>& draw) {
    auto out = bench(app.renderer(), std::stoi(a.get("bench")), clocked, draw);
    out["size"] = {width, height};
    out["opened_ms"] = opened_ms;
    if (const auto* m = app.renderer().model()) out["triangles"] = m->triangles();
    std::ofstream(wide(a.get("report"))) << out.dump(1);
    return 0;
}

void tell_cloth(const Renderer& r, const View& view) {
    if (const auto* cloth = r.cloth(); cloth && view.cloth)
        std::printf("cloth: %zu points, %zu vertices, %llu steps of %.3f ms, dressed in %.3f ms\n", cloth->points(), cloth->vertices(), static_cast<unsigned long long>(cloth->steps()), cloth->step_ms(), cloth->dress_ms());
}

int screenshot(App& app, const Arguments& a) {
    int width = 1200, height = 900;
    if (std::sscanf(a.get("size", "1200x900").c_str(), "%dx%d", &width, &height) != 2 || width < 16 || height < 16 || width > 8192 || height > 8192)
        throw std::runtime_error("--size is WIDTHxHEIGHT");
    if (a.has("moves")) return moves_picture(app, a, width, height);
    const auto begun = ticks();
    app.open(a.get("model"));
    settle(app);
    if (a.has("bench") && app.renderer().model()) {
        app.renderer().draw(app.view(), width, height);
        app.renderer().read_back(app.renderer().drawn());
    }
    opened_ms = milliseconds(begun);
    if (a.has("tab")) app.show_tab(tab_of(a));
    if (a.has("shot") && app.photographed()) {   // a scene that is lit like a photograph
        const int view = app.find_view(a.get("shot"));
        if (view < 0) throw std::runtime_error("no photograph called " + a.get("shot"));
        app.show_tab(Tab::Render);
        app.look_from(view);
        app.arrive();
    } else if (a.has("shot")) {
        const int shot = app.find_photograph(a.get("shot"));
        if (shot < 0) throw std::runtime_error("no photograph called " + a.get("shot"));
        app.show_tab(Tab::Screenshots);
        app.go_to(shot);
        settle(app);
        app.arrive();
        if (!app.stage() || !app.stage()->is_open()) throw std::runtime_error(app.status().empty() ? "this photograph has no set" : app.status());
        if (a.has("edit")) {   // the set with its controls, and one of its pieces chosen
            const int piece = app.find_piece(a.get("edit"));
            if (piece == -1) throw std::runtime_error("no piece called " + a.get("edit"));
            app.edit_scene(true);
            app.choose_piece(piece);
        }
        if (a.has("bench")) {   // its light is gathered while the camera turns, as in the window
            Lens lens = app.lens();
            return bench_of(app, a, width, height, false, [&](int) {
                lens.turn(.01f, 0);
                app.stage()->refine(1);
                app.stage()->draw(lens, width, height);
            });
        }
        app.light_set();
        if (!a.has("ui")) {
            app.stage()->draw(app.lens(), width, height);
            write_png(wide(a.get("screenshot")), app.renderer().read_back(app.stage()->drawn()));
            return 0;
        }
    }
    if (a.has("step")) {
        const auto& steps = app.shown().steps;
        const auto at = std::find_if(steps.begin(), steps.end(), [&](const Step& s) { return s.id == a.get("step"); });
        if (at == steps.end()) throw std::runtime_error("no step called " + a.get("step"));
        app.show_step(static_cast<int>(at - steps.begin()));
    }
    if (a.has("lod")) {
        const int level = std::stoi(a.get("lod"));
        app.show_level(level);
        settle(app);
        if (app.level() != level) throw std::runtime_error(app.status().empty() ? "this model has no LOD" + a.get("lod") : app.status());
    }
    if (a.has("object")) {
        const int object = app.find_object(a.get("object"));
        if (object < 0) throw std::runtime_error("no object called " + a.get("object"));
        app.show_object(object);
        settle(app);
        if (a.has("look")) {   // of a piece of a map: its High, its Low, Painted
            app.show_look(a.get("look"));
            settle(app);
            if (!app.look() || app.look()->name != (a.get("look") == "Render" ? "Painted" : a.get("look")) || !app.on_own_file()) throw std::runtime_error(app.status().empty() ? "this piece has no such look, or its file was not made yet (Pipeline/panel/piece_look.py)" : app.status());
        }
    }
    auto& view = app.view();
    const auto* model = app.renderer().model();
    if (!model && !a.has("ui")) throw std::runtime_error(app.status().empty() ? "this entry has no 3D model" : app.status());
    app.show_mode(choose<Mode>(a.get("mode", a.get("look") == "Render" ? "render" : "textured"), {{"textured", Mode::Textured}, {"clay", Mode::Clay}, {"wire", Mode::Wire}, {"uv", Mode::Uv}, {"render", Mode::Render}}));
    settle(app);   // of a piece alone it shows another look
    if (view.mode == Mode::Render && !app.can_render()) throw std::runtime_error("this model is not painted yet");
    view.weather = choose<Weather>(a.get("light", "sun"), {{"sun", Weather::Sun}, {"evening", Weather::Evening}, {"overcast", Weather::Overcast}});
    if (a.has("light")) app.weather() = view.weather;
    if (a.has("sun")) view.sun = app.light().sun_turn = std::stof(a.get("sun"));
    const auto from_where = [&] {   // --eye yaw,pitch,zoom[,x,y,z]: degrees; the last three move the point that is looked at, in metres
        if (a.has("from")) {   // --from x,y,z,yaw,pitch,metres: the point that is looked at, the way the eye lies from it in degrees, and how far; for photographs out of doors
            float x, y, z, yaw, pitch, away;
            if (std::sscanf(a.get("from").c_str(), "%f,%f,%f,%f,%f,%f", &x, &y, &z, &yaw, &pitch, &away) != 6 || away <= 0) throw std::runtime_error("--from takes x,y,z,yaw,pitch,metres");
            if (app.in_render()) return app.stand_at({x, y, z, yaw, pitch, away});
            auto& c = view.camera;
            c.target = {x, y, z};
            c.yaw = yaw * 3.14159265f / 180;
            c.pitch = pitch * 3.14159265f / 180;
            c.zoom = 1;
            c.half_width = 1e-3f;
            c.half_height = away * .3152988f / 1.2f;   // Camera::away() of it is this distance again
            return;
        }
        if (!a.has("eye")) return;
        std::istringstream in(a.get("eye"));
        std::vector<float> v;
        for (std::string part; std::getline(in, part, ',');) v.push_back(std::stof(part));
        if (v.size() != 3 && v.size() != 6) throw std::runtime_error("--eye takes yaw,pitch,zoom[,x,y,z]");
        auto& c = view.camera;
        c.yaw = v[0] * 3.14159265f / 180;
        c.pitch = v[1] * 3.14159265f / 180;
        c.zoom = v[2];
        if (v.size() == 6) c.target = {c.target.x + v[3], c.target.y + v[4], c.target.z + v[5]};
    };
    view.skeleton = a.has("skeleton");
    view.grid = a.has("grid");
    view.backdrop = a.has("backdrop");
    view.cloth = choose<bool>(a.get("cloth", "on"), {{"on", true}, {"off", false}});
    view.wind = std::clamp(std::stof(a.get("wind", "0")), 0.f, 30.f);
    if (a.has("side")) app.show_side(choose<Side>(a.get("side"), {{"front", Side::Front}, {"quarter", Side::Quarter}, {"side", Side::Profile}, {"back", Side::Back}}));
    if (model && a.has("clip")) {
        const auto at = std::find_if(model->clips.begin(), model->clips.end(), [&](const Clip& c) { return c.name == a.get("clip"); });
        if (at == model->clips.end()) throw std::runtime_error("no clip called " + a.get("clip"));
        view.clip = static_cast<int>(at - model->clips.begin());
    }
    view.time = std::stof(a.get("time", "0"));
    from_where();
    app.renderer().settle_cloth(view);   // as the clip has it at that time
    if (model && view.backdrop) view.camera.fit(*model, view.clip, view.time, view.only);   // a picture for the list
    std::string off = a.get("off");
    for (std::size_t at; !off.empty(); off.erase(0, at == std::string::npos ? at : at + 1)) {
        at = off.find(',');
        app.switch_map(choose<unsigned>(off.substr(0, at), {{"colour", MapColor}, {"normal", MapNormal}, {"orm", MapOrm}, {"ao", MapAo}, {"glow", MapGlow}}));
    }
    auto& r = app.renderer();
    const auto file = wide(a.get("screenshot"));
    if (!a.has("ui")) {
        View shot = app.in_render() ? app.scene_view(static_cast<float>(width) / height) : view;
        shot.maps = MapAll & ~app.maps_off();
        const float scale = choose<float>(a.get("upscale", "off"), {{kUpscales[0].name, kUpscales[0].scale}, {kUpscales[1].name, kUpscales[1].scale}, {kUpscales[2].name, kUpscales[2].scale}, {kUpscales[3].name, kUpscales[3].scale}});
        if (a.has("bench")) {
            const float length = model && shot.clip >= 0 ? model->clips[shot.clip].duration : 0;
            return bench_of(app, a, width, height, true, [&](int) {
                shot.camera.yaw += .01f;
                if (length > 0) {
                    shot.time = std::fmod(shot.time + 1 / 60.f, length);
                    r.move_cloth(shot, 1 / 60.f, 1);
                }
                r.draw(shot, width, height, scale);
            });
        }
        if (a.has("film")) {   // played on from that time, as the window does it
            const int count = std::clamp(std::stoi(a.get("film")), 1, 64);
            const float every = std::clamp(std::stof(a.get("every", ".0333")), .001f, 10.f), length = model && shot.clip >= 0 ? model->clips[shot.clip].duration : 0;
            Picture film{width * count, height, std::vector<std::uint8_t>(std::size_t{4} * width * count * height)};
            for (int i = 0; i < count; ++i) {
                for (float left = i ? every : 0; left > 0 && length > 0; left -= 1 / 60.f) {
                    const float passes = std::min(left, 1 / 60.f);
                    shot.time = std::fmod(shot.time + passes, length);
                    r.move_cloth(shot, passes, 1);
                }
                do r.draw(shot, width, height, scale); while (r.unfinished());
                const auto one = r.read_back(r.drawn());
                for (int y = 0; y < height; ++y) std::memcpy(&film.rgba[(std::size_t(y) * film.width + std::size_t(i) * width) * 4], &one.rgba[std::size_t(y) * width * 4], std::size_t(width) * 4);
            }
            tell_cloth(r, view);
            write_png(file, film);
            return 0;
        }
        const auto start = ticks();
        int pictures = 0;
        do { r.draw(shot, width, height, scale); ++pictures; } while (r.unfinished());   // out of doors it takes some to be done
        const auto done = r.read_back(r.drawn());
        tell_cloth(r, view);
        if (shot.mode == Mode::Render) std::printf("%d pictures in %.1f ms\n", pictures, milliseconds(start));
        write_png(file, done);
        return 0;
    }
    app.list_as(a.get("filter"), choose<Order>(a.get("order", "newest"), {{"newest", Order::Newest}, {"name", Order::Name}, {"animations", Order::Clips}, {"triangles", Order::Triangles}}));
    if (a.has("area")) {
        app.show_area(choose<const char*>(a.get("area"), {{kAreas[0], kAreas[0]}, {kAreas[1], kAreas[1]}, {kAreas[2], kAreas[2]}, {kAreas[3], kAreas[3]}}));
        settle(app);
    }
    if (a.has("texture")) {
        const auto t = a.get("texture");
        const auto colon = t.find(':');
        app.open_texture(t.substr(0, colon), colon == std::string::npos ? 0 : choose<int>(t.substr(colon + 1), {{"r", 1}, {"g", 2}, {"b", 3}}));
    }
    write_png(file, picture_of(app, width, height));
    return 0;
}

int check_all(App& app) {
    int bad = 0;
    for (const auto& e : app.library().entries)
        for (const auto& m : e.models) {
            const auto start = ticks();
            app.open(m.piece.empty() ? e.id : e.id + '/' + m.piece);
            settle(app);
            bool ok = app.status().empty();
            if (ok && app.renderer().model()) app.renderer().draw(app.view(), 1280, 960);
            for (int level = 1; ok && level <= static_cast<int>(m.lods.size()); ++level) {
                app.show_level(level);
                settle(app);
                app.renderer().draw(app.view(), 1280, 960);
                ok = app.level() == level && app.status().empty();
            }
            bad += !ok;
            std::printf("%s %s%s%s %s %.0f ms%s%s\n", ok ? "ok  " : "FAIL", e.name.c_str(), m.piece.empty() ? "" : "/", m.piece.c_str(), m.glb.empty() ? "picture" : "model", milliseconds(start),
                        ok ? "" : " ", app.status().c_str());
        }
    std::printf("%d not opened\n", bad);
    return bad ? 1 : 0;
}

int switches(App& app, const Arguments& a) {
    std::vector<std::string> files;
    for (const auto& e : app.library().entries)
        for (const auto& m : e.models) if (!m.glb.empty()) files.push_back(e.id + '/' + m.piece);
    if (a.has("older"))
        for (const auto& f : std::filesystem::directory_iterator(wide(a.get("older"))))
            if (f.path().extension() == ".glb") files.push_back(std::filesystem::absolute(f.path()).generic_string());
    if (files.empty()) throw std::runtime_error("no model to switch between");
    nlohmann::json rows = nlohmann::json::array();
    const int count = std::stoi(a.get("switches"));
    for (int i = 0; i <= count; ++i) {   // one opening, then the switches; it ends on the model it began with
        const auto& file = files[i == count ? 0 : i % files.size()];
        const auto start = ticks();
        app.open(file);
        settle(app);
        const auto* m = app.renderer().model();
        if (!m) throw std::runtime_error(file + ": " + app.status());
        app.renderer().draw(app.view(), 1920, 1200);
        app.renderer().read_back(app.renderer().drawn());   // waits for the card
        rows.push_back({{"model", file}, {"triangles", m->triangles()}, {"open_ms", milliseconds(start)}, {"video_memory_bytes", app.renderer().video_memory()}});
        if (i == 0 || i == count) Sleep(static_cast<DWORD>(std::stod(a.get("hold", "0")) * 1000));   // time to measure it from outside
    }
    std::ofstream(wide(a.get("report"))) << nlohmann::json{{"process", GetCurrentProcessId()}, {"rows", rows}}.dump(1);
    return 0;
}

int restless(App& app, const Arguments& a) {
    const int steps = std::stoi(a.get("restless"));
    app.list_as(a.get("filter"), Order::Name);
    const auto r = be_restless(app, steps, std::stoul(a.get("seed", "1")));
    std::printf("%d steps: %d models opened, %d lists read, %d pictures, %d refused, at most %.2f GB on the card\n", steps, r.opened, r.lists, r.pictures, r.refused, r.most / 1073741824.);
    return 0;
}

int without_window(const std::filesystem::path& root, const Arguments& a) {
    App app(root, nullptr, 1);
    if (!wide(a.get("model")).has_extension()) app.read_index();
    if (a.has("crash-test")) {
        app.open(a.get("model"));
        settle(app);
        picture_of(app, 640, 400);
        app.crash_test(a.get("crash-test"));
    }
    const int code = a.has("check") ? check_all(app) : a.has("restless") ? restless(app, a) : a.has("switches") ? switches(app, a) : screenshot(app, a);
    app.renderer().flush();
    if (const auto errors = app.renderer().device()->rhi().GetErrorCount()) {
        std::fprintf(stderr, "UzCatalog: %u errors of the debug layer\n", errors);
        return 3;
    }
    return code;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    bool quiet = true;
    fall::here("drawing");
    try {
        const auto fell = fall::reader();
        const auto a = parse();
        if (fell && !a.has("again")) return 0;
        const char* run = "window";
        for (const char* name : {"screenshot", "bench", "check", "switches", "restless", "hidden-run", "crash-test"}) if (a.has(name)) { run = name; break; }
        const bool windowless = std::strcmp(run, "window") && !a.has("hidden-run");
        quiet = windowless || a.has("hidden-run");
        if (fell && !fall::opens_again(*fell)) {   // a second time within a minute: it would go on like that
            if (!quiet) fall::tell(*fell);
            return 0;
        }
        const auto root = find_root(a);
        fall::watch(root, run, !quiet);
        if (a.has("backend")) Renderer::wanted.backend = choose<uz::RHIBackend>(a.get("backend"), {{"d3d11", uz::RHIBackend::DX11}, {"d3d12", uz::RHIBackend::DX12}});
        Renderer::wanted.validate = a.has("card-validate");
        Renderer::wanted.debug = a.has("card-debug") || a.has("card-validate");
        const int code = windowless ? without_window(root, a) : run_window(root, a.get("model"), std::stod(a.get("hidden-run", "0")), wide(a.get("report")), a.has("tab") ? std::optional(tab_of(a)) : std::nullopt, a.get("moves"), a.has("tour"), a.get("crash-test"));
        fall::over();
        return code;
    } catch (const std::exception& e) {
        if (quiet) std::fprintf(stderr, "UzCatalog: %s\n", e.what());
        else if (!fall::caught(e.what())) MessageBoxW(nullptr, wide(e.what()).c_str(), L"Catalogue", MB_ICONERROR);
        return 1;
    }
}
