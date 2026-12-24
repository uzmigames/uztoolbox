#include "play.hpp"

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace catalog {
namespace {

constexpr const char* kFiles[] = {"world.lua", "player.lua"};
constexpr int kLongest = 20'000'000;   // steps of Lua in one call: more is a loop without an end

double number_in(lua_State* L, int table, const char* name, double otherwise) {
    lua_getfield(L, table, name);
    const double v = lua_isnil(L, -1) ? otherwise : luaL_checknumber(L, -1);
    lua_pop(L, 1);
    return v;
}

Vec3 colour_in(lua_State* L, int table, const char* name, Vec3 otherwise) {
    lua_getfield(L, table, name);
    if (lua_istable(L, -1)) {
        float* const to[] = {&otherwise.x, &otherwise.y, &otherwise.z};
        for (int i = 0; i < 3; ++i) { lua_rawgeti(L, -1, i + 1); *to[i] = static_cast<float>(luaL_checknumber(L, -1)); lua_pop(L, 1); }
    }
    lua_pop(L, 1);
    return otherwise;
}

float f(lua_State* L, int at) { return static_cast<float>(luaL_checknumber(L, at)); }
float f(lua_State* L, int at, double otherwise) { return static_cast<float>(luaL_optnumber(L, at, otherwise)); }

std::string narrow(const std::filesystem::path& p) { const auto s = p.filename().u8string(); return {s.begin(), s.end()}; }

int explained(lua_State* L) {   // where it happened, in the words of Lua
    luaL_traceback(L, L, lua_tostring(L, 1), 1);
    return 1;
}
void too_long(lua_State* L, lua_Debug*) { luaL_error(L, "the script does not come to an end"); }

}  // namespace

struct Bridge {   // the functions of the scripts; the Game is in the registry of its Lua
    static Game& of(lua_State* L) {
        lua_getfield(L, LUA_REGISTRYINDEX, "game");
        auto* g = static_cast<Game*>(lua_touserdata(L, -1));
        lua_pop(L, 1);
        return *g;
    }

    // ---- values that can be changed while it plays
    static void add(lua_State* L, Tunable t) {
        auto& g = of(L);
        for (const auto& other : g.tunables_) if (other.name == t.name) luaL_error(L, "two values are called '%s'", t.name.c_str());
        t.value = t.usual;
        lua_getglobal(L, "T");
        if (t.kind == Tunable::Kind::Switch) lua_pushboolean(L, t.value != 0);
        else if (t.kind == Tunable::Kind::Choice) lua_pushstring(L, t.choices[static_cast<std::size_t>(t.value)].c_str());
        else lua_pushnumber(L, t.value);
        lua_setfield(L, -2, t.name.c_str());
        lua_pop(L, 1);
        g.tunables_.push_back(std::move(t));
    }
    static int tune(lua_State* L) {   // tune(group, name, title, 1.5, 0, 3) or tune(group, name, title, true)
        Tunable t;
        t.group = luaL_checkstring(L, 1); t.name = luaL_checkstring(L, 2); t.title = luaL_checkstring(L, 3);
        if (lua_isboolean(L, 4)) { t.kind = Tunable::Kind::Switch; t.usual = lua_toboolean(L, 4); }
        else { t.usual = luaL_checknumber(L, 4); t.least = luaL_checknumber(L, 5); t.most = luaL_checknumber(L, 6); }
        add(L, std::move(t));
        return 0;
    }
    static int choose(lua_State* L) {   // choose(group, name, title, {"free", "strafe"})
        Tunable t;
        t.group = luaL_checkstring(L, 1); t.name = luaL_checkstring(L, 2); t.title = luaL_checkstring(L, 3);
        t.kind = Tunable::Kind::Choice;
        luaL_checktype(L, 4, LUA_TTABLE);
        for (lua_Integer i = 1; i <= luaL_len(L, 4); ++i) { lua_rawgeti(L, 4, i); t.choices.emplace_back(luaL_checkstring(L, -1)); lua_pop(L, 1); }
        luaL_argcheck(L, !t.choices.empty(), 4, "nothing to choose from");
        add(L, std::move(t));
        return 0;
    }
    static void hand_over(Game& g) {   // the values as they are now, into T
        lua_State* L = g.lua_;
        lua_getglobal(L, "T");
        for (const auto& t : g.tunables_) {
            if (t.kind == Tunable::Kind::Switch) lua_pushboolean(L, t.value != 0);
            else if (t.kind == Tunable::Kind::Choice) lua_pushstring(L, t.choices[std::min(t.choices.size() - 1, static_cast<std::size_t>(std::max(0., t.value)))].c_str());
            else lua_pushnumber(L, t.value);
            lua_setfield(L, -2, t.name.c_str());
        }
        lua_pop(L, 1);
    }
    static int set(lua_State* L) {   // a key of the game changes a value: set("movement", "strafe")
        auto& g = of(L);
        const std::string name = luaL_checkstring(L, 1);
        for (auto& t : g.tunables_) {
            if (t.name != name) continue;
            if (t.kind == Tunable::Kind::Choice) {
                const std::string to = luaL_checkstring(L, 2);
                const auto at = std::find(t.choices.begin(), t.choices.end(), to);
                if (at == t.choices.end()) return luaL_error(L, "'%s' cannot be '%s'", name.c_str(), to.c_str());
                t.value = static_cast<double>(at - t.choices.begin());
            } else t.value = t.kind == Tunable::Kind::Switch ? lua_toboolean(L, 2) : luaL_checknumber(L, 2);
            hand_over(g);
            return 0;
        }
        return luaL_error(L, "no value called '%s'", name.c_str());
    }
    static int help(lua_State* L) { of(L).help_ = luaL_checkstring(L, 1); return 0; }
    static int fact(lua_State* L) {
        const char* name = luaL_checkstring(L, 1);
        std::string text;
        if (lua_type(L, 2) == LUA_TNUMBER && !lua_isinteger(L, 2)) { char s[32]; std::snprintf(s, sizeof s, "%.2f", lua_tonumber(L, 2)); text = s; }
        else text = luaL_tolstring(L, 2, nullptr);
        of(L).facts_.emplace_back(name, text);
        return 0;
    }

    // ---- keys
    static int key(lua_State* L) { const auto& g = of(L); lua_pushboolean(L, g.input_ && g.input_->down.contains(luaL_checkstring(L, 1))); return 1; }
    static int pressed(lua_State* L) {
        const auto& g = of(L);
        const std::string name = luaL_checkstring(L, 1);
        lua_pushboolean(L, g.input_ && g.input_->down.contains(name) && !g.down_before_.contains(name));
        return 1;
    }
    static int mouse(lua_State* L) {
        const auto* in = of(L).input_;
        for (const float x : {in ? in->turn_x : 0, in ? in->turn_y : 0, in ? in->wheel : 0}) lua_pushnumber(L, x);
        return 3;
    }
    static int stick(lua_State* L) {
        const auto* in = of(L).input_;
        for (int i = 0; i < 4; ++i) lua_pushnumber(L, in ? in->stick[i] : 0);
        for (int i = 0; i < 2; ++i) lua_pushnumber(L, in ? in->triggers[i] : 0);
        return 6;
    }

    // ---- springs
    static int spring_speed(lua_State* L) {   // x, v, a = spring_speed(x, v, a, goal of v, halflife, dt)
        float x = f(L, 1), v = f(L, 2), a = f(L, 3);
        gain_speed(x, v, a, f(L, 4), f(L, 5), f(L, 6));
        for (const float out : {x, v, a}) lua_pushnumber(L, out);
        return 3;
    }
    static int spring_to(lua_State* L) {   // x, v = spring_to(x, v, goal, halflife, dt)
        float x = f(L, 1), v = f(L, 2);
        follow(x, v, f(L, 3), f(L, 4), f(L, 5));
        lua_pushnumber(L, x);
        lua_pushnumber(L, v);
        return 2;
    }
    static int spring_look(lua_State* L) {   // the same for an angle, the short way round
        float x = f(L, 1), v = f(L, 2);
        const float goal = x + wrapped(f(L, 3) - x);
        follow(x, v, goal, f(L, 4), f(L, 5));
        lua_pushnumber(L, x);
        lua_pushnumber(L, v);
        return 2;
    }
    static int wrap(lua_State* L) { lua_pushnumber(L, wrapped(f(L, 1))); return 1; }

    // ---- the animation
    static int play(lua_State* L) {   // anim.play("idle", {at = 0, blend = .1})
        auto& g = of(L);
        const auto* clip = g.moves_->clip(luaL_checkstring(L, 1));
        if (!clip) return luaL_error(L, "no clip called '%s'", lua_tostring(L, 1));
        const bool more = lua_istable(L, 2);
        g.animator_->play(clip->first, clip->frames, clip->loop, more ? static_cast<float>(number_in(L, 2, "at", 0)) * kMotionRate : 0, more ? static_cast<float>(number_in(L, 2, "blend", .1)) : .1f);
        return 0;
    }
    static int match(lua_State* L) {   // changed, cost = anim.match{way = {x, z, x, z, x, z}, look = {...}, weight = {...}, groups = {...}, stay = , blend = }
        auto& g = of(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        const int now = g.animator_->frame();
        if (now < 0) return luaL_error(L, "nothing plays yet: call anim.play first");
        Moves::Wanted w;
        const auto list = [&](const char* name, int first) {
            lua_getfield(L, 1, name);
            if (!lua_istable(L, -1)) luaL_error(L, "anim.match needs '%s', six numbers", name);
            for (int i = 0; i < 6; ++i) { lua_rawgeti(L, -1, i + 1); w.features[first + i] = static_cast<float>(luaL_checknumber(L, -1)); lua_pop(L, 1); }
            lua_pop(L, 1);
        };
        list("way", 0);
        list("look", 6);
        g.moves_->scale(w.features);
        std::array<float, kFeatures> shown;
        g.moves_->traits(now, shown);
        std::copy(shown.begin() + 12, shown.end(), w.features.begin() + 12);
        lua_getfield(L, 1, "weight");
        if (lua_istable(L, -1)) {
            const char* const names[] = {"way", "look", "feet", "feet_speed", "hip_speed"};
            for (int i = 0; i < kTraits; ++i) w.weight[i] = static_cast<float>(number_in(L, lua_gettop(L), names[i], 1));
        }
        lua_pop(L, 1);
        lua_getfield(L, 1, "groups");
        luaL_checktype(L, -1, LUA_TTABLE);
        for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
            if (lua_type(L, -2) != LUA_TSTRING) return luaL_error(L, "groups are named: {actor = 0}");
            w.group[lua_tostring(L, -2)] = static_cast<float>(luaL_checknumber(L, -1));
        }
        lua_pop(L, 1);
        const auto found = g.moves_->search(w, now, static_cast<float>(number_in(L, 1, "stay", 0)));
        const bool changed = found.frame >= 0 && found.frame != now;
        if (changed) {
            const auto& s = g.moves_->spans[found.span];
            g.animator_->play(s.first, s.frames, false, static_cast<float>(found.frame - s.first), static_cast<float>(number_in(L, 1, "blend", .1)));
        }
        lua_pushboolean(L, changed);
        lua_pushnumber(L, found.cost);
        return 2;
    }
    static int step(lua_State* L) {   // x, z, look = anim.step(dt, rate): the way of the root, seen from it
        const Root r = of(L).animator_->step(f(L, 1), f(L, 2, 1));
        for (const float x : {r.x, r.z, r.look}) lua_pushnumber(L, x);
        return 3;
    }
    static int now(lua_State* L) {
        const auto& g = of(L);
        const int frame = g.animator_->frame();
        lua_newtable(L);
        if (frame < 0) return 1;
        const auto put = [&](const char* name, const std::string& text) { lua_pushstring(L, text.c_str()); lua_setfield(L, -2, name); };
        for (const auto& c : g.moves_->clips) if (frame >= c.first && frame < c.first + c.frames) { put("clip", c.id); put("take", c.id); }
        if (const int span = g.moves_->span_of(frame); span >= 0) { put("group", g.moves_->spans[span].group); put("take", g.moves_->spans[span].take); }
        lua_pushnumber(L, g.animator_->at() / kMotionRate); lua_setfield(L, -2, "at");
        lua_pushnumber(L, g.animator_->left()); lua_setfield(L, -2, "left");
        for (int k = 0; k < 2; ++k) { lua_pushboolean(L, g.animator_->carries(k)); lua_setfield(L, -2, k ? "right" : "left_foot"); }
        return 1;
    }

    // ---- the body, the world, the camera
    static int place(lua_State* L) { auto& g = of(L); g.at_ = {f(L, 1), f(L, 2), f(L, 3)}; g.look_ = f(L, 4); return 0; }
    static int put_down(lua_State* L) { of(L).moved_far_ = true; return place(L); }
    static int feet(lua_State* L) {
        auto& t = of(L).feet_;
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, 1, "lock");
        if (!lua_isnil(L, -1)) t.lock = lua_toboolean(L, -1);
        lua_pop(L, 1);
        t.radius = static_cast<float>(number_in(L, 1, "radius", t.radius));
        t.halflife = static_cast<float>(number_in(L, 1, "halflife", t.halflife));
        return 0;
    }
    static int move(lua_State* L) {   // x, z, blocked = world.move(x, y, z, dx, dz, radius, height, step)
        const auto m = of(L).world_.move({f(L, 1), f(L, 2), f(L, 3)}, {f(L, 4), 0, f(L, 5)}, f(L, 6, .32), f(L, 7, 1.8), f(L, 8, .35));
        lua_pushnumber(L, m.at.x);
        lua_pushnumber(L, m.at.z);
        lua_pushboolean(L, m.blocked);
        return 3;
    }
    static int ground(lua_State* L) {   // y, nx, ny, nz = world.ground(x, z, from)
        Vec3 n;
        lua_pushnumber(L, of(L).world_.ground(f(L, 1), f(L, 2), f(L, 3, 1000), &n));
        for (const float x : {n.x, n.y, n.z}) lua_pushnumber(L, x);
        return 4;
    }
    static int block(lua_State* L) {   // box{x=, y=, z=, w=, d=, h=, turn=, colour=}; the kind is the upvalue
        luaL_checktype(L, 1, LUA_TTABLE);
        Block b;
        b.kind = static_cast<Block::Kind>(lua_tointeger(L, lua_upvalueindex(1)));
        const auto n = [&](const char* name, double otherwise) { return static_cast<float>(number_in(L, 1, name, otherwise)); };
        b.at = {n("x", 0), n("y", 0), n("z", 0)};
        b.size = {n("w", 1), n("h", 1), n("d", number_in(L, 1, "w", 1))};
        luaL_argcheck(L, b.size.x > 0 && b.size.y > 0 && b.size.z > 0, 1, "w, d and h have to be above 0");
        b.look = n("turn", 0) * .01745329f;
        b.colour = colour_in(L, 1, "colour", {.44f, .45f, .47f});
        of(L).world_.blocks.push_back(b);
        return 0;
    }
    static int edge(lua_State* L) { of(L).world_.edge = f(L, 1); return 0; }
    static int camera(lua_State* L) {   // camera(from x, y, z, to x, y, z, fov)
        of(L).eye_ = {{f(L, 1), f(L, 2), f(L, 3)}, {f(L, 4), f(L, 5), f(L, 6)}, f(L, 7, 50)};
        return 0;
    }
    static int draw(lua_State* L) {   // show.line(ax, ay, az, bx, by, bz, {r, g, b}, size); show.dot(x, y, z, colour, size)
        const auto kind = static_cast<Drawn::Kind>(lua_tointeger(L, lua_upvalueindex(1)));
        Drawn d{kind, {f(L, 1), f(L, 2), f(L, 3)}, {}, {1, 1, 1}, 2};
        int at = 4;
        if (kind != Drawn::Kind::Dot) { d.b = {f(L, 4), f(L, 5), f(L, 6)}; at = 7; }
        if (lua_istable(L, at)) {
            float* const to[] = {&d.colour.x, &d.colour.y, &d.colour.z};
            for (int i = 0; i < 3; ++i) { lua_rawgeti(L, at, i + 1); *to[i] = static_cast<float>(luaL_checknumber(L, -1)); lua_pop(L, 1); }
        }
        d.size = f(L, at + 1, 2);
        if (of(L).drawn_.size() < 4000) of(L).drawn_.push_back(d);
        return 0;
    }

    static lua_State* state(Game& g) {
        lua_State* L = luaL_newstate();
        if (!L) throw std::runtime_error("no memory for Lua");
        lua_pushlightuserdata(L, &g);
        lua_setfield(L, LUA_REGISTRYINDEX, "game");
        luaL_requiref(L, "_G", luaopen_base, 1);     // no files, programs or packages: a script only plays
        luaL_requiref(L, "math", luaopen_math, 1);
        luaL_requiref(L, "table", luaopen_table, 1);
        luaL_requiref(L, "string", luaopen_string, 1);
        lua_settop(L, 0);
        for (const char* none : {"dofile", "loadfile", "load"}) { lua_pushnil(L); lua_setglobal(L, none); }
        lua_newtable(L);
        lua_setglobal(L, "T");
        for (const auto& [name, function] : {std::pair<const char*, lua_CFunction>{"tune", tune}, {"choose", choose}, {"set", set}, {"help", help}, {"fact", fact}, {"key", key}, {"pressed", pressed},
                                             {"mouse", mouse}, {"stick", stick}, {"spring_speed", spring_speed}, {"spring_to", spring_to}, {"spring_look", spring_look}, {"wrap", wrap},
                                             {"camera", camera}, {"edge", edge}, {"feet", feet}})
            lua_register(L, name, function);
        const auto table = [&](const char* name, std::initializer_list<luaL_Reg> all) {
            lua_newtable(L);
            for (const auto& r : all) { lua_pushcfunction(L, r.func); lua_setfield(L, -2, r.name); }
            lua_setglobal(L, name);
        };
        table("anim", {{"play", play}, {"match", match}, {"step", step}, {"now", now}});
        table("body", {{"place", place}, {"put_down", put_down}});
        table("world", {{"move", move}, {"ground", ground}});
        for (const auto& [name, kind] : {std::pair{"box", Block::Kind::Box}, {"ramp", Block::Kind::Ramp}, {"post", Block::Kind::Post}}) {
            lua_pushinteger(L, static_cast<lua_Integer>(kind));
            lua_pushcclosure(L, block, 1);
            lua_setglobal(L, name);
        }
        lua_newtable(L);
        for (const auto& [name, kind] : {std::pair{"line", Drawn::Kind::Line}, {"dot", Drawn::Kind::Dot}, {"arrow", Drawn::Kind::Arrow}}) {
            lua_pushinteger(L, static_cast<lua_Integer>(kind));
            lua_pushcclosure(L, draw, 1);
            lua_setfield(L, -2, name);
        }
        lua_setglobal(L, "show");
        return L;
    }

    // Calls what lies on the stack with so many values; false: `error` says why.
    static bool call(lua_State* L, int given, std::string& error) {
        const int at = lua_gettop(L) - given;
        lua_pushcfunction(L, explained);
        lua_insert(L, at);
        lua_sethook(L, too_long, LUA_MASKCOUNT, kLongest);
        const bool good = lua_pcall(L, given, 0, at) == LUA_OK;
        if (!good) { error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "the script stopped"; lua_pop(L, 1); }
        lua_remove(L, at);
        return good;
    }
    static bool global(lua_State* L, const char* name) {
        if (lua_getglobal(L, name) == LUA_TFUNCTION) return true;
        lua_pop(L, 1);
        return false;
    }
};

Game::Game(const Skeleton& skeleton, const Moves& moves, std::filesystem::path scripts, std::filesystem::path tuning)
    : skeleton_(&skeleton), moves_(&moves), scripts_(std::move(scripts)), tuning_(std::move(tuning)), animator_(std::make_unique<Animator>(moves)) {
    try {
        if (std::ifstream in(tuning_); in) kept_ = nlohmann::json::parse(in).get<std::map<std::string, double>>();
    } catch (const std::exception&) { kept_.clear(); }   // a broken file is written anew by keep()
    load(true);
}

Game::~Game() { if (lua_) lua_close(lua_); }

std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> Game::stamps() const {
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> out;
    for (const auto* name : kFiles) {
        std::error_code none;
        out.emplace_back(scripts_ / name, std::filesystem::last_write_time(scripts_ / name, none));
    }
    return out;
}

bool Game::refresh() { return stamps() != read_ && load(false); }

void Game::restart() {
    at_ = {};
    look_ = 0;
    load(true);
}

bool Game::load(bool first) {
    read_ = stamps();
    const auto old_tunables = std::move(tunables_);
    const auto old_world = std::move(world_);
    const auto old_help = help_;
    lua_State* const old = lua_;
    tunables_.clear();
    world_ = {};
    std::string error;
    lua_ = Bridge::state(*this);
    const auto run = [&] {
        for (const auto& [file, time] : read_) {
            std::ifstream in(file, std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            if (!in) { error = narrow(file) + " cannot be read"; return false; }
            if (luaL_loadbufferx(lua_, text.data(), text.size(), ("@" + narrow(file)).c_str(), "t") != LUA_OK) { error = lua_tostring(lua_, -1); return false; }
            if (!Bridge::call(lua_, 0, error)) return false;
        }
        for (const char* name : {"start", "update"}) if (!Bridge::global(lua_, name)) { error = std::string("player.lua has no function ") + name; return false; }
        lua_settop(lua_, 0);
        for (auto& t : tunables_) {   // what was changed by hand stays through a new version of the script
            const auto was = std::find_if(old_tunables.begin(), old_tunables.end(), [&](const Tunable& o) { return o.name == t.name && o.kind == t.kind; });
            if (was != old_tunables.end() && was->value != was->usual) t.value = was->value;
            else if (const auto kept = kept_.find(t.name); was == old_tunables.end() && kept != kept_.end()) t.value = kept->second;
            t.value = t.kind == Tunable::Kind::Choice ? std::clamp(t.value, 0., t.choices.size() - 1.) : t.kind == Tunable::Kind::Switch ? t.value != 0 : t.value;
        }
        Bridge::hand_over(*this);
        Bridge::global(lua_, "start");
        for (const float x : {at_.x, at_.y, at_.z, look_}) lua_pushnumber(lua_, x);
        return Bridge::call(lua_, 4, error);
    };
    const bool good = run();
    error_ = error;
    if (!good && old) {   // the last good one goes on
        lua_close(lua_);
        lua_ = old;
        tunables_ = old_tunables;
        world_ = old_world;
        help_ = old_help;
        return false;
    }
    if (old) lua_close(old);
    stopped_ = !good;
    ++world_version_;
    if (first) moved_far_ = true;
    place_body(0);
    return good;
}

void Game::tick(const Input& input, float seconds) {
    if (stopped_ || !lua_) return;
    const auto start = std::chrono::steady_clock::now();
    const int parts = std::clamp(static_cast<int>(std::ceil(seconds / .034f)), 1, 4);
    const float dt = std::clamp(seconds / parts, .001f, .034f);
    Input now = input;
    for (int i = 0; i < parts && !stopped_; ++i) {
        input_ = &now;
        drawn_.clear();
        facts_.clear();
        Bridge::hand_over(*this);
        Bridge::global(lua_, "update");
        lua_pushnumber(lua_, dt);
        std::string error;
        if (!Bridge::call(lua_, 1, error)) { error_ = error; stopped_ = true; }
        input_ = nullptr;
        down_before_ = now.down;
        now.turn_x = now.turn_y = now.wheel = 0;
        place_body(dt);
    }
    lua_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void Game::place_body(float dt) {
    if (moved_far_) { feet_.forget(); moved_far_ = false; }
    if (!animator_->playing()) animator_->play(0, 2, true, 0, .1f);
    stand_body(*skeleton_, at_, looking(look_), animator_->pose(), places_, turns_);
    const bool carries[] = {animator_->carries(0), animator_->carries(1)};
    feet_.set(*skeleton_, [&](float x, float z, float from) { Feet::Ground g; g.height = world_.ground(x, z, from, &g.normal); return g; }, at_.y, carries, dt, places_, turns_);
}

void Game::keep() {
    kept_.clear();
    for (const auto& t : tunables_) if (t.value != t.usual) kept_[t.name] = t.value;
    std::ofstream(tuning_) << nlohmann::json(kept_).dump(1) << '\n';
}

bool Game::changed() const {
    for (const auto& t : tunables_) {
        const auto kept = kept_.find(t.name);
        if (t.value != (kept == kept_.end() ? t.usual : kept->second)) return true;
    }
    return false;
}

void Game::back_to_usual() { for (auto& t : tunables_) t.value = t.usual; }

}  // namespace catalog
