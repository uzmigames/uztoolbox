// The catalogue program: what is open, what is loading, and when a frame is worth drawing.
#pragma once
#include "background.hpp"
#include "fall.hpp"
#include "library.hpp"
#include "moves_room.hpp"
#include "now.hpp"
#include "renderer.hpp"
#include "sound.hpp"
#include "stage.hpp"
#include "tempo.hpp"

#include <imgui.h>

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace catalog {

class UiDraw;

enum class Tab { Model, Process, Screenshots, Render };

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
struct Upscale { const char *name, *title; float scale; };   // of what moves: drawn this much smaller, brought to full size by FSR
inline constexpr Upscale kUpscales[] = {{"off", "FSR off", 1}, {"quality", "FSR quality", 1 / 1.5f}, {"balanced", "FSR balanced", 1 / 1.7f}, {"performance", "FSR performance", .5f}};

struct PanView { float zoom = 1; ImVec2 centre{.5f, .5f}; };   // 1 fits the picture

class App {
public:
    App(std::filesystem::path root, HWND window, float scale);   // window null: windowless
    ~App();

    // ---- what is open
    void open(const std::string& wanted);        // an id of the list, or a GLB file; empty: the newest creature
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
    void open_texture(const std::string& kind, int channel);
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
    bool panel() const { return panel_; }        // the right column, in every tab; in the full screen the controls over the picture
    bool list_open() const { return list_; }     // the left one
    void show_sides(bool list, bool panel);      // a closed column is a strip with its button; kept with the closed groups

    void take_photograph();                    // from where the camera is: at once as it is seen, then the final one by the path tracer
    bool in_process() const { return !in_screenshots() && !shown_.steps.empty() && (tab_ == Tab::Process || shown_.glb.empty()); }   // no 3D model yet: only the steps
    bool on_model() const {   // the step is seen on the model itself: a paint, a map, a creature that is still a sketch
        return in_process() && (in_scene() || shown_.sketch ? shown_.steps[step_].pictures.empty() : being_painted(shown_) && step_ == current_step(shown_));
    }
    void show_step(int step);
    const Listed& shown() const { return shown_; }
    int step() const { return step_; }
    void show_level(int level);                  // 0: the open model; 1, 2...: its levels of detail
    int level() const { return level_; }
    bool in_scene() const { return !shown_.scene.empty() && renderer_.model(); }   // many objects side by side, each an object of the model
    void show_object(int object);                // one object of the scene alone; -1: all of them
    int find_object(const std::string& name) const;   // -1: none
    void show_look(const std::string& name);     // of the piece alone: "High", "Low", "Painted", and "Render": the painted one out of doors; the one it is in goes on with the work
    const Look* look() const;                    // the one that is wanted of it; null: no piece alone, or it has none of its own
    bool on_own_file() const { return own_piece_ >= 0; }   // the piece is on the card from its own file, and nothing else of the scene
    bool bringing() const;                       // another file will take the place of what is on the card
    void show_mode(Mode mode);
    bool can_render() const;                     // it has textures; of a piece alone: it is painted
    Mode mode() const { return view_.mode == Mode::Render && !can_render() ? Mode::Textured : view_.mode; }   // what is drawn: a piece that is not painted yet waits in the studio
    void switch_map(unsigned flag) { maps_off_ ^= flag; wake(); }
    unsigned maps_off() const { return maps_off_; }
    const Library& library() const { return *library_; }
    std::string open_id() const { return piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_; }
    bool texture_open() const { return window_open_; }
    const std::vector<Job>& jobs() const { return jobs_; }   // everything at work now, over all creatures and maps
    const std::deque<Change>& changes() const { return changes_; }   // the last ones, the newest first
    bool turning() const { return bringing() || (!jobs_.empty() && !jobs_.front().waiting); }   // something is at work: its sign turns
    bool signs() const { return turning() && !window_open_ && !(full_ && in_render()); }   // and is seen: the interface is drawn again and again, the picture of the model is not
    void go_to_job(Job job);                     // to its piece in a scene, else to its step
    bool idle() const { return !refresh_at_ && !build_after_; }   // no helper program is due
    bool helping() const { return lister_.running() || builder_.running() || reading_ || !refreshed_; }   // a helper program works, or the first one is due
    const std::string& filter() const { return filter_; }
    void list_as(const std::string& filter, Order order) { filter_ = filter; order_ = order; wake(); }
    void show_area(const std::string& area);     // a tab: what was last open in it, else its first entry
    const std::string& area() const { return area_; }
    MovesRoom& moves();                          // the animations of the players, read when they are first looked at
    void show_moves(bool on);                    // in the tab Players: its animations in place of its characters
    bool in_moves() const { return moves_on_ && area_ == kAreas[1]; }
    bool in_area() const { return entry_id_.empty() || open_area_ == area_; }   // false: this tab has nothing to open
    void fold(const std::string& group, bool closed);   // "<tab>/<group>": its title alone, or with its rows
    bool folded(const std::string& group) const { return folded_.contains(group); }
    void remember(const std::filesystem::path& file, bool keep = true);   // the closed groups and the upscale are read from this file, and kept there
    void set_upscale(int choice);                // into kUpscales
    int upscale() const { return upscale_; }
    bool upscaled() const { return drawn_scale_ < 1; }   // the last picture of the model was drawn small

    // ---- drawing
    void draw_frame(gpu::View* target, int width, int height, float seconds);   // interface and model
    bool wants_frame() const { return frames_ > 0; }
    bool animating() const;
    void wake(int frames = 3) { frames_ = std::max(frames_, frames); }
    void set_scale(float scale);
    void tell_fall(std::optional<fall::Told> fell) { fell_ = std::move(fell); wake(); }   // the last time: a line until it was read
    void crash_test(const std::string& kind);    // as fall::test; "worker": in the thread that loads

    // ---- work beside the drawing
    std::vector<HANDLE> handles() const;
    void poll();                                 // finished loads, helper programs, changed files
    DWORD next_deadline() const;                 // milliseconds until poll() has something to do
    void start_helpers() { helpers_ = true; refresh_at_ = 1; }
    Tempo& tempo() { return tempo_; }            // of the drawing thread
    void pretend(std::vector<Job> jobs) { pretended_ = std::move(jobs); look_at_ = 0; }   // these are at work, whatever the notes say: to measure it

private:
    struct Tile { Texture texture; std::filesystem::file_time_type time{}; bool loading = false, old = false; };   // old: its file is another one now; it stays until that is read
    void show(const Entry& entry, const Listed& model, bool keep);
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
    void work_line(float from, float width, float height);
    std::filesystem::path tile_file(const Listed& model) const;
    std::filesystem::path glb_file(const Listed& model) const { return root_ / wide(model.glb); }

    void ui();
    void fall_line();
    void say_what_is_open();
    void side_keys();
    void grip(bool of_list, float edge, float top);   // the button that closes and opens a column; edge: where the middle begins or ends
    void tab_bar(float width, float height);
    void nothing_here(ImVec2 at, ImVec2 size);
    void list_column(ImVec2 at, ImVec2 size);
    void data_column(ImVec2 at, ImVec2 size);
    void toolbar(ImVec2 at, float width, float height);
    void clip_bar(ImVec2 at, float width, float height);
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
    static Tab usual_tab(const Listed& model) { return (model.painted && !being_painted(model)) || model.steps.empty() ? Tab::Model : Tab::Process; }
    void begin_photo(bool keep);
    void hold_lens();
    void focus_on(float x, float y);
    void fit_screen();
    void in_hand() { if (flying_ < 1) light_ = light_to_; flying_ = 1; walked_away_ = true; }   // the viewer moves the camera or the light of the tab Render: no flight goes on
    void render_keys();
    void render_view(ImVec2 at, ImVec2 size);
    void render_bar();
    void render_column();
    Shot shot_of(int view) const;
    void compare_with(const Shot& shot);
    std::filesystem::path pictures_folder() const;
    std::string shown_path(const std::filesystem::path& file) const;   // as the project calls it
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
    std::string arranged_filter_;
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
    std::string area_ = kAreas[0], open_area_;   // the tab; the one the open model is in
    std::map<std::string, std::string> last_;    // what was last open in each tab
    bool several_ = false, finished_ = false;
    Tab tab_ = Tab::Model;
    int step_ = -1, level_ = 0;
    std::size_t level_points_ = 0;
    std::atomic<int> level_load_{0};
    std::atomic<int> load_{0};                   // the newest request; older ones stop
    std::string status_;

    View view_, drawn_view_;
    gpu::View* drawn_ = nullptr;
    int drawn_width_ = 0, drawn_height_ = 0;
    float drawn_scale_ = 1;                      // below 1: it moved; at rest it is drawn once more in full
    int upscale_ = 1;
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
    static Side side_of(const Model& m);         // from where a model is seen first
    void aim_work(bool fresh, bool next = false);
    void touch_work();
    void work_switch();
    void work_caption(ImVec2 at, ImVec2 size);
    float passed_ = 0;                           // seconds from the last frame to this one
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
    bool list_ = true, panel_ = true;            // the columns that are open
    bool full_ = false, covers_ = false, comparing_ = false;
    int keeping_ = 0;                            // pictures of the interface until one is kept: it is said before
    Texture compared_;
    std::string compared_file_;
    WINDOWPLACEMENT framed_{};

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
    std::vector<Job> jobs_;                      // what is worked on first, then what waits
    std::deque<Change> changes_;
    Job own_build_, own_photo_;                  // what this window is making
    std::optional<std::vector<Job>> pretended_;
    ULONGLONG look_at_ = 0;                      // when the notes are read again
    bool looking_ = false;                       // they are being read

    std::string filter_;
    Order order_ = Order::Newest;
    std::set<std::string> folded_;
    std::filesystem::path kept_;                 // empty: nothing is kept
    std::map<std::string, Tile> tiles_;
    std::map<std::string, std::string> faces_;   // the last small picture of each model: it stays until the one of a newer preview is drawn
    std::map<std::string, Tile> shots_;          // the pictures of the open step
    void read_again(const std::string& file);    // a picture that is another one now
    std::atomic<int> shots_load_{0};
    Texture whole_;                              // the picture of an entry without a 3D model
    PanView whole_pan_;

    Texture source_;                             // the texture window
    bool window_open_ = false, source_ready_ = false;
    MapFile source_file_;
    std::string source_set_, source_title_;
    int channel_ = 0;
    PanView source_pan_;
    std::atomic<int> source_load_{0};

    bool helpers_ = false;
    Child lister_, builder_, photographer_, maker_;
    std::string making_, making_file_;           // the look maker_ works on
    std::string photographing_;                  // the file it is working on
    bool open_file_changed() const;
    std::vector<std::unique_ptr<FolderWatch>> watches_;
    ULONGLONG refresh_at_ = 0, refreshed_ = 0, build_after_ = 0;
    bool listing_ = false;                       // lister_ is refreshing the index (else it draws a tile)
    bool pictures_due_ = true;                   // something has changed since look_for_pictures() found nothing
    std::string building_key_, tile_glb_, tile_path_;
    std::set<std::string> failed_;               // previews and tiles that could not be made in this run
};

void settle(App& app);                                  // without a window: until all that was asked for has been read and is on the card
Picture picture_of(App& app, int width, int height);    // the whole interface without a window, once everything in it is there

int run_window(const std::filesystem::path& root, const std::string& wanted, double hidden_seconds, const std::filesystem::path& report, std::optional<Tab> tab = {}, const std::string& moves = {}, bool tour = false, const std::string& crash_test = {});   // moves: a clip of the players, or "game"; tour: the hidden run goes on to what is hard on the drawing

// Opens whatever the list has, in any order, and seldom waits for it: tabs, pieces, levels, photographs, new lists. What falls only now and then falls here.
struct Restless { int opened = 0, lists = 0, pictures = 0, refused = 0; std::uint64_t most = 0; };   // most: bytes on the card
Restless be_restless(App& app, int steps, unsigned seed, const std::function<void(int)>& before = {});   // before: each step

}  // namespace catalog
