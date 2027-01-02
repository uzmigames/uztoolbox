// The studio of the catalogue: one model on the card, drawn on request into a picture the window shows.
#pragma once
#include "cloth.hpp"
#include "dots.hpp"
#include "gpu.hpp"
#include "pieces.hpp"

#include <memory>
#include <optional>
#include <vector>

namespace catalog {

class LiveEffect;

enum class Mode { Textured, Clay, Wire, Uv, Render, Cinematic };   // Render: out of doors, with a sun and a sky (renderer_day.cpp); Cinematic: soft lamps, as for a portrait (renderer_studio.cpp); all others in the studio
inline bool painted(Mode m) { return m == Mode::Textured || m == Mode::Cinematic; }   // in the colours of its paint, in a studio
enum Map : unsigned { MapColor = 1, MapNormal = 2, MapOrm = 4, MapAo = 8, MapGlow = 16, MapHeight = 32, MapAll = 63 };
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
    Hidden hidden;                              // draws of a model that are left out (pieces.hpp), in everything that is drawn of it
    float uv_zoom = 1;                          // UV layout: 1 fits the picture, around uv_centre
    DirectX::XMFLOAT2 uv_centre{.5f, .5f};
    Weather weather = Weather::Sun;             // of Mode::Render
    float sun = -70, sun_from = 0;              // degrees to the side of the yaw the model is opened with: it never stands behind the viewer by chance
    std::optional<Photo> photo;                 // of a scene that is lit like a photograph: the light of this view, in place of the scene's own
    bool cloth = true;                          // what the model wears of cloth moves; else it hangs on the bones of the clip
    float wind = 0;                             // metres a second, on that cloth
    unsigned cloth_state = 0;                   // set by move_cloth() and settle_cloth(): another number, another picture
    unsigned worn = 0;                          // the same, set after wear()
    unsigned dyed = 0;                          // the same, set after dye()
    unsigned moved = 0;                         // the same, set after shift()
    bool operator==(const View& o) const {
        return camera == o.camera && mode == o.mode && maps == o.maps && skeleton == o.skeleton && grid == o.grid && backdrop == o.backdrop && clip == o.clip && time == o.time && only == o.only && hidden == o.hidden &&
               uv_zoom == o.uv_zoom && uv_centre.x == o.uv_centre.x && uv_centre.y == o.uv_centre.y && weather == o.weather && sun == o.sun && sun_from == o.sun_from && photo == o.photo &&
               cloth == o.cloth && cloth_state == o.cloth_state && worn == o.worn && dyed == o.dyed && moved == o.moved;
    }
};

inline bool left_out(const Hidden& hidden, const Mesh& mesh, const Draw& draw) {
    const auto at = static_cast<std::size_t>(&draw - mesh.draws.data());
    return (at < hidden.size() && hidden[at]) || !mesh.worn(at);
}

class HueCard;
struct Dyeing;
struct PaintPictures;
struct Dyed;

struct Texture {
    gpu::Ref<gpu::Texture> texture;
    gpu::Ref<gpu::View> view, picture;   // as the material reads it; as stored, for the interface
    int width = 0, height = 0;
    Texel texel = Texel::Color;
};

// A studio for a portrait (renderer_studio.cpp), as its file tells it: panels that stand still before the camera. Where they are is seen from the model: x to the right of the picture, y up, z to the camera.
struct Studio {
    struct Lamp {
        bool whole = false;                 // from everywhere alike: the surround
        DirectX::XMFLOAT3 at{0, 0, 1};      // the way to the middle of the panel
        DirectX::XMFLOAT2 half{10, 10};     // how far it reaches from there, degrees: across, up
        float power = 1;                    // on a surface that faces all of it
        DirectX::XMFLOAT3 colour{1, 1, 1};
        int count = 1;                      // of small lamps in a round
        int moving = 0;                     // into how many it is parted while something moves; 0: as it is best
        float shine = 1;                    // how much of it leather, horn and the like mirror: a surround that is mirrored whole lies on dark colours like a haze
        float hair = 1, rest = 1;           // how strong it is on hair; on everything else
        float low = -1;                     // of the surround: how far down it reaches, -1 to 1
        float blunt = 0;                    // more than that of the studio, for few lamps that stand far apart
    };
    std::vector<Lamp> lamps;
    std::vector<std::pair<std::string, float>> thin;   // materials that light from behind shines through, and how much of it
    int rounds = 16;
    float around = .02f;                    // light without a shadow, which has been thrown back often
    float sheen = 1.6f, blunt = .06f;       // the shine of skin; how much the small lamps run together in a mirror
    float exposure = 1, hue = .5f;          // how much a colour stays what it is where it is bright
    float flesh = 1, round = .3f;           // how far light spreads in skin, 1: as measured; how far a lamp reaches round its form
    DirectX::XMFLOAT3 bands{1, 1, 1};       // of hair: the white shine, the coloured one, what comes through
    float dye = 0;                          // how much deeper than the hair itself the coloured one is
    float window = .2f;                     // how bright the first panel stands in the eyes
    DirectX::XMFLOAT3 middle{.17f, .19f, .22f}, edge{.05f, .06f, .075f};   // the background, as it is seen
};
Studio read_studio(const std::filesystem::path& file);
Studio studio_for(const std::filesystem::path& folder);   // of the model in that folder: its portrait.json, or without a good one the standard light. Lamps are placed by the size of what is seen

class Renderer {
public:
    std::optional<Studio> studio;                // with it a painted model is drawn as a portrait; without it as ever
    bool studio_moves = false;                   // something moves: one picture with a few wide lamps in place of the rounds
    LiveEffect* effect = nullptr;                // plays in the picture of every mode in the studio, on the model or alone (vfx.cpp)
    int studio_changed = 0, studio_step = 0;     // counted up with every other studio; how many rounds a picture may add, 0: all that are left
    static inline bool skin_in_studio = true;    // a material that is skin as a whole ({"skin": 2}) has its own light in the studio too, and its fine relief; false: it is drawn like any other thing there
    static inline bool skin_spreads = true;      // and light spreads in it; false: only its short form (skin.hlsli)
    static inline bool skin_of_all = false;      // the same for skin that is found by its colour ({"skin": 1}), the players: off until the owner has decided
    static inline bool hair_by_sample = false;   // hair, brows and lashes are cut at each sample of a pixel, as cloth is
    static inline bool dots = true;              // a model of more than a million triangles is drawn once for a portrait, and the lamps light what is seen of it (renderer_dots.cpp); false: again for every lamp
    static inline std::size_t dots_from = 1'000'000;   // so many triangles; below it nothing is won
    bool by_dots() const { return by_dots_; }   // the last picture went that way
    static inline uz::RHIDeviceDesc wanted;   // the card and how to talk to it, of every Renderer that is made after it was set
    Renderer();
    ~Renderer();
    void finish_dots();   // waits for the thread of dots_; for measuring and tests
    gpu::Device* device() const { return device_.get(); }
    gpu::Context* context() const { return context_; }

    struct Brought { std::vector<Texture> maps; gpu::Ref<gpu::Buffer> vertices, indices; };
    // By any thread: what is heavy of a model, put on the card so that the drawing does not wait for it. None: there was no room, open() tries it all again when the open one is gone.
    std::optional<Brought> bring(Model& model);
    void open(Model&& model, bool painted, std::optional<Brought> brought = {});   // releases the model on the card first
    void close();
    static std::uint64_t weight(const Model& model);   // the bytes bring() puts on the card
    void give_way();                  // the open model leaves the card, for one that is on its way: nothing is drawn of it any more, all else that is known of it stays
    void rest();                      // everything of the open model and of its pictures leaves the card, for somebody else who needs it; what is known of it stays, and open() brings it back
    bool away() const { return away_; }
    const Model* model() const { return loaded_ ? &model_ : nullptr; }
    void show_level(Model&& level);   // a level of detail in place of the open model's mesh: its bones, clips, maps and framing stay
    void show_whole();                // the model's own mesh again
    bool wear(const Worn& worn);      // of what is worn one at a time: nothing is loaded, only drawn or not; false: it is worn already
    void shift(std::vector<DirectX::XMFLOAT4X4> by_object);   // moves whole objects of the open model on top of its pose, empty: none; skinned ones stay
    HueCard& hues() { return *hues_; }   // the strips of the hues, once for all that is drawn (hues.hpp)
    void dye(const std::vector<Dyeing>& materials);   // by material of the open model, empty: as painted. Throws when a mask cannot be read, and then it is as painted
    // The cloth of the model (cloth.hpp), before draw(): on to the clip and the time of the view. seconds since the last picture; rate: how fast the clip plays, 0 when it stands. True: it still moves.
    bool move_cloth(View& view, float seconds, float rate);
    void settle_cloth(View& view);    // as it is there when the clip was played up to that time: always the same picture
    const Wardrobe* cloth() const { return wardrobe_.get(); }   // none: the model has no cloth
    bool begin_clock();               // of one picture: laps() after it are what each part of it took on the card
    void lap(const char* name);
    void end_clock();
    struct Lap { std::string name; double ms; };
    const std::vector<Lap>& laps() const { return laps_; }
    void flush() { context_->flush(); }
    bool timing() const { return timing_; }   // the card has not told yet: frame_ms() asks it
    double frame_ms();                // what the card needed for the last measured picture; 0: not known yet
    unsigned maps() const { return available_; }        // which maps the model has
    const Texture* map_picture(const std::string& kind, const std::string& set, DirectX::XMFLOAT4& mask) const;

    // scale below 1: drawn that much smaller and brought to full size by FSR 1, for a picture that moves
    gpu::View* draw(const View& view, int width, int height, float scale = 1);
    gpu::View* draw_done(const View& view, int width, int height);   // for a file: drawn until nothing gets better, also while a clip plays in the window
    Picture read_back(gpu::Texture* texture);
    gpu::Texture* drawn() const { return shown_; }
    // Mode::Render: the camera of the view gets its eye, as draw() does it; whoever asks the camera where something is asks after this.
    void stand(View& view) const;
    bool unfinished() const { return (day_ && (day_->left > 0 || day_->rounds < day_->wanted)) || (in_portrait_ && studio && (portrait_->swift || portrait_->rounds < studio->rounds)); }   // drawn again, the same view gets better: more of the sky, softer edges
    // Mode::Render: what lies under a model that brings no ground of its own. `pictures`: the folder of our photographs of ground; without them it is bare earth. `meadow`: grass grows on it.
    void set_ground(const std::filesystem::path& pictures, bool meadow);
    std::optional<float> distance_at(float x, float y);   // from the eye of the last picture, along its axis, to what is seen there (0 to 1); none: the sky
    bool leave_day();                 // gives back what Mode::Render holds; true: it held something, and what it drew last is gone

    Texture upload(const Picture& picture, Texel texel, bool mipmaps, bool beside = false);   // beside: by any thread; its smaller levels are for the drawing thread to make
    // A paint that is being made, on the open model (paint_live.hpp): its maps in place of those of the materials with the name of its set. All of it again with every call; none: the model's own.
    struct PaintMaps { std::string set; Texture base, normal, orm, glow, fresh; };
    PaintMaps bring_paint(const std::string& set, const PaintPictures& pictures);   // by the thread that loads
    void finish_paint(const PaintMaps& maps);                                       // once, by the thread that draws, before paint()
    void paint(const std::vector<PaintMaps>& sets);
    void paint_light(const std::string& set, float strength);                       // what is new of it stands out in orange, 0 to 1
    bool own_paint() const { return own_look_ ? own_look_->painted : painted_; }    // the file of the open model has a paint
    void begin_picture_ui(gpu::View* source, const DirectX::XMFLOAT4& mask);   // inside an ImGui callback
    std::uint64_t video_memory() const;   // dedicated bytes this process uses

private:
    struct Target { gpu::Ref<gpu::Texture> texture; gpu::Ref<gpu::View> rtv; gpu::Ref<gpu::View> srv; };
    struct Canvas {   // what a picture of one size needs
        int width = 0, height = 0;
        Target color, shown;   // with its samples; resolved
        gpu::Ref<gpu::Texture> depth;
        gpu::Ref<gpu::View> dsv, depth_srv;   // the second only for an effect
        Target under, under_temp;       // the light in the skin, made with the first model that has some
        gpu::Ref<gpu::Texture> under_depth;
        gpu::Ref<gpu::View> under_dsv;
    };
    const Canvas& portrait_canvas() const;   // of the picture that the studio has just made
    gpu::View* with_effect(const View& view, const Canvas& canvas, gpu::View* shown, int full_width, int full_height);   // vfx.cpp
    struct Swift {   // the shadow maps of all panels in one picture, for a portrait that moves
        gpu::Ref<gpu::Texture> maps;
        gpu::Ref<gpu::View> dsv, srv;
        gpu::Ref<gpu::Buffer> panels;
        Target film;
        Canvas small;
    };
    struct Portrait {
        Canvas canvas;
        Target sum, shown;
        std::optional<View> seen;
        int rounds = 0, changed = 0;
        bool swift = false;                  // the last picture was one of motion
        gpu::View* before = nullptr;         // that picture: the one at rest is faded in over it, while it gets softer
        int before_width = 0, before_height = 0;
    };
    static constexpr int kSides = 32, kRounds = 32;   // sides of the sky; pictures of a view at rest that are brought together
    struct Depths {   // what lies in the way of one light, or of several of the same size
        gpu::Ref<gpu::Texture> texture;
        std::vector<gpu::Ref<gpu::View>> dsv;
        gpu::Ref<gpu::View> srv;
    };
    struct Outdoors;       // of a scene that is lit like a photograph (renderer_photo.cpp)
    struct PhotoShaders;
    struct Day {   // only while Mode::Render is shown
        std::shared_ptr<Outdoors> outdoors;
        Depths sun, sky, under;       // under: seen from below, for what grows on the ground
        int width = 0, height = 0;    // of the whole picture; one that moves takes a corner of it
        gpu::Ref<gpu::Texture> light, depth;
        gpu::Ref<gpu::View> light_rtv;
        gpu::Ref<gpu::View> light_srv;
        gpu::Ref<gpu::View> depth_dsv, depth_kept;   // kept: it can be read while it is used
        gpu::Ref<gpu::View> depth_srv;
        gpu::Ref<gpu::View> air, ground_colour, ground_shape;   // the sky of this weather; our photographs of ground
        int air_of = -1, sun_size = 0;
        bool ground_asked = false;
        Target sum, halo, halo_temp, whole, part;   // the rounds so far; what shines beyond white; the finished picture, and the small one of what moves
        int part_width = 0, part_height = 0;
        Box box;                      // of the model in the open clip, for the maps of its shadows
        int box_clip = -2, box_only = -2;
        unsigned box_maps = 0;
        Hidden hidden;
        int left = kSides, next = 0, ready = 0;   // sides of the sky: still to be drawn for this pose; which is next; how many can be used
        bool sun_drawn = false;
        DirectX::XMFLOAT2 planes{0, 0};   // the nearest and the farthest that the last picture shows
        View view;                    // of the last picture
        gpu::Ref<gpu::View> shown;
        int view_width = 0, view_height = 0, rounds = 0, wanted = kRounds;
    };
    struct DayShaders {   // made at the first picture, then kept
        gpu::Ref<gpu::Shader> model, ground, sky, grass;
        gpu::Ref<gpu::Shader> cut, lit, lit_relief, relief_cut, earth, blade, behind, average, glare, glare_wide, develop;
        gpu::Ref<gpu::Buffer> constants;
    };
    void enter_day(int width, int height);
    void day_canvas(int width, int height);
    const Target& day_picture(bool reduced, int width, int height);
    gpu::View* show_day(bool reduced, int width, int height, int full_width, int full_height, bool measure);
    bool like_a_photograph(const View& view) const;
    void enter_photo();
    void forget_mesh();
    void draw_standing(int as, unsigned which, const DirectX::XMFLOAT4X4& clip, float pixels, float fine, float least);
    gpu::View* draw_photo(const View& view, int width, int height, float scale);
    Depths depths(int size, int count);
    void load_ground();
    gpu::Ref<gpu::View> pictures(const std::vector<Picture>& layers, bool colour);
    gpu::View* draw_day(const View& view, int width, int height, float scale);
    void pose(const View& view);
    Target target(int width, int height, gpu::Format format, int samples = 1, bool read = false);   // read: its samples are read by a shader
    void resize(Canvas& canvas, int width, int height);
    void enlarge(const Canvas& from, int width, int height);   // into large_
    void upload_mesh(Brought* brought = nullptr);
    const Box& shown_box(const View& view) const { return view.only >= 0 ? model_.objects[view.only].box : model_.box; }
    void draw_model(unsigned pass, const View& view);
    void draw_backs(const View& view, int width, int height, bool day = false);   // for relief.hlsli, with the camera that frame_ holds; before the targets are set
    void draw_blended(const View& view);         // over what draw_model(PassLit) has just drawn, with the same targets and lights
    void draw_shadows(const View& view);
    bool lights_skin(const Material& m) const;   // it has the light of skin in the studio
    bool spreads(const View& view) const;        // and there is some to be drawn, whose light spreads
    void draw_under(const View& view, Canvas& canvas, int width, int height, gpu::View* shadow, gpu::Shader* shader = nullptr);
    void thin_map();
    gpu::View* draw_studio(const View& view, int width, int height);
    gpu::View* draw_swift(const View& view, int width, int height, float scale);
    void find_dotted(const View& view);
    void begin_dots();
    const Dots::Level* dots_level(float across) const;
    void cast_dotted(const Dots::Level* level);
    void draw_dots(const View& view, gpu::View* depth, const DirectX::XMFLOAT4X4& view_proj, int width, int height);
    void draw_uv(const View& view, int width, int height);
    void draw_lines(const std::vector<DirectX::XMFLOAT3>& points, const DirectX::XMFLOAT4& color);
    void fill(gpu::Shader* shader, const Target& to, gpu::View* from, int width, int height, const gpu::Blend& blend = {});

    std::unique_ptr<gpu::Device> device_;   // before all that lies on it
    gpu::Context* context_ = nullptr;
    gpu::Ref<gpu::Shader> vs_lit_, vs_depth_, vs_screen_, vs_floor_, vs_line_, vs_uv_, vs_picture_, vs_place_;
    gpu::Ref<gpu::Shader> ps_lit_, ps_cloth_, ps_cutout_, ps_contact_, ps_moments_v_, ps_moments_h_, ps_blur_, ps_floor_, ps_line_, ps_picture_, ps_picture_ui_, ps_depth_, ps_easu_, ps_rcas_, ps_under_, ps_spread_, ps_gather_, ps_portrait_, ps_portrait_shares_;
    gpu::Ref<gpu::Layout> mesh_layout_, line_layout_;
    gpu::Ref<gpu::Buffer> frame_, object_, vertices_, indices_, bones_, lines_, uv_edges_;
    gpu::Ref<gpu::View> bones_view_;
    gpu::Ref<gpu::Texture> shadow_depth_;
    gpu::Ref<gpu::View> shadow_dsv_;
    gpu::Ref<gpu::View> shadow_srv_;
    gpu::Ref<gpu::Texture> backs_;        // of a body with relief: where a look comes out of it
    gpu::Ref<gpu::View> backs_dsv_, backs_srv_;
    int backs_width_ = 0, backs_height_ = 0;
    gpu::Ref<gpu::Texture> thin_depth_;   // of the skin alone, as the lamp sees it
    gpu::Ref<gpu::View> thin_dsv_, thin_srv_;
    Target moments_, moments_temp_, contact_, contact_temp_;
    std::unique_ptr<Portrait> portrait_;
    std::unique_ptr<Swift> swift_;
    gpu::Ref<gpu::Shader> ps_fade_, ps_many_, ps_many_cloth_, ps_many_under_, ps_many_torn_, ps_many_cut_, ps_lit_relief_, ps_many_relief_, ps_many_relief_cut_, ps_dot_, ps_dots_moving_, ps_dots_still_;
    bool in_portrait_ = false;     // the last picture was one
    Canvas full_, small_;          // small_ is made with the first picture that moves
    Target enlarged_, large_;      // of FSR, before and after its sharpening
    int large_width_ = 0, large_height_ = 0;
    gpu::Ref<gpu::Texture> shown_;   // the last picture: of full_ or large_
    unsigned uv_edge_count_ = 0;

    Model model_;
    std::optional<Mesh> whole_mesh_;   // the model's own mesh while a level of detail is on the card
    std::vector<Lap> laps_;
    bool ticking_ = false;
    bool timing_ = false, first_time_ = true;   // the first picture of a mesh also brings it to the card: not counted
    double frame_ms_ = 0;
    bool away_ = false;
    bool loaded_ = false, painted_ = true;
    unsigned available_ = 0;
    struct OwnLook { std::vector<Material> materials; bool painted; unsigned available; std::size_t maps; };
    std::optional<OwnLook> own_look_;   // while a paint lies on it
    struct Fresh { int material, fresh, glow; DirectX::XMFLOAT3 emissive; };
    std::vector<Fresh> fresh_;          // what paint_light() changes
    std::vector<Texture> maps_;
    std::unique_ptr<HueCard> hues_;
    std::vector<Dyed> dyed_;           // by material, or empty
    std::vector<DirectX::XMFLOAT4X4> world_;
    std::vector<DirectX::XMFLOAT3X4> palette_;
    std::vector<DirectX::XMFLOAT4X4> shifts_;   // by object, or empty
    int posed_clip_ = -2;   // what the bone buffer and the shadow maps hold
    float posed_time_ = 0;
    unsigned posed_cloth_ = 0;     // 0: on the bones
    std::unique_ptr<Wardrobe> wardrobe_;   // only for a model with cloth
    gpu::Ref<gpu::Buffer> dressed_;    // its vertices, where they are now
    DirectX::XMFLOAT4 shadow_key_{0, 0, 0, 0};
    Hidden shadow_hidden_, uv_hidden_;
    DirectX::XMFLOAT4X4 light_{};
    DirectX::XMFLOAT4 floor_{0, 0, 0, 0};
    std::unique_ptr<Day> day_;
    std::filesystem::path ground_pictures_;
    bool meadow_ = false;
    DayShaders sunny_;
    std::shared_ptr<PhotoShaders> photo_shaders_;
    std::vector<char> dotted_;     // the draws of this picture that go through dots; empty outside of a portrait
    bool beside_dots_ = false;     // and there are others
    bool by_dots_ = false;         // stays when dotted_ is emptied after the picture
    std::unique_ptr<Dots> dots_;   // the last: its thread reads the mesh and makes buffers
};

}  // namespace catalog
