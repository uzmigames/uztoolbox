// The room of the player animations, in the tab Players: the clips by category in a fixed scene, and a game to try the controller in.
#pragma once
#include "arena.hpp"
#include "background.hpp"
#include "play.hpp"

#include <imgui.h>

#include <memory>
#include <optional>
#include <set>

namespace catalog {

class MovesRoom {
public:
    MovesRoom(Renderer& renderer, std::filesystem::path folder, HWND window);   // Races/Animations; window null: windowless
    ~MovesRoom();
    void load(Worker& worker);                 // the files, once; until then a line says so
    bool ready() const { return library_ != nullptr; }
    const std::string& status() const { return status_; }

    void advance(float seconds);               // before the interface is made
    bool running() const;                      // something moves: draw again
    void leave();                              // another tab: the mouse is free again
    void set_scale(float scale) { scale_ = scale; }
    void start_with(const std::string& id);    // a clip, or "game"; it may still have to be read: then it plays as soon as it is there
    void list(float width);                    // inside the left column
    void middle(ImVec2 at, ImVec2 size, float bar);
    void data(ImVec2 at, ImVec2 size);
    std::size_t clips() const { return library_ ? library_->moves.clips.size() : 0; }

    // ---- for the checks without a window
    void show_clip(const std::string& id, float seconds, bool on_its_way);
    void show_game();
    void set_value(const std::string& name, double value);   // one of the game; of a choice: its number
    void turn_eye(float yaw, float pitch, float away) { yaw_ = yaw; pitch_ = pitch; away_ = away; }
    void draw_clip(int width, int height) { yaw_ += .01f; clip_scene(width, height); }   // the clip alone, without the controls, from a little further round every time
    void show_bones(bool on) { bones_ = on; }
    // Plays the game by itself: "w 1.5, w+d 1, - 1" are keys and seconds; `mouse x`: the look turns so many degrees a second.
    // Gives `count` pictures side by side and what was measured.
    Picture film(const std::string& keys, int count, int width, int height, std::string& report);

private:
    struct Loaded;
    enum class Mode { Clip, Game };
    void choose(const ClipInfo& clip);
    void clip_scene(int width, int height);
    void game_scene(int width, int height);
    void toolbar(ImVec2 at, float width, float height);
    void bottom(ImVec2 at, float width, float height);
    void clip_data();
    void game_data();
    void overlay(const Eye& eye, ImVec2 lo, ImVec2 hi);
    void track(const ClipInfo& clip, ImVec2 size);
    void line(const char* name, const std::string& value);
    Input keys_now();
    void hold_mouse(bool on);
    float px(float x) const { return x * scale_; }

    Renderer* renderer_;
    std::filesystem::path folder_;
    HWND window_;
    float scale_ = 1;
    std::string status_, wanted_;              // wanted: the clip to play once everything is read
    bool asked_ = false;
    std::unique_ptr<Library3> library_;
    std::unique_ptr<Arena> arena_;
    std::unique_ptr<Game> game_;
    Mode mode_ = Mode::Clip;
    int world_shown_ = -1;                     // of which scene the arena holds the blocks: 0 the stage, else a version of the game's
    Blockout stage_;

    int clip_ = 0;
    float at_ = 0, speed_ = 1, rest_ = 0;      // in frames; a clip that is over waits a moment
    bool playing_ = true, on_its_way_ = false, follow_ = true;
    float yaw_ = .7f, pitch_ = .12f, away_ = 4.2f;
    bool bones_ = false, feet_ = true, way_ = true, reveal_ = true;
    std::set<std::string> closed_;
    Eye eye_;
    Joints places_;
    Turned turns_;
    std::vector<Matrix34> skin_;
    Vec3 root_;
    gpu::View* picture_ = nullptr;

    bool held_ = false;                        // the mouse turns the camera of the game
    POINT back_to_{};
    float wheel_ = 0;
    ULONGLONG looked_ = 0, pad_asked_ = 0;     // for a newer script; for a pad that was not there
};

}  // namespace catalog
