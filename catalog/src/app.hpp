// The catalogue program: what is open, what is loading, and when a frame is worth drawing.
#pragma once
#include "background.hpp"
#include "library.hpp"
#include "renderer.hpp"

#include <imgui.h>

#include <map>
#include <memory>
#include <set>

namespace catalog {

struct PanView { float zoom = 1; ImVec2 centre{.5f, .5f}; };   // 1 fits the picture

class App {
public:
    App(std::filesystem::path root, HWND window, float scale);   // window null: windowless
    ~App();

    // ---- what is open
    void open(const std::string& wanted);        // an id of the list, or a GLB file; empty: the newest creature
    void read_index();
    bool settled() const;                        // nothing loading (windowless runs wait for it)
    const std::string& status() const { return status_; }
    Renderer& renderer() { return renderer_; }
    View& view() { return view_; }
    bool playing = true;
    float speed = 1;
    void open_texture(const std::string& kind, int channel);
    void show_side(Side side);
    void switch_map(unsigned flag) { maps_off_ ^= flag; wake(); }
    unsigned maps_off() const { return maps_off_; }
    const Library& library() const { return library_; }
    std::string open_id() const { return piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_; }
    bool texture_open() const { return window_open_; }
    bool helping() const { return lister_.running() || builder_.running() || !refreshed_; }   // a helper program works, or the first one is due
    const std::string& filter() const { return filter_; }
    void list_as(const std::string& filter, Order order) { filter_ = filter; order_ = order; wake(); }

    // ---- drawing
    void draw_frame(ID3D11RenderTargetView* target, int width, int height, float seconds);   // interface and model
    bool wants_frame() const { return frames_ > 0; }
    bool animating() const;
    void wake(int frames = 3) { frames_ = std::max(frames_, frames); }
    void set_scale(float scale);

    // ---- work beside the drawing
    std::vector<HANDLE> handles() const;
    void poll();                                 // finished loads, helper programs, changed files
    DWORD next_deadline() const;                 // milliseconds until poll() has something to do
    void start_helpers() { helpers_ = true; refresh_at_ = 1; }

private:
    struct Tile { Texture texture; std::filesystem::file_time_type time{}; bool loading = false; };
    void show(const Entry& entry, const Listed& model, bool keep);
    void apply(Model&& model, bool painted, bool keep);
    void run_helpers();
    std::filesystem::path tile_file(const Listed& model) const;
    std::filesystem::path glb_file(const Listed& model) const { return root_ / wide(model.glb); }

    void ui();
    void list_column(ImVec2 at, ImVec2 size);
    void data_column(ImVec2 at, ImVec2 size);
    void toolbar(ImVec2 at, float width, float height);
    void clip_bar(ImVec2 at, float width, float height);
    void middle(ImVec2 at, ImVec2 size);
    void texture_window();
    bool row(const Entry& entry, const Listed& model, bool sub, bool selected);
    void picture(ImDrawList* draw, const Texture& texture, ImVec2 lo, ImVec2 hi, ImVec2 uv0, ImVec2 uv1, DirectX::XMFLOAT4 mask);
    void pan_picture(const char* id, ImVec2 at, ImVec2 size, const Texture& texture, PanView& pan, DirectX::XMFLOAT4 mask);
    const Tile* tile(const Listed& model);
    float px(float x) const { return x * scale_; }

    std::filesystem::path root_, cache_;
    HWND window_;
    float scale_;
    HANDLE wake_event_;
    Renderer renderer_;
    std::unique_ptr<Worker> loads_, pictures_;   // the open model; the list's pictures

    Library library_;
    std::string entry_id_, piece_;               // the open model
    std::string shown_file_;                     // what is on the card
    double shown_time_ = 0;
    Listed shown_;                               // its data, for the right column
    std::string shown_name_, shown_family_;
    bool several_ = false;
    std::atomic<int> load_{0};                   // the newest request; older ones stop
    std::string status_;

    View view_, drawn_view_;
    ID3D11ShaderResourceView* drawn_ = nullptr;
    int drawn_width_ = 0, drawn_height_ = 0;
    bool model_changed_ = true;
    unsigned maps_off_ = 0;                      // kept while the owner moves between models
    int frames_ = 3;

    std::string filter_;
    Order order_ = Order::Newest;
    std::map<std::string, Tile> tiles_;
    Texture whole_;                              // the picture of an entry without a 3D model
    PanView whole_pan_;

    Texture source_;                             // the texture window
    bool window_open_ = false, source_ready_ = false;
    MapFile source_file_;
    std::string source_set_;
    int channel_ = 0;
    PanView source_pan_;
    std::atomic<int> source_load_{0};

    bool helpers_ = false;
    Child lister_, builder_;
    std::vector<std::unique_ptr<FolderWatch>> watches_;
    ULONGLONG refresh_at_ = 0, refreshed_ = 0, build_after_ = 0;
    bool listing_ = false;                       // lister_ is refreshing the index (else it draws a tile)
    std::string building_key_, tile_glb_, tile_path_;
    std::set<std::string> failed_;               // previews and tiles that could not be made in this run
};

int run_window(const std::filesystem::path& root, const std::string& wanted, double hidden_seconds, const std::filesystem::path& report);

}  // namespace catalog
