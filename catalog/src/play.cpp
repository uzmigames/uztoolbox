#include "play.hpp"

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace catalog {
namespace {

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

void push_json(lua_State* L, const nlohmann::json& j) {   // lists count from 1
    luaL_checkstack(L, 4, "too deep");
    if (j.is_object()) {
        lua_newtable(L);
        for (const auto& [name, v] : j.items()) { push_json(L, v); lua_setfield(L, -2, name.c_str()); }
    } else if (j.is_array()) {
        lua_newtable(L);
        lua_Integer i = 0;
        for (const auto& v : j) { push_json(L, v); lua_rawseti(L, -2, ++i); }
    } else if (j.is_string()) lua_pushstring(L, j.get_ref<const std::string&>().c_str());
    else if (j.is_boolean()) lua_pushboolean(L, j.get<bool>());
    else if (j.is_number_integer()) lua_pushinteger(L, j.get<lua_Integer>());
    else if (j.is_number()) lua_pushnumber(L, j.get<double>());
    else lua_pushnil(L);
}

std::string text_in(lua_State* L, int table, const char* name) {   // "" when it is not there
    lua_getfield(L, table, name);
    const std::string s = lua_isnil(L, -1) ? "" : luaL_checkstring(L, -1);
    lua_pop(L, 1);
    return s;
}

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
    static const ClipInfo& clip_at(lua_State* L, int at) {
        const auto* clip = of(L).moves_->clip(luaL_checkstring(L, at));
        if (!clip) luaL_error(L, "no clip called '%s'", lua_tostring(L, at));
        return *clip;
    }
    // anim.play("idle", {at = 0, blend = .1, speed = 1, part = "upper"}): without a part on the whole body, else on that bone and all below it, over what
    // the body does; "upper" is from the waist up. On a part it goes on by itself and ends by itself when it is over.
    static int play(lua_State* L) {
        auto& g = of(L);
        const auto& clip = clip_at(L, 1);
        float at = 0, blend = .1f, speed = 1;
        std::string part;
        if (lua_istable(L, 2)) {
            at = static_cast<float>(number_in(L, 2, "at", 0)) * kMotionRate;
            blend = static_cast<float>(number_in(L, 2, "blend", .1));
            speed = static_cast<float>(number_in(L, 2, "speed", 1));
            part = text_in(L, 2, "part");
        }
        if (part.empty()) {
            g.animator_->play(clip.first, clip.frames, clip.loop, at, blend);
            g.rate_ = speed;
            return 0;
        }
        const int bone = g.part(part);
        if (bone < 0) return luaL_error(L, "no part of the body called '%s'", part.c_str());
        auto it = std::find_if(g.layers_.begin(), g.layers_.end(), [&](const Game::Layer& l) { return l.bone == bone; });
        if (it == g.layers_.end()) it = g.layers_.insert(it, Game::Layer{bone, Animator(*g.moves_)});
        it->animator.play(clip.first, clip.frames, clip.loop, at, blend);
        it->clip = clip.id;
        it->goal = 1;
        it->fade = std::max(blend, .001f);
        it->rate = speed;
        return 0;
    }
    static int stop(lua_State* L) {   // anim.stop("upper", .2): the part does again what the body does; without a part: all of them
        auto& g = of(L);
        const std::string name = luaL_optstring(L, 1, "");
        const int bone = name.empty() ? -1 : g.part(name);
        for (auto& l : g.layers_) if (name.empty() || l.bone == bone) { l.goal = 0; l.fade = std::max(f(L, 2, .15), .001f); }
        return 0;
    }
    static int has(lua_State* L) { lua_pushboolean(L, of(L).moves_->clip(luaL_checkstring(L, 1)) != nullptr); return 1; }
    static int clips(lua_State* L) {   // the names of all clips
        lua_newtable(L);
        lua_Integer i = 0;
        for (const auto& c : of(L).moves_->clips) { lua_pushstring(L, c.id.c_str()); lua_rawseti(L, -2, ++i); }
        return 1;
    }
    static int info(lua_State* L) {   // all that is written about a clip, and its seconds
        const auto& clip = clip_at(L, 1);
        push_json(L, clip.all.empty() ? nlohmann::json::object() : nlohmann::json::parse(clip.all));
        lua_pushnumber(L, clip.seconds());
        lua_setfield(L, -2, "seconds");
        return 1;
    }
    static int passed(lua_State* L) {   // anim.passed("hit"), anim.passed("hit", "upper"), anim.passed(.35): did the last step go over it
        auto& g = of(L);
        const auto* a = g.animator_of(luaL_optstring(L, 2, ""));
        bool yes = false;
        if (a && lua_type(L, 1) == LUA_TNUMBER) yes = a->passed(f(L, 1) * kMotionRate);
        else if (a) {
            const std::string mark = luaL_checkstring(L, 1);
            for (const auto& c : g.moves_->clips)
                if (c.first == a->span_first() && c.frames == a->span_frames())
                    for (const auto& [name, at] : c.marks) yes = yes || (name == mark && a->passed(at * kMotionRate));
        }
        lua_pushboolean(L, yes);
        return 1;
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
            g.rate_ = 1;
        }
        lua_pushboolean(L, changed);
        lua_pushnumber(L, found.cost);
        return 2;
    }
    static int step(lua_State* L) {   // x, z, look = anim.step(dt, rate): the way of the root, seen from it
        const Root r = of(L).animator_->step(f(L, 1), f(L, 2, 1) * of(L).rate_);
        for (const float x : {r.x, r.z, r.look}) lua_pushnumber(L, x);
        return 3;
    }
    static int weapon(lua_State* L) {   // anim.weapon(): {weapon, offhand: ids, "" for none; hands; clips: made for it and played once; drawn, offhand_drawn: it is in the hand; out, away, offhand_out, offhand_away: the clips that bring it there and back, "" without one}
        const auto& held = of(L).held_;
        lua_newtable(L);
        lua_pushstring(L, held.weapon.c_str()); lua_setfield(L, -2, "weapon");
        lua_pushstring(L, held.offhand.c_str()); lua_setfield(L, -2, "offhand");
        lua_pushinteger(L, held.hands); lua_setfield(L, -2, "hands");
        lua_newtable(L);
        for (std::size_t i = 0; i < held.clips.size(); ++i) { lua_pushstring(L, held.clips[i].c_str()); lua_rawseti(L, -2, static_cast<int>(i) + 1); }
        lua_setfield(L, -2, "clips");
        const char* names[2][3] = {{"drawn", "out", "away"}, {"offhand_drawn", "offhand_out", "offhand_away"}};
        for (int k = 0; k < 2; ++k) {
            lua_pushboolean(L, !(k ? held.offhand : held.weapon).empty() && of(L).lies_[k] == HandOver::To::Hand); lua_setfield(L, -2, names[k][0]);
            for (int to = 0; to < 2; ++to) { lua_pushstring(L, held.over[k][to].c_str()); lua_setfield(L, -2, names[k][to + 1]); }
        }
        return 1;
    }
    static int now(lua_State* L) {   // anim.now(), anim.now("upper"): what plays there; an empty table when nothing does
        auto& g = of(L);
        const std::string part = luaL_optstring(L, 1, "");
        const auto* animator = g.animator_of(part);
        const int frame = animator ? animator->frame() : -1;
        lua_newtable(L);
        if (frame < 0) return 1;
        const auto put = [&](const char* name, const std::string& text) { lua_pushstring(L, text.c_str()); lua_setfield(L, -2, name); };
        for (const auto& c : g.moves_->clips) if (frame >= c.first && frame < c.first + c.frames) { put("clip", c.id); put("take", c.id); }
        if (const int span = g.moves_->span_of(frame); span >= 0) { put("group", g.moves_->spans[span].group); put("take", g.moves_->spans[span].take); }
        lua_pushnumber(L, animator->at() / kMotionRate); lua_setfield(L, -2, "at");
        lua_pushnumber(L, animator->left()); lua_setfield(L, -2, "left");
        lua_pushnumber(L, animator->span_frames() / kMotionRate); lua_setfield(L, -2, "seconds");
        if (!part.empty()) for (const auto& l : g.layers_) if (&l.animator == animator) { lua_pushnumber(L, l.weight); lua_setfield(L, -2, "weight"); }
        for (int k = 0; k < 2; ++k) { lua_pushboolean(L, animator->carries(k)); lua_setfield(L, -2, k ? "right" : "left_foot"); }
        return 1;
    }

    // ---- the body, the world, the camera
    static int place(lua_State* L) {   // body.place(x, y, z, look[, {keep = true}]): keep: what is shown stays where it is until the clip that is played next has it
        auto& g = of(L);
        const Vec3 to{f(L, 1), f(L, 2), f(L, 3)};
        const float look = f(L, 4);
        if (lua_istable(L, 5)) {
            lua_getfield(L, 5, "keep");
            if (lua_toboolean(L, -1) && g.animator_->playing()) g.animator_->rebase(looking(-look) * (g.at_ - to), looking(g.look_ - look));
            lua_pop(L, 1);
        }
        g.at_ = to;
        g.look_ = look;
        return 0;
    }

    // ---- another figure
    static Figure& figure_of(lua_State* L) { return *static_cast<Figure*>(lua_touserdata(L, lua_upvalueindex(1))); }
    static int clip_of(lua_State* L, const Figure& f, int i) {
        const char* name = luaL_checkstring(L, i);
        const int clip = f.model().clip(name);
        return clip >= 0 ? clip : luaL_error(L, "%s has no clip '%s'", f.model().name.c_str(), name);
    }
    static int node_of(lua_State* L, const Figure& f, int i) {
        const char* name = luaL_checkstring(L, i);
        const int node = f.model().node(name);
        return node >= 0 ? node : luaL_error(L, "%s has no bone '%s'", f.model().name.c_str(), name);
    }
    static int push_place(lua_State* L, const Vec3& p, const Quat& q) {
        for (const float x : {p.x, p.y, p.z, q.x, q.y, q.z, q.w}) lua_pushnumber(L, x);
        return 7;
    }
    static int figure_play(lua_State* L) {   // play("walk", {at = seconds, blend = half in}): false: there is no such clip
        auto& it = figure_of(L);
        const int clip = it.model().clip(luaL_checkstring(L, 1));
        if (clip >= 0) it.play(clip, lua_istable(L, 2) ? number_in(L, 2, "at", 0) : 0, lua_istable(L, 2) ? number_in(L, 2, "blend", .1f) : .1f);
        lua_pushboolean(L, clip >= 0);
        return 1;
    }
    static int figure_mix(lua_State* L) { auto& it = figure_of(L); it.mix(lua_isnoneornil(L, 1) ? -1 : clip_of(L, it, 1), f(L, 2, 0)); return 0; }
    static int figure_step(lua_State* L) {   // forward, turned = step(dt[, rate])
        const auto s = figure_of(L).step(f(L, 1), f(L, 2, 1));
        lua_pushnumber(L, s.way);
        lua_pushnumber(L, s.turn);
        return 2;
    }
    static int figure_place(lua_State* L) { figure_of(L).place({f(L, 1), f(L, 2), f(L, 3)}, looking(f(L, 4)) * about({1, 0, 0}, -f(L, 5, 0))); return 0; }   // x, y, z, look[, pitch]: its head goes up
    static int figure_where(lua_State* L) {   // x, y, z, look, or nil: it was never put anywhere
        const auto& it = figure_of(L);
        if (!it.placed()) { lua_pushnil(L); return 1; }
        const Vec3 way = it.look() * Vec3{0, 0, 1};
        for (const float x : {it.at().x, it.at().y, it.at().z, std::atan2(way.x, way.z)}) lua_pushnumber(L, x);
        return 4;
    }
    static int figure_bone(lua_State* L) { auto& it = figure_of(L); Vec3 p; Quat q; it.bone(node_of(L, it, 1), p, q); return push_place(L, p, q); }
    static int figure_now(lua_State* L) {   // clip, at, seconds = now()
        const auto& it = figure_of(L);
        lua_pushstring(L, it.model().model.clips[it.clip()].name.c_str());
        lua_pushnumber(L, it.time());
        lua_pushnumber(L, it.seconds());
        return 3;
    }
    static int figure_has(lua_State* L) { lua_pushboolean(L, figure_of(L).model().clip(luaL_checkstring(L, 1)) >= 0); return 1; }
    static int figure_clips(lua_State* L) {
        lua_newtable(L);
        int i = 0;
        for (const auto& c : figure_of(L).model().model.clips) { lua_pushstring(L, c.name.c_str()); lua_rawseti(L, -2, ++i); }
        return 1;
    }
    static int figure_info(lua_State* L) {   // what its .json says of the clip; nil: there is none
        const auto& m = figure_of(L).model();
        const int clip = m.clip(luaL_checkstring(L, 1));
        if (clip < 0 || m.notes[clip].all.empty()) lua_pushnil(L);
        else push_json(L, nlohmann::json::parse(m.notes[clip].all));
        return 1;
    }
    static int figure_passed(lua_State* L) { lua_pushboolean(L, figure_of(L).passed(luaL_checkstring(L, 1))); return 1; }
    static int figure_worn(lua_State* L) {   // horse.worn("saddle"): "War", as it is now, also when it was chosen after the scripts started; nil: none, or it has no such choice
        const auto& worn = figure_of(L).worn;
        const auto it = worn.find(luaL_checkstring(L, 1));
        if (it == worn.end() || it->second.empty()) lua_pushnil(L);
        else lua_pushstring(L, it->second.c_str());
        return 1;
    }
    static int figure(lua_State* L) {   // horse = figure("horse"): Play/horse.glb; nil: it is not read yet, and the scripts start again when it is
        auto& g = of(L);
        const std::string name = luaL_checkstring(L, 1);
        luaL_argcheck(L, plain(std::filesystem::path(name + ".glb")), 1, "a file of the folder Play, without .glb");
        g.asked_.insert(name);
        const auto it = g.figures_.find(name);
        if (it == g.figures_.end()) { lua_pushnil(L); return 1; }
        lua_newtable(L);
        for (const auto& [word, function] : {std::pair<const char*, lua_CFunction>{"play", figure_play}, {"mix", figure_mix}, {"step", figure_step}, {"place", figure_place}, {"where", figure_where},
                                             {"bone", figure_bone}, {"now", figure_now}, {"has", figure_has}, {"clips", figure_clips}, {"info", figure_info}, {"passed", figure_passed}, {"worn", figure_worn}}) {
            lua_pushlightuserdata(L, &it->second);
            lua_pushcclosure(L, function, 1);
            lua_setfield(L, -2, word);
        }
        return 1;
    }
    static int ride(lua_State* L) {   // body.ride("horse", clip, at[, hold[, bone]]): the clip of the body was made on that clip of the horse; it goes with the saddle as it is now
        auto& g = of(L);
        const auto it = g.figures_.find(luaL_checkstring(L, 1));
        if (it == g.figures_.end()) return luaL_error(L, "no figure called '%s'", lua_tostring(L, 1));
        const char* bone = luaL_optstring(L, 5, "rider");
        const int node = it->second.model().node(bone);
        if (node < 0) return luaL_error(L, "%s has no bone '%s'", lua_tostring(L, 1), bone);
        g.ride_ = {&it->second, clip_of(L, it->second, 2), node, f(L, 3), std::clamp(f(L, 4, 1), 0.f, 1.f)};
        return 0;
    }
    static int put_down(lua_State* L) { of(L).moved_far_ = true; return place(L); }
    static int feet(lua_State* L) {
        auto& t = of(L).feet_;
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, 1, "lock");
        if (!lua_isnil(L, -1)) t.lock = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "on");
        if (!lua_isnil(L, -1)) of(L).feet_on_ = lua_toboolean(L, -1);
        lua_pop(L, 1);
        t.radius = static_cast<float>(number_in(L, 1, "radius", t.radius));
        t.halflife = static_cast<float>(number_in(L, 1, "halflife", t.halflife));
        return 0;
    }
    static int bone(lua_State* L) {   // x, y, z, qx, qy, qz, qw = body.bone("hand_r"): where it was in the last picture
        const auto& g = of(L);
        const char* name = luaL_checkstring(L, 1);
        const auto it = std::find(g.skeleton_->names.begin(), g.skeleton_->names.end(), name);
        if (it == g.skeleton_->names.end()) return luaL_error(L, "no bone called '%s'", name);
        const auto i = static_cast<std::size_t>(it - g.skeleton_->names.begin());
        const Vec3 p = i < g.places_.size() ? g.places_[i] : g.at_;
        const Quat q = i < g.turns_.size() ? g.turns_[i] : Quat{0, 0, 0, 1};
        for (const float x : {p.x, p.y, p.z, q.x, q.y, q.z, q.w}) lua_pushnumber(L, x);
        return 7;
    }

    // ---- other files
    static bool plain(const std::filesystem::path& p) {   // inside its folder
        return p.is_relative() && !p.has_root_name() && std::none_of(p.begin(), p.end(), [](const auto& part) { return part == ".."; });
    }
    static int use(lua_State* L) {   // use("riding"): runs Play/riding.lua here, and gives what it returns
        auto& g = of(L);
        const std::string name = luaL_checkstring(L, 1);
        const std::filesystem::path file = name + ".lua";
        luaL_argcheck(L, plain(file), 1, "a file of the folder Play, without .lua");
        bool good = false;
        {
            std::ifstream in(g.scripts_ / file, std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            if (!in) lua_pushfstring(L, "%s.lua cannot be read", name.c_str());
            else good = luaL_loadbufferx(L, text.data(), text.size(), ("@" + name + ".lua").c_str(), "t") == LUA_OK;
        }
        if (!good) return lua_error(L);
        lua_call(L, 0, 1);
        return 1;
    }
    static int data(lua_State* L) {   // data("Riding/riding.json"): a table; nil when the file is not there. A newer one starts the scripts again
        auto& g = of(L);
        std::filesystem::path file = luaL_checkstring(L, 1);
        luaL_argcheck(L, plain(file) && file.extension() == ".json", 1, "a .json below Races/Animations");
        if (const auto other = g.instead_.find(file); other != g.instead_.end()) file = other->second;
        g.data_.insert(file);
        std::string wrong;
        {
            std::ifstream in(g.scripts_.parent_path() / file, std::ios::binary);
            if (!in) { lua_pushnil(L); return 1; }
            const auto j = nlohmann::json::parse(in, nullptr, false);
            if (j.is_discarded()) wrong = narrow(file) + " is broken";
            else push_json(L, j);
        }
        if (wrong.empty()) return 1;
        lua_pushstring(L, wrong.c_str());
        std::string().swap(wrong);
        return lua_error(L);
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
                                             {"camera", camera}, {"edge", edge}, {"feet", feet}, {"use", use}, {"data", data}, {"figure", figure}})
            lua_register(L, name, function);
        const auto table = [&](const char* name, std::initializer_list<luaL_Reg> all) {
            lua_newtable(L);
            for (const auto& r : all) { lua_pushcfunction(L, r.func); lua_setfield(L, -2, r.name); }
            lua_setglobal(L, name);
        };
        lua_pushstring(L, g.ground_.c_str());
        lua_setglobal(L, "GROUND");
        table("anim", {{"play", play}, {"match", match}, {"step", step}, {"now", now}, {"stop", stop}, {"has", has}, {"clips", clips}, {"info", info}, {"passed", passed}, {"weapon", weapon}});
        table("body", {{"place", place}, {"put_down", put_down}, {"bone", bone}, {"ride", ride}});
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
    static std::vector<double> kept(lua_State* L) {   // the numbers that the script wants back in start(), after the place: the camera
        std::vector<double> out;
        if (!L) return out;
        const int before = lua_gettop(L);
        if (global(L, "kept")) {
            lua_sethook(L, too_long, LUA_MASKCOUNT, kLongest);
            if (lua_pcall(L, 0, LUA_MULTRET, 0) == LUA_OK)
                for (int i = before + 1; i <= std::min(lua_gettop(L), before + 16); ++i) out.push_back(lua_tonumber(L, i));
        }
        lua_settop(L, before);
        return out;
    }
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
    std::error_code none;
    std::set<std::filesystem::path> all{scripts_ / (ground_ + ".lua"), scripts_ / "player.lua"};
    for (std::filesystem::directory_iterator it(scripts_, none), end; !none && it != end; it.increment(none)) if (it->path().extension() == ".lua") all.insert(it->path());
    for (const auto& file : data_) all.insert(scripts_.parent_path() / file);
    for (const auto& file : all) {
        std::error_code missing;
        out.emplace_back(file, std::filesystem::last_write_time(file, missing));
    }
    return out;
}

std::vector<std::string> Game::grounds() const {
    std::vector<std::string> out;
    std::error_code none;
    for (std::filesystem::directory_iterator it(scripts_, none), end; !none && it != end; it.increment(none))
        if (const auto name = narrow(it->path()); name.starts_with("world") && name.ends_with(".lua")) out.push_back(name.substr(0, name.size() - 4));
    std::sort(out.begin(), out.end());
    return out;
}

void Game::set_ground(const std::string& name) {
    if (name == ground_) return;
    const Left here{at_, look_, Bridge::kept(lua_)};
    const auto before = std::exchange(ground_, name);
    const bool feet = std::exchange(feet_on_, true);
    const auto it = left_.find(name);
    const Left there = it == left_.end() ? Left{} : it->second;
    at_ = there.at;
    look_ = there.look;
    if (!load(true, there.more)) {
        ground_ = before;     // the last good one is at work again; the line says what was wrong
        at_ = here.at;
        look_ = here.look;
        feet_on_ = feet;
        read_ = stamps();
        return;
    }
    left_[before] = here;
    if (it == left_.end() || !world_.move(there.at, {}, .25f, 1.8f, .35f).blocked) return;
    for (const auto& figure : asked_) if (const auto f = figures_.find(figure); f != figures_.end()) f->second.leave();
    restart();                // something was built there meanwhile
}

int Game::part(const std::string& name) const {
    const auto it = std::find(skeleton_->names.begin(), skeleton_->names.end(), name == "upper" ? "spine_01" : name);
    return it == skeleton_->names.end() ? -1 : static_cast<int>(it - skeleton_->names.begin());
}

Animator* Game::animator_of(const std::string& name) {
    if (name.empty()) return animator_.get();
    const int bone = part(name);
    for (auto& l : layers_) if (l.bone == bone) return &l.animator;
    return nullptr;
}

void Game::adopt(const Skeleton& skeleton, const Moves& moves) {
    const auto lead_on = [&](Animator& a) {   // false: that clip is gone
        const int first = a.span_first(), frames = a.span_frames();
        const float at = a.at();
        const ClipInfo* clip = nullptr;
        const Span* span = nullptr;
        for (const auto& c : moves_->clips) if (c.first == first && c.frames == frames) clip = moves.clip(c.id);
        if (!clip) {   // a stretch of a take, found by anim.match: the same place in the same take
            int nth = 0;
            for (const auto& s : moves_->spans) {
                if (s.first == first && s.frames == frames) {
                    for (const auto& n : moves.spans) if (n.group == s.group && n.take == s.take && nth-- == 0) span = &n;
                    break;
                }
            }
            if (!span) for (const auto& s : moves_->spans) if (s.first == first && s.frames == frames) for (const auto& n : moves.spans) if (!span && n.group == s.group && n.take == s.take && at < n.frames) span = &n;
        }
        const bool loops = a.loops();
        a.turn_to(moves);
        if (clip) a.play(clip->first, clip->frames, clip->loop, at, .1f);
        else if (span) a.play(span->first, span->frames, loops, at, .1f);
        return clip || span;
    };
    const bool played = animator_->playing();
    if (!lead_on(*animator_) && played) {
        const auto* idle = moves.clip("idle");
        if (!idle) idle = &moves.clips.front();
        animator_->play(idle->first, idle->frames, idle->loop, 0, .2f);
    }
    std::erase_if(layers_, [&](Layer& l) { return !lead_on(l.animator); });
    for (auto& l : layers_) l.bone = [&] { const auto it = std::find(skeleton.names.begin(), skeleton.names.end(), skeleton_->names[l.bone]); return static_cast<int>(it - skeleton.names.begin()); }();
    std::erase_if(layers_, [&](const Layer& l) { return l.bone >= static_cast<int>(skeleton.names.size()); });
    skeleton_ = &skeleton;
    moves_ = &moves;
    if (stopped_ || !error_.empty()) load(false);   // it may have waited for these
    else place_body(0);
}

bool Game::refresh() { return stamps() != read_ && load(false); }

void Game::restart() {
    at_ = {};
    look_ = 0;
    load(true);
}

bool Game::load(bool first, std::vector<double> more) {
    if (!first) more = Bridge::kept(lua_);
    const auto old_asked = std::exchange(asked_, {});
    data_.clear();
    const auto old_tunables = std::move(tunables_);
    const auto old_world = std::move(world_);
    const auto old_help = help_;
    lua_State* const old = lua_;
    tunables_.clear();
    world_ = {};
    std::string error;
    lua_ = Bridge::state(*this);
    const auto first_stamps = stamps();
    const auto run = [&] {
        for (const auto& file : {scripts_ / (ground_ + ".lua"), scripts_ / "player.lua"}) {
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
        for (const double x : more) lua_pushnumber(lua_, x);
        return Bridge::call(lua_, 4 + static_cast<int>(more.size()), error);
    };
    const bool good = run();
    read_ = stamps();
    for (auto& [file, time] : read_)   // saved while it was read: once more
        for (const auto& [was, then] : first_stamps) if (was == file) time = then;
    error_ = error;
    if (!good && old) {   // the last good one goes on
        lua_close(lua_);
        lua_ = old;
        tunables_ = old_tunables;
        world_ = old_world;
        help_ = old_help;
        asked_ = old_asked;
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

void Game::read_instead(const std::filesystem::path& asked, const std::filesystem::path& file) {
    const auto it = instead_.find(asked);
    if (it == instead_.end() ? file.empty() : it->second == file) return;
    if (file.empty()) instead_.erase(it); else instead_[asked] = file;
    load(false);
}

void Game::set_figure(std::shared_ptr<const FigureModel> model) {
    if (const auto it = figures_.find(model->name); it != figures_.end()) { it->second.turn_to(std::move(model)); return; }
    const std::string name = model->name;
    figures_.emplace(name, Figure(std::move(model)));
    load(false);   // the scripts asked for it, and went on without
}

void Game::hold_reins(const Figure* ridden, float dt) {
    for (auto& [name, figure] : figures_) {
        if (!figure.model().rein) continue;
        const auto rider = &figure == ridden ? Rein::hands_of(*skeleton_, places_) : Rein::Hands{};
        reins_[name].step(figure, rider, dt);
        hangs_[name].step(figure, reins_[name], rider, dt);
    }
}

void Game::place_body(float dt) {
    if (moved_far_ || !feet_on_) { feet_.forget(); if (moved_far_) carry_.forget(); moved_far_ = false; }
    if (!animator_->playing()) animator_->play(0, 2, true, 0, .1f);
    BodyPose pose = animator_->pose();
    const auto clip_of = [&](const Animator& a) -> const ClipInfo* {
        const auto it = std::ranges::find_if(moves_->clips, [now = a.frame()](const ClipInfo& c) { return now >= c.first && now < c.first + c.frames; });
        return it == moves_->clips.end() ? nullptr : &*it;
    };
    const auto speaks_of = [](const ClipInfo* c, int piece) { return c && std::ranges::find(c->arms, piece, &HandOver::piece) != c->arms.end(); };
    const auto hand_over = [&](const ClipInfo* clip, const Animator& a, float weight) {
        for (int k = 0; k < 2; ++k) {
            if (!speaks_of(clip, k)) continue;
            carries_[k] = carried(clip, k, a.at() / kMotionRate, lies_[k]);
            carries_[k].weight = weight;
            if (carries_[k].place != HandOver::To::Free) lies_[k] = carries_[k].place;
        }
    };
    const auto* playing = clip_of(*animator_);
    const bool own = ride_.figure || (playing && !playing->weapons.empty());
    carries_ = {Carried{lies_[0]}, Carried{lies_[1]}};
    hand_over(playing, *animator_, 1);
    std::array<float, 2> much{};
    for (int k = 0; k < 2; ++k) {
        const bool other = !ride_.figure && playing && !playing->arms.empty() && !speaks_of(playing, k);   // he draws the one and goes on carrying the other
        holds_[k] = std::clamp(holds_[k] + ((own && !other) || lies_[k] != HandOver::To::Hand ? -dt : dt) / .2f, 0.f, 1.f);
        much[k] = holds_[k] * holds_[k] * (3 - 2 * holds_[k]);
    }
    carry_.step(*skeleton_, pose, at_, looking(look_), held_, dt);
    carry_.lay(*skeleton_, *moves_, held_, much, pose);
    for (auto& l : layers_) {
        l.animator.step(dt, l.rate);
        if (!l.animator.loops() && l.animator.left() <= l.fade) l.goal = 0;
        l.weight = std::clamp(l.weight + (l.goal > l.weight ? dt : -dt) / l.fade, std::min(l.weight, l.goal), std::max(l.weight, l.goal));
        const float eased = l.weight * l.weight * (3 - 2 * l.weight);
        lay_over(*skeleton_, l.bone, l.animator.pose(), eased, pose);
        if (const auto* clip = clip_of(l.animator)) {   // what plays on a part of the body speaks last
            hand_over(clip, l.animator, eased);
            lay_other(*skeleton_, *moves_, held_, *clip, lies_, eased, carry_, pose);
        }
    }
    std::erase_if(layers_, [](const Layer& l) { return l.goal == 0 && l.weight == 0; });
    stand_body(*skeleton_, at_, looking(look_), pose, places_, turns_);
    saddled_ = ride_.figure;
    if (ride_.figure) {   // from the saddle that the clip was made on to the saddle as it is
        Vec3 is, was;
        Quat turned, had;
        ride_.figure->bone(ride_.node, is, turned);
        saddle_ = is;
        ride_.figure->bone_of(ride_.clip, ride_.at, ride_.node, was, had);
        // The pose goes over from clip to clip bit by bit; the saddle that belongs to it has to do the same, or the sway of the horse shows as a jump of the rider.
        const auto speed_at = [&](float at, Vec3& p, Quat& q, Vec3& speed, Vec3& spin) {
            Vec3 b;
            Quat r;
            const float from = std::max(at - 1 / kMotionRate, 0.f);
            ride_.figure->bone_of(ride_.clip, at, ride_.node, p, q);
            ride_.figure->bone_of(ride_.clip, from, ride_.node, b, r);
            speed = (p - b) * kMotionRate;
            spin = as_vector(q * back(r)) * kMotionRate;
        };
        if (seat_.clip < 0) seat_.off = seat_.off_speed = seat_.turn = seat_.turn_speed = {};
        else if (seat_.clip != ride_.clip || std::abs(ride_.at - seat_.at - dt) > .04f) {
            Vec3 p, speed, spin;
            Quat q;
            speed_at(std::max(ride_.at - dt, 0.f), p, q, speed, spin);
            seat_.off = seat_.off + seat_.was - p;
            seat_.off_speed = seat_.off_speed + seat_.speed - speed;
            seat_.turn = as_vector(from_vector(seat_.turn) * seat_.had * back(q));
            seat_.turn_speed = seat_.turn_speed + seat_.spin - spin;
        }
        fade(seat_.off, seat_.off_speed, animator_->blend(), dt);
        fade(seat_.turn, seat_.turn_speed, animator_->blend(), dt);
        seat_.clip = ride_.clip;
        seat_.at = ride_.at;
        speed_at(ride_.at, seat_.was, seat_.had, seat_.speed, seat_.spin);
        was = was + seat_.off;
        had = from_vector(seat_.turn) * had;
        was = at_ + looking(look_) * was;
        const Quat all = near_side(unit(turned * back(looking(look_) * had)));
        const Quat turn = mix(Quat{0, 0, 0, 1}, all, ride_.hold);
        const Vec3 to = mix(was, is, ride_.hold);
        for (auto& p : places_) p = to + turn * (p - was);
        for (auto& q : turns_) q = turn * q;
        hold_reins(std::exchange(ride_.figure, nullptr), dt);
    } else {
        seat_.clip = -1;
        hold_reins(nullptr, dt);
    }
    const auto ground = [&](float x, float z, float from) { Feet::Ground g; g.height = world_.ground(x, z, from, &g.normal); return g; };
    const bool carries[] = {animator_->carries(0), animator_->carries(1)};
    if (feet_on_) feet_.set(*skeleton_, ground, at_.y, carries, dt, places_, turns_);
    if (!layers_.empty() || ride_.figure || saddled_) much = {};
    carry_.clear(*skeleton_, held_, much, ground, at_.y, dt, places_, turns_);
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
