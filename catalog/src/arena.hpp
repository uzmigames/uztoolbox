// The picture of the player animations: a skinned body on a test ground, by day or on a dark stage. It shares the device of the studio and nothing else.
#pragma once
#include "blockout.hpp"
#include "motion.hpp"
#include "play.hpp"
#include "renderer.hpp"

#include <map>
#include <string>

namespace catalog {

class Arena {
public:
    explicit Arena(Renderer& renderer);
    void set_body(const Skeleton& skeleton, const BodyMesh& body, const std::map<std::string, Picture>& maps);
    void set_world(const Blockout& world);
    struct Shot { Eye eye; Vec3 focus; bool stage = false; bool body = true; };   // focus: where the body stands, for its shadows
    ID3D11ShaderResourceView* draw(const Shot& shot, const std::vector<Matrix34>& bones, int width, int height);
    ID3D11Texture2D* drawn() const { return shown_.texture.Get(); }

private:
    struct Target { Com<ID3D11Texture2D> texture; Com<ID3D11RenderTargetView> rtv; Com<ID3D11ShaderResourceView> srv; };
    Target target(int width, int height, DXGI_FORMAT format, int samples);
    void resize(int width, int height);
    Renderer* renderer_;
    Com<ID3D11VertexShader> vs_world_, vs_world_shadow_, vs_body_, vs_body_shadow_, vs_all_;
    Com<ID3D11PixelShader> ps_world_, ps_body_, ps_behind_, ps_near_, ps_show_;
    Com<ID3D11InputLayout> world_layout_, body_layout_;
    Com<ID3D11Buffer> frame_, bones_, body_vertices_, body_indices_, world_vertices_, world_indices_;
    Com<ID3D11ShaderResourceView> bones_view_, shadow_view_, depth_view_;
    Com<ID3D11Texture2D> shadow_, depth_;
    Com<ID3D11DepthStencilView> shadow_to_[2], depth_to_;
    Com<ID3D11SamplerState> repeat_, compare_, clamp_;
    Com<ID3D11RasterizerState> solid_, casting_;
    Com<ID3D11DepthStencilState> depth_on_, depth_last_, depth_off_;
    Target light_, resolved_, near_, shown_;
    Texture colour_, normal_, orm_;
    UINT body_count_ = 0, world_count_ = 0;
    int width_ = 0, height_ = 0;
    float edge_ = 60;
};

// Where a place is seen in the picture, in pixels; false: behind the eye.
bool seen_at(const Eye& eye, const Vec3& place, float width, float height, float& x, float& y);

}  // namespace catalog
