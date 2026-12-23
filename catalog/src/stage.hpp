// The set of a photograph, live: a perspective camera with a lens, free to move, in the light the path tracer measured.
// The files are written by Pipeline/screenshots/realtime.py. It draws on the card of the Renderer and never touches the model view.
#pragma once
#include "renderer.hpp"

#include <array>
#include <map>
#include <set>

namespace catalog {

struct Lens {   // metres, Z up
    DirectX::XMFLOAT3 at{0, -3, 1}, target{0, 0, 0};
    float mm = 50, stop = 8, focus = 3;   // of a frame 36 mm wide; focus: metres from the camera
    float light = 0;                      // stops over the light of the picture
    float distance() const;
    void turn(float yaw, float pitch);    // round the target, in radians; never upside down, never below the ground
    void move(float right, float up);     // both ends, by parts of the height of the frame
    void closer(float factor);              // the distance to the target times this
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
    std::vector<std::uint8_t> bytes;              // the blocks of the file
    std::size_t vertices = 0, vertices_size = 0, indices = 0, indices_size = 0, parts = 0, parts_size = 0, cube = 0, view = 0;
};
Set read_set(const std::filesystem::path& file);   // throws std::runtime_error with a plain message

class Stage {
public:
    explicit Stage(Renderer& renderer);
    std::set<std::string> loaded() const;         // the files that are on the card
    void open(Set&& set, std::map<std::string, Picture>&& pictures);   // with those of its files that are not on the card yet
    void close();
    bool is_open() const { return vertices_ != nullptr; }
    const Set& set() const { return set_; }
    ID3D11ShaderResourceView* draw(const Lens& lens, int width, int height);
    ID3D11Texture2D* drawn() const { return shown_.texture.Get(); }
    std::optional<float> distance_at(float x, float y);   // to what is seen there, 0 to 1 from the left and the top, in the last picture

private:
    struct Target { Com<ID3D11Texture2D> texture; Com<ID3D11RenderTargetView> rtv; Com<ID3D11ShaderResourceView> srv; int width = 0, height = 0; };
    Target target(int width, int height, DXGI_FORMAT format, int samples = 1);
    void resize(int width, int height);
    void pass(ID3D11PixelShader* shader, const Target& to, const Target& from, const Target* glow = nullptr);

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
    Target samples_, folded_, open_, shown_;
    std::vector<Target> glow_;
    Com<ID3D11Texture2D> depth_;
    Com<ID3D11DepthStencilView> dsv_;
    Set set_;
    std::map<std::string, Texture> textures_;   // by file: most are the same in every set of a model
};

}  // namespace catalog
