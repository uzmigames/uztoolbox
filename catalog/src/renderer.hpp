// The studio of the catalogue on Direct3D 11: one model on the card, drawn on request into a picture the window shows.
#pragma once
#include "model.hpp"

#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <optional>

namespace catalog {

template <class T> using Com = Microsoft::WRL::ComPtr<T>;

enum class Mode { Textured, Clay, Wire, Uv };
enum Map : unsigned { MapColor = 1, MapNormal = 2, MapOrm = 4, MapAo = 8, MapGlow = 16, MapAll = 31 };
enum class Side { Front, Quarter, Profile, Back };

struct Camera {   // orthographic, turning around a target
    DirectX::XMFLOAT3 target{0, 0, 0};
    float yaw = 0, pitch = 0, zoom = 1;
    float half_width = 1, half_height = 1;   // of the framed model, before zoom
    float extent(float aspect) const { return (half_height > half_width / aspect ? half_height : half_width / aspect) / zoom; }   // half height shown
    void frame(const Box& box, Side side);
    void fit(const Model& model, int clip, float time, int only = -1);   // the pose (or one draw of it) as this camera sees it fills the picture
    DirectX::XMFLOAT2 place(const DirectX::XMFLOAT3& point, float aspect) const;    // where it is seen, 0 to 1 from the left and from the top
    void XM_CALLCONV ray(float x, float y, float aspect, DirectX::XMVECTOR& from, DirectX::XMVECTOR& direction) const;   // through such a place
    bool operator==(const Camera& o) const {
        return target.x == o.target.x && target.y == o.target.y && target.z == o.target.z && yaw == o.yaw && pitch == o.pitch && zoom == o.zoom &&
               half_width == o.half_width && half_height == o.half_height;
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
    bool operator==(const View& o) const {
        return camera == o.camera && mode == o.mode && maps == o.maps && skeleton == o.skeleton && grid == o.grid && backdrop == o.backdrop && clip == o.clip && time == o.time && only == o.only &&
               uv_zoom == o.uv_zoom && uv_centre.x == o.uv_centre.x && uv_centre.y == o.uv_centre.y;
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
    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }

    void open(Model&& model, bool painted);   // releases the model on the card first
    void close();
    const Model* model() const { return loaded_ ? &model_ : nullptr; }
    void show_level(Model&& level);   // a level of detail in place of the open model's mesh: its bones, clips, maps and framing stay
    void show_whole();                // the model's own mesh again
    double frame_ms();                // what the card needed for the last measured picture; 0: not known yet
    unsigned maps() const { return available_; }        // which maps the model has
    const Texture* map_picture(const std::string& kind, const std::string& set, DirectX::XMFLOAT4& mask) const;

    // scale below 1: drawn that much smaller and brought to full size by FSR 1, for a picture that moves
    ID3D11ShaderResourceView* draw(const View& view, int width, int height, float scale = 1);
    Picture read_back(ID3D11Texture2D* texture);
    ID3D11Texture2D* drawn() const { return shown_.Get(); }

    Texture upload(const Picture& picture, Texel texel, bool mipmaps);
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
    Target target(int width, int height, DXGI_FORMAT format, int samples = 1);
    void resize(Canvas& canvas, int width, int height);
    void enlarge(const Canvas& from, int width, int height);   // into large_
    void upload_mesh();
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
    Com<ID3D11PixelShader> ps_lit_, ps_cutout_, ps_contact_, ps_moments_v_, ps_moments_h_, ps_blur_, ps_floor_, ps_line_, ps_picture_, ps_picture_ui_, ps_easu_, ps_rcas_;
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
    bool loaded_ = false, painted_ = true;
    unsigned available_ = 0;
    std::vector<Texture> maps_;
    std::vector<DirectX::XMFLOAT4X4> world_;
    std::vector<DirectX::XMFLOAT3X4> palette_;
    int posed_clip_ = -2;   // what the bone buffer and the shadow maps hold
    float posed_time_ = 0;
    DirectX::XMFLOAT4 shadow_key_{0, 0, 0, 0};
    DirectX::XMFLOAT4X4 light_{};
    DirectX::XMFLOAT4 floor_{0, 0, 0, 0};
};

}  // namespace catalog
