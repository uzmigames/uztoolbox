// The room of the player animations, in the tab Players: the clips by category in a fixed scene, and a game to try the controller in.
#pragma once
#include "arena.hpp"
#include "arms.hpp"
#include "background.hpp"
#include "cloth_motion.hpp"
#include "mounts.hpp"
#include "wardrobe.hpp"
#include "pieces.hpp"
#include "play.hpp"

#include <imgui.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <set>

namespace catalog {

class MovesRoom {
public:
    enum class Mode { Clip, Game };
    struct Look {                              // what is played and seen, for a room that is made again
        std::string clip, legs;
        Mode mode = Mode::Clip;
        Hands hands;
        float at = 0, speed = 1, yaw = 0, pitch = 0, away = 0;
        bool playing = true, follow = true, bones = false, feet = true, way = true;
        std::set<std::string> closed;
    };
    MovesRoom(Renderer& renderer, std::filesystem::path folder, HWND window);   // Races/Animations; window null: windowless
    ~MovesRoom();
    void load(Worker& worker);                 // the files, once; until then a line says so
    bool watch();                              // takes over files that changed since, read beside the running picture; true: there is something new to draw
    ULONGLONG next_look() const { return next_look_; }
    const std::string& refused() const { return refused_; }   // why the newest files are not in use
    static inline std::filesystem::path instead;   // for the checks: this folder in place of Races/Animations
    bool ready() const { return library_ != nullptr; }
    const std::string& status() const { return status_; }

    void advance(float seconds);               // before the interface is made
    bool running() const;                      // something moves: draw again
    void leave();                              // another tab: the mouse is free again
    void set_scale(float scale) { scale_ = scale; }
    void start_with(const std::string& id);    // a clip, or "game"; it may still have to be read: then it plays as soon as it is there
    void list(float width);                    // inside the left column
    void middle(ImVec2 at, ImVec2 size, float bar);
    void data(ImVec2 at, ImVec2 size, const std::function<void()>& hues = {});   // hues: draws the colours of the mount
    // ---- the mount of the riding ground, its colour and what it wears
    std::vector<TileRow> hand_rows() const;    // the body and what it holds
    std::vector<TileRow> rows() const;         // what can be chosen now: nothing outside of the riding ground and while one rides
    void pick(const std::string& row, const std::string& label);
    const Ride& ride() const { return ride_; }
    void ride_with(Ride next);                 // also before anything is read
    std::function<void()> dressed;             // another mount, coat or saddle is on the card
    const std::vector<FigureMesh::Part>* mount_parts() const;   // null: none is there
    std::pair<std::string, std::string> mount_name() const;     // and its coat; empty: the one that it was made with
    std::map<std::string, std::string> mount_worn() const { return worn(); }
    void dye(const std::vector<Dyeing>& parts);
    bool changing() const { return laying_ || reading_; }
    // ---- the body, and what lies in its hands
    static inline bool everything = false;     // the list shows every clip, not only those that go with what lies in the hands
    static inline Hands chosen;                // before there is a room, and for the next one
    const Hands& hands() const { return hands_; }
    void arm_with(Hands next, bool at_once = false);   // at once: read here, for the checks without a window; throws when it is not there
    std::string cloth_motion(const std::string& lines);   // the painted map of the cloth that is worn: commands of ClothMotion, with ; between them; answers the last; throws std::runtime_error
    const Arm* arm(bool offhand) const;        // null: the hand is empty, or the other one needs both
    std::filesystem::path root;                // of the project: the effects of the weapons lie there
    bool effects_on = true;                    // what belongs to a weapon plays on it
    std::filesystem::path tile_folder;         // where the small pictures of the weapons are kept; empty: they have none
    std::function<void(ImVec2 at, ImVec2 size)> tiles;   // draws the rows over the picture
    std::function<void()> hand_tiles;          // draws the hand rows in the panel
    std::size_t clips() const { return library_ ? library_->moves.clips.size() : 0; }

    // ---- for the checks without a window
    void show_clip(const std::string& id, float seconds, bool on_its_way);
    void set_legs(const std::string& id);      // the legs go by this clip while the trunk plays what is clicked; "": the whole clip
    std::vector<std::string> list_now() const; // the ids in the list, in its order
    const ClipInfo& shown_clip() const { return library_->moves.clips[clip_]; }
    void show_game();
    Look look() const;
    void put_on(Look look);                    // as soon as everything is read
    gpu::Texture* drawn() const { return arena_ ? arena_->drawn() : nullptr; }
    float seconds() const;                     // how long the clip is
    Picture still(float at, int width, int height);   // the clip at this frame, as it is seen; nothing else changes
    void set_ground(const std::string& name);
    void set_value(const std::string& name, double value);   // one of the game; of a choice: its number
    void turn_eye(float yaw, float pitch, float away) { yaw_ = yaw; pitch_ = pitch; away_ = away; }
    void draw_clip(int width, int height) { yaw_ += .01f; mode_ == Mode::Game ? game_scene(width, height) : clip_scene(width, height); }   // the clip or the game alone, without the controls, from a little further round every time
    void show_bones(bool on) { bones_ = on; }
    const Game& game() const { return *game_; }
    // Plays the game by itself: "w 1.5, w+d 1, - 1" are keys and seconds; `mouse x`: the look turns so many degrees a second.
    // Gives `count` pictures side by side and what was measured.
    struct FilmWish { std::optional<std::array<float, 3>> eye; float after = 0; std::filesystem::path trace; };   // eye: yaw, pitch, metres, beside him in place of the game's own; after: the pictures begin there, in seconds; trace: every tick in numbers
    Picture film(const std::string& keys, int count, int width, int height, std::string& report, const FilmWish& wish);

private:
    struct Loaded;
    struct Stamp { std::filesystem::path file; std::filesystem::file_time_type time; std::uintmax_t size = 0; bool operator==(const Stamp&) const = default; };
    static std::vector<Stamp> stamps_of(std::vector<std::filesystem::path> files);
    std::vector<Stamp> stamps(const std::string& body) const;   // of the clips, the body and its maps
    void read();                               // all of it, on the thread of the files
    static void load_all(const std::filesystem::path& folder, Loaded& got);
    void take_over(Loaded& got);
    std::string body_file(const std::string& body) const;   // in Pack/; the man's when there is no other
    struct Armory;
    void watch_arms();
    struct Wardrobe { std::vector<OutfitRow> rows; std::string id, wrong; std::shared_ptr<ArmourSet> outfit; };                           // the list of the sets, and the chosen one when it was read
    Wardrobe read_wardrobe(const std::string& id) const;
    void take_wardrobe(Wardrobe& got);
    void watch_outfits();
    bool armoured();                            // the chosen set is on the body, and the skin under it away
    void wear(const Vec3& wind);               // the set over places_ and turns_
    void run_up();                             // a clip that is shown from the middle: what hangs has come there with it
    Vec3 wind_of_clip() const;                 // on the spot the air comes to him
    static Armory read_armory(const std::filesystem::path& folder, const std::filesystem::path& tiles);
    void take_armory(Armory& got);
    void hold_arms(std::vector<Arena::Shown>& shown);   // the fingers over places_ and turns_, and the pieces
    bool watch_figures();                      // true: one of them is being read
    void read_figure(const std::string& name);
    void take_figure(FigureFile& got);
    struct Coat;
    bool watch_mounts();                       // true: the table is another one
    const Mount* mount() const;                // the chosen one, or the first; null: there is no table
    const Mount::Coat* coat() const;
    std::string file_of(const std::string& figure) const;   // Play/<this>.glb
    std::map<std::string, std::string> worn() const;
    void dress();
    void know_mount();                         // the tiles and the pairs of the rider follow the choice
    void change_mount();
    static Coat maps_of(const std::filesystem::path& folder, const Mount::Coat* coat);
    void lay_coat(bool at_once = false);
    void choose(const ClipInfo& clip);
    bool listed(const ClipInfo& clip) const;
    const ClipInfo* legs() const;              // the clip of the legs while they go apart
    Held held() const;
    Carried carries(int piece) const;      // in the clip that is shown, or in the game
    BodyPose pose_now();
    void fade_from(bool whole);                // what is shown now leads over into what comes
    void to_the_hold();                        // when what plays does not go with what lies in the hands
    void clip_scene(int width, int height);
    void game_scene(int width, int height, const std::array<float, 3>* eye = nullptr);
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
    Worker* worker_ = nullptr;
    struct Watched { std::vector<Stamp> seen, tried; };
    std::map<std::string, Watched> figures_;   // of the figures that the scripts asked for
    bool reading_ = false;
    int tries_ = 0;                            // of the same files that were refused
    ULONGLONG next_look_ = 0;
    std::vector<Stamp> read_, seen_, not_taken_;   // in use; at the last look; refused
    std::vector<std::string> maps_;            // the files of the body's maps
    std::string refused_;
    std::string game_ground_ = "world";        // where "game" leads back to from the riding
    std::vector<Mount> mounts_;
    std::vector<Stamp> mounts_seen_, mounts_read_;
    bool mounts_known_ = false, laying_ = false;
    std::string mounts_wrong_;                 // why the newest table or the coat is not in use
    Ride ride_;
    Hands hands_ = chosen;
    std::string body_shown_ = "Male";          // of the library that is there
    std::vector<Arm> arms_;                    // those that can be shown
    std::vector<Option> body_tiles_, weapon_tiles_, offhand_tiles_;
    std::vector<Stamp> arms_seen_, arms_read_;
    bool arms_known_ = false, arming_ = false;
    int arms_tries_ = 0;                       // of files that were refused
    std::vector<OutfitRow> outfits_;
    std::vector<Option> outfit_tiles_;         // those for this body
    std::shared_ptr<ArmourSet> outfit_;           // on the card
    std::string outfit_id_;                    // which one it is
    std::unique_ptr<Dressed> dressed_;
    ClothMotion cloth_motion_;                  // how its cloth moves, painted
    std::vector<std::uint32_t> body_triangles_;
    bool cut_ = false, dressing_ = false, outfits_known_ = false;
    std::vector<Stamp> outfits_seen_, outfits_read_;
    std::string outfits_wrong_, outfit_asked_;
    float since_ = 0, dressed_at_ = -1;        // seconds since the set was moved, and where the clip was
    int dressed_clip_ = -1;
    std::string arms_wrong_;                   // why the newest table or a piece is not in use
    std::array<std::vector<Matrix34>, 2> held_at_;
    struct InHand { Playing of; std::shared_ptr<LiveEffect> live; bool seen = false; };   // live: null while it is read, or when it cannot be
    std::array<InHand, 2> plays_;              // of the hand that carries, and of the other
    std::string plays_wrong_;
    void play_effects(float seconds, bool at_once = false);   // those of what is in the hands now, this much later
    std::vector<LiveEffect*> effects_seen() const;
    std::vector<Option> mount_tiles_, coat_tiles_, only_;   // only: the saddle of a full skin
    std::vector<WornOne> gear_;                // of the figure that is there
    std::shared_ptr<const FigureModel> mounted_;   // the mount that is there: which of its pieces lock others
    std::shared_ptr<std::atomic<unsigned>> coats_ = std::make_shared<std::atomic<unsigned>>(0);   // counts the changes: an older one stops
    std::set<std::string> fresh_;              // the clips that came with the last change
    std::unique_ptr<Library3> library_;
    std::unique_ptr<Arena> arena_;
    std::unique_ptr<Game> game_;
    Mode mode_ = Mode::Clip;
    int world_shown_ = -1;                     // of which scene the arena holds the blocks: 0 the stage, else a version of the game's
    Blockout stage_;

    int clip_ = 0;
    std::vector<Option> legs_tiles_;
    std::vector<std::string> legs_ids_;        // of the tiles
    std::string legs_;
    std::optional<Look> look_;                 // still to be put on
    float legs_at_ = 0, fade_ = 0;
    BodyPose shown_, before_;
    bool has_shown_ = false, fade_all_ = false, let_go_ = false;   // let go: the click that caught the mouse is over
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
#ifdef _WIN32
    POINT back_to_{};
#endif
    float wheel_ = 0;
    ULONGLONG looked_ = 0, pad_asked_ = 0;     // for a newer script; for a pad that was not there
};

}  // namespace catalog
