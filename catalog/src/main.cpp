// UzCatalog: every creature and prop of the project as a 3D model, in a native window.
//   UzCatalog                                            the window, on the newest creature
//   UzCatalog --model "Demons/Abyssal Lasher" [--tab T]   the window, on that model
//   UzCatalog --moves game|CLIP                          the window, in the game or on that clip of the players
//   UzCatalog --screenshot out.png [--model ID|FILE.glb] [--size 1200x900] [--ui] [--mode textured|clay|wire|uv|render]
//             [--light sun|evening|overcast] [--sun DEGREES round the model]    of the mode render
//             [--side front|quarter|side|back] [--clip NAME] [--time S] [--off colour,normal,orm,ao,glow,height] [--skeleton]
//             [--grid] [--backdrop] [--cloth off] [--wind METRES A SECOND] [--film N [--every S]: N pictures of the clip side by side] [--area Creatures|Players|Maps|VFX] [--filter WORDS] [--order newest|name|animations|triangles]
//             [--texture KIND[:r|g|b]] [--lod N] [--tab model|process|screenshots|render] [--step ID] [--object NAME [--look High|Low|Painted|Render|Cinematic]]
//             [--shot NAME: the camera of a photograph; without --ui only its set, or its scene] [--edit PIECE: its controls, with that piece chosen]
//             [--hide "NAME,NAME"] [--only NAME]: pieces of the model, named as in the list over its picture
//             [--upscale off|quality|balanced|performance]    [--scaling 1.5: of the interface]    no window: one picture (the upscale: as it looks while it moves)
//   UzCatalog --screenshot out.png --moves CLIP [--time S] [--root-motion] [--skeleton] [--eye yaw,pitch,metres] [--size]    the animations of the players: the program with that clip
//   UzCatalog --screenshot out.png --moves game [--keys "w 1.5, w+d 1 90, - 1"] [--set stay=.1,looks=1] [--film N] [--size of one picture]   the game plays these keys (seconds; degrees a second of
//                                                        the mouse): N pictures side by side, and what was measured; without --film the program as it looks at the end
//                                                        [--after S: the pictures begin there] [--eye yaw,pitch,metres: seen from there, not by the game's eye] [--trace ticks.csv: for Races/Animations/Project/game_moves.py]
//             [--ground NAME: the game on Play/NAME.lua] [--animations FOLDER: in place of Races/Animations]
//             [--live N: N pictures out-1.png ... two seconds apart, while files of that folder are swapped; with it what the program took over and refused]
//   UzCatalog --screenshot out.png --effect FILE.uzvc [--effect-at x,y,z] [--effect-time s] [--model FILE] [--film N --every s]    no window: an effect of UzVFX, alone or on the model
//   UzCatalog --screenshot out.png --ui [--click x,y [--soon N]] [--effect-time s] [--blocks list|work,below[=HEIGHT],details]    no window: the interface, after a click there (N frames after it, not waiting for what is read), with the effect that is open at that moment
//             --blocks: only these blocks are open ("none": the model alone); [--at-work N] so many jobs are pretended; [--to-see N] so many items of "To see"; [--words "WORDS|NOTE"] as Pipeline/panel/show.py says them; [--controlled] with the border and the badge of a session that controls the window (also of a --hidden-run); [--door] a --hidden-run that takes commands as the window does (uzcatalog_mcp.py)
//   UzCatalog --check                                    no window: opens every model of the list
//   UzCatalog --switches N --report out.json [--older DIR] [--hold S]    no window: video memory and time per switch; waits S
//                                                        seconds on the first model and again on it at the end
//   UzCatalog --hidden-run S --report out.json [--mode M] [--size WxH] [--clip NAME] [--eye yaw,pitch,zoom[,x,y,z]] [--tour]  the window loop without showing it (--model "FIRST>SECOND": the second one after the first): frames, CPU and what held up the drawing, playing/idle/minimised;
//                                                        the tour goes on with a sign that turns, a list that is read again, other models and the pictures of their steps
//   UzCatalog --bench N --report out.json [as for a picture]     no window: what a picture of that view costs on the processor and on the card, over N of them while the camera turns; --last FILE.png: the last of them, as it is in motion
//   UzCatalog --restless N [--seed S] [--filter WORDS]   no window: N steps through whatever there is, in any order
//   UzCatalog --hidden-run S --report out.json --record FILE.mp4 [--seconds N] --mode cinematic --model ID [--clip NAME] [--eye ...] [--upscale quality]   without showing it: the camera goes round, first
//             unrecorded, then a film of it is taken; the report has the time of a picture in both, and what the film is
//   UzCatalog --crash-test memory|worker|terminate|throw|purecall|parameter|stack|heap|card [--hidden-run 1]    falls on purpose: its log is in Pipeline/panel/cache/crash
//   any of them with --list FILE     reads that list and not Pipeline/panel/cache/catalog.json, from the project folder: cache/catalog-work.json also has the photo sets still in work
//   any of them with --backend d3d11|d3d12     how it talks to the video card (d3d12 when not said; on Linux there is only vulkan); with [--card-debug | --card-validate]: what the debug layer of Direct3D finds goes to stderr, and without a window the program ends with 3
// Whoever falls starts the program again with --fell LOG and what belongs to it (fall.hpp); --again opens the window too.
#include "agent/say.h"
#include "app.hpp"
#include "bench.hpp"
#include "fall.hpp"
#include "vfx.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>
#ifdef _WIN32
#include <shellapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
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

Arguments parse(const std::vector<std::string>& list) {
    static const std::set<std::string> valued{"cloth-motion", "dots", "last", "legs", "hologram", "hologram-next", "hologram-time", "hologram-film", "wear", "hue", "dye", "pick", "try", "adjust", "move", "at-work", "to-see", "words", "blocks", "hide", "only", "click", "soon", "effect", "effect-at", "effect-time", "studio", "root", "from", "model", "screenshot", "size", "mode", "side", "clip", "time", "off", "texture", "filter", "order", "switches", "report", "record", "seconds", "older", "hold", "hidden-run", "lod", "tab", "step", "object", "area", "upscale", "scaling", "shot", "edit", "look", "light", "sun", "eye", "moves", "keys", "film", "set", "cloth", "wind", "every", "restless", "after", "trace", "seed", "crash-test", "fell", "process", "thread", "pointers", "bench", "backend", "skin-light", "skin-spread", "skin-all", "hair-cut", "animations", "ground", "live", "mount", "weapon", "offhand", "outfit", "body", "list", "slot", "agent-say", "agent-program", "agent-mode"},
        plain{"again", "ui", "door", "skeleton", "grid", "backdrop", "check", "root-motion", "moving", "tour", "card-debug", "card-validate", "controlled", "aside", "fit", "person"};
    Arguments out;
    for (std::size_t i = 1; i < list.size(); ++i) {
        std::string name = list[i];
        if (!name.starts_with("--")) throw std::runtime_error("unexpected argument " + name);
        name.erase(0, 2);
        if (name.starts_with("agent-") && i + 1 < list.size()) { out.values[name] = list[++i]; continue; }   // of the assistant, in runs that nobody sees
        if (plain.contains(name)) out.values[name] = "1";
        else if (valued.contains(name) && i + 1 < list.size()) out.values[name] = list[++i];
        else throw std::runtime_error("unknown or incomplete option --" + name);
    }
    return out;
}

std::filesystem::path find_root(const Arguments& a) {
    const auto good = [](const std::filesystem::path& p) { std::error_code none; return std::filesystem::exists(p / "Pipeline/panel/portal.py", none) || std::filesystem::exists(p / "Pipeline/panel/cache/catalog.json", none); };   // the second alone: a folder that a package was imported into
    if (a.has("root")) {
        const auto root = std::filesystem::absolute(wide(a.get("root")));
        if (!good(root)) throw std::runtime_error("--root is not the project folder");
        return root;
    }
    for (auto p = own_path().parent_path();; p = p.parent_path()) {
        if (good(p)) return p;
        if (p == p.parent_path()) break;
    }
    if (good(std::filesystem::current_path())) return std::filesystem::current_path();
    throw std::runtime_error("The project folder was not found. Keep UzCatalog inside the Assets3D folder.");
}

template <class T> T choose(const std::string& value, const std::vector<std::pair<const char*, T>>& all) {
    for (const auto& [name, v] : all) if (value == name) return v;
    throw std::runtime_error("unknown value " + value);
}

Tab tab_of(const Arguments& a) { return choose<Tab>(a.get("tab"), {{"model", Tab::Model}, {"process", Tab::Process}, {"screenshots", Tab::Screenshots}, {"render", Tab::Render}}); }

std::vector<float> eye_of(const Arguments& a) {
    std::istringstream in(a.get("eye"));
    std::vector<float> v;
    for (std::string part; std::getline(in, part, ',');) v.push_back(std::stof(part));
    if (v.size() != 3 && v.size() != 6) throw std::runtime_error("--eye takes yaw,pitch,zoom[,x,y,z]");
    return v;
}

Mode mode_of(const Arguments& a, const char* usual) {
    return choose<Mode>(a.get("mode", usual), {{"textured", Mode::Textured}, {"clay", Mode::Clay}, {"wire", Mode::Wire}, {"uv", Mode::Uv}, {"render", Mode::Render}, {"cinematic", Mode::Cinematic}});
}

std::chrono::steady_clock::time_point ticks() { return std::chrono::steady_clock::now(); }
double milliseconds(std::chrono::steady_clock::time_point from) { return std::chrono::duration<double, std::milli>(ticks() - from).count(); }

double opened_ms = 0;   // from the order to open a model until its first picture was on the card

int bench_of(App& app, const Arguments& a, int width, int height, bool clocked, const std::function<void(int)>& draw);

// The room as it runs in the window, for so many pictures, one every two seconds: files that change meanwhile are taken over. Prints the longest wait for a picture.
Ride ride_of(const std::string& text) {   // Destrier/Raven/Pack: the mount, its colour, its saddle ("-": none, the bare back)
    std::istringstream in(text);
    std::string mount, coat, saddle;
    std::getline(in, mount, '/'), std::getline(in, coat, '/'), std::getline(in, saddle, '/');
    Ride out{mount, coat, {}};
    if (!saddle.empty()) out.worn["saddle"] = saddle == "-" ? "" : saddle;
    return out;
}
int moves_live(App& app, MovesRoom& room, const Arguments& a, int width, int height) {
    const auto out = std::filesystem::path(wide(a.get("screenshot")));
    auto last = ticks();
    double longest = 0;
    const int count = std::stoi(a.get("live"));
    std::istringstream mounts(a.get("mount"));   // several with commas: another one before each picture
    for (int i = 1; i <= count; ++i) {
        if (std::string one; std::getline(mounts, one, ',')) room.ride_with(ride_of(one));
        double change = 0;
        for (const auto from = ticks(); milliseconds(from) < 2000 || (room.changing() && milliseconds(from) < 60000);) {
            if (room.changing()) change = milliseconds(from);
            const double passed = milliseconds(last);
            last = ticks();
            app.poll();
            room.advance(static_cast<float>(passed / 1000));
            picture_of(app, width, height, 1);   // as the window draws: without waiting for what is still being read
            longest = std::max(longest, milliseconds(last));
        }
        write_png(out.parent_path() / (out.stem().wstring() + L"-" + std::to_wstring(i) + L".png"), picture_of(app, width, height, 1));
        std::printf("picture %d: %zu clips, longest %.0f ms, changed after %.0f ms%s%s\n", i, room.clips(), longest, change, room.refused().empty() ? "" : ", ", room.refused().c_str());
        std::fflush(stdout);
        longest = 0;
        last = ticks();
    }
    return 0;
}

// --agent-say WORDS --agent-program FILE [--agent-wait SECONDS] beside a picture: the column of the assistant is in it, with the answer of that program.
void tell_agent(App& app, const Arguments& a) {
    if (!a.has("agent-program")) return;
    app.agent_say(a.get("agent-say"), std::stod(a.get("agent-wait", "0")));
    std::printf("%s\n", app.agent_state().c_str());
}

int moves_picture(App& app, const Arguments& a, int width, int height) {
    app.show_area(kAreas[1]);
    app.show_moves(true);
    settle(app);
    auto& room = app.moves();
    if (!room.ready()) throw std::runtime_error(room.status());
    room.show_bones(a.has("skeleton"));
    if (a.has("dye")) app.use_areas(wide(a.get("dye")));
    if (a.has("hue")) if (const auto wrong = app.set_hues(a.get("hue")); !wrong.empty()) throw std::runtime_error(wrong);   // laid as soon as the mount is there
    if (a.has("mount")) room.ride_with(ride_of(a.get("mount").substr(0, a.get("mount").find(','))));
    if (a.has("ground")) room.set_ground(a.get("ground"));
    if (a.has("weapon") || a.has("offhand") || a.has("body") || a.has("outfit")) room.arm_with({a.get("body", "Male"), a.get("weapon"), a.get("offhand"), a.get("outfit")}, true);
    if (a.has("cloth-motion")) std::printf("%s\n", room.cloth_motion(a.get("cloth-motion")).c_str());
    if (a.has("live")) {
        if (a.get("moves") == "game") room.show_game();
        else room.start_with(a.get("moves"));
        return moves_live(app, room, a, width, height);
    }
    if (a.get("moves") == "game") {
        std::string report;
        std::istringstream values(a.get("set"));
        for (std::string one; std::getline(values, one, ',');) {
            const auto at = one.find('=');
            if (at == std::string::npos) throw std::runtime_error("--set takes name=value,name=value");
            room.set_value(one.substr(0, at), std::stod(one.substr(at + 1)));
        }
        const int count = a.has("film") ? std::stoi(a.get("film")) : 1;
        MovesRoom::FilmWish wish;
        wish.after = std::stof(a.get("after", "0"));
        wish.trace = wide(a.get("trace", ""));
        if (a.has("eye")) {
            std::array<float, 3> eye{};
            if (std::sscanf(a.get("eye").c_str(), "%f,%f,%f", &eye[0], &eye[1], &eye[2]) != 3) throw std::runtime_error("--eye takes yaw,pitch,metres");
            for (int i = 0; i < 2; ++i) eye[i] /= 57.29578f;
            wish.eye = eye;
        }
        const auto film = room.film(a.get("keys", "- 0.5"), count, a.has("film") ? width : 64, a.has("film") ? height : 64, report, wish);
        std::printf("%s\n", report.c_str());
        if (a.has("film")) { write_png(wide(a.get("screenshot")), film); return 0; }
    } else room.show_clip(a.get("moves"), std::stof(a.get("time", "0")), a.has("root-motion"));
    if (a.has("legs")) room.set_legs(a.get("legs"));
    if (a.has("eye")) {
        float yaw, pitch, away;
        if (std::sscanf(a.get("eye").c_str(), "%f,%f,%f", &yaw, &pitch, &away) != 3) throw std::runtime_error("--eye takes yaw,pitch,metres");
        room.turn_eye(yaw / 57.29578f, pitch / 57.29578f, away);
    }
    if (a.has("bench")) return bench_of(app, a, width, height, false, [&](int) { room.draw_clip(width, height); });
    tell_agent(app, a);
    write_png(wide(a.get("screenshot")), picture_of(app, width, height));
    return 0;
}

int bench_of(App& app, const Arguments& a, int width, int height, bool clocked, const std::function<void(int)>& draw) {
    auto out = bench(app.renderer(), std::stoi(a.get("bench")), clocked, draw);
    out["size"] = {width, height};
    out["opened_ms"] = opened_ms;
    if (const auto* e = app.renderer().effect) out["effect"] = {{"card_ms", e->usual_ms().first}, {"wait_ms", e->usual_ms().second}};
    if (const auto* m = app.renderer().model()) out["triangles"] = m->triangles();
    std::ofstream(wide(a.get("report"))) << out.dump(1);
    if (a.has("last")) write_png(wide(a.get("last")), app.renderer().read_back(app.renderer().drawn()));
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
    if (a.has("animations")) MovesRoom::instead = wide(a.get("animations"));
    if (a.has("moves")) return moves_picture(app, a, width, height);
    const auto begun = ticks();
    if (a.has("model") || !(a.has("effect") || a.has("try") || a.has("adjust"))) app.open(a.get("model"));
    if (a.has("try"))   // --try "man,set=Moon Knight,helmet=,chest=<entry>/<piece>": as clicks in the list of "try on", from left to right
        if (const auto wrong = app.try_on(a.get("try")); !wrong.empty()) throw std::runtime_error(wrong);
    if (a.has("adjust")) app.show_adjust(a.get("adjust"));   // a set in the tab Items > adjust
    settle(app);
    if (a.has("move")) {   // --move "Tasset=30,0,-10[,0,0,5[,1.02]]": millimetres, degrees and size, as the hand does it
        const auto told = a.get("move");
        const auto cut = told.find('=');
        double v[7] = {0, 0, 0, 0, 0, 0, 1};
        if (cut == std::string::npos || std::sscanf(told.c_str() + cut + 1, "%lf,%lf,%lf,%lf,%lf,%lf,%lf", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6) < 3) throw std::runtime_error("--move is PIECE=X,Y,Z[,RX,RY,RZ[,SCALE]]");
        if (const auto wrong = app.move_piece(told.substr(0, cut), {v[0], v[1], v[2]}, {v[3], v[4], v[5]}, v[6]); !wrong.empty()) throw std::runtime_error(wrong);
    }
    if (a.has("fit")) {
        if (!app.fit()) throw std::runtime_error(app.tailor_note());
        while (app.fitting()) std::this_thread::sleep_for(std::chrono::milliseconds(100)), app.poll();
        std::printf("%s\n", app.tailor_note().c_str());
        settle(app);
    }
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
            if (!app.look() || app.look()->name != (a.get("look") == "Render" || a.get("look") == "Cinematic" ? "Painted" : a.get("look")) || !app.on_own_file()) throw std::runtime_error(app.status().empty() ? "this piece has no such look, or its file was not made yet (Pipeline/panel/piece_look.py)" : app.status());
        }
    }
    if (a.has("wear")) {   // --wear "saddle=Pack", --wear "saddle=": as a click on its tile
        const auto told = a.get("wear");
        const auto cut = told.find('=');
        if (cut == std::string::npos) throw std::runtime_error("--wear wants choice=label, as in saddle=War.");
        if (const auto wrong = app.wear(told.substr(0, cut), told.substr(cut + 1)); !wrong.empty()) throw std::runtime_error(wrong);
    }
    if (a.has("dye")) app.use_areas(wide(a.get("dye")));   // a folder with dye.json, for a model of any file
    if (a.has("hue")) if (const auto wrong = app.set_hues(a.get("hue")); !wrong.empty()) throw std::runtime_error(wrong);   // --hue "Saddle.leather=214,Coat=37"
    if (a.has("pick")) app.pick_hue(a.get("pick"));   // the palette of that area is open
    if (a.has("hide") || a.has("only")) {   // --hide "Saddle,Coat", --only "Body": as the eyes of the list do it
        std::vector<std::string> names;
        std::istringstream list(a.get("hide"));
        for (std::string name; std::getline(list, name, ',');) names.push_back(name);
        if (const auto wrong = app.hide_pieces(names, a.get("only")); !wrong.empty()) throw std::runtime_error(wrong);
    }
    auto& view = app.view();
    const auto* model = app.renderer().model();
    if (!model && !a.has("ui") && !a.has("effect") && !a.has("hologram")) throw std::runtime_error(app.status().empty() ? "this entry has no 3D model" : app.status());
    app.show_mode(mode_of(a, a.get("look") == "Render" ? "render" : a.get("look") == "Cinematic" ? "cinematic" : "textured"));
    settle(app);   // of a piece alone it shows another look
    if (view.mode == Mode::Render && !app.can_render()) throw std::runtime_error("this model is not painted yet");
    if (view.mode == Mode::Cinematic && !app.can_film() && (model || !a.has("effect"))) throw std::runtime_error("the cinematic light is for one thing: a creature, or one piece (--object)");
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
        stand_at(view.camera, eye_of(a));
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
        app.switch_map(choose<unsigned>(off.substr(0, at), {{"colour", MapColor}, {"normal", MapNormal}, {"orm", MapOrm}, {"ao", MapAo}, {"glow", MapGlow}, {"height", MapHeight}}));
    }
    auto& r = app.renderer();
    if (a.has("studio")) { r.studio = read_studio(wide(a.get("studio"))); r.studio_moves = a.has("moving"); view.mode = Mode::Cinematic; }   // a portrait (renderer_studio.cpp)
    std::unique_ptr<LiveEffect> effect;
    if (a.has("effect")) {   // --effect FILE.uzvc [--effect-at x,y,z in metres] [--effect-time seconds]: it plays on the model, or alone
        effect = std::make_unique<LiveEffect>(*r.device(), read_effect(find_root(a), std::filesystem::absolute(wide(a.get("effect"))), r.device()->rhi().GetAdapterLuid()));
        if (a.has("effect-at") && std::sscanf(a.get("effect-at").c_str(), "%f,%f,%f", &effect->at.x, &effect->at.y, &effect->at.z) != 3) throw std::runtime_error("--effect-at takes x,y,z");
        effect->seek(std::stod(a.get("effect-time", "0")));
        if (!model && !a.has("eye")) effect->look_from(view.camera);
        r.effect = effect.get();
    }
    if (a.has("person")) app.show_person(true);   // with --ui: somebody of 1.80 m beside the model
    const auto file = wide(a.get("screenshot"));
    if (!a.has("ui")) {
        View shot = app.in_render() ? app.scene_view(static_cast<float>(width) / height) : view;
        shot.maps = MapAll & ~app.maps_off();
        const float scale = choose<float>(a.get("upscale", "off"), {{kUpscales[0].name, kUpscales[0].scale}, {kUpscales[1].name, kUpscales[1].scale}, {kUpscales[2].name, kUpscales[2].scale}, {kUpscales[3].name, kUpscales[3].scale}});
        if (a.has("bench")) {
            const float length = model && shot.clip >= 0 ? model->clips[shot.clip].duration : 0;
            r.studio_moves = true;
            r.draw(shot, width, height, scale);
            r.finish_dots();
            return bench_of(app, a, width, height, true, [&](int) {
                shot.camera.yaw += .01f;
                if (length > 0) {
                    shot.time = std::fmod(shot.time + 1 / 60.f, length);
                    r.move_cloth(shot, 1 / 60.f, 1);
                }
                if (effect) effect->advance(1 / 60.);
                r.draw(shot, width, height, scale);
                if (effect) effect->count();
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
                if (effect && i) effect->advance(every);
                do r.draw(shot, width, height, scale); while (r.unfinished() && !r.studio_moves);
                const auto one = r.read_back(r.drawn());
                for (int y = 0; y < height; ++y) std::memcpy(&film.rgba[(std::size_t(y) * film.width + std::size_t(i) * width) * 4], &one.rgba[std::size_t(y) * width * 4], std::size_t(width) * 4);
            }
            tell_cloth(r, view);
            write_png(file, film);
            return 0;
        }
        const auto start = ticks();
        int pictures = 0;
        do { r.draw(shot, width, height, scale); ++pictures; } while (r.unfinished() && !r.studio_moves);   // out of doors it takes some to be done
        const auto done = r.read_back(r.drawn());
        tell_cloth(r, view);
        if (shot.mode == Mode::Render) std::printf("%d pictures in %.1f ms\n", pictures, milliseconds(start));
        write_png(file, done);
        return 0;
    }
    app.list_as(a.get("filter"), choose<Order>(a.get("order", "newest"), {{"newest", Order::Newest}, {"name", Order::Name}, {"animations", Order::Clips}, {"triangles", Order::Triangles}}));
    if (a.has("slot")) {
        std::vector<std::pair<const char*, std::string>> slots;
        for (const auto* s : kSlots) slots.push_back({s, s});
        app.list_slot(choose<std::string>(a.get("slot"), slots));
    }
    if (a.has("blocks")) {
        const auto open = "," + a.get("blocks") + ",";
        const auto has = [&](const char* name) { return open.find("," + std::string(name) + ",") != std::string::npos; };
        Sides sides{has("list") || has("work") || has("to-see"), open.find(",below") != std::string::npos, has("details")};
        if (const auto high = open.find(",below="); high != std::string::npos) sides.below_high = std::clamp(std::stof(open.substr(high + 7)), 0.f, kHighest);
        app.set_blocks(sides, has("to-see") ? Beside::ToSee : has("work") ? Beside::Work : Beside::Area);
    }
    if (a.has("aside")) {   // the window has stepped aside for a high that is pretended
        settle(app);
        picture_of(app, width, height);
        app.allow_aside(true);
        app.pretend({{"", "high", "the high is generated from its picture", {"Shoulder-Plate"}, 850, static_cast<double>(std::time(nullptr)) - 312, false, {}}});
        settle(app);
    }
    if (a.has("at-work")) {
        const auto now = static_cast<double>(std::time(nullptr));
        std::vector<Job> jobs;
        for (int i = 0; i < std::stoi(a.get("at-work")); ++i) {
            const auto& entries = app.library().entries;
            jobs.push_back({entries.empty() ? "" : entries[i * 7 % entries.size()].id, "high", i % 2 ? "the hands and the line on the forearms are being repaired, the second version follows" : "the high is made", {}, i % 2 ? 0 : 900., now - 75 - 200 * i, i > 2, {}});
        }
        app.pretend(jobs);
        settle(app);
    }
    if (a.has("to-see")) {   // the second with its field open
        const char* const said[][2] = {{"Horse: new braid", "How the braid falls on the neck, and the bow at its end."}, {"Goatfiend: paint of the chest", "Skin of chest and hands from near, in the studio light."}, {"Tournament yard: sand", "Whether the track looks used, without a visible repeat."}};
        const auto now = static_cast<double>(std::time(nullptr));
        const auto& entries = app.library().entries;
        std::vector<ToSee> items;
        for (int i = 0; i < std::stoi(a.get("to-see")) && !entries.empty(); ++i) {
            const auto& e = entries[i * 7 % entries.size()];
            items.push_back({"item-" + std::to_string(i), said[i % 3][0], e.id, "model", e.models.empty() ? "" : e.models.front().picture, said[i % 3][1], 1, now - 1500 - 40000. * i});
        }
        app.pretend(std::move(items), "item-1");
        settle(app);
    }
    if (a.has("controlled")) app.pretend_control(true);
    if (a.has("words")) {
        const auto said = a.get("words");
        const auto bar = said.find('|');
        app.take_pointed(Pointed{1, app.open_id(), view.mode == Mode::Clay ? "clay" : view.mode == Mode::Cinematic ? "cinematic" : "textured", "", said.substr(0, bar), bar == std::string::npos ? "" : said.substr(bar + 1)});
        settle(app);
        app.take_pointed(Pointed{1});
    }
    if (a.has("area")) {
        app.show_area(choose<const char*>(a.get("area"), {{kAreas[0], kAreas[0]}, {kAreas[1], kAreas[1]}, {kAreas[2], kAreas[2]}, {kAreas[3], kAreas[3]}, {kAreas[4], kAreas[4]}}));
        settle(app);
    }
    if (a.has("texture")) {
        const auto t = a.get("texture");
        const auto colon = t.find(':');
        app.open_texture(t.substr(0, colon), colon == std::string::npos ? 0 : choose<int>(t.substr(colon + 1), {{"r", 1}, {"g", 2}, {"b", 3}}));
    }
    if (a.has("click")) {
        float x, y;
        if (std::sscanf(a.get("click").c_str(), "%f,%f", &x, &y) != 2) throw std::runtime_error("--click takes x,y");
        auto& io = ImGui::GetIO();
        picture_of(app, width, height);
        io.AddMousePosEvent(x, y);
        for (const bool down : {true, false}) {
            picture_of(app, width, height);
            io.AddMouseButtonEvent(0, down);
        }
        if (a.has("soon")) {   // what stands there meanwhile
            write_png(file, picture_of(app, width, height, std::stoi(a.get("soon"))));
            return 0;
        }
        picture_of(app, width, height);
    }
    if (a.has("hologram") || a.has("hologram-time") || a.has("hologram-film")) {
        if (a.has("hologram") && !a.has("hologram-next")) app.show_hologram(wide(a.get("hologram")));
        else {   // the one of the open creature, also when it has a live model
            app.call_hologram(true);
            picture_of(app, width, height);
        }
        app.seek_hologram(std::stod(a.get("hologram-time", "9")));
        if (a.has("hologram-film")) film_of_hologram(app, wide(a.get("hologram-film")), width, height, a.has("hologram-next") ? 8 : 10, wide(a.get("hologram-next", "")), a.has("hologram-next") ? wide(a.get("hologram", "")) : L"");
        app.seek_hologram(std::stod(a.get("hologram-time", "9")));
    }
    if (a.has("effect-time")) app.seek_effect(std::stod(a.get("effect-time")));   // of the effect that is open in the interface
    tell_agent(app, a);
    if (a.has("screenshot")) write_png(file, picture_of(app, width, height));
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
    App app(root, nullptr, std::stof(a.get("scaling", "1")));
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

Filming filming_of(const Arguments& a) {
    Filming out{wide(a.get("record")), std::stod(a.get("seconds", "10"))};
    for (int i = 0; i < static_cast<int>(std::size(kUpscales)); ++i) if (a.get("upscale") == kUpscales[i].name) out.upscale = i;
    return out;
}

#ifdef _WIN32
const std::vector<std::pair<const char*, uz::RHIBackend>> kBackends{{"d3d11", uz::RHIBackend::DX11}, {"d3d12", uz::RHIBackend::DX12}};
#else
const std::vector<std::pair<const char*, uz::RHIBackend>> kBackends{{"vulkan", uz::RHIBackend::Vulkan}};
#endif

int start(const std::vector<std::string>& list) {
    bool quiet = true;
    fall::here("drawing");
    try {
        const auto fell = fall::reader();
        const auto a = parse(list);
        if (fell && !a.has("again")) return 0;
        const char* run = "window";
        for (const char* name : {"screenshot", "hologram-film", "bench", "check", "switches", "restless", "hidden-run", "crash-test", "agent-say"}) if (a.has(name)) { run = name; break; }
        const bool windowless = std::strcmp(run, "window") && !a.has("hidden-run");
        quiet = windowless || a.has("hidden-run");
        if (fell && !fall::opens_again(*fell)) {   // a second time within a minute: it would go on like that
            if (!quiet) fall::tell(*fell);
            return 0;
        }
        const auto root = find_root(a);
        fall::watch(root, run, !quiet);
        App::agent_start = {std::strcmp(run, "window") != 0, wide(a.get("agent-program")), wide(a.get("agent-store")), a.has("door")};
        if (!std::strcmp(run, "agent-say")) {
#ifdef _WIN32
            return uz::editor::SayToAgent(root, a.get("agent-say"), a.get("agent-program"), a.get("agent-mode"));
#else
            throw std::runtime_error("the assistant is only for Windows");
#endif
        }
        App::index_file = wide(a.get("list"));
        if (a.has("list") && !std::filesystem::is_regular_file(root / App::index_file)) throw std::runtime_error("--list: no such file, " + a.get("list"));
        if (a.has("backend")) Renderer::wanted.backend = choose<uz::RHIBackend>(a.get("backend"), kBackends);
        Renderer::skin_in_studio = choose<bool>(a.get("skin-light", "on"), {{"on", true}, {"off", false}});
        Renderer::dots = choose<bool>(a.get("dots", "on"), {{"on", true}, {"off", false}});
        Renderer::skin_spreads = choose<bool>(a.get("skin-spread", "on"), {{"on", true}, {"off", false}});
        Renderer::skin_of_all = choose<bool>(a.get("skin-all", "off"), {{"on", true}, {"off", false}});
        Renderer::hair_by_sample = choose<bool>(a.get("hair-cut", "pixel"), {{"sample", true}, {"pixel", false}});
        Renderer::wanted.validate = a.has("card-validate");
        Renderer::wanted.debug = a.has("card-debug") || a.has("card-validate");
        std::pair<int, int> inside{};
        if (const auto s = a.get("size"); a.has("hidden-run") && !s.empty()) inside = {std::stoi(s), std::stoi(s.substr(s.find('x') + 1))};
        const int code = windowless ? without_window(root, a) : run_window(root, a.get("model"), std::stod(a.get("hidden-run", "0")), wide(a.get("report")), a.has("tab") ? std::optional(tab_of(a)) : std::nullopt, a.get("moves"), a.has("tour"), a.get("crash-test"), a.has("mode") ? std::optional(mode_of(a, "")) : std::nullopt, inside, a.get("clip"), a.has("eye") ? eye_of(a) : std::vector<float>(), filming_of(a), a.has("controlled"));
        fall::over();
        return code;
    } catch (const std::exception& e) {
        if (quiet) std::fprintf(stderr, "UzCatalog: %s\n", e.what());
        else if (!fall::caught(e.what())) show_error("UzCatalog", e.what());
        return 1;
    }
}

}  // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int count = 0;
    LPWSTR* given = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<std::string> list;
    for (int i = 0; i < count; ++i) {
        const auto s = std::filesystem::path(given[i]).u8string();
        list.emplace_back(s.begin(), s.end());
    }
    LocalFree(given);
    return start(list);
}
#else
int main(int count, char** list) { return start({list, list + count}); }
#endif
