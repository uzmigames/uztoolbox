// The studio of the catalogue on Direct3D 11: one model on the card, drawn on request into a picture the window shows.
#pragma once
#include "cloth.hpp"

#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <memory>
#include <optional>

namespace catalog {

template <class T> using Com = Microsoft::WRL::ComPtr<T>;

enum class Mode { Textured, Clay, Wire, Uv, Render };   // Render: out of doors, with a sun and a sky (renderer_day.cpp); all others in the studio
enum Map : unsigned { MapColor = 1, MapNormal = 2, MapOrm = 4, MapAo = 8, MapGlow = 16, MapAll = 31 };
enum class Side { Front, Quarter, Profile, Back };
enum class Weather { Sun, Evening, Overcast };   // of Mode::Render

struct Camera {   // turning around a target; orthographic, or with an eye
    DirectX::XMFLOAT3 target{0, 0, 0};
    float yaw = 0, pitch = 0, zoom = 1;
    float half_width = 1, half_height = 1;   // of the framed model, before zoom
    bool perspective = false;                // then a little more is seen: what stands nearer than the target is larger, and its shadow lies beside it
    float least = 0;                         // how far the eye stays from the target, at least: nearer, it looks through a longer lens
    float field = .3152988f;                 // the tangent of half the angle it sees from top to bottom: 35 degrees, or the lens of a photograph
    float extent(float aspect) const { return (half_height > half_width / aspect ? half_height : half_width / aspect) / zoom * (perspective ? 1.2f : 1); }   // half height shown, as far away as the target
    float away(float aspect) const { const float to = extent(aspect) / field; return to > least ? to : least; }   // of the eye
    void frame(const Box& box, Side side);
    void fit(const Model& model, int clip, float time, int only = -1);   // the pose (or one draw of it) as this camera sees it fills the picture
    DirectX::XMFLOAT2 place(const DirectX::XMFLOAT3& point, float aspect) const;    // where it is seen, 0 to 1 from the left and from the top
    void XM_CALLCONV ray(float x, float y, float aspect, DirectX::XMVECTOR& from, DirectX::XMVECTOR& direction) const;   // through such a place
    bool operator==(const Camera& o) const {
        return target.x == o.target.x && target.y == o.target.y && target.z == o.target.z && yaw == o.yaw && pitch == o.pitch && zoom == o.zoom &&
               half_width == o.half_width && half_height == o.half_height && perspective == o.perspective && least == o.least && field == o.field;
    }
};

struct View {
    Camera camera;
    Mode mode = Mode::Textured;
    unsigned maps = MapAll;
    bool skeleton = false, grid = false, backdrop = false;   // backdrop: the light studio backdrop, for the list's pictures
    int clip = -1;
    float time = 0;
    int only = -1;                              // one draw of a scene without the others
    float uv_zoom = 1;                          // UV layout: 1 fits the picture, around uv_centre
    DirectX::XMFLOAT2 uv_centre{.5f, .5f};
    Weather weather = Weather::Sun;             // of Mode::Render
    float sun = -70, sun_from = 0;              // degrees to the side of the yaw the model is opened with: it never stands behind the viewer by chance
    std::optional<Photo> photo;                 // of a scene that is lit like a photograph: the light of this view, in place of the scene's own
    bool cloth = true;                          // what the model wears of cloth moves; else it hangs on the bones of the clip
    float wind = 0;                             // metres a second, on that cloth
    unsigned cloth_state = 0;                   // set by move_cloth() and settle_cloth(): another number, another picture
    bool operator==(const View& o) const {
        return camera == o.camera && mode == o.mode && maps == o.maps && skeleton == o.skeleton && grid == o.grid && backdrop == o.backdrop && clip == o.clip && time == o.time && only == o.only &&
               uv_zoom == o.uv_zoom && uv_centre.x == o.uv_centre.x && uv_centre.y == o.uv_centre.y && weather == o.weather && sun == o.sun && sun_from == o.sun_from && photo == o.photo &&
               cloth == o.cloth && cloth_state == o.cloth_state;
    }
};

struct Texture {
    Com<ID3D11Texture2D> texture;
    Com<ID3D11ShaderResourceView> view, picture;   // as the material reads it; as stored, for the interface
    int width = 0, height = 0;
    Texel texel = Texel::Color;
};

class Renderer {
public:
    Renderer();
    ~Renderer();
    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }

    struct Brought { std::vector<Texture> maps; Com<ID3D11Buffer> vertices, indices; };
    // By any thread: what is heavy of a model, put on the card so that the drawing does not wait for it. None: there was no room, open() tries it all again when the open one is gone.
    std::optional<Brought> bring(Model& model);
    void open(Model&& model, bool painted, std::optional<Brought> brought = {});   // releases the model on the card first
    void close();
    static std::uint64_t weight(const Model& model);   // the bytes bring() puts on the card
    void give_way();                  // the open model leaves the card, for one that is on its way: nothing is drawn of it any more, all else that is known of it stays
    bool away() const { return away_; }
    const Model* model() const { return loaded_ ? &model_ : nullptr; }
    void show_level(Model&& level);   // a level of detail in place of the open model's mesh: its bones, clips, maps and framing stay
    void show_whole();                // the model's own mesh again
    // The cloth of the model (cloth.hpp), before draw(): on to the clip and the time of the view. seconds since the last picture; rate: how fast the clip plays, 0 when it stands. True: it still moves.
    bool move_cloth(View& view, float seconds, float rate);
    void settle_cloth(View& view);    // as it is there when the clip was played up to that time: always the same picture
    const Wardrobe* cloth() const { return wardrobe_.get(); }   // none: the model has no cloth
    double frame_ms();                // what the card needed for the last measured picture; 0: not known yet
    unsigned maps() const { return available_; }        // which maps the model has
    const Texture* map_picture(const std::string& kind, const std::string& set, DirectX::XMFLOAT4& mask) const;

    // scale below 1: drawn that much smaller and brought to full size by FSR 1, for a picture that moves
    ID3D11ShaderResourceView* draw(const View& view, int width, int height, float scale = 1);
    Picture read_back(ID3D11Texture2D* texture);
    ID3D11Texture2D* drawn() const { return shown_.Get(); }
    // Mode::Render: the camera of the view gets its eye, as draw() does it; whoever asks the camera where something is asks after this.
    void stand(View& view) const;
    bool unfinished() const { return day_ && (day_->left > 0 || day_->rounds < day_->wanted); }   // drawn again, the same view gets better: more of the sky, softer edges
    // Mode::Render: what lies under a model that brings no ground of its own. `pictures`: the folder of our photographs of ground; without them it is bare earth. `meadow`: grass grows on it.
    void set_ground(const std::filesystem::path& pictures, bool meadow);
    std::optional<float> distance_at(float x, float y);   // from the eye of the last picture, along its axis, to what is seen there (0 to 1); none: the sky
    bool leave_day();                 // gives back what Mode::Render holds; true: it held something, and what it drew last is gone

    Texture upload(const Picture& picture, Texel texel, bool mipmaps, bool beside = false);   // beside: by any thread; its smaller levels are for the drawing thread to make
    void begin_picture_ui(ID3D11ShaderResourceView* source, const DirectX::XMFLOAT4& mask);   // inside an ImGui callback
    std::uint64_t video_memory() const;   // dedicated bytes this process uses, from DXGI

private:
    struct Target { Com<ID3D11Texture2D> texture; Com<ID3D11RenderTargetView> rtv; Com<ID3D11ShaderResourceView> srv; };
    struct Canvas {   // what a picture of one size needs
        int width = 0, height = 0;
        Target color, shown;   // with its samples; resolved
        Com<ID3D11Texture2D> depth;
        Com<ID3D11DepthStencilView> dsv;
    };
    static constexpr int kSides = 32, kRounds = 32;   // sides of the sky; pictures of a view at rest that are brought together
    struct Depths {   // what lies in the way of one light, or of several of the same size
        Com<ID3D11Texture2D> texture;
        std::vector<Com<ID3D11DepthStencilView>> dsv;
        Com<ID3D11ShaderResourceView> srv;
    };
    struct Outdoors;       // of a scene that is lit like a photograph (renderer_photo.cpp)
    struct PhotoShaders;
    struct Day {   // only while Mode::Render is shown
        std::shared_ptr<Outdoors> outdoors;
        Depths sun, sky, under;       // under: seen from below, for what grows on the ground
        int width = 0, height = 0;    // of the whole picture; one that moves takes a corner of it
        Com<ID3D11Texture2D> light, depth;
        Com<ID3D11RenderTargetView> light_rtv;
        Com<ID3D11ShaderResourceView> light_srv;
        Com<ID3D11DepthStencilView> depth_dsv, depth_kept;   // kept: it can be read while it is used
        Com<ID3D11ShaderResourceView> depth_srv;
        Com<ID3D11ShaderResourceView> air, ground_colour, ground_shape;   // the sky of this weather; our photographs of ground
        int air_of = -1, sun_size = 0;
        bool ground_asked = false;
        Target sum, halo, halo_temp, whole, part;   // the rounds so far; what shines beyond white; the finished picture, and the small one of what moves
        int part_width = 0, part_height = 0;
        Box box;                      // of the model in the open clip, for the maps of its shadows
        int box_clip = -2, box_only = -2;
        unsigned box_maps = 0;
        int left = kSides, next = 0, ready = 0;   // sides of the sky: still to be drawn for this pose; which is next; how many can be used
        bool sun_drawn = false;
        DirectX::XMFLOAT2 planes{0, 0};   // the nearest and the farthest that the last picture shows
        View view;                    // of the last picture
        Com<ID3D11ShaderResourceView> shown;
        int view_width = 0, view_height = 0, rounds = 0, wanted = kRounds;
    };
    struct DayShaders {   // made at the first picture, then kept
        Com<ID3D11VertexShader> model, ground, sky, grass;
        Com<ID3D11PixelShader> cut, lit, earth, blade, behind, average, glare, glare_wide, develop;
        Com<ID3D11Buffer> constants;
        Com<ID3D11SamplerState> outside;
        Com<ID3D11BlendState> mix;
    };
    void enter_day(int width, int height);
    void day_canvas(int width, int height);
    const Target& day_picture(bool reduced, int width, int height);
    ID3D11ShaderResourceView* show_day(bool reduced, int width, int height, int full_width, int full_height, bool measure);
    bool like_a_photograph(const View& view) const;
    void enter_photo();
    void forget_mesh();
    void draw_standing(int as, unsigned which, const DirectX::XMFLOAT4X4& clip, float pixels, float fine, float least);
    ID3D11ShaderResourceView* draw_photo(const View& view, int width, int height, float scale);
    Depths depths(int size, int count);
    void load_ground();
    Com<ID3D11ShaderResourceView> pictures(const std::vector<Picture>& layers, bool colour);
    ID3D11ShaderResourceView* draw_day(const View& view, int width, int height, float scale);
    void pose(const View& view);
    bool begin_clock();
    void end_clock();
    Target target(int width, int height, DXGI_FORMAT format, int samples = 1);
    void resize(Canvas& canvas, int width, int height);
    void enlarge(const Canvas& from, int width, int height);   // into large_
    void upload_mesh(Brought* brought = nullptr);
    const Box& shown_box(const View& view) const { return view.only >= 0 ? model_.objects[view.only].box : model_.box; }
    void draw_model(unsigned pass, const View& view);
    void draw_shadows(const View& view);
    void draw_uv(const View& view, int width, int height);
    void draw_lines(const std::vector<DirectX::XMFLOAT3>& points, const DirectX::XMFLOAT4& color);
    void fill(ID3D11PixelShader* shader, const Target& to, ID3D11ShaderResourceView* from, int width, int height);

    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> context_;
    Com<IDXGIAdapter3> adapter_;
    Com<ID3D11VertexShader> vs_lit_, vs_depth_, vs_screen_, vs_floor_, vs_line_, vs_uv_, vs_picture_;
    Com<ID3D11PixelShader> ps_lit_, ps_cloth_, ps_cutout_, ps_contact_, ps_moments_v_, ps_moments_h_, ps_blur_, ps_floor_, ps_line_, ps_picture_, ps_picture_ui_, ps_depth_, ps_easu_, ps_rcas_;
    Com<ID3D11InputLayout> mesh_layout_, line_layout_;
    Com<ID3D11Buffer> frame_, object_, vertices_, indices_, bones_, lines_, uv_edges_;
    Com<ID3D11ShaderResourceView> bones_view_;
    Com<ID3D11SamplerState> aniso_, bilinear_;
    Com<ID3D11RasterizerState> cull_back_, cull_front_, cull_none_, behind_, wire_;
    Com<ID3D11BlendState> opaque_, over_, darkest_;
    Com<ID3D11DepthStencilState> depth_on_, depth_read_, depth_off_;
    Com<ID3D11Texture2D> shadow_depth_;
    Com<ID3D11DepthStencilView> shadow_dsv_;
    Com<ID3D11ShaderResourceView> shadow_srv_;
    Target moments_, moments_temp_, contact_, contact_temp_;
    Canvas full_, small_;          // small_ is made with the first picture that moves
    Target enlarged_, large_;      // of FSR, before and after its sharpening
    int large_width_ = 0, large_height_ = 0;
    Com<ID3D11Texture2D> shown_;   // the last picture: of full_ or large_
    UINT uv_edge_count_ = 0;

    Model model_;
    std::optional<Mesh> whole_mesh_;   // the model's own mesh while a level of detail is on the card
    Com<ID3D11Query> clock_, clock_start_, clock_end_;
    bool timing_ = false, first_time_ = true;   // the first picture of a mesh also brings it to the card: not counted
    double frame_ms_ = 0;
    bool away_ = false;
    bool loaded_ = false, painted_ = true;
    unsigned available_ = 0;
    std::vector<Texture> maps_;
    std::vector<DirectX::XMFLOAT4X4> world_;
    std::vector<DirectX::XMFLOAT3X4> palette_;
    int posed_clip_ = -2;   // what the bone buffer and the shadow maps hold
    float posed_time_ = 0;
    unsigned posed_cloth_ = 0;     // 0: on the bones
    std::unique_ptr<Wardrobe> wardrobe_;   // only for a model with cloth
    Com<ID3D11Buffer> dressed_;    // its vertices, where they are now
    DirectX::XMFLOAT4 shadow_key_{0, 0, 0, 0};
    DirectX::XMFLOAT4X4 light_{};
    DirectX::XMFLOAT4 floor_{0, 0, 0, 0};
    std::unique_ptr<Day> day_;
    std::filesystem::path ground_pictures_;
    bool meadow_ = false;
    DayShaders sunny_;
    std::shared_ptr<PhotoShaders> photo_shaders_;
};

}  // namespace catalog
