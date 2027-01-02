// The catalogue program: what is open, what is loading, and when a frame is worth drawing.
#pragma once
#include "app_frame.hpp"
#include "background.hpp"
#include "fall.hpp"
#include "hologram.hpp"
#include "hues.hpp"
#include "making.hpp"
#include "library.hpp"
#include "outfit.hpp"
#include "tailor.hpp"
#include "moves_room.hpp"
#include "now.hpp"
#include "package_desk.hpp"
#include "person.hpp"
#include "renderer.hpp"
#include "sound.hpp"
#include "stage.hpp"
#include "tempo.hpp"

#include <imgui.h>

#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

namespace catalog {

class UiDraw;

class Recorder;
std::string film_name(const std::string& model, const std::string& clip, int hour, int minute);   // of its file, without the end

inline constexpr const char* kModes[] = {"textured", "clay", "wire", "uv", "render", "cinematic"};   // as Mode
enum class Tab { Model, Process, Screenshots, Render };
enum class Beside { Area, Work, ToSee };           // what stands in the side bar: a list, what is being made, what waits for the owner's word

inline constexpr float kFlight = .9f;   // seconds the camera is on its way to where a photograph was taken

inline constexpr int kFps = 60;   // of every preview, at most (owner 2026-12-23: 30 was tried the same day and refused)

// How long a picture stays on a screen of so many refreshes a second: a whole number of them where that comes near kFps, so that
// all pictures stay equally long; else (144 Hz: 72 or 48) kFps by the clock, each shown at the next refresh.
struct Pace {
    int screens = 1;
    double seconds = 1. / kFps;
    bool even = false;
};
Pace pace_of(int hertz);
void show_error(const char* title, const char* text);   // in a window of its own
struct Upscale { const char *name, *title; float scale; };   // of what moves: drawn this much smaller, brought to full size by FSR
inline constexpr Upscale kUpscales[] = {{"off", "FSR off", 1}, {"quality", "FSR quality", 1 / 1.5f}, {"balanced", "FSR balanced", 1 / 1.7f}, {"performance", "FSR performance", .5f}};

struct PanView { float zoom = 1; ImVec2 centre{.5f, .5f}; };   // 1 fits the picture

// Where the window stands on the desk. Kept with the closed groups, and taken again by the next start.
struct Stand {
    RECT frame{};              // with its border, in pixels of the whole desk; of a maximised window: what it goes back to
    bool maximised = false;
    bool operator==(const Stand& o) const { return EqualRect(&frame, &o.frame) && maximised == o.maximised; }
};
#ifdef _WIN32
Stand stand_of(HWND window, const WINDOWPLACEMENT* framed = nullptr);   // framed: from before it covered the whole screen
#else
Stand stand_of(HWND window, const Stand& before = {});                  // before: the last time; what is maximised, minimised or covers the whole screen does not know its frame any more
#endif
std::optional<Stand> kept_stand(const std::filesystem::path& file);     // none: nothing was kept, or that screen is gone
bool on_a_screen(const RECT& at);

class AgentPanel;
class Command;
class CommandPipe;

struct AgentStart { bool hidden = false; std::filesystem::path program, store; bool door = false; };   // of a run that nobody sees

class App {
public:
    App(std::filesystem::path root, HWND window, float scale);   // window null: windowless
    ~App();

    // ---- what is open
    void open(const std::string& wanted);        // an id of the list, or a GLB file; empty: the newest creature
    static inline AgentStart agent_start;
    AgentPanel& agent();                         // the conversation with Claude; there from the first time that it is shown
    void show_agent(bool open);
    void open_door();                            // this window does what other programs of the same user ask for; the assistant gets it with each conversation
    void agent_say(const std::string& words, double seconds);   // waits so long for the answer; 0: they are only written
    std::string agent_state() const;             // JSON
    void agent_dropped(const std::vector<std::filesystem::path>& files);
    void ask_picture(bool strip);                // of the view, for the message: the next frame gives it
    static inline std::filesystem::path index_file;    // --list: the file that is read for the list, from the project folder; empty: the one of the cache
    void read_index(bool beside = false);        // beside: on a thread of its own, and it takes its place when it is read; else it is there at once
    bool settled() const;                        // nothing loading (windowless runs wait for it)
    const std::string& status() const { return status_; }
    Renderer& renderer() { return renderer_; }
    int object() const { return view_.only; }
    View& view() { return view_; }
    bool playing = true;
    float speed = 1;
    inline static std::uint64_t light_model = 300'000'000;   // bytes on the card: a model of so much or more never lies there beside the one before it
    Sounds& sounds() { return sounds_; }
    void set_volume(float volume);               // of the sounds of the clips; kept
    const std::string& open_set() const { return source_set_; }   // of the texture in its window
    void open_texture(const std::string& kind, int channel, const std::string& set = {});   // set: empty for the first that has it
    void open_shot(const Shot& shot);            // a picture of a step in the same full-size window
    void show_side(Side side);
    // A live assembly: the camera goes to the part that is being adjusted, until the owner's hand moves it.
    inline static unsigned work_rest = 30'000;   // milliseconds without a touch before it goes on
    inline static unsigned work_turn = 12'000;   // milliseconds at one part while others are being adjusted too
    bool live_work() const;
    void follow_work(bool on);                   // kept
    bool follows_work() const { return work_.on && !work_.resume; }
    void show_tab(Tab tab);
    bool in_screenshots() const { return tab_ == Tab::Screenshots && shown_.staged; }
    bool in_set() const { return in_screenshots() && stage_ && stage_->is_open(); }   // the set of a photograph is on the card
    void go_to(int photograph);                  // the camera flies to where it was taken, on its set
    int photograph() const { return shot_; }
    int find_photograph(const std::string& name) const;   // by its title or its file; -1: none
    Stage* stage() { return stage_.get(); }
    Lens& lens() { return lens_; }
    void arrive() { if (flying_ < 1) { flying_ = 1; lens_ = to_; light_ = light_to_; } }   // without the flight
    void light_set();                            // all the light of a live set now, and not from picture to picture
    // ---- changing the set (app_edit.cpp)
    void edit_scene(bool on) { editing_ = on; if (!on && stage_) choose_piece(-1); wake(); }
    bool editing() const { return editing_; }
    void choose_piece(int piece);                // as Stage::choose
    int chosen() const { return chosen_; }
    int find_piece(const std::string& name) const;   // "table", "creature 1"; -1: none
    nlohmann::json scene_change() const;         // what differs from the file; an empty object: nothing
    void scene_changed();                        // after a change of the pieces, creatures or lamps of the set
    void keep_scene(const nlohmann::json& more = {});   // into scene.json, and the set is laid out again

    // ---- a scene that is lit like a photograph: its own tab (app_render.cpp)
    bool photographed() const { return !views_.empty() && renderer_.model(); }
    bool in_render() const { return tab_ == Tab::Render && photographed() && own_piece_ < 0; }
    const std::vector<Seen>& views() const { return views_; }   // from where it can be seen: those of the scene, then those that were kept here
    int find_view(const std::string& name) const;
    void look_from(int view);                    // the camera flies there, and the light goes over to the one of that photograph
    int looking_from() const { return seen_; }
    void stand_at(const std::array<float, 6>& from);   // as Photo::from
    Photo& light() { return light_; }
    Weather& weather() { return weather_; }
    View scene_view(float aspect) const;
    void keep_picture();                         // of what is seen, in 4K, beside the photographs
    void full_screen(bool on);
    bool in_full() const { return full_; }
    bool panel() const { return sides_.panel; }        // the right column, in every tab; in the full screen the controls over the picture
    bool list_open() const { return sides_.list; }   // the side bar
    bool below_open() const { return sides_.below; }
    const Sides& sides() const { return sides_; }
    void set_blocks(const Sides& sides, Beside side) { sides_ = sides; side_ = side; wake(); }   // for a picture: nothing is kept
    void show_sides(bool list, bool panel);      // kept with the closed groups
    void show_below(bool below);                 // the clips and their time
    void show_beside(Beside side);               // in the side bar, in place of a list; pressed again it closes the bar
    const std::vector<Cell>& foot() const { return foot_; }
    bool work_shown() const { return side_ == Beside::Work && sides_.list; }
    bool to_see_shown() const { return side_ == Beside::ToSee && sides_.list; }
    const std::vector<ToSee>& to_see() const { return to_see_; }   // what waits for the owner's word, the newest first
    struct Press { std::string key, what; ImVec2 lo, hi; };        // open, aceito, refazer, why, enviar: where it stood in the last picture
    const std::vector<Press>& to_see_presses() const { return presses_; }
    void pretend(std::vector<ToSee> items, const std::string& redo) { to_see_ = std::move(items); redo_ = redo; pretends_ = true; wake(); }   // for a picture; redo: the key of the one whose field is open

    void take_photograph();                    // from where the camera is: at once as it is seen, then the final one by the path tracer
    bool in_process() const { return !in_screenshots() && !shown_.steps.empty() && (tab_ == Tab::Process || (shown_.glb.empty() && !effect_)); }   // no 3D model yet: only the steps
    bool on_model() const {   // the step is seen on the model itself: a paint, a map, a creature that is still a sketch
        return in_process() && (in_scene() || shown_.sketch ? shown_.steps[step_].pictures.empty() : being_painted(shown_) && step_ == current_step(shown_));
    }
    // ---- an effect of the tab VFX, played (app_vfx.cpp)
    bool in_effect() const;
    LiveEffect* effect() { return effect_.get(); }
    void seek_effect(double to);                 // seconds; of the one on the model when none is open by itself, also before it is read
    // ---- and one that belongs to the open model (Listed::effects), played on it
    bool can_carry() const;                      // it has one, and this view can show it
    bool carries() const { return carried_.live && carried_.on && can_carry(); }   // it is seen
    LiveEffect* carried() { return carried_.live.get(); }
    bool effects_on() const { return carried_.on; }
    void show_effects(bool on);
    std::string carry_out(const std::string& line);   // one command of another program: JSON in, JSON out; throws
    void show_step(int step);
    const Listed& shown() const { return shown_; }
    int step() const { return step_; }
    void show_level(int level);                  // 0: the open model; 1, 2...: its levels of detail
    int level() const { return level_; }
    bool in_scene() const { return !shown_.scene.empty() && renderer_.model(); }   // many objects side by side, each an object of the model
    void show_object(int object);                // one object of the scene alone; -1: all of them
    int find_object(const std::string& name) const;   // -1: none
    void show_look(const std::string& name);     // of the piece alone: "High", "Low", "Painted", and "Render" and "Cinematic": the painted one out of doors, and under soft lamps; the one it is in goes on with the work
    const Look* look() const;                    // the one that is wanted of it; null: no piece alone, or it has none of its own
    bool on_own_file() const { return own_piece_ >= 0; }   // the piece is on the card from its own file, and nothing else of the scene
    bool bringing() const;                       // another file will take the place of what is on the card
    void show_mode(Mode mode);
    bool can_stand() const;                      // somebody of known height can be put beside what is open
    void show_person(bool on);
    bool can_render() const;                     // it has textures; of a piece alone: it is painted
    bool can_film() const { return renderer_.model() ? !in_scene() || alone_ >= 0 : effect_ != nullptr; }   // soft lamps stand round one thing, not round a place
    Mode mode() const { return (view_.mode == Mode::Render && !can_render()) || (view_.mode == Mode::Cinematic && !can_film()) ? Mode::Textured : view_.mode; }   // what is drawn: a piece that is not painted yet waits in the studio
    void switch_map(unsigned flag) { maps_off_ ^= flag; wake(); }
    unsigned maps_off() const { return maps_off_; }
    const Library& library() const { return *library_; }
    std::string open_id() const { return piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_; }
    bool texture_open() const { return window_open_; }
    // ---- a model with all its originals in one file (app_package.cpp)
    PackageDesk& packages() { return *packages_; }
    void export_package();                       // of the open creature: its window comes, and the files are looked at
    void import_package();                       // the package is chosen first
    bool package_open() const { return package_shown_; }
    const std::vector<Job>& jobs() const { return jobs_; }   // everything at work now, over all creatures and maps
    const std::deque<Change>& changes() const { return changes_; }   // the last ones, the newest first
    bool turning() const { return bringing() || (!jobs_.empty() && !jobs_.front().waiting); }   // something is at work: its sign turns
    bool signs() const { return !aside_.on && (((turning() || ordered_seen_) && !window_open_ && !(full_ && in_render())) || control_shown_ > 0 || controlled()); }   // and is seen: the interface is drawn again and again, the picture of the model is not
    void go_to_job(Job job);                     // to its piece in a scene, else to its step
    bool idle() const { return !refresh_at_ && !build_after_; }   // no helper program is due
    bool helping() const { return lister_.running() || builder_.running() || reading_ || !refreshed_; }   // a helper program works, or the first one is due
    const std::string& filter() const { return filter_; }
    void list_as(const std::string& filter, Order order) { filter_ = filter; order_ = order; wake(); }
    const std::string& slot() const { return slot_; }
    void list_slot(const std::string& slot) { slot_ = slot; wake(); }   // of the tab Items only the parts for this one of kSlots; empty: all
    void show_area(const std::string& area);     // a tab: what was last open in it, else its first entry
    const std::string& area() const { return area_; }
    MovesRoom& moves();                          // the animations of the players, read when they are first looked at
    void show_moves(bool on);                    // in the tab Players: its animations in place of its characters
    void show_try(bool on);                      // in the tab Items: the mannequin that is dressed, in place of its sets
    bool in_try() const { return try_on_ && area_ == kAreas[4]; }
    void show_adjust(const std::string& set);    // in the tab Items: the pieces of this set, to be moved by hand
    void leave_adjust();
    bool in_adjust() const { return adjust_ && area_ == kAreas[4]; }
    std::string move_piece(const std::string& piece, const tailor::Three& millimetres, const tailor::Three& degrees, double scale);   // as the hand does it, from where the machine put it; what is wrong, or nothing
    bool undo_move();
    bool fit();                                  // the machine lays the set out again, in the background; what was moved stays where it is
    bool fitting() const { return tailor_.running(); }
    const tailor::Hands& hands() const { return tailoring_.hands; }
    const std::string& tailor_note() const { return tailoring_.note; }
    const Outfit& outfit() const { return outfit_; }
    void wear_outfit(Outfit outfit);             // on the mannequin, which is shown if it is not yet
    std::string try_on(const std::string& told);   // the same in words, see change() of outfit.hpp: what is wrong with them, or nothing
    const std::vector<std::string>& try_notes() const { return try_notes_; }
    bool in_moves() const { return moves_on_ && area_ == kAreas[1]; }
    bool in_area() const { return entry_id_.empty() || open_area_ == area_; }   // false: this tab has nothing to open
    void fold(const std::string& group, bool closed);   // "<tab>/<group>": its title alone, or with its rows
    bool folded(const std::string& group) const { return folded_.contains(group); }
    void remember(const std::filesystem::path& file, bool keep = true);   // the closed groups and the upscale are read from this file, and kept there
    Stand stand() const;                         // of the window; the whole screen counts as what it was before
    void keep_stand() const { keep(); }          // and what is open, for the next start
    void set_upscale(int choice);                // into kUpscales
    int upscale() const { return upscale_; }
    bool upscaled() const { return drawn_scale_ < 1; }   // the last picture of the model was drawn small

    // ---- drawing
    void draw_frame(gpu::View* target, int width, int height, float seconds);   // interface and model
    bool wants_frame() const { return frames_ > 0; }
    static inline ULONGLONG loading_after = 150;   // milliseconds: a model that is there sooner takes the place of the last one without a sign in between
    void show_hologram(const std::filesystem::path& file);   // throws when it cannot be read
    static bool another_form(const Box& was, const Box& is);   // a newer version that would not be seen well from where the last one was
    void seek_hologram(double to);
    static inline bool holograms = false;        // off: a sculpture is seen live in its own file instead (owner, 2027-01-02); --hologram FILE still shows one
    bool in_hologram() const;                    // the middle shows the hologram
    bool has_hologram() const;                   // it can be called
    void call_hologram(bool on);                 // by the person; until then it comes and goes by itself
    bool reel_shown() const;                     // and the row of the newest pictures
    void change_hologram(const std::filesystem::path& file);   // the next form, as when a step has made one
    void keep_film_time();                       // without a window nothing moves by itself; from here on its time is that of the pictures
    bool arriving() const { return opening_ && another_ && GetTickCount64() - asked_ >= loading_after; }   // another model is on its way: the last one is not shown under its name
    bool animating() const;
    bool moving() const { return animating() || (carries() && !window_open_); }   // a clip, or an effect on a model that stands still
    void wake(int frames = 3) { frames_ = std::max(frames_, frames); }
    // ---- a high is generated: the card belongs to the generator
    bool aside() const { return aside_.on; }                // nothing is drawn but the message, once a second
    bool steps_aside() const { return steps_aside_; }       // the setting
    void let_aside(bool on);
    void allow_aside(bool on) { may_step_aside_ = on; }     // for the checks: without a window that somebody uses
    void use_now();                                         // it takes the card again, until ten minutes have passed without a hand in it
    void write_aside() const;                               // cache/aside.json, for gpu_turn.py
    void set_scale(float scale);
    void tell_fall(std::optional<fall::Told> fell) { fell_ = std::move(fell); wake(); }   // the last time: a line until it was read
    void crash_test(const std::string& kind);    // as fall::test; "worker": in the thread that loads

    // ---- work beside the drawing
    std::vector<HANDLE> handles() const;
    void poll();                                 // finished loads, helper programs, changed files
    DWORD next_deadline() const;                 // milliseconds until poll() has something to do
    void start_helpers() { helpers_ = true; refresh_at_ = 1; }
    void watch_folders();                        // every folder that holds an entry of the list, whatever its tab
    bool watches(const std::string& folder) const { return watches_.contains(folder); }
    bool folder_changed();                       // since it was asked last, in a file the list is made of
    Tempo& tempo() { return tempo_; }            // of the drawing thread
    void take_pointed(std::optional<Pointed> pointed);   // opens what a session shows, then its camera goes there; asked once a second
    bool pointed_at() const { return aimed_ && !aiming_; }
    void take_hold(std::optional<Hold> hold) { control_.held(hold); }
    bool controlled() const { return pretends_control_ || (window_ && in_control()); }   // the sign is due: only in a window, never in a picture that does not ask for it
    bool in_control() const;                     // a session has the window in its hands
    float control_shown() const { return control_shown_; }   // 0 to 1: it comes and goes softly
    void pretend_control(bool on) { pretends_control_ = on; wake(); }   // for a picture, or to measure it
    // ---- a film of what is seen (app_record.cpp)
    bool can_record() const;                     // a model in the cinematic light
    void start_film(const std::filesystem::path& file, double most = 60);   // seconds, then it ends by itself
    void end_film();
    bool filming() const;
    bool film_busy() const { return film_ != nullptr; }   // or it is being closed
    double film_seconds() const;
    struct FilmTold { std::filesystem::path file; double seconds = 0; int pictures = 0, repeated = 0; bool by_card = false; std::string error; };
    const FilmTold& film_told() const { return film_told_; }   // the last one
    struct PaintTold { std::string set; int version = 0; double after = 0; bool lit = false; };   // seconds from its file to the card
    const std::vector<PaintTold>& paints_told() const { return paint_.told; }   // those that came while the model was open

    // ---- the pieces of the open model (app_pieces.cpp)
    bool has_pieces() const { return pieces_.size() > 1; }
    const std::vector<Piece>& pieces() const { return pieces_; }
    bool shows_piece(const Piece& piece) const;
    std::string hide_pieces(const std::vector<std::string>& names, const std::string& only = {});   // these and no others; empty: every name was found
    ImVec2 piece_at(std::size_t i) const { return i < piece_at_.size() ? piece_at_[i] : all_at_; }    // where its row lies, else the one that shows all
    // What is worn one at a time (the saddles of a horse): tiles with their pictures at the foot of the view, on the left.
    const std::vector<WornOne>& wardrobe() const { return wardrobe_; }
    std::string worn(const std::string& choice) const;                                     // its label; empty: none of them
    // ---- the hues (app_hues.cpp)
    std::string set_hues(const std::string& told);                                         // "Saddle.leather=214,Coat=37", 0: as painted; empty: they are on
    void use_areas(const std::filesystem::path& folder);                                   // for the checks: its dye.json, and its hues.json when it has one
    void pick_hue(const std::string& area);                                                // for the checks: as a click on its row
    const std::string& hues_wrong() const { return hues_wrong_; }
    std::string wear(const std::string& choice, const std::string& label);                 // the empty label takes it off. Nothing is loaded; empty: it is there and it is worn
    const std::vector<std::pair<ImVec2, ImVec2>>& hand_tiles_at() const { return hand_tile_at_; }   // the same of the small ones in the panel of the animations
    const std::vector<std::pair<ImVec2, ImVec2>>& tiles() const { return tile_at_; }       // the corners of each, choice after choice, the one for none after the others
    void pretend(std::vector<Job> jobs) { pretended_ = std::move(jobs); look_at_ = 0; }   // these are at work, whatever the notes say: to measure it

private:
    struct Tile { Texture texture; std::filesystem::file_time_type time{}; bool loading = false, old = false; };   // old: its file is another one now; it stays until that is read
    void show(const Entry& entry, const Listed& model, bool keep);
    void dress(bool keep);
    std::string try_state() const;
    void try_column();
    std::vector<std::string> adjustable() const;
    void show_fitted(bool keep);
    void read_fit();
    void look_at_fit();
    void fit_done(unsigned long code);
    std::vector<int> piece_objects(const std::string& piece) const;
    DirectX::XMFLOAT4X4 shift_of(int object) const;
    void lay_out();
    tailor::ByHand hand_of(const std::string& piece) const;
    void hand_to(const std::string& piece, const tailor::ByHand& hand);
    void begin_move();
    void end_move();
    void keep_hands();
    int object_under(float x, float y, float aspect, float* far) const;
    bool adjust_mouse(ImVec2 at, ImVec2 size);
    void chosen_box(ImVec2 at, ImVec2 size);
    void adjust_column();
    void follow(const Entry& entry, const Listed& model);   // the data shown; the tab and the step go along with the work
    void open_source(const MapFile& file, const std::string& set, const std::string& title, int channel);
    void apply(Model&& model, bool painted, bool keep, std::optional<Renderer::Brought> brought = {});
    // By the thread that reads: puts it on the card, then hands it to the drawing. `then` asks itself whether it is still wanted.
    Worker::Apply to_card(std::shared_ptr<Model> loaded, std::function<bool()> unwanted, std::function<void(std::optional<Renderer::Brought>)> then);
    void clear_card();
    void look_at(int object);                    // the camera, and what it leaves out
    void bring();                                // the file of what is looked at, in place of the one on the card
    void make_look(const Look& look);
    void run_helpers();
    void look_for_work(bool beside);             // reads the notes of what is being made
    void take_list(const std::vector<Change>& changes, const std::vector<std::string>& old);   // old: pictures whose file is another one now
    void take_jobs(std::vector<Job> found);
    void look_for_pictures();                    // which model, or which view of a scene, has none yet
    void hand_over(bool beside, std::function<Worker::Apply()> job);   // to the thread that reads; else it is done at once
    const std::vector<const Entry*>& arranged(const std::string& area);   // as arrange() has the list, until it is another one
    std::vector<const Job*> jobs_of(const Entry& entry) const;
    const Job* job_on(const std::string& piece) const;   // of the open creature or map; null: nobody works on it
    const Change* fresh_change(const std::string& piece) const;   // it passed a step some seconds ago
    std::filesystem::path tile_file(const Listed& model) const;
    std::filesystem::path glb_file(const Listed& model) const { return root_ / wide(model.glb); }

    void ui();
    void feel_hand();                            // a click or the wheel, wherever it is: the owner has the window again
    void control_sign(float seconds);            // over everything: the border and the badge
    void arrival(ImVec2 at, ImVec2 size);        // app_ui.cpp
    void say_what_is_open();
    void side_keys();
    std::string agent_sees(bool brief) const;
    bool has_moment() const;                     // a clip that a strip can be made of
    void tend_agent();
    void give_view();
    void give_strip();
    Picture strip_of_clip(std::string& about, std::optional<float> from = {}, std::optional<float> step = {});   // six pictures round this moment, or from that second on
    Picture picture_of_view(int width, int height);
    struct Deed;                                 // one command: its name, what is said of it, what it does
    static const std::vector<Deed>& deeds();
    void serve_door();
    std::string door_state() const;
    void poll_agent();
    ULONGLONG agent_due() const;                 // 0: nothing is waited for
    float agent_wide() const;                    // in pixels, of this picture; 0: it is closed
    void agent_column(ImVec2 at, ImVec2 size);
    void activity_bar(ImVec2 at, ImVec2 size);   // app_activity.cpp
    void side_bar(ImVec2 at, ImVec2 size, float bar);
    void work_column(ImVec2 at, ImVec2 size);
    void see_column(ImVec2 at, ImVec2 size);     // what became ready and was not seen yet, with "aceito" and "refazer"
    void take_to_see(std::vector<ToSee> found);
    void show_item(const ToSee& item);           // its entry and its tab
    void say(const ToSee& item, bool accepted);  // into a file for to_see.py; nothing else changes
    void status_bar(ImVec2 at, ImVec2 size);     // app_frame.cpp
    void tend_package();
    void package_window();
    Cell package_cell();
    bool covered() const { return window_open_ || package_shown_; }   // by a window of its own: keys belong to that one
    std::vector<Cell> messages();                // what is to be said now, the most urgent first
    void say(const std::string& what, ImU32 ink) { if (!what.empty()) said_.emplace_back(what, ink); }
    void block_frames(const Frame& f);
    void layout_buttons(const Pane& model, float bar);
    float layout_buttons_wide() const;
    void bar_ends(const char* name, const Pane& bar);   // a row that has more than fits is moved by the arrows at its ends, or the wheel
    void pull_edge(bool of_list, const Frame& f);
    void grip(bool of_list, const Frame& f);     // the arrow that closes and opens a side
    void pull_below(const Frame& f, float bar);
    void clip_names(ImVec2 at, ImVec2 size);
    bool section(const std::string& key, const std::string& text, bool closed_first = false);   // of the details
    void nothing_here(ImVec2 at, ImVec2 size);
    void list_column(ImVec2 at, ImVec2 size);
    void data_column(ImVec2 at, ImVec2 size);
    void toolbar(ImVec2 at, float width, float height);
    void clip_bar(ImVec2 at, float width, float height);
    void hold_camera(ImVec2 size);               // the mouse on the last item turns, moves and nears it
    void open_effect(const std::string& file, bool keep);   // empty: none
    void close_effect();
    void carry();                                // the effect of the open model is read, if it is not there and is wanted
    void drop_carried();
    void no_effect(const std::string& why);
    void move_effect(float seconds);
    void effect_view(ImVec2 at, ImVec2 size);
    void hologram_view(ImVec2 at, ImVec2 size);
    void making_line(ImVec2 at, ImVec2 size);
    void reel(ImVec2 at, ImVec2 size);
    ImVec2 flat_form(ImVec2 size) const;
    Corner corner(ImVec2 size) const;            // where the row lies
    float beside_reel(ImVec2 size, const std::vector<Seen2>& seen, float foot, float disc);   // finds the places of both; the size of the thing
    void stand_beside(View& now, ImVec2 size);   // the live model
    void effect_bar(ImVec2 at, float width, float height);
    void middle(ImVec2 at, ImVec2 size);
    void pick_object(ImVec2 at, ImVec2 size);    // what the mouse points at in a scene, and what a click does
    void object_names(ImVec2 at, ImVec2 size);
    void object_list();
    void process_view(ImVec2 at, ImVec2 size);
    void process_column();
    void screenshots_view(ImVec2 at, ImVec2 size);
    void screenshots_column();
    void lens_bar();
    struct Picked { int wanted = -1, open = -1; };
    Picked strip(const std::vector<Shot>& shots, int chosen);   // small pictures in two columns: a click wants one, a double click opens it
    static Tab usual_tab(const Listed& model) { return opens_on_model(model) ? Tab::Model : Tab::Process; }
    void begin_photo(bool keep);
    void hold_lens();
    void focus_on(float x, float y);
    void fit_screen();
    void open_window();   // these three: the interface and the window it is in
    void close_window();
    void window_frame();
    void in_hand() { if (flying_ < 1) light_ = light_to_; flying_ = 1; walked_away_ = true; }   // the viewer moves the camera or the light of the tab Render: no flight goes on
    void render_keys();
    void render_view(ImVec2 at, ImVec2 size);
    void render_bar();
    void render_column();
    Shot shot_of(int view) const;
    void compare_with(const Shot& shot);
    std::filesystem::path pictures_folder() const;
    std::string shown_path(const std::filesystem::path& file) const;   // as the project calls it
    gpu::View* draw_carried(const View& now, int w, int h, float scale);   // with the effect that belongs to it
    void draw_model(const View& now, ImVec2 at, ImVec2 size, bool in_hand);   // the picture of the model on the card, drawn anew only when it has to be
    void open_set(const std::string& file, std::function<Lens(const Set&)> aim);
    void edit_column();
    bool edit_mouse(ImVec2 lo, int w, int h);
    void move_chosen(float x, float y);
    void turn_chosen(float by);
    void begin_scene();
    void end_scene();
    bool compose(const std::wstring& how);
    void scene_kept(unsigned long code);
    void leave_set();
    void renew_set();
    void fly(const Lens& to);
    void gallery(ImVec2 at, ImVec2 size, const std::vector<Shot>& pictures);   // all at once, as large as they fit
    void film_now();
    void tend_film();
    void tell_film(const std::string& what);
    void film_part(ImVec2& at, ImVec2& size) const;
    ImVec2 film_size(ImVec2 size) const;         // of the picture that is drawn
    void film_picture();
    void film_switch();
    const PieceChoice& piece_choice() const;
    void list_pieces();                          // of what is on the card now, and what of it is left out
    void choose_pieces(PieceChoice choice);
    void press_piece(const std::string& name, bool twice, bool alone);
    void pieces_switch();
    void piece_list(ImVec2 at, ImVec2 size);
    void wear_tiles(ImVec2 at, ImVec2 size);
    void ride_tiles(ImVec2 at, ImVec2 size);
    void hand_tiles();
    std::optional<std::pair<std::size_t, std::string>> tile_rows(const std::vector<TileRow>& rows, ImVec2 at, ImVec2 size, float foot);   // which one was clicked, in which row
    Worn worn_here() const;
    void count_pieces(std::string& triangles, std::string& vertices) const;   // while one is hidden
    void make_room(float aspect);                // all of the person is seen, in the picture as wide as it is now
    Box stands_beside();                         // the model as its clip moves it
    void person(const View& now, ImVec2 at, ImVec2 size);
    void counts(ImVec2 at, float width);         // over the model: its triangles and vertices, the pace, the levels of detail
    void texture_window();
    bool group_title(const std::string& group, const std::vector<const Entry*>& shown);
    bool row(const Entry& entry, const Listed& model, bool sub, bool selected);
    void picture(ImDrawList* draw, const Texture& texture, ImVec2 lo, ImVec2 hi, ImVec2 uv0, ImVec2 uv1, DirectX::XMFLOAT4 mask);
    void pan_picture(const char* id, ImVec2 at, ImVec2 size, const Texture& texture, PanView& pan, DirectX::XMFLOAT4 mask);
    const Tile* tile(const Entry& entry, const Listed& model);
    const Tile* thumbnail(const Shot& shot, int side);
    const std::string& object_name(int object) const { return renderer_.model()->objects[object].name; }
    void keep() const;
    void photo(const Shot& shot);                // in the right column; a click opens it
    void piece_pictures(const std::vector<Shot>& pictures);
    Counted object_counts(int object) const;     // of its source
    float px(float x) const { return x * scale_; }

    std::filesystem::path root_, cache_;
    HWND window_;
    float scale_;
    HANDLE wake_event_;
    Tempo tempo_;
    Renderer renderer_;
    std::unique_ptr<UiDraw> ui_draw_;
    std::unique_ptr<Worker> loads_, pictures_, notes_;   // the open model; the list's pictures; the list itself, the notes of what is being made, and what has to be looked for in folders

    std::shared_ptr<const Library> library_ = std::make_shared<Library>();   // never changed, only replaced: the thread that reads the next one compares them
    std::shared_ptr<const Library> last_read_ = library_;   // which may not have taken its place yet
    std::string last_said_;                      // the file it was read from, as it was
    std::mutex last_read_lock_;
    int reading_ = 0;                            // lists that are being read
    std::map<std::string, std::vector<const Entry*>> arranged_;   // by tab, of this list, filter and order
    std::shared_ptr<const Library> arranged_of_;
    std::string arranged_filter_, arranged_slot_;
    Order arranged_order_ = Order::Newest;
    std::string entry_id_, piece_;               // the open model
    std::string shown_file_;                     // what is on the card
    std::string missing_;                        // a live assembly that was gone before it could be read
    double shown_time_ = 0;
    Listed shown_;                               // its data, for the right column
    std::string shown_name_, shown_family_;
    Sounds sounds_;                              // of the open creature
    float louder_ = .8f;                         // the volume before it was switched off
    std::unique_ptr<MovesRoom> moves_;
    bool moves_on_ = false;
    bool try_on_ = false;                        // the tab Items shows the mannequin
    Outfit outfit_;                              // kept, for both bodies one
    bool adjust_ = false;                        // the tab Items shows a set whose pieces are moved by hand
    struct Tailoring {
        std::string set, running, chosen, note;  // entry; the one the command works on; piece; what is said below the button
        bool wrong = false, held = false, turns = false;
        int under = -1;
        tailor::Fitted fitted;
        tailor::Hands hands;
        std::vector<tailor::Hands> before;       // to undo
        tailor::ByHand start;                    // of the piece that is held
        DirectX::XMFLOAT3 grabbed{}, facing{};
        std::filesystem::file_time_type stamp{};
        std::chrono::steady_clock::time_point began{}, looked{};
    } tailoring_;
    Child tailor_;
    std::vector<std::string> try_notes_;         // what could not be put on, and why
    std::string try_state_;                      // of the files it was dressed from
    std::string area_ = kAreas[0], open_area_;   // the tab; the one the open model is in
    std::map<std::string, std::string> last_;    // what was last open in each tab
    bool several_ = false, finished_ = false;
    bool ready_ = false;   // what is shown has its own steps behind it, or is a part of a finished entry: it needs no hologram
    Tab tab_ = Tab::Model;
    int step_ = -1, level_ = 0;
    std::size_t level_points_ = 0;
    std::atomic<int> level_load_{0};
    std::atomic<int> load_{0};                   // the newest request; older ones stop
    std::string status_;

    std::unique_ptr<Recorder> film_;             // while one is taken, and until it is closed
    bool film_ending_ = false, film_own_ = false;   // own: the owner takes it; it goes to the clipboard
    double film_most_ = 60, film_since_ = 0;
    std::string film_note_;
    ULONGLONG film_note_until_ = 0;
    std::filesystem::path film_kept_;
    FilmTold film_told_;

    std::vector<Piece> pieces_;
    std::map<std::string, PieceChoice> choices_;   // by model, until the program ends: a newer version of it is opened with the same ones hidden
    PieceChoice before_click_;
    std::string clicked_;
    std::vector<ImVec2> piece_at_;
    Ride ride_;                                    // the mount of the riding ground as it was kept; the room holds it once it is there
    std::vector<WornOne> wardrobe_;
    std::map<std::string, std::string> worn_;      // by entry and choice, kept: all coats of a horse wear the same saddle
    std::vector<std::pair<ImVec2, ImVec2>> tile_at_, hand_tile_at_;
    struct Hued {   // what takes hues: the open model, the mount of the riding ground
        std::string id, variant;                   // id: under which its hues are kept, a coat with its own
        std::filesystem::path file;                // of its areas
        std::filesystem::file_time_type time{};
        DyeSheet sheet;
        std::vector<DyeRow> rows;
        std::optional<std::map<std::string, int>> laid;   // on the card now
        std::string wrong;
    };
    const HueTable& hue_table();                   // read once; empty when it cannot be read
    void read_areas(Hued& thing, const std::filesystem::path& folder);
    void hue_model();
    void hue_mount();
    void lay_hues(Hued& thing);
    int hue_of(const Hued& thing, const DyeRow& row) const;
    void set_hue(Hued& thing, const std::vector<std::string>& rows, int number);
    std::string take_hues(Hued& thing, const std::string& told);
    void tend_hues();
    struct LivePaint {                           // of the open model, while it is being made (app_paint.cpp)
        std::string id;
        std::vector<PaintFolder> folders;
        int round = 0;                           // what was asked for before it is not wanted any more
        double since = 0;                        // when the model was opened
        std::vector<PaintState> states = {};     // one of each folder
        std::vector<PaintMoment> moments = {};
        Timeline line = {};
        struct Laid { PaintVersion version; Renderer::PaintMaps maps; bool shown = false; };
        std::vector<Laid> laid = {};             // what of each set is on the card
        bool on = false, looking = false, loading = false;
        ULONGLONG next = 0, ticked = 0, lit_at = 0;
        std::string lit = {};                    // the set in which something is new
        std::string doing = {};                  // what is done at it now, as the panel has it
        std::vector<PaintTold> told = {};
        float bright = -1;
    } paint_;
    bool paint_seen() const;
    ULONGLONG paint_due() const;
    void tend_paint();
    void lay_paint();
    void show_paint();
    void drop_paint();
    bool light_paint();
    bool timeline_bar(const char* id, Timeline& line, ImVec2 at, float wide, const std::string& text);
    void paint_bar(ImVec2 at, ImVec2 size);
    float paint_bar_top(ImVec2 size) const;      // the small pictures stand over it
    void paint_section();
    void hue_section(Hued& thing);
    void hue_palette(Hued& thing, const HueTable& table);
    std::map<std::string, std::map<std::string, int>> hues_;   // by Hued::id and DyeRow::kept(), kept
    std::vector<int> last_hues_;                   // the newest first, kept
    std::unique_ptr<HueTable> hue_table_;
    std::string hues_wrong_, hues_told_;           // told: for a mount that is still read
    std::filesystem::path dye_instead_;
    Hued hued_, ridden_;
    Hued* picking_ = nullptr;                      // whose palette is open
    std::vector<std::string> picked_;              // for these rows
    std::string picked_name_, hue_find_, hue_family_;
    int hover_ = 0;                                // the hue under the mouse
    bool hues_there_ = false;   // the folder of the hues is there: only then a fault in it is told at the foot
    bool hues_seen_ = false;                       // the section was drawn in this picture
    float tiles_wide_ = 0;                         // and how far they reach from the left
    float tiles_high_ = 0;                         // what they take of the view: the list of the pieces ends above them
    ImVec2 all_at_{};
    bool pieces_open_ = true;
    View view_, drawn_view_;
    gpu::View* drawn_ = nullptr;
    int drawn_width_ = 0, drawn_height_ = 0;
    float drawn_scale_ = 1;                      // below 1: it moved; at rest it is drawn once more in full
    int upscale_ = 1;
    struct Beside_ { bool on = false, failed = false, due = false; std::unique_ptr<Person> who; float back = 1; int clip = -2; Box rest, box; } person_;   // due: room is made at the next picture, whose width is known there; back: what the zoom was divided by for it
    bool model_changed_ = true;
    int pointed_ = -1, listed_ = -1;             // the object under the mouse: anywhere, in the list of the right column
    bool reveal_ = false;                        // the list goes to the object that was chosen in the picture
    Camera scene_camera_;                        // where the whole scene was seen from, to go back to it
    int alone_ = -1;                             // the object that was chosen; view_.only follows once it can be drawn
    std::string look_;                           // picked of its looks; empty: the state it is in
    Stands stands_;                              // of the open scene
    std::string own_;                            // the look on the card in place of the scene; empty: the scene is there
    int own_piece_ = -1;                         // of which object it is
    std::size_t own_points_ = 0;
    std::string coming_;                         // what is being read for the card: the key of a look, or kScene
    std::atomic<int> own_load_{0};
    bool opening_ = false;                       // another model, or a newer scene, is being read
    bool another_ = false;                       // it is another model, not a newer version of the one that is seen
    ULONGLONG asked_ = 0;                        // when it was asked for
    int warm_ = 0;                               // pictures still to draw before the time of one is worth reading
    unsigned maps_off_ = 0;                      // kept while the owner moves between models
    int frames_ = 3;
    struct Work {
        bool on = true, aimed = false;           // aimed: `to` is where the camera is, or goes
        ULONGLONG resume = 0;                    // the owner has moved the camera: when it is followed again
        float way = 1;                           // from `from` to `to`
        Camera from, to;
        struct Seen { std::uint64_t mesh = 0, visit = 0; bool news = false; };   // news: it has a new mesh, and comes next
        std::map<std::string, Seen> seen;        // of the parts that are being adjusted
        std::uint64_t visits = 0;
        ULONGLONG turn = 0;                      // when the next one is visited; 0: there is one only, or the hand of the owner holds
        std::string at, note;                    // the name of what is visited
        int number = 0, of = 0;
    } work_;
    std::optional<Pointed> aimed_;             // what a session shows; the hand of the owner ends it
    long long last_aimed_ = 0;
    bool aiming_ = false;                      // its model is being read, or a hand holds the picture
    Control control_;
    float control_shown_ = 0, control_breath_ = 0;   // the breath: seconds since the sign came
    bool pretends_control_ = false;
    struct Block { ImVec2 lo, hi; };
    Block badge_room_{};                       // the picture, under its tools
    std::vector<Block> over_picture_;          // what stands on it in this frame: the badge goes beside it
    static Side side_of(const Model& m);         // from where a model is seen first
    void aim_work(bool fresh, bool next = false);
    void touch_work();
    void work_switch();
    void work_caption(ImVec2 at, ImVec2 size);
    float passed_ = 0;                           // seconds from the last frame to this one
    bool ordered_seen_ = false;                  // the last frame had the tile of something that is only ordered: its light runs
    std::chrono::steady_clock::time_point frame_at_{}, pace_from_{};
    int pace_frames_ = 0;
    float pace_ = 0;                             // pictures a second in the last half second; 0: not known yet

    std::vector<Seen> views_;                    // of the open scene; empty: it is not lit like a photograph
    std::vector<DirectX::XMFLOAT3> ground_;      // what one walks on in it
    int seen_ = -1;                              // the view the camera was sent to
    bool walked_away_ = false;                   // and it, or the light, was changed since
    Photo light_, light_from_, light_to_;        // on the way as the lens
    Weather weather_ = Weather::Sun;
    Tab scene_tab_ = Tab::Render;                // the next scene like this one opens on it
    ImVec2 focus_mark_{-1, -1};
    std::unique_ptr<AgentPanel> agent_;
    std::unique_ptr<CommandPipe> door_;          // app_commands.cpp: other programs ask for things here
    std::deque<std::shared_ptr<Command>> told_;
    int pictures_given_ = 0;
    bool agent_open_ = false;
    float agent_wide_ = 420;
    int agent_wants_ = 0;                        // 1: the view, 2: a strip of the clip
    int agent_settle_ = 0;                       // rounds until nothing is asked any more: what changed is written in them
    ULONGLONG agent_due_ = 0;
    Sides sides_;                                // the blocks that are open
    Beside side_ = Beside::Area;                 // what the side bar shows
    bool has_below_ = false, has_panel_ = true;  // there is something to show in them now
    std::vector<Cell> foot_;                     // as it was drawn last
    std::vector<std::pair<std::string, ImU32>> said_;   // in this picture, by what is seen: the line at the foot shows it
    std::vector<std::string> counted_;           // of the model that is seen: for the line at the foot
    bool full_ = false, covers_ = false, comparing_ = false;
    int keeping_ = 0;                            // pictures of the interface until one is kept: it is said before
    Texture compared_;
    std::string compared_file_;
#ifdef _WIN32
    WINDOWPLACEMENT framed_{};
#else
    mutable Stand framed_;                       // the last one that was not of the whole screen
#endif

    std::unique_ptr<Stage> stage_;               // only while the screenshots are looked at
    std::string set_file_;                       // what stage_ shows, or is about to
    std::atomic<int> set_load_{0};
    int shot_ = -1;                              // the photograph the camera was sent to
    Lens lens_, from_, to_, drawn_lens_;
    float flying_ = 1;                           // 0 to 1 on the way to a photograph; 1: there
    bool set_changed_ = false;
    struct Scene {   // what can be changed in a set
        std::vector<SetPiece> pieces;
        std::vector<Actor> actors;
        std::vector<Rig> rig;
        std::vector<Footlight> footlights;
        std::vector<Lamp> fixed;
        DirectX::XMFLOAT3 camera{}, target{};
        std::optional<Lens> taken;
    };
    static Scene scene_of(const Live& live);
    void put_back(const Scene& scene);
    bool editing_ = false, holding_ = false, previewing_ = false, reveal_piece_ = false;
    int chosen_ = -1, pressed_ = -1;
    ImVec2 grip_{};                              // from the mouse to the foot of what it holds, in parts of the picture
    std::optional<Lens> taken_;                  // the picture is to be taken from here
    Scene as_read_;
    std::map<std::string, Scene> unsaved_;       // by set: changes that were not kept yet
    std::filesystem::file_time_type opened_time_{};
    std::string opened_, composing_, choose_next_, open_lamp_;   // the set on the card; the one that is laid out again
    Child composer_;
    gpu::View* set_picture_ = nullptr;
    int set_width_ = 0, set_height_ = 0;

    std::optional<fall::Told> fell_;
    ULONGLONG card_asked_ = 0;                   // when the log of a fall gets the memory on the card again
    struct Aside {
        bool on = false, back = false;           // back: with the next picture
        Texture still;                           // the last picture
        Job job;                                 // the high that is made, and its name when its note tells no piece
        std::string name;
        ULONGLONG seen = 0;                      // when it was still made
        std::string open, set;                   // what stood here
        int level = 0;
        Lens lens;
        double effect = -1;                      // its time
        Camera eye;
        std::optional<MovesRoom::Look> moves;
    } aside_;
    bool steps_aside_ = true, may_step_aside_ = false;
    ULONGLONG used_at_ = 0;                      // the last touch since the owner asked for the catalogue; 0: nobody did
    void tend_aside();
    void step_aside();
    void come_back();
    void after_aside();
    void tell_aside() const;
    bool still_view(ImVec2 at, ImVec2 size);
    void aside_view(ImVec2 at, ImVec2 size);
    std::vector<Job> jobs_;                      // what is worked on first, then what waits
    std::deque<Change> changes_;
    std::vector<ToSee> to_see_;
    std::set<std::pair<std::string, long long>> answered_;   // here; a look that began before may still bring them
    std::vector<Press> presses_;
    std::string redo_, why_;                     // the item whose reason is being written, and the reason
    std::optional<ToSee> to_open_;               // clicked in the last frame
    long long redo_version_ = 0;
    bool to_write_ = false, pretends_ = false;   // the field is open since this picture; the items are not those of the folder
    Job own_build_, own_photo_;                  // what this window is making
    std::optional<std::vector<Job>> pretended_;
    ULONGLONG look_at_ = 0;                      // when the notes are read again
    bool looking_ = false;                       // they are being read

    std::string filter_, slot_;
    bool narrowed(const std::string& area) const { return !filter_.empty() || (area == kAreas[4] && !slot_.empty()); }   // its list does not show everything
    Order order_ = Order::Newest;
    std::set<std::string> folded_;
    std::filesystem::path kept_;                 // empty: nothing is kept
    std::map<std::string, Tile> tiles_;
    std::map<std::string, std::string> faces_;   // the last small picture of each model: it stays until the one of a newer preview is drawn
    std::map<std::string, Tile> shots_;          // the pictures of the open step
    void read_again(const std::string& file);    // a picture that is another one now
    std::atomic<int> shots_load_{0};
    std::unique_ptr<LiveEffect> effect_;
    struct Carried {                             // the effect on the open model
        bool on = true;                          // the person wants to see it
        Playing of;                              // what was asked for, also when it could not be read
        double start = 0;                        // seconds
        std::unique_ptr<LiveEffect> live;
        bool drawn = false;                      // it is in the last picture
    } carried_;
    std::atomic<int> carried_load_{0};
    std::unique_ptr<Hologram> hologram_;
    struct Atelier {                             // what the open creature shows of its making
        std::string id;                          // whose file was read
        std::filesystem::file_time_type time{};
        std::optional<Making> now;
        bool on = false, asked = false, trial = false;   // the hologram is seen; the person chose what is seen; it is a file of the command line
        std::string of, key, loading;            // whose hologram there is, and of which shape
        float at = 0, to = 0;                    // the picture that stands large, and the one that will
        ULONGLONG next = 0, fresh = 0;           // when the next one comes; until when the newest is marked
        bool over = false;                       // the pointer is on them
        Clear beside;                            // how it and the row share the window: on its way to where it will be
        bool placed = false;                     // it stood there in the frame before
    } atelier_;
    std::map<std::string, Tile> reel_;           // its newest pictures, small
    static std::string reel_key(const Making::Pic& p);
    const Tile* reel_tile(const Making::Pic& p);
    ULONGLONG reel_due() const;
    std::optional<double> film_clock_;           // milliseconds
    ULONGLONG clock() const { return film_clock_ ? static_cast<ULONGLONG>(*film_clock_) : GetTickCount64(); }
    bool without_model() const;                  // it has nothing that is finished: a sketch at most
    void take_making(const std::string& id, std::filesystem::file_time_type time, std::optional<Making> found);
    void tend_making();
    float rest_ = 0;                             // seconds since the end of what happens once
    Texture whole_;                              // the picture of an entry without a 3D model
    PanView whole_pan_;

    Texture source_;                             // the texture window
    bool window_open_ = false, source_ready_ = false;
    std::unique_ptr<PackageDesk> packages_;
    bool package_shown_ = false;
    PackageDesk::Step package_was_ = PackageDesk::Step::Closed;   // when it was looked at last
    MapFile source_file_;
    std::string source_set_, source_title_;
    int channel_ = 0;
    PanView source_pan_;
    std::atomic<int> source_load_{0};

    bool helpers_ = false;
    Child lister_, builder_, photographer_, maker_, teller_;   // teller_: looks for what is being made, as long as the window is open
    ULONGLONG tell_at_ = 0;
    std::string making_, making_file_;           // the look maker_ works on
    std::string photographing_;                  // the file it is working on
    bool open_file_changed() const;
    std::map<std::string, std::unique_ptr<FolderWatch>> watches_;
    std::shared_ptr<const Library> watched_;     // the list they were chosen by
    ULONGLONG refresh_at_ = 0, refreshed_ = 0, build_after_ = 0;
    bool listing_ = false;                       // lister_ is refreshing the index (else it draws a tile)
    bool pictures_due_ = true;                   // something has changed since look_for_pictures() found nothing
    std::string building_key_, tile_glb_, tile_path_;
    std::set<std::string> failed_;               // previews and tiles that could not be made in this run
};

void settle(App& app);                                  // without a window: until all that was asked for has been read and is on the card
void film_of_hologram(App& app, const std::filesystem::path& file, int width, int height, double seconds, const std::filesystem::path& next = {}, const std::filesystem::path& first = {});   // the window with the hologram from its first moment; next: it is there, as it is or as first, and becomes this one
Picture picture_of(App& app, int width, int height, int soon = 0);    // the whole interface without a window, once everything in it is there

void stand_at(Camera& camera, const std::vector<float>& eye);   // yaw, pitch in degrees, zoom[, x, y, z from where it looks now]
struct Filming { std::filesystem::path file; double seconds = 10; int upscale = -1; };   // of a hidden run: a film while the camera goes round; upscale: one of kUpscales, else as it was left
int run_window(const std::filesystem::path& root, const std::string& wanted, double hidden_seconds, const std::filesystem::path& report, std::optional<Tab> tab = {}, const std::string& moves = {}, bool tour = false, const std::string& crash_test = {}, std::optional<Mode> mode = {}, std::pair<int, int> inside = {}, const std::string& clip = {}, const std::vector<float>& eye = {}, const Filming& film = {}, bool controlled = false);   // controlled: a hidden run with the sign of a session that controls the window; moves: a clip of the players, or "game"; tour: the hidden run goes on to what is hard on the drawing

// Opens whatever the list has, in any order, and seldom waits for it: tabs, pieces, levels, photographs, new lists. What falls only now and then falls here.
struct Restless { int opened = 0, lists = 0, pictures = 0, refused = 0; std::uint64_t most = 0; };   // most: bytes on the card
Restless be_restless(App& app, int steps, unsigned seed, const std::function<void(int)>& before = {});   // before: each step

}  // namespace catalog
