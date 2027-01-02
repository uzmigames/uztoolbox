// The game of the tab Players: a body led by a script. Races/Animations/Play/player.lua decides everything that can be a matter of taste (keys, speeds,
// camera, when to look for another pose); here is what it calls. A script that is saved takes over at once; one that cannot be read leaves the last good one at work.
#pragma once
#include "arms.hpp"
#include "blockout.hpp"
#include "handover.hpp"
#include "hang.hpp"
#include "carry.hpp"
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
    void adopt(const Skeleton& skeleton, const Moves& moves);   // other animations while it plays: what is shown leads on in the clip of the same name. The old ones have to be there until this returns
    std::vector<std::string> grounds() const;  // the names of Play/world*.lua
    const std::string& ground() const { return ground_; }
    void set_ground(const std::string& name);  // goes on there as it was left; the first time from its start
    void restart();
    const std::set<std::string>& asked() const { return asked_; }   // the figures that a script wants: Play/<name>.glb
    void read_instead(const std::filesystem::path& asked, const std::filesystem::path& file);   // of data(); empty: as asked. Another one starts the scripts again
    void set_figure(std::shared_ptr<const FigureModel> model);      // here it is, or a new version of it
    std::map<std::string, Figure>& figures() { return figures_; }
    const Rein& rein(const std::string& figure) { return reins_[figure]; }
    const Joints& places() const { return places_; }
    void tick(const Input& input, float seconds);      // one picture further; a long one in parts

    void set_held(Held held) {
        if (held.weapon != held_.weapon) lies_[0] = {};
        if (held.offhand != held_.offhand) lies_[1] = {};
        held_ = std::move(held);
    }
    const std::array<Carried, 2>& carries() const { return carries_; }   // the weapon and the off hand   // the arms carry it while the body moves; the script asks with anim.weapon()

    const std::string& error() const { return error_; }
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
    const Vec3* saddle() const { return saddled_ ? &saddle_ : nullptr; }   // of the animal that he rides, gets on or off; else none
    float look() const { return look_; }
    double lua_ms() const { return lua_ms_; }

private:
    friend struct Bridge;                      // what Lua sees (play.cpp)
    bool load(bool first, std::vector<double> more = {});   // more: what kept() of the script said, it follows the place into start()
    void place_body(float dt);
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> stamps() const;   // of every script, and of what they read
    struct Layer { int bone = 0; Animator animator; std::string clip; float weight = 0, goal = 1, fade = .1f, rate = 1; };   // a clip on one part of the body, over the other
    Animator* animator_of(const std::string& part);     // "": the whole body; null: nothing plays there
    int part(const std::string& name) const;   // its first bone

    const Skeleton* skeleton_;
    const Moves* moves_;
    std::filesystem::path scripts_, tuning_;
    std::string ground_ = "world";
    std::map<std::filesystem::path, std::filesystem::path> instead_;   // of a file that they ask for: this one
    std::set<std::filesystem::path> data_;     // what the scripts read besides
    lua_State* lua_ = nullptr;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> read_;
    std::string error_, help_;
    std::map<std::string, double> kept_;
    std::vector<Tunable> tunables_;
    std::unique_ptr<Animator> animator_;
    float rate_ = 1;                           // of the clip that anim.play began
    std::vector<Layer> layers_;
    Held held_;
    std::array<HandOver::To, 2> lies_{};     // where the last clip that spoke of it left each piece
    std::array<Carried, 2> carries_;
    std::array<float, 2> holds_{1, 1};                          // 0: a clip of its own plays on the whole body, or he rides
    Carry carry_;                              // the arms with what they hold, along with the legs
    Feet feet_;
    bool feet_on_ = true;                      // false: the body is as the clip says, whatever lies under it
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
    std::set<std::string> asked_;
    std::map<std::string, Figure> figures_;
    struct Left { Vec3 at; float look = 0; std::vector<double> more; };
    std::map<std::string, Left> left_;         // by ground: where the player stood when it was left. A figure stays where it is
    struct Ride { Figure* figure = nullptr; int clip = 0, node = 0; float at = 0, hold = 1; } ride_;   // said anew in every picture
    Vec3 saddle_;
    bool saddled_ = false;
    std::map<std::string, Rein> reins_;        // of each figure
    std::map<std::string, Hang> hangs_;        // what hangs on each
    void hold_reins(const Figure* ridden, float dt);
    struct Seat { int clip = -1; float at = 0; Vec3 was, speed, off, off_speed; Quat had; Vec3 turn, turn_speed, spin; } seat_;   // the saddle of the clip, and what is left of the one before
    bool stopped_ = false;                     // by a mistake while it ran, until it is saved again
    double lua_ms_ = 0;
};

}  // namespace catalog
