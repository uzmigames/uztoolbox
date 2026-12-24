// The set of a photograph, live: a perspective camera with a lens, free to move, in the light the path tracer measured.
// Sets that are finished come from Pipeline/screenshots/realtime.py, those that are put together here from compose.py; these are lit
// here too. It draws on the card of the Renderer and never touches the model view.
#pragma once
#include "live.hpp"
#include "renderer.hpp"

#include <array>
#include <map>
#include <set>

namespace catalog {

struct Lens {   // metres, Z up
    DirectX::XMFLOAT3 at{0, -3, 1}, target{0, 0, 0};
    float mm = 50, stop = 8, focus = 3;   // of a frame 36 mm wide; focus: metres from the camera
    float light = 0;                      // stops over the light of the picture
    float room = 7.5f;                    // how far from the middle of the set it may go
    float low = .05f;                     // the eye stays above this
    float distance() const;
    void turn(float yaw, float pitch);    // round the target, in radians; never upside down, never below the ground
    void move(float right, float up);     // both ends, by parts of the height of the frame
    void closer(float factor);              // the distance to the target times this
    void look(float yaw, float pitch);    // the eye stays where it is and looks elsewhere, in radians
    void walk(float ahead, float side, float up);   // metres along the ground, both ends
    void hold();                          // back inside the room
    bool operator==(const Lens& o) const;
};
Lens between(const Lens& a, const Lens& b, float t);   // 0 to 1, along the arc round the target

struct Set {   // as read; nothing of it is on the card yet
    struct Drawn { unsigned kind = 0; std::uint32_t first = 0, count = 0; int maps[4] = {-1, -1, -1, -1}; };
    struct Wanted { std::string file; Texel texel = Texel::Color; };
    std::string name, title;
    Lens lens;                                    // the one the picture was taken with
    float exposure = 0, saturation = 1, vignette = 0, bloom = 0, fog = 0;
    DirectX::XMFLOAT3 fog_colour{};
    DirectX::XMFLOAT4 matt[9]{}, steep{}, melt_edge{4.5f, 12, 0, 0};
    float cube_low = -10, cube_span = 16;
    int cube_side = 0;
    std::vector<std::array<int, 2>> round;        // the sizes of the view all round, from sharp to rough
    std::vector<Drawn> draws;
    std::vector<Wanted> textures;
    int grain = -1;
    std::shared_ptr<Live> live;                   // put together here and lit by Stage; without it the light was measured by the path tracer
    std::vector<std::uint8_t> bytes;              // the blocks of the file
    std::size_t vertices = 0, vertices_size = 0, indices = 0, indices_size = 0, parts = 0, parts_size = 0, cube = 0, view = 0;
};
// Throws std::runtime_error with a plain message. Root and glb, the model that stands in it, are for a live set only.
Set read_set(const std::filesystem::path& file, const std::filesystem::path& root = {}, const std::filesystem::path& glb = {});

struct FrameData;

class Stage {
public:
    explicit Stage(Renderer& renderer);
    std::set<std::string> loaded() const;         // the files that are on the card
    void open(Set&& set, std::map<std::string, Picture>&& pictures);   // with those of its files that are not on the card yet
    void close();
    bool is_open() const { return vertices_ != nullptr; }
    const Set& set() const { return set_; }
    ID3D11ShaderResourceView* draw(const Lens& lens, int width, int height, bool marked = false);   // marked: the chosen piece has a bright edge

    // A live set: its light is gathered round after round, so it is there at once and gets finer while nothing changes.
    static constexpr int kRounds = 96;
    Live* live() { return set_.live.get(); }
    bool refining() const { return set_.live && rounds_ < kRounds; }
    void refine(int rounds);
    void changed();                                   // what Live has moved goes to the card, and the light begins again
    void choose(int piece) { chosen_ = piece + 1; }   // -1: none; -2 and less: one of the actors
    int piece_at(const Lens& lens, float x, float y, int width, int height);   // -1: the room
    ID3D11Texture2D* drawn() const { return shown_.texture.Get(); }
    std::optional<float> distance_at(float x, float y);   // to what is seen there, 0 to 1 from the left and the top, in the last picture

private:
    struct Target { Com<ID3D11Texture2D> texture; Com<ID3D11RenderTargetView> rtv; Com<ID3D11ShaderResourceView> srv; int width = 0, height = 0; };
    Target target(int width, int height, DXGI_FORMAT format, int samples = 1);
    void resize(int width, int height);
    void pass(ID3D11PixelShader* shader, const Target& to, const Target& from, const Target* glow = nullptr);
    static DirectX::XMFLOAT4X4 seen_through(const Lens& lens, int width, int height);
    void draw_pieces(const FrameData& frame, bool with_model, int chosen);
    void open_measured();

    struct Shadow { Com<ID3D11DepthStencilView> dsv; Com<ID3D11ShaderResourceView> srv; int side = 0; };   // stage_light.cpp
    Shadow shadow(int side);
    void open_live();
    void prepare_light();
    void forget_light();
    void cast(unsigned which, const Shadow& into, bool open = false);
    void gather(unsigned which, const Shadow& from);
    void bounce(int lamp, int ray, float all, float reach);
    void one_round();
    void look_round();
    void light_beams();
    void draw_air(const Lens& lens);

    Renderer& renderer_;
    ID3D11Device* device_;
    ID3D11DeviceContext* context_;
    Com<ID3D11VertexShader> vs_set_, vs_whole_;
    Com<ID3D11PixelShader> ps_set_, ps_lens_, ps_bright_, ps_halve_, ps_double_, ps_finish_;
    Com<ID3D11InputLayout> layout_;
    Com<ID3D11Buffer> frame_, draw_, vertices_, indices_, parts_;
    Com<ID3D11ShaderResourceView> parts_view_, round_, cube_;
    Com<ID3D11SamplerState> tiling_, edge_, around_;
    Com<ID3D11RasterizerState> both_sides_;
    Com<ID3D11BlendState> opaque_, added_;
    Com<ID3D11DepthStencilState> depth_on_, depth_off_;
    Target samples_, folded_, open_, shown_, air_;   // air_: the light that hangs in it, at half the size
    std::vector<Target> glow_;
    Com<ID3D11Texture2D> depth_;
    Com<ID3D11DepthStencilView> dsv_;

    Com<ID3D11VertexShader> vs_cast_;
    Com<ID3D11ComputeShader> cs_gather_, cs_bounce_, cs_forget_;
    Com<ID3D11PixelShader> ps_round_, ps_smaller_, ps_rough_, ps_pick_, ps_air_;
    Com<ID3D11InputLayout> cast_layout_;
    Com<ID3D11SamplerState> nearer_;
    Com<ID3D11Buffer> round_data_, look_data_, casts_, places_, points_, gathered_, shining_, beams_, air_data_;
    Com<ID3D11ShaderResourceView> casts_view_, places_view_, points_view_, gathered_view_, shining_view_, sides_view_;
    Com<ID3D11UnorderedAccessView> casts_to_, gathered_to_;
    Shadow shadow_, small_shadow_, beam_shadows_[4];
    Com<ID3D11ShaderResourceView> beams_view_;
    std::vector<Com<ID3D11RenderTargetView>> sides_;
    Com<ID3D11DepthStencilView> sides_depth_;
    std::vector<Target> mirrors_;               // round_, one for every roughness
    Target few_;                                // the same small, for the rough ones and for the matt light
    std::vector<Lamp> lamps_;
    int rounds_ = 0, chosen_ = 0, beam_count_ = 0, air_count_ = 0;

    Set set_;
    std::map<std::string, Texture> textures_;   // by file: most are the same in every set of a model
};

}  // namespace catalog
