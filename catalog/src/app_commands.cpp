#include "app.hpp"
#include "command_pipe.hpp"
#include "moves_room.hpp"
#include "stage.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <format>

// What another program of this computer, above all the assistant, can do here: one table, and the door that it is asked through.

namespace catalog {

namespace {

using Json = nlohmann::json;

constexpr int kRoundsStill = 2;              // without anything loading: what was asked for before is in the picture
constexpr ULONGLONG kLongestWait = 90000;    // of a list that never stops loading
constexpr const char* kTabs[] = {"model", "process", "screenshots", "render"};
constexpr const char* kViews[] = {"textured", "clay", "wireframe", "uv", "render", "cinematic"};
constexpr const char* kSides[] = {"front", "quarter", "side", "back"};

template <std::size_t N> int number_of(const char* const (&names)[N], const std::string& name) {
    std::string all;
    for (std::size_t i = 0; i < N; ++i) {
        if (name == names[i]) return static_cast<int>(i);
        all += (i ? ", " : "") + std::string(names[i]);
    }
    throw std::runtime_error("\"" + name + "\" is none of: " + all);
}

std::string word(const Json& told, const char* name, const std::string& standard = {}) {
    const auto at = told.find(name);
    if (at == told.end() || at->is_null()) return standard;
    if (!at->is_string()) throw std::runtime_error(std::string(name) + " has to be a text");
    return at->get<std::string>();
}

std::string needed(const Json& told, const char* name) {
    auto text = word(told, name);
    if (text.empty()) throw std::runtime_error(std::string("say the ") + name);
    return text;
}

std::optional<float> number(const Json& told, const char* name) {
    const auto at = told.find(name);
    if (at == told.end() || at->is_null()) return std::nullopt;
    if (!at->is_number()) throw std::runtime_error(std::string(name) + " has to be a number");
    return at->get<float>();
}

std::optional<bool> yes(const Json& told, const char* name) {
    const auto at = told.find(name);
    if (at == told.end() || at->is_null()) return std::nullopt;
    if (!at->is_boolean()) throw std::runtime_error(std::string(name) + " has to be true or false");
    return at->get<bool>();
}

void right(const std::string& wrong) {
    if (!wrong.empty()) throw std::runtime_error(wrong);
}

constexpr float kTurn = 57.29578f;

}  // namespace

struct App::Deed {
    const char *name, *about, *arguments;
    Json (*run)(App& app, const Json& told);
};

// The one list. What is said of each is what the assistant reads.
const std::vector<App::Deed>& App::deeds() {
    static const std::vector<Deed> list{
        {"list", "The entries of one tab: id, name, group, and the pieces of each with their clips counted.", "area: Creatures, Players, Maps, VFX or Items (the open one); find: only names with this in them",
         [](App& app, const Json& told) -> Json {
             const auto area = word(told, "area", app.area_), find = word(told, "find");
             Json all = Json::array();
             for (const auto& e : app.library_->entries) {
                 if (e.area != area || (!find.empty() && e.id.find(find) == std::string::npos && e.name.find(find) == std::string::npos)) continue;
                 Json pieces = Json::array();
                 for (const auto& m : e.models) pieces.push_back({{"piece", m.piece}, {"name", m.name}, {"variant", m.variant}, {"file", m.glb}, {"clips", m.clips}});
                 all.push_back({{"id", e.id}, {"name", e.name}, {"group", e.group}, {"pieces", pieces}});
             }
             return all;
         }},
        {"area", "Goes to a tab at the top.", "name: Creatures, Players, Maps, VFX or Items",
         [](App& app, const Json& told) -> Json {
             const auto name = needed(told, "name");
             if (std::find(std::begin(kAreas), std::end(kAreas), name) == std::end(kAreas)) throw std::runtime_error("there is no tab " + name);
             app.show_area(name);
             return app.area_;
         }},
        {"open", "Opens an entry, one of its pieces or variants, or any GLB file.", "id: an entry, entry/piece, or the path of a GLB",
         [](App& app, const Json& told) -> Json {
             const auto id = needed(told, "id");
             app.open(id);
             return app.open_id();
         }},
        {"tab", "The page of the open entry.", "name: model, process, screenshots or render; step: number of the step on the page process",
         [](App& app, const Json& told) -> Json {
             app.show_tab(static_cast<Tab>(number_of(kTabs, needed(told, "name"))));
             if (const auto step = number(told, "step")) app.show_step(static_cast<int>(*step));
             return nullptr;
         }},
        {"view", "How the model is drawn. What is not named stays.",
         "mode: textured, clay, wireframe, uv, render or cinematic; level: level of detail, 0 is the full one; skeleton, grid, cloth, effects (those that belong to the model): true or false; wind: metres a second",
         [](App& app, const Json& told) -> Json {
             if (app.in_moves()) {
                 if (const auto on = yes(told, "skeleton")) app.moves().show_bones(*on);
                 return nullptr;
             }
             if (const auto mode = word(told, "mode"); !mode.empty()) {
                 const auto wanted = static_cast<Mode>(number_of(kViews, mode));
                 if (wanted == Mode::Render && !app.can_render()) throw std::runtime_error("this model is not painted yet");
                 if (wanted == Mode::Cinematic && !app.can_film()) throw std::runtime_error("the cinematic light is for one thing: a creature, or one piece");
                 app.show_mode(wanted);
             }
             if (const auto level = number(told, "level")) app.show_level(static_cast<int>(*level));
             if (const auto on = yes(told, "skeleton")) app.view_.skeleton = *on;
             if (const auto on = yes(told, "grid")) app.view_.grid = *on;
             if (const auto on = yes(told, "person")) app.show_person(*on);
             if (const auto on = yes(told, "effects")) app.show_effects(*on);
             if (const auto on = yes(told, "cloth")) app.view_.cloth = *on;
             if (const auto wind = number(told, "wind")) app.view_.wind = std::clamp(*wind, 0.f, 30.f);
             return nullptr;
         }},
        {"clip", "Plays or holds a clip, of the open model or of the players' room. What is not named stays.",
         "name: the clip; second: where it stands; speed: 1 is its own; play: true or false; legs: in the players' room, the clip that moves the legs meanwhile (\"\": none)",
         [](App& app, const Json& told) -> Json {
             const auto name = word(told, "name");
             if (app.in_moves()) {
                 auto& room = app.moves();
                 if (!name.empty()) {
                     room.start_with(name);
                     if (room.look().clip != name || room.look().mode != MovesRoom::Mode::Clip) throw std::runtime_error("there is no clip " + name + " in the players' room; clips gives their names");
                 }
                 auto look = room.look();
                 if (const auto at = number(told, "second")) look.at = std::clamp(*at, 0.f, room.seconds()) * 30;
                 if (const auto speed = number(told, "speed")) look.speed = std::clamp(*speed, .05f, 4.f);
                 if (const auto play = yes(told, "play")) look.playing = *play;
                 if (told.contains("legs")) look.legs = word(told, "legs");
                 room.put_on(look);
                 return nullptr;
             }
             const auto* m = app.renderer_.model();
             if (!m || m->clips.empty()) throw std::runtime_error("the open model has no clips");
             if (!name.empty()) {
                 const auto at = std::find_if(m->clips.begin(), m->clips.end(), [&](const Clip& c) { return c.name == name; });
                 if (at == m->clips.end()) throw std::runtime_error("there is no clip " + name + "; clips gives their names");
                 if (app.view_.clip != at - m->clips.begin()) app.view_.time = 0;
                 app.view_.clip = static_cast<int>(at - m->clips.begin());
             }
             if (app.view_.clip < 0) throw std::runtime_error("no clip is chosen");
             if (const auto at = number(told, "second")) app.view_.time = std::clamp(*at, 0.f, m->clips[app.view_.clip].duration);
             if (const auto speed = number(told, "speed")) app.speed = std::clamp(*speed, .05f, 4.f);
             if (const auto play = yes(told, "play")) app.playing = *play;
             return nullptr;
         }},
        {"clips", "The clips that can be played now, with their seconds.", "",
         [](App& app, const Json&) -> Json {
             Json all = Json::array();
             if (app.in_moves()) for (const auto& id : app.moves().list_now()) all.push_back(id);
             else if (const auto* m = app.renderer_.model()) for (const auto& c : m->clips) all.push_back({{"name", c.name}, {"seconds", c.duration}});
             return all;
         }},
        {"camera", "Turns the camera. What is not named stays. Yaw 0 is the front.",
         "side: front, quarter, side or back; yaw, pitch: degrees; zoom: 1 shows all of the model; metres: how far it stands, only in the players' room; x, y, z: the point that is looked at, not there",
         [](App& app, const Json& told) -> Json {
             if (app.in_moves()) {
                 auto& room = app.moves();
                 const auto look = room.look();
                 const auto yaw = number(told, "yaw"), pitch = number(told, "pitch"), away = number(told, "metres");
                 room.turn_eye(yaw ? *yaw / kTurn : look.yaw, pitch ? *pitch / kTurn : look.pitch, away ? std::clamp(*away, .3f, 40.f) : look.away);
                 return nullptr;
             }
             if (const auto side = word(told, "side"); !side.empty()) app.show_side(static_cast<Side>(number_of(kSides, side)));
             auto& c = app.view_.camera;
             if (const auto v = number(told, "yaw")) c.yaw = *v / kTurn;
             if (const auto v = number(told, "pitch")) c.pitch = *v / kTurn;
             if (const auto v = number(told, "zoom")) c.zoom = std::clamp(*v, .05f, 60.f);
             if (const auto v = number(told, "x")) c.target.x = *v;
             if (const auto v = number(told, "y")) c.target.y = *v;
             if (const auto v = number(told, "z")) c.target.z = *v;
             return nullptr;
         }},
        {"pieces", "The pieces of the open model, and which are hidden. Hides these and no others, or shows one alone.",
         "hide: list of names, [] shows all of them; only: the one that is seen alone",
         [](App& app, const Json& told) -> Json {
             if (app.in_moves()) throw std::runtime_error("the players' room has no pieces to hide; equip changes what is worn");
             const auto* m = app.renderer_.model();
             if (!m) throw std::runtime_error("no model is open");
             if (told.contains("hide") || told.contains("only")) right(app.hide_pieces(told.value("hide", std::vector<std::string>{}), word(told, "only")));
             Json all = Json::array();
             for (const auto& o : m->objects) all.push_back(o.name);
             return all;
         }},
        {"wear", "Of the pieces of a model of which one is worn at a time, as the saddle of a mount.", "choice: as saddle; label: as War; \"\" takes it off. Without choice: what there is",
         [](App& app, const Json& told) -> Json {
             if (const auto choice = word(told, "choice"); !choice.empty()) right(app.wear(choice, word(told, "label")));
             Json all = Json::object();
             for (const auto& c : app.wardrobe()) {
                 Json labels = Json::array();
                 for (const auto& o : c.options) labels.push_back(o.label);
                 all[c.name] = labels;
             }
             return all;
         }},
        {"hues", "Dyes areas of the open model, or of the mount in the players' room.", "set: as \"Saddle.leather=214,Coat=37\", degrees of the colour circle; 0 is as painted",
         [](App& app, const Json& told) -> Json { right(app.set_hues(needed(told, "set"))); return nullptr; }},
        {"try_on", "Dresses the figure of the tab Items, in the words of its own command line.", "words: as --try-on takes them",
         [](App& app, const Json& told) -> Json { right(app.try_on(needed(told, "words"))); return nullptr; }},
        {"players", "The room with the animations of the players: opens or closes it.", "open: true or false; game: true plays the game there, false the clips; ground: its name",
         [](App& app, const Json& told) -> Json {
             const bool on = yes(told, "open").value_or(true);
             if (on && app.area_ != kAreas[1]) app.show_area(kAreas[1]);
             app.show_moves(on);
             if (!on) return nullptr;
             if (const auto game = yes(told, "game")) {
                 if (*game) app.moves().start_with("game");
                 else { auto look = app.moves().look(); look.mode = MovesRoom::Mode::Clip; app.moves().put_on(look); }
             }
             if (const auto ground = word(told, "ground"); !ground.empty()) app.moves().set_ground(ground);
             return nullptr;
         }},
        {"equip", "What the player of that room wears, holds and rides. What is not named stays; \"\" takes it off.",
         "body: Male or Female; weapon, offhand, outfit: ids, as Moon-Knight; mount: as Destrier; coat; worn: as {\"saddle\": \"War\"}",
         [](App& app, const Json& told) -> Json {
             if (!app.in_moves()) throw std::runtime_error("first open the room with players");
             auto& room = app.moves();
             auto hands = room.look().hands;
             const auto before = hands;
             hands.body = word(told, "body", hands.body), hands.weapon = word(told, "weapon", hands.weapon);
             hands.offhand = word(told, "offhand", hands.offhand), hands.outfit = word(told, "outfit", hands.outfit);
             if (hands != before) room.arm_with(hands, true);
             auto ride = room.ride();
             const auto rode = ride;
             ride.mount = word(told, "mount", ride.mount), ride.coat = word(told, "coat", ride.coat);
             if (told.contains("worn")) for (const auto& [name, label] : told["worn"].items()) ride.worn[name] = label.is_string() ? label.get<std::string>() : "";
             if (ride != rode) room.ride_with(ride);
             return nullptr;
         }},
        {"cloth", "The painted map of how the cloth that is worn in the players' room moves. Commands with ; between them, answers the last. Nothing is in the file before save.",
         "do: as \"view r; brush set; value 0; size 50; dab 0 0.8 -0.25\" (Pipeline/cloth/MOTION.md has them all)",
         [](App& app, const Json& told) -> Json {
             if (!app.in_moves()) throw std::runtime_error("first open the room with players, and put an outfit with a cape on");
             return app.moves().cloth_motion(needed(told, "do"));
         }},
        {"volume", "Of the sounds of the clips; kept.", "value: 0 to 1",
         [](App& app, const Json& told) -> Json { app.set_volume(std::clamp(number(told, "value").value_or(1), 0.f, 1.f)); return nullptr; }},
        {"refresh", "Reads the list again: after files of a model were made or changed.", "", [](App& app, const Json&) -> Json { app.read_index(true); return nullptr; }},
    };
    return list;
}

void App::open_door() {
    door_ = std::make_unique<CommandPipe>();
    door_->open([event = wake_event_] { SetEvent(event); });
}

std::string App::door_state() const {
    Json all = {{"open", open_id()}, {"area", area_}, {"seen", agent_sees(false)}, {"loading", !settled()}};
    if (!status_.empty()) all["said"] = status_;
    return all.dump(-1, ' ', false, Json::error_handler_t::replace);
}

Picture App::picture_of_view(int width, int height) {
    if (in_moves() && moves_->look().mode == MovesRoom::Mode::Clip) return moves_->still(moves_->look().at, width, height);
    auto* last = in_moves() ? moves_->drawn() : in_screenshots() && stage_ ? stage_->drawn() : nullptr;
    if (!last && in_area() && renderer_.model()) {
        renderer_.draw_done(view_, width, height);
        last = renderer_.drawn();
        model_changed_ = true;
    }
    if (!last) throw std::runtime_error("there is no picture of the view here");
    return renderer_.read_back(last);
}

std::string App::carry_out(const std::string& line) {
    const auto told = Json::parse(line);
    const auto what = told.at("do").get<std::string>();
    const auto arguments = told.value("arguments", Json::object());
    if (!arguments.is_object()) throw std::runtime_error("arguments has to be an object");
    Json answer;
    if (what == "commands") {
        for (const auto& o : deeds()) answer.push_back({{"name", o.name}, {"about", o.about}, {"arguments", o.arguments}});
    } else if (what == "status") {
        answer = Json::parse(door_state());
    } else if (what == "command") {
        const auto name = needed(told, "name");
        const auto at = std::find_if(deeds().begin(), deeds().end(), [&](const Deed& o) { return o.name == name; });
        if (at == deeds().end()) throw std::runtime_error("there is no command " + name + "; commands gives them");
        answer = {{"answer", at->run(*this, arguments)}, {"seen", agent_sees(false)}};
    } else if (what == "picture" || what == "strip") {
        Picture picture;
        std::string about = agent_sees(false);
        if (what == "strip") {
            if (!has_moment()) throw std::runtime_error("no clip is shown that a strip could be made of");
            picture = strip_of_clip(about, number(arguments, "from"), number(arguments, "step"));
        } else {
            picture = picture_of_view(std::clamp(static_cast<int>(number(arguments, "width").value_or(1280)), 160, 3840), std::clamp(static_cast<int>(number(arguments, "height").value_or(720)), 90, 2160));
        }
        const auto file = cache_ / std::format("seen-{}-{}.png", GetCurrentProcessId(), ++pictures_given_);
        write_png(file, picture);
        const auto path = file.u8string();
        answer = {{"file", std::string(path.begin(), path.end())}, {"about", about}};
    } else {
        throw std::runtime_error("\"do\" is none of: commands, status, command, picture, strip");
    }
    return Json{{"result", std::move(answer)}}.dump(-1, ' ', false, Json::error_handler_t::replace);
}

// In every turn of the loop. One after the other, and each waits until what the one before asked for is loaded.
void App::serve_door() {
    if (!door_) return;
    for (auto& command : door_->take()) told_.push_back(std::move(command));
    while (!told_.empty()) {
        auto& next = *told_.front();
        const auto now = GetTickCount64();
        if (!next.since) next.since = now;
        std::string answer;
        try {
            const bool looks = next.line.find("\"do\": \"status\"") != std::string::npos || next.line.find("\"do\":\"status\"") != std::string::npos;
            if (aside_.on) throw std::runtime_error("the catalogue has stepped aside while a model is generated on this card; it comes back by itself");
            const bool still = settled() && (!in_moves() || (moves_ && moves_->ready() && !moves_->changing()));
            next.settled = still ? next.settled + 1 : 0;
            if (!looks && next.settled <= kRoundsStill && now - next.since < kLongestWait) return wake();
            answer = carry_out(next.line);
        } catch (const std::exception& e) {
            answer = Json{{"error", e.what()}}.dump(-1, ' ', false, Json::error_handler_t::replace);
        }
        next.answer(std::move(answer));
        told_.pop_front();
        wake();
        if (!told_.empty()) return;   // what it did is drawn first
    }
}

}  // namespace catalog
