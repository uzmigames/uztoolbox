// The game of the tab Players: a body led by a script. Races/Animations/Play/player.lua decides everything that can be a matter of taste (keys, speeds,
// camera, when to look for another pose); here is what it calls. A script that is saved takes over at once; one that cannot be read leaves the last good one at work.
#pragma once
#include "blockout.hpp"
#include "motion.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>

struct lua_State;

namespace catalog {

struct Eye { Vec3 at{0, 1.6f, -4}, to{0, 1, 0}; float fov = 50; };   // fov: degrees from top to bottom

struct Input {   // since the last tick
    std::set<std::string> down;                // "w", "shift", "space", "left", "pad a" ...
    float turn_x = 0, turn_y = 0, wheel = 0;   // of the mouse, in points
    float stick[4]{};                          // left x, y, right x, y, -1 to 1
    float triggers[2]{};
};

struct Tunable {
    enum class Kind { Number, Switch, Choice };
    std::string name, title, group;
    Kind kind = Kind::Number;
    double value = 0, usual = 0, least = 0, most = 1;   // usual: what the script says
    std::vector<std::string> choices;
};

struct Drawn { enum class Kind { Line, Dot, Arrow }; Kind kind; Vec3 a, b; Vec3 colour; float size; };   // over the picture, for the eyes of who makes the controller

class Game {
public:
    Game(const Skeleton& skeleton, const Moves& moves, std::filesystem::path scripts, std::filesystem::path tuning);
    ~Game();
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    bool refresh();                            // reads scripts that were saved since; true: something new runs
    void restart();
    void tick(const Input& input, float seconds);      // one picture further; a long one in parts

    const std::string& error() const { return error_; }
    const Joints& places() const { return places_; }
    const Turned& turns() const { return turns_; }
    const Eye& eye() const { return eye_; }
    const Blockout& world() const { return world_; }
    int world_version() const { return world_version_; }
    std::vector<Tunable>& tunables() { return tunables_; }
    void keep();                               // the values that differ from the script go to tuning.json, which is read with it
    bool changed() const;                      // from what is kept
    void back_to_usual();
    const std::vector<Drawn>& drawn() const { return drawn_; }
    const std::vector<std::pair<std::string, std::string>>& facts() const { return facts_; }   // what the script tells
    const std::string& help() const { return help_; }
    const Animator& animator() const { return *animator_; }
    const Feet& feet() const { return feet_; }
    const Vec3& at() const { return at_; }
    float look() const { return look_; }
    double lua_ms() const { return lua_ms_; }

private:
    friend struct Bridge;                      // what Lua sees (play.cpp)
    bool load(bool first);
    void place_body(float dt);
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> stamps() const;

    const Skeleton* skeleton_;
    const Moves* moves_;
    std::filesystem::path scripts_, tuning_;
    lua_State* lua_ = nullptr;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> read_;
    std::string error_, help_;
    std::map<std::string, double> kept_;
    std::vector<Tunable> tunables_;
    std::unique_ptr<Animator> animator_;
    Feet feet_;
    Blockout world_;
    int world_version_ = 0;
    Vec3 at_;
    float look_ = 0;
    bool moved_far_ = true;                    // set down somewhere else: nothing is carried over
    Eye eye_;
    Joints places_;
    Turned turns_;
    std::vector<Drawn> drawn_;
    std::vector<std::pair<std::string, std::string>> facts_;
    const Input* input_ = nullptr;
    std::set<std::string> down_before_;
    bool stopped_ = false;                     // by a mistake while it ran, until it is saved again
    double lua_ms_ = 0;
};

}  // namespace catalog
