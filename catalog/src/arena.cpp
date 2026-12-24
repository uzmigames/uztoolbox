#include "arena.hpp"
#include "renderer_tools.hpp"

#include "shaders/PSBehind.h"
#include "shaders/PSBody.h"
#include "shaders/PSNear.h"
#include "shaders/PSShow.h"
#include "shaders/PSWorld.h"
#include "shaders/VSAll.h"
#include "shaders/VSBody.h"
#include "shaders/VSBodyShadow.h"
#include "shaders/VSWorld.h"
#include "shaders/VSWorldShadow.h"

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadow = 2048;
constexpr float kNearReach = 2.6f, kFarReach = 34, kNear = .08f, kFar = 420;

struct ArenaFrame {
    XMFLOAT4X4 view_proj, sun_near, sun_far;
    Vec3 eye; float stage;
    Vec3 sun; float edge;
    XMFLOAT4 right, up, ahead;
    XMFLOAT2 size; float near_reach, far_reach;
    Vec3 focus; float near_plane;
    float far_plane, normal_way, ao_reach, body_only;
};
static_assert(sizeof(ArenaFrame) % 16 == 0);

XMVECTOR vec(const Vec3& v) { return XMVectorSet(v.x, v.y, v.z, 0); }

struct Basis { Vec3 ahead, right, up; };
Basis basis(const Eye& e) {
    const Vec3 ahead = unit(e.to - e.at), right = unit(cross(ahead, {0, 1, 0}));
    return {ahead, right, cross(right, ahead)};
}

}  // namespace

bool seen_at(const Eye& eye, const Vec3& place, float width, float height, float& x, float& y) {
    const auto b = basis(eye);
    const Vec3 to = place - eye.at;
    const float deep = dot(to, b.ahead);
    if (deep < .05f) return false;
    const float tall = std::tan(eye.fov * .00872664626f) * deep;
    x = width * .5f + dot(to, b.right) / tall * height * .5f;
    y = height * .5f - dot(to, b.up) / tall * height * .5f;
    return true;
}

Arena::Arena(Renderer& renderer) : renderer_(&renderer) {
    auto* d = renderer.device();
    const auto vs = [&](const auto& code, Com<ID3D11VertexShader>& to) { check(d->CreateVertexShader(code, sizeof code, nullptr, &to), "vertex shader"); };
    const auto ps = [&](const auto& code, Com<ID3D11PixelShader>& to) { check(d->CreatePixelShader(code, sizeof code, nullptr, &to), "pixel shader"); };
    vs(g_VSWorld, vs_world_); vs(g_VSWorldShadow, vs_world_shadow_); vs(g_VSBody, vs_body_); vs(g_VSBodyShadow, vs_body_shadow_); vs(g_VSAll, vs_all_);
    ps(g_PSWorld, ps_world_); ps(g_PSBody, ps_body_); ps(g_PSBehind, ps_behind_); ps(g_PSNear, ps_near_); ps(g_PSShow, ps_show_);
    const D3D11_INPUT_ELEMENT_DESC world[] = {{"PLACE", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
                                              {"COLOUR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0}},
        body[] = {{"PLACE", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
                  {"UV", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0}, {"BONES", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
                  {"WEIGHTS", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    static_assert(sizeof(BodyMesh::Vertex) == 36 && sizeof(Blockout::Vertex) == 36);
    check(d->CreateInputLayout(world, 3, g_VSWorld, sizeof g_VSWorld, &world_layout_), "input layout");
    check(d->CreateInputLayout(body, 5, g_VSBody, sizeof g_VSBody, &body_layout_), "input layout");
    frame_ = buffer(d, sizeof(ArenaFrame), D3D11_BIND_CONSTANT_BUFFER, nullptr);

    const CD3D11_TEXTURE2D_DESC shadow(DXGI_FORMAT_R32_TYPELESS, kShadow, kShadow, 2, 1, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
    check(d->CreateTexture2D(&shadow, nullptr, &shadow_), "no memory for the shadows");
    for (UINT i = 0; i < 2; ++i) {
        const CD3D11_DEPTH_STENCIL_VIEW_DESC to(D3D11_DSV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_D32_FLOAT, 0, i, 1);
        check(d->CreateDepthStencilView(shadow_.Get(), &to, &shadow_to_[i]), "shadow view");
    }
    const CD3D11_SHADER_RESOURCE_VIEW_DESC read(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_R32_FLOAT, 0, 1, 0, 2);
    check(d->CreateShaderResourceView(shadow_.Get(), &read, &shadow_view_), "shadow view");

    CD3D11_SAMPLER_DESC s{CD3D11_DEFAULT{}};
    s.Filter = D3D11_FILTER_ANISOTROPIC; s.MaxAnisotropy = 8;
    s.AddressU = s.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    check(d->CreateSamplerState(&s, &repeat_), "sampler");
    s = CD3D11_SAMPLER_DESC(CD3D11_DEFAULT{});
    check(d->CreateSamplerState(&s, &clamp_), "sampler");
    s.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; s.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    check(d->CreateSamplerState(&s, &compare_), "sampler");
    CD3D11_RASTERIZER_DESC r{CD3D11_DEFAULT{}};
    r.FrontCounterClockwise = TRUE; r.MultisampleEnable = TRUE;
    check(d->CreateRasterizerState(&r, &solid_), "rasterizer");
    r.CullMode = D3D11_CULL_NONE; r.DepthBias = 40; r.SlopeScaledDepthBias = 2; r.DepthClipEnable = FALSE;
    check(d->CreateRasterizerState(&r, &casting_), "rasterizer");
    CD3D11_DEPTH_STENCIL_DESC z{CD3D11_DEFAULT{}};
    check(d->CreateDepthStencilState(&z, &depth_on_), "depth");
    z.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; z.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    check(d->CreateDepthStencilState(&z, &depth_last_), "depth");
    z.DepthEnable = FALSE;
    check(d->CreateDepthStencilState(&z, &depth_off_), "depth");
}

void Arena::set_body(const Skeleton& skeleton, const BodyMesh& body, const std::map<std::string, Picture>& maps) {
    auto* d = renderer_->device();
    body_vertices_ = buffer(d, body.vertices.size() * sizeof(BodyMesh::Vertex), D3D11_BIND_VERTEX_BUFFER, body.vertices.data());
    body_indices_ = buffer(d, body.indices.size() * 4, D3D11_BIND_INDEX_BUFFER, body.indices.data());
    body_count_ = static_cast<UINT>(body.indices.size());
    bones_ = buffer(d, skeleton.names.size() * sizeof(Matrix34), D3D11_BIND_SHADER_RESOURCE, nullptr, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Matrix34));
    check(d->CreateShaderResourceView(bones_.Get(), nullptr, &bones_view_), "bones");
    colour_ = renderer_->upload(maps.at("colour"), Texel::Color, true);
    normal_ = renderer_->upload(maps.at("normal"), Texel::Normal, true);
    orm_ = renderer_->upload(maps.at("orm"), Texel::Data, true);
}

void Arena::set_world(const Blockout& world) {
    std::vector<Blockout::Vertex> v;
    std::vector<std::uint32_t> i;
    world.mesh(v, i);
    const auto n = static_cast<std::uint32_t>(v.size());
    const Vec3 ground{-1, -1, -1};   // the shader knows it by that
    for (const auto& [x, z] : {std::pair{-1.f, -1.f}, {-1.f, 1.f}, {1.f, 1.f}, {1.f, -1.f}}) v.push_back({{x * 380, 0, z * 380}, {0, 1, 0}, ground});
    for (const std::uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) i.push_back(n + k);
    auto* d = renderer_->device();
    world_vertices_ = buffer(d, v.size() * sizeof v[0], D3D11_BIND_VERTEX_BUFFER, v.data());
    world_indices_ = buffer(d, i.size() * 4, D3D11_BIND_INDEX_BUFFER, i.data());
    world_count_ = static_cast<UINT>(i.size());
    edge_ = world.edge;
}

Arena::Target Arena::target(int width, int height, DXGI_FORMAT format, int samples) {
    Target t;
    const CD3D11_TEXTURE2D_DESC d(format, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, samples);
    check(renderer_->device()->CreateTexture2D(&d, nullptr, &t.texture), "no memory for a picture");
    check(renderer_->device()->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv), "picture");
    check(renderer_->device()->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv), "picture");
    return t;
}

void Arena::resize(int width, int height) {
    if (width == width_ && height == height_) return;
    width_ = width; height_ = height;
    light_ = target(width, height, DXGI_FORMAT_R11G11B10_FLOAT, kSamples);
    resolved_ = target(width, height, DXGI_FORMAT_R11G11B10_FLOAT, 1);
    near_ = target((width + 1) / 2, (height + 1) / 2, DXGI_FORMAT_R16G16_FLOAT, 1);
    shown_ = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1);
    auto* d = renderer_->device();
    const CD3D11_TEXTURE2D_DESC depth(DXGI_FORMAT_R32_TYPELESS, width, height, 1, 1, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, kSamples);
    check(d->CreateTexture2D(&depth, nullptr, &depth_), "no memory for a picture");
    const CD3D11_DEPTH_STENCIL_VIEW_DESC to(D3D11_DSV_DIMENSION_TEXTURE2DMS, DXGI_FORMAT_D32_FLOAT);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC from(D3D11_SRV_DIMENSION_TEXTURE2DMS, DXGI_FORMAT_R32_FLOAT);
    check(d->CreateDepthStencilView(depth_.Get(), &to, &depth_to_), "depth");
    check(d->CreateShaderResourceView(depth_.Get(), &from, &depth_view_), "depth");
}

ID3D11ShaderResourceView* Arena::draw(const Shot& shot, const std::vector<Matrix34>& bones, int width, int height) {
    resize(width, height);
    auto* c = renderer_->context();
    c->ClearState();
    const auto b = basis(shot.eye);
    const float tall = std::tan(shot.eye.fov * .00872664626f), wide = tall * width / height;
    ArenaFrame f{};
    const auto view = XMMatrixLookAtRH(vec(shot.eye.at), vec(shot.eye.to), XMVectorSet(0, 1, 0, 0));
    XMStoreFloat4x4(&f.view_proj, view * XMMatrixPerspectiveRH(2 * wide * kNear, 2 * tall * kNear, kNear, kFar));
    f.sun = unit(shot.stage ? Vec3{.62f, 1.05f, .85f} : Vec3{.55f, .95f, -.42f});
    const Vec3 centre = shot.focus + Vec3{0, .9f, 0};
    const auto light = [&](float reach) {   // moves in steps of a texel, so that its edges do not crawl
        const auto turn = XMMatrixLookToRH(XMVectorZero(), vec(f.sun * -1), XMVectorSet(0, 0, 1, 0));
        XMFLOAT3 at;
        XMStoreFloat3(&at, XMVector3Transform(vec(centre), turn));
        const float texel = reach * 2 / kShadow;
        at.x = std::floor(at.x / texel) * texel;
        at.y = std::floor(at.y / texel) * texel;
        return turn * XMMatrixTranslation(-at.x, -at.y, -at.z) * XMMatrixOrthographicRH(reach * 2, reach * 2, -reach * 1.5f - 4, reach * 1.5f + 4);
    };
    XMStoreFloat4x4(&f.sun_near, light(kNearReach));
    XMStoreFloat4x4(&f.sun_far, light(kFarReach));
    f.eye = shot.eye.at;
    f.stage = shot.stage ? 1.f : 0.f;
    f.edge = edge_;
    f.right = {b.right.x, b.right.y, b.right.z, wide};
    f.up = {b.up.x, b.up.y, b.up.z, tall};
    f.ahead = {b.ahead.x, b.ahead.y, b.ahead.z, 0};
    f.size = {static_cast<float>(width), static_cast<float>(height)};
    f.near_reach = kNearReach; f.far_reach = kFarReach;
    f.focus = shot.focus;
    f.near_plane = kNear; f.far_plane = kFar;
    f.normal_way = 1; f.ao_reach = .5f;
    const bool body = shot.body && body_count_ && !bones.empty();
    if (body) put(c, bones_.Get(), bones.data(), bones.size());

    ID3D11Buffer* constants = frame_.Get();
    c->VSSetConstantBuffers(0, 1, &constants);
    c->PSSetConstantBuffers(0, 1, &constants);
    c->VSSetShaderResources(0, 1, bones_view_.GetAddressOf());
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = 36, none = 0;
    const auto draw_world = [&](ID3D11VertexShader* vs) {
        c->IASetInputLayout(world_layout_.Get());
        c->IASetVertexBuffers(0, 1, world_vertices_.GetAddressOf(), &stride, &none);
        c->IASetIndexBuffer(world_indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
        c->VSSetShader(vs, nullptr, 0);
        c->DrawIndexed(world_count_, 0, 0);
    };
    const auto draw_body = [&](ID3D11VertexShader* vs) {
        if (!body) return;
        c->IASetInputLayout(body_layout_.Get());
        c->IASetVertexBuffers(0, 1, body_vertices_.GetAddressOf(), &stride, &none);
        c->IASetIndexBuffer(body_indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
        c->VSSetShader(vs, nullptr, 0);
        c->DrawIndexed(body_count_, 0, 0);
    };
    const auto viewport = [&](int w, int h) { const CD3D11_VIEWPORT v(0.f, 0.f, static_cast<float>(w), static_cast<float>(h)); c->RSSetViewports(1, &v); };

    viewport(kShadow, kShadow);
    c->RSSetState(casting_.Get());
    c->OMSetDepthStencilState(depth_on_.Get(), 0);
    for (int i = 0; i < 2; ++i) {   // near, then far
        f.body_only = i ? 0.f : 1.f;
        put(c, frame_.Get(), &f, 1);
        c->OMSetRenderTargets(0, nullptr, shadow_to_[i].Get());
        c->ClearDepthStencilView(shadow_to_[i].Get(), D3D11_CLEAR_DEPTH, 1, 0);
        draw_world(vs_world_shadow_.Get());
        draw_body(vs_body_shadow_.Get());
    }

    viewport(width, height);
    c->RSSetState(solid_.Get());
    c->OMSetRenderTargets(1, light_.rtv.GetAddressOf(), depth_to_.Get());
    c->ClearDepthStencilView(depth_to_.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    ID3D11ShaderResourceView* const maps[] = {colour_.view.Get(), normal_.view.Get(), orm_.view.Get(), shadow_view_.Get()};
    c->PSSetShaderResources(1, 4, maps);
    ID3D11SamplerState* const samplers[] = {repeat_.Get(), compare_.Get(), clamp_.Get()};
    c->PSSetSamplers(0, 3, samplers);
    c->PSSetShader(ps_body_.Get(), nullptr, 0);
    draw_body(vs_body_.Get());
    c->PSSetShader(ps_world_.Get(), nullptr, 0);
    draw_world(vs_world_.Get());
    const auto whole = [&](ID3D11PixelShader* ps) {
        c->IASetInputLayout(nullptr);
        c->RSSetState(nullptr);   // it goes round the other way than the blocks
        c->VSSetShader(vs_all_.Get(), nullptr, 0);
        c->PSSetShader(ps, nullptr, 0);
        c->Draw(3, 0);
    };
    c->OMSetDepthStencilState(depth_last_.Get(), 0);
    whole(ps_behind_.Get());

    c->OMSetRenderTargets(0, nullptr, nullptr);
    c->ResolveSubresource(resolved_.texture.Get(), 0, light_.texture.Get(), 0, DXGI_FORMAT_R11G11B10_FLOAT);
    c->OMSetDepthStencilState(depth_off_.Get(), 0);
    c->PSSetShaderResources(5, 1, depth_view_.GetAddressOf());
    viewport((width + 1) / 2, (height + 1) / 2);
    c->OMSetRenderTargets(1, near_.rtv.GetAddressOf(), nullptr);
    whole(ps_near_.Get());
    viewport(width, height);
    c->OMSetRenderTargets(1, shown_.rtv.GetAddressOf(), nullptr);
    c->PSSetShaderResources(6, 1, resolved_.srv.GetAddressOf());
    c->PSSetShaderResources(7, 1, near_.srv.GetAddressOf());
    whole(ps_show_.Get());
    c->ClearState();
    return shown_.srv.Get();
}

}  // namespace catalog
