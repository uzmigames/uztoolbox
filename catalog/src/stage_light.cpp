// The light of a live set. Round after round every lamp shines from another point of its face, with a shadow of its own, and a few of
// its rays go on from where they land; the shaders add up what falls on every corner (stage.hlsl). Watts as in Blender: a lamp of P
// watts and area A shines with P / (pi A), narrowed by its spread as Cycles does it; a flame with P / (4 pi) to all sides.
#include "stage_data.hpp"

#include "shaders/CSBounce.h"
#include "shaders/CSForget.h"
#include "shaders/CSGather.h"
#include "shaders/PSAir.h"
#include "shaders/PSPick.h"
#include "shaders/PSRound.h"
#include "shaders/PSRough.h"
#include "shaders/PSSmaller.h"
#include "shaders/VSCast.h"

#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadow = 2048, kSmallShadow = 1024, kSide = 256, kBounces = 3, kMostLamps = 48;
constexpr float kMatte[3] = {.075f, .070f, .070f};                     // how much of the light the stones of a set give back, by colour
constexpr float kRough[] = {0, .12f, .28f, .45f, .62f, .8f, 1};       // as in mirrored() of stage.hlsl

struct Cast { XMFLOAT3 at; float reach; XMFLOAT3 right; unsigned form; XMFLOAT3 up; float edge; XMFLOAT3 dir; float even; XMFLOAT3 colour; float pad; };
struct RoundData { unsigned which = 0, count = 0, side = 0, casters = 0; XMFLOAT2 lands{}; float pad[2]{}; XMFLOAT4 matte{}; };
struct Shining { XMFLOAT3 at; float radius; XMFLOAT3 dir; float edge; XMFLOAT3 colour; float even; };
struct LookData { XMFLOAT4 middle{}; unsigned shinings = 0; float rough = 0; float pad[2]{}; };
struct AirData { XMFLOAT3 ahead; float thick; XMFLOAT3 across; unsigned beams; XMFLOAT3 above; unsigned all; };
struct Place { std::uint32_t part, light; int piece; };
struct Gathered { XMFLOAT4 light, way; };

float part(double x) { return static_cast<float>(x - std::floor(x)); }
XMFLOAT3 XM_CALLCONV three(FXMVECTOR v) { XMFLOAT3 f; XMStoreFloat3(&f, v); return f; }
float bright(const XMFLOAT3& c) { return c.x * .2126f + c.y * .7152f + c.z * .0722f; }
float strength(const Lamp& l) { return l.power * bright(l.colour); }

struct Edge { float tangent = 0, even = 1; };   // of the angle a lamp holds its light in
Edge edge_of(const Lamp& l) {
    if (l.round() || l.spread >= 179) return {};
    const float half = XMConvertToRadians(std::max(l.spread, 2.f)) / 2, t = std::tan(half);
    return {t, 1 / (t - half)};
}

Cast XM_CALLCONV cast_of(const Lamp& l, FXMVECTOR towards, float out, float round) {   // from a point of its face, `out` of its middle
    const XMVECTOR dir = XMVector3Normalize(towards);
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(std::abs(XMVectorGetZ(dir)) < .98f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(1, 0, 0, 0), dir)), up = XMVector3Cross(dir, right);
    const auto edge = edge_of(l);
    Cast c{};
    c.at = three(XMLoadFloat3(&l.at) + right * (out * std::cos(round)) + up * (out * std::sin(round)));
    c.right = three(right);
    c.up = three(up);
    c.dir = three(dir);
    c.form = l.round() ? 1 : 0;
    c.reach = 1 / std::tan(XMConvertToRadians(l.round() ? 120.f : std::clamp(l.spread, 6.f, 150.f)) / 2);
    c.edge = edge.tangent;
    c.even = edge.even;
    c.colour = {l.colour.x * l.power, l.colour.y * l.power, l.colour.z * l.power};
    return c;
}

template <class T> Com<ID3D11Buffer> list(ID3D11Device* device, std::size_t count, const T* data, UINT bind = D3D11_BIND_SHADER_RESOURCE) {   // one that can change
    const D3D11_BUFFER_DESC d{static_cast<UINT>(count * sizeof(T)), D3D11_USAGE_DEFAULT, bind, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(T)};
    const D3D11_SUBRESOURCE_DATA from{data, 0, 0};
    Com<ID3D11Buffer> out;
    check(device->CreateBuffer(&d, data ? &from : nullptr, &out), "no memory for the light");
    return out;
}
template <class T> void put(ID3D11DeviceContext* context, ID3D11Buffer* to, std::size_t first, std::size_t count, const T* data) {
    if (!count) return;
    const D3D11_BOX box{static_cast<UINT>(first * sizeof(T)), 0, 0, static_cast<UINT>((first + count) * sizeof(T)), 1, 1};
    context->UpdateSubresource(to, 0, &box, data, 0, 0);
}

}  // namespace

void Stage::prepare_light() {
#define SHADER(kind, member, name) check(device_->Create##kind##Shader(g_##name, sizeof(g_##name), nullptr, &member), "shader " #name)
    SHADER(Vertex, vs_cast_, VSCast);
    SHADER(Compute, cs_gather_, CSGather); SHADER(Compute, cs_bounce_, CSBounce); SHADER(Compute, cs_forget_, CSForget);
    SHADER(Pixel, ps_round_, PSRound); SHADER(Pixel, ps_smaller_, PSSmaller); SHADER(Pixel, ps_rough_, PSRough); SHADER(Pixel, ps_pick_, PSPick);
    SHADER(Pixel, ps_air_, PSAir);
#undef SHADER
    const D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    check(device_->CreateInputLayout(layout, ARRAYSIZE(layout), g_VSCast, sizeof(g_VSCast), &cast_layout_), "set layout");
    round_data_ = buffer(device_, sizeof(RoundData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    look_data_ = buffer(device_, sizeof(LookData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    air_data_ = buffer(device_, sizeof(AirData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    const D3D11_SAMPLER_DESC s{D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_LESS_EQUAL, {}, 0, 0};
    check(device_->CreateSamplerState(&s, &nearer_), "sampler");
}

void Stage::forget_light() {
    casts_.Reset(); places_.Reset(); points_.Reset(); gathered_.Reset(); shining_.Reset();
    casts_view_.Reset(); places_view_.Reset(); points_view_.Reset(); gathered_view_.Reset(); shining_view_.Reset(); sides_view_.Reset();
    casts_to_.Reset(); gathered_to_.Reset();
    shadow_ = small_shadow_ = {};
    for (auto& s : beam_shadows_) s = {};
    beams_.Reset();
    beams_view_.Reset();
    beam_count_ = air_count_ = 0;
    sides_.clear();
    sides_depth_.Reset();
    mirrors_.clear();
    few_ = {};
    lamps_.clear();
    rounds_ = chosen_ = 0;
}

Stage::Shadow Stage::shadow(int side) {
    const D3D11_TEXTURE2D_DESC d{static_cast<UINT>(side), static_cast<UINT>(side), 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    Com<ID3D11Texture2D> t;
    Shadow out;
    out.side = side;
    check(device_->CreateTexture2D(&d, nullptr, &t), "no memory for the shadows");
    const CD3D11_DEPTH_STENCIL_VIEW_DESC to(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC from(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT);
    check(device_->CreateDepthStencilView(t.Get(), &to, &out.dsv), "shadows");
    check(device_->CreateShaderResourceView(t.Get(), &from, &out.srv), "shadows");
    return out;
}

void Stage::open_live() {
    auto& l = *set_.live;
    const D3D11_BUFFER_DESC v{static_cast<UINT>(l.vertices.size() * sizeof(SetVertex)), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA from{l.vertices.data(), 0, 0};
    check(device_->CreateBuffer(&v, &from, &vertices_), "no memory for the set");
    indices_ = buffer(device_, l.indices.size() * 4, D3D11_BIND_INDEX_BUFFER, l.indices.data());
    std::vector<Place> at;
    for (const auto& p : l.placed) at.push_back({p.part, p.light, l.of_piece[p.part]});
    constexpr UINT both = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    parts_ = list(device_, l.parts.size(), l.parts.data());
    places_ = list(device_, at.size(), at.data());
    points_ = list(device_, l.points.size(), l.points.data());
    casts_ = list<Cast>(device_, 2, nullptr, both);
    gathered_ = list<Gathered>(device_, l.points.size(), nullptr, both);
    shining_ = list<Shining>(device_, kMostLamps, nullptr);
    beams_ = list<Cast>(device_, kMostLamps, nullptr);
    const auto view = [&](const Com<ID3D11Buffer>& of, Com<ID3D11ShaderResourceView>& to) { check(device_->CreateShaderResourceView(of.Get(), nullptr, to.ReleaseAndGetAddressOf()), "light"); };
    view(parts_, parts_view_);
    view(places_, places_view_);
    view(points_, points_view_);
    view(casts_, casts_view_);
    view(gathered_, gathered_view_);
    view(shining_, shining_view_);
    view(beams_, beams_view_);
    check(device_->CreateUnorderedAccessView(casts_.Get(), nullptr, &casts_to_), "light");
    check(device_->CreateUnorderedAccessView(gathered_.Get(), nullptr, &gathered_to_), "light");
    shadow_ = shadow(kShadow);
    small_shadow_ = shadow(kSmallShadow);

    const D3D11_TEXTURE2D_DESC six{kSide, kSide, 1, 6, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    Com<ID3D11Texture2D> sides, deep, flat;
    check(device_->CreateTexture2D(&six, nullptr, &sides), "no memory for the reflections");
    check(device_->CreateShaderResourceView(sides.Get(), nullptr, &sides_view_), "reflections");
    for (UINT k = 0; k < 6; ++k) {
        const CD3D11_RENDER_TARGET_VIEW_DESC one(D3D11_RTV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, k, 1);
        Com<ID3D11RenderTargetView> to;
        check(device_->CreateRenderTargetView(sides.Get(), &one, &to), "reflections");
        sides_.push_back(to);
    }
    const D3D11_TEXTURE2D_DESC z{kSide, kSide, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    check(device_->CreateTexture2D(&z, nullptr, &deep), "no memory for the reflections");
    check(device_->CreateDepthStencilView(deep.Get(), nullptr, &sides_depth_), "reflections");
    const D3D11_TEXTURE2D_DESC all{static_cast<UINT>(set_.round[0][0]), static_cast<UINT>(set_.round[0][1]), static_cast<UINT>(set_.round.size()), 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {1, 0},
                                   D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    check(device_->CreateTexture2D(&all, nullptr, &flat), "no memory for the reflections");
    check(device_->CreateShaderResourceView(flat.Get(), nullptr, round_.ReleaseAndGetAddressOf()), "reflections");
    for (UINT k = 0; k < all.MipLevels; ++k) {
        Target t;
        t.texture = flat;
        t.width = set_.round[k][0];
        t.height = set_.round[k][1];
        const CD3D11_RENDER_TARGET_VIEW_DESC to(D3D11_RTV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R16G16B16A16_FLOAT, k);
        const CD3D11_SHADER_RESOURCE_VIEW_DESC level(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R16G16B16A16_FLOAT, k, 1);
        check(device_->CreateRenderTargetView(flat.Get(), &to, &t.rtv), "reflections");
        check(device_->CreateShaderResourceView(flat.Get(), &level, &t.srv), "reflections");
        mirrors_.push_back(t);
    }
    few_ = target(128, 64, DXGI_FORMAT_R16G16B16A16_FLOAT);
}

void Stage::changed() {
    if (!is_open() || !set_.live) return;
    auto& l = *set_.live;
    for (const auto& s : l.new_vertices) put(context_, vertices_.Get(), s.first, s.count, l.vertices.data() + s.first);
    for (const auto& s : l.new_points) put(context_, points_.Get(), s.first, s.count, l.points.data() + s.first);
    put(context_, parts_.Get(), 0, l.parts.size(), l.parts.data());
    l.clean();
    rounds_ = 0;
}

void Stage::cast(unsigned which, const Shadow& s, bool open) {   // the shadows as that one sees them; open: the walls of a house let it through
    ID3D11ShaderResourceView* none[1] = {};
    context_->CSSetShaderResources(14, 1, none);
    context_->OMSetRenderTargets(0, nullptr, s.dsv.Get());
    context_->ClearDepthStencilView(s.dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    const D3D11_VIEWPORT port{0, 0, static_cast<float>(s.side), static_cast<float>(s.side), 0, 1};
    context_->RSSetViewports(1, &port);
    RoundData r;
    r.which = which;
    context_->UpdateSubresource(round_data_.Get(), 0, nullptr, &r, 0, 0);
    ID3D11Buffer* constants[] = {frame_.Get(), draw_.Get(), round_data_.Get()};
    context_->VSSetConstantBuffers(0, 3, constants);
    ID3D11ShaderResourceView* in[] = {places_view_.Get(), nullptr, casts_view_.Get()};
    context_->VSSetShaderResources(0, 1, parts_view_.GetAddressOf());
    context_->VSSetShaderResources(10, 3, in);
    const UINT stride = kVertex, offset = 0;
    context_->IASetInputLayout(cast_layout_.Get());
    context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context_->IASetIndexBuffer(indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->VSSetShader(vs_cast_.Get(), nullptr, 0);
    context_->PSSetShader(nullptr, nullptr, 0);
    context_->RSSetState(both_sides_.Get());
    context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    for (const auto& b : set_.live->batches) {
        if (b.kind == 5 || b.kind == 7 || b.kind == 8 || (open && b.shell)) continue;   // melt, embers and ash throw no shadow
        DrawData d;
        d.first = b.first;
        context_->UpdateSubresource(draw_.Get(), 0, nullptr, &d, 0, 0);
        context_->DrawIndexedInstanced(b.range.count, b.count, b.range.first, static_cast<INT>(b.range.base), 0);
    }
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->VSSetShaderResources(12, 1, none);
}

void Stage::gather(unsigned which, const Shadow& s) {   // adds its light to every corner it reaches
    RoundData r;
    r.which = which;
    r.count = static_cast<unsigned>(set_.live->points.size());
    r.side = static_cast<unsigned>(s.side);
    context_->UpdateSubresource(round_data_.Get(), 0, nullptr, &r, 0, 0);
    ID3D11ShaderResourceView *in[] = {casts_view_.Get(), points_view_.Get(), s.srv.Get()}, *none[3] = {};
    ID3D11UnorderedAccessView *to = gathered_to_.Get(), *nowhere = nullptr;
    context_->CSSetConstantBuffers(2, 1, round_data_.GetAddressOf());
    context_->CSSetSamplers(3, 1, nearer_.GetAddressOf());
    context_->CSSetShaderResources(12, 3, in);
    context_->CSSetUnorderedAccessViews(0, 1, &to, nullptr);
    context_->CSSetShader(cs_gather_.Get(), nullptr, 0);
    context_->Dispatch((r.count + 63) / 64, 1, 1);
    context_->CSSetUnorderedAccessViews(0, 1, &nowhere, nullptr);
    context_->CSSetShaderResources(12, 3, none);
}

void Stage::bounce(int lamp, int ray, float all, float reach) {   // one ray of the lamp in casts_[0] goes on from where it lands, into casts_[1]
    const auto& l = lamps_[lamp];
    const float held = edge_of(l).tangent;
    RoundData r;
    r.side = kShadow;
    for (int n = 0; n < 200; ++n) {   // more of them where it shines more
        const double s = rounds_ * 131.0 + ray * 17.0 + n + 1;
        const float x = part(s * .7548776662) * 2 - 1, y = part(s * .5698402910) * 2 - 1, t = std::hypot(x, y) / reach, cosine = 1 / std::sqrt(1 + t * t);
        const float likely = l.round() ? (cosine > .5f ? cosine * cosine * cosine : 0) : (held > 0 ? std::max(held - t, 0.f) / held : 1) * cosine * cosine * cosine * cosine;
        r.lands = {x * .5f + .5f, .5f - y * .5f};
        if (likely > part(s * .3819660113)) break;
    }
    r.matte = {kMatte[0], kMatte[1], kMatte[2], all / (kBounces * std::max(strength(l), 1e-6f))};
    context_->UpdateSubresource(round_data_.Get(), 0, nullptr, &r, 0, 0);
    ID3D11ShaderResourceView *in = shadow_.srv.Get(), *none = nullptr;
    ID3D11UnorderedAccessView *to = casts_to_.Get(), *nowhere = nullptr;
    context_->CSSetConstantBuffers(2, 1, round_data_.GetAddressOf());
    context_->CSSetShaderResources(14, 1, &in);
    context_->CSSetUnorderedAccessViews(1, 1, &to, nullptr);
    context_->CSSetShader(cs_bounce_.Get(), nullptr, 0);
    context_->Dispatch(1, 1, 1);
    context_->CSSetUnorderedAccessViews(1, 1, &nowhere, nullptr);
    context_->CSSetShaderResources(14, 1, &none);
}

void Stage::one_round() {
    const int k = rounds_;
    float all = 0;
    for (const auto& l : lamps_) all += strength(l);
    std::vector<int> goes_on;   // the lamps whose rays go on in this round, by their strength
    for (int m = 0; m < kBounces && all > 0; ++m) {
        float left = (m + part(.5 + k * .61803398875)) / kBounces * all;
        std::size_t i = 0;
        while (i + 1 < lamps_.size() && (left -= strength(lamps_[i])) > 0) ++i;
        goes_on.push_back(static_cast<int>(i));
    }
    for (int i = 0; i < static_cast<int>(lamps_.size()); ++i) {
        const auto& l = lamps_[i];
        XMVECTOR dir;
        if (l.round()) {   // four corners of a tetrahedron, turned from round to round
            static constexpr float corner[4][3] = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
            const auto& c = corner[k % 4];
            const float a = XM_2PI * part(.5 + (k / 4) * .61803398875 + i * .3), b = XM_2PI * part((k / 4) * .7548776662 + i * .7);
            dir = XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(c[0], c[1], c[2], 0), XMMatrixRotationZ(a) * XMMatrixRotationX(b)));
        } else dir = XMLoadFloat3(&l.to) - XMLoadFloat3(&l.at);
        const auto c = cast_of(l, dir, std::sqrt(part(.5 + k * .7548776662 + i * .618034)) * l.size / 2, XM_2PI * part(.5 + k * .5698402910 + i * .414214));
        put(context_, casts_.Get(), 0, 1, &c);
        cast(0, shadow_, l.kind == "lights" || l.kind == "footlights");
        gather(0, shadow_);
        for (int m = 0; m < static_cast<int>(goes_on.size()); ++m) {
            if (goes_on[m] != i) continue;
            bounce(i, m, all, c.reach);
            cast(1, small_shadow_);
            gather(1, small_shadow_);
        }
    }
}

void Stage::refine(int rounds) {
    if (!is_open() || !set_.live) return;
    for (; rounds > 0 && rounds_ < kRounds; --rounds) {
        if (!rounds_) {
            lamps_ = set_.live->lamps();
            if (lamps_.size() > kMostLamps) lamps_.resize(kMostLamps);
            RoundData r;
            r.count = static_cast<unsigned>(set_.live->points.size());
            context_->UpdateSubresource(round_data_.Get(), 0, nullptr, &r, 0, 0);
            ID3D11UnorderedAccessView *to = gathered_to_.Get(), *nowhere = nullptr;
            context_->CSSetConstantBuffers(2, 1, round_data_.GetAddressOf());
            context_->CSSetUnorderedAccessViews(0, 1, &to, nullptr);
            context_->CSSetShader(cs_forget_.Get(), nullptr, 0);
            context_->Dispatch((r.count + 63) / 64, 1, 1);
            context_->CSSetUnorderedAccessViews(0, 1, &nowhere, nullptr);
            light_beams();
        }
        one_round();
        ++rounds_;
        if (rounds_ == 1 || rounds_ == 8 || rounds_ == 32 || rounds_ == kRounds) look_round();
    }
}

void Stage::light_beams() {   // which lamps are seen in the air: the held ones with a shadow, then the flames
    std::vector<Cast> all;
    const auto add = [&](const Lamp& l) {
        auto c = cast_of(l, l.round() ? XMVectorSet(0, 0, 1, 0) : XMLoadFloat3(&l.to) - XMLoadFloat3(&l.at), 0, 0);
        c.colour = {c.colour.x * l.haze, c.colour.y * l.haze, c.colour.z * l.haze};
        all.push_back(c);
    };
    beam_count_ = 0;
    for (const auto& l : lamps_) {
        if (l.round() || l.haze <= 0 || beam_count_ == static_cast<int>(std::size(beam_shadows_))) continue;
        add(l);
        auto& s = beam_shadows_[beam_count_++];
        if (!s.side) s = shadow(kSmallShadow);
        put(context_, casts_.Get(), 0, 1, &all.back());
        cast(0, s, l.kind == "lights" || l.kind == "footlights");
    }
    for (const auto& l : lamps_) if (l.round() && l.haze > 0) add(l);
    air_count_ = static_cast<int>(all.size());
    put(context_, beams_.Get(), 0, all.size(), all.data());
}

void Stage::draw_air(const Lens& lens) {   // into air_, as far as folded_ says; the big triangle is bound
    AirData a{};
    const XMVECTOR ahead = XMVector3Normalize(XMLoadFloat3(&lens.target) - XMLoadFloat3(&lens.at)), across = XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0)));
    const float wide = kFrame / 2 / lens.mm;
    a.ahead = three(ahead);
    a.across = three(across * wide);
    a.above = three(XMVector3Cross(across, ahead) * (wide * folded_.height / folded_.width));
    a.thick = set_.fog;
    a.beams = static_cast<unsigned>(beam_count_);
    a.all = static_cast<unsigned>(air_count_);
    context_->UpdateSubresource(air_data_.Get(), 0, nullptr, &a, 0, 0);
    ID3D11ShaderResourceView *in[std::size(beam_shadows_)], *none[std::size(beam_shadows_)] = {};
    for (std::size_t k = 0; k < std::size(beam_shadows_); ++k) in[k] = beam_shadows_[k].srv.Get();
    context_->PSSetConstantBuffers(3, 1, air_data_.GetAddressOf());
    context_->PSSetSamplers(3, 1, nearer_.GetAddressOf());
    context_->PSSetShaderResources(12, 1, beams_view_.GetAddressOf());
    context_->PSSetShaderResources(15, static_cast<UINT>(std::size(in)), in);
    pass(ps_air_.Get(), air_, folded_);
    context_->PSSetShaderResources(12, 1, none);
    context_->PSSetShaderResources(15, static_cast<UINT>(std::size(in)), none);
}

void Stage::look_round() {   // what the smooth surfaces mirror, seen from the middle of the picture without the model
    const auto& l = *set_.live;
    FrameData f{};
    f.eye = l.target;
    f.steep = set_.steep;
    f.melt_edge = set_.melt_edge;
    static constexpr float ahead[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}, above[6][3] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};   // as in stage.hlsl
    ID3D11ShaderResourceView* none[8] = {};
    context_->PSSetShaderResources(6, 1, none);
    context_->PSSetShaderResources(15, 1, none);
    for (int k = 0; k < 6; ++k) {
        XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(XMLoadFloat3(&f.eye), XMVectorSet(ahead[k][0], ahead[k][1], ahead[k][2], 0), XMVectorSet(above[k][0], above[k][1], above[k][2], 0)) * XMMatrixPerspectiveRH(.04f, .04f, .02f, 60));
        const D3D11_VIEWPORT port{0, 0, kSide, kSide, 0, 1};
        context_->RSSetViewports(1, &port);
        const float empty[4] = {0, 0, 0, 60};
        context_->OMSetRenderTargets(1, sides_[k].GetAddressOf(), sides_depth_.Get());
        context_->ClearRenderTargetView(sides_[k].Get(), empty);
        context_->ClearDepthStencilView(sides_depth_.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        context_->PSSetShader(ps_set_.Get(), nullptr, 0);
        draw_pieces(f, false, 0);
    }
    std::vector<Shining> all;
    for (const auto& p : lamps_) {
        Shining s{};
        const float radius = std::max(p.size / 2, .01f), k = p.power / (XM_PI * XM_PI * radius * radius * (p.round() ? 4 : 1));
        const auto e = edge_of(p);
        s.at = p.at;
        s.radius = p.round() ? -radius : radius;
        if (!p.round()) s.dir = three(XMVector3Normalize(XMLoadFloat3(&p.to) - XMLoadFloat3(&p.at)));
        s.edge = e.tangent;
        s.even = e.even;
        s.colour = {p.colour.x * k, p.colour.y * k, p.colour.z * k};
        all.push_back(s);
    }
    put(context_, shining_.Get(), 0, all.size(), all.data());
    LookData o;
    o.middle = {l.target.x, l.target.y, l.target.z, 0};
    o.shinings = static_cast<unsigned>(all.size());
    context_->IASetInputLayout(nullptr);
    context_->VSSetShader(vs_whole_.Get(), nullptr, 0);
    context_->OMSetDepthStencilState(depth_off_.Get(), 0);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->PSSetConstantBuffers(3, 1, look_data_.GetAddressOf());
    context_->PSSetShaderResources(12, 1, shining_view_.GetAddressOf());
    context_->PSSetShaderResources(15, 1, sides_view_.GetAddressOf());
    const auto fill = [&](const Com<ID3D11PixelShader>& shader, const Target& to, const Target& from, float rough) {
        o.rough = rough;
        context_->UpdateSubresource(look_data_.Get(), 0, nullptr, &o, 0, 0);
        pass(shader.Get(), to, from);
    };
    fill(ps_round_, mirrors_[0], few_, 0);
    fill(ps_smaller_, few_, mirrors_[0], 8);
    fill(ps_smaller_, mirrors_[1], mirrors_[0], 2);
    for (std::size_t k = 2; k < mirrors_.size(); ++k) fill(ps_rough_, mirrors_[k], few_, kRough[k]);
    context_->PSSetShaderResources(7, 2, none);
    context_->PSSetShaderResources(12, 4, none);
    context_->OMSetRenderTargets(0, nullptr, nullptr);

    // the light a matt surface gets, by its direction (nine numbers a colour), as realtime.py has them
    D3D11_TEXTURE2D_DESC d{};
    few_.texture->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> here;
    check(device_->CreateTexture2D(&d, nullptr, &here), "read back");
    context_->CopyResource(here.Get(), few_.texture.Get());
    D3D11_MAPPED_SUBRESOURCE at{};
    check(context_->Map(here.Get(), 0, D3D11_MAP_READ, 0, &at), "read back");
    double sum[9][3]{};
    for (int y = 0; y < 64; ++y) {
        const auto* row = reinterpret_cast<const PackedVector::HALF*>(static_cast<const std::uint8_t*>(at.pData) + std::size_t(y) * at.RowPitch);
        const float e = (.5f - (y + .5f) / 64) * XM_PI, solid = std::cos(e) * 2 * XM_PI * XM_PI / (128 * 64);
        for (int x = 0; x < 128; ++x) {
            const float t = ((x + .5f) / 128 - .5f) * XM_2PI, dx = std::sin(t) * std::cos(e), dy = std::cos(t) * std::cos(e), dz = std::sin(e);
            const float basis[9] = {.282095f, .488603f * dy, .488603f * dz, .488603f * dx, 1.092548f * dx * dy, 1.092548f * dy * dz, .315392f * (3 * dz * dz - 1), 1.092548f * dx * dz, .546274f * (dx * dx - dy * dy)};
            for (int c = 0; c < 3; ++c) {
                const double light = PackedVector::XMConvertHalfToFloat(row[x * 4 + c]);
                for (int n = 0; n < 9; ++n) sum[n][c] += basis[n] * solid * light;
            }
        }
    }
    context_->Unmap(here.Get(), 0);
    for (int n = 0; n < 9; ++n) {
        const float band = n == 0 ? 1 : n < 4 ? 2 / 3.f : .25f;
        set_.matt[n] = {static_cast<float>(sum[n][0]) * band, static_cast<float>(sum[n][1]) * band, static_cast<float>(sum[n][2]) * band, 0};
    }
    XMFLOAT3 hue{};   // the air has the colour of the lamps and the brightness of the room
    for (const auto& p : lamps_) { hue.x += p.colour.x * p.power; hue.y += p.colour.y * p.power; hue.z += p.colour.z * p.power; }
    const float k = bright(hue) > 0 ? bright({set_.matt[0].x, set_.matt[0].y, set_.matt[0].z}) * .282095f * .55f / bright(hue) : 0;
    set_.fog_colour = {hue.x * k, hue.y * k, hue.z * k};
}

int Stage::piece_at(const Lens& lens, float x, float y, int width, int height) {
    if (!is_open() || !set_.live) return -1;
    const Target one = target(1, 1, DXGI_FORMAT_R32_SINT);
    const D3D11_TEXTURE2D_DESC z{1, 1, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    Com<ID3D11Texture2D> deep, here;
    Com<ID3D11DepthStencilView> dsv;
    check(device_->CreateTexture2D(&z, nullptr, &deep), "pick");
    check(device_->CreateDepthStencilView(deep.Get(), nullptr, &dsv), "pick");
    FrameData f{};
    f.eye = lens.at;
    f.view_proj = seen_through(lens, width, height);
    const D3D11_VIEWPORT port{-std::floor(x * width), -std::floor(y * height), static_cast<float>(width), static_cast<float>(height), 0, 1};   // the picture, moved until that pixel is the only one
    context_->RSSetViewports(1, &port);
    context_->OMSetRenderTargets(1, one.rtv.GetAddressOf(), dsv.Get());
    const float empty[4] = {-1, 0, 0, 0};
    context_->ClearRenderTargetView(one.rtv.Get(), empty);
    context_->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    context_->PSSetShader(ps_pick_.Get(), nullptr, 0);
    draw_pieces(f, true, 0);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    const D3D11_TEXTURE2D_DESC d{1, 1, 1, 1, DXGI_FORMAT_R32_SINT, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    check(device_->CreateTexture2D(&d, nullptr, &here), "pick");
    context_->CopyResource(here.Get(), one.texture.Get());
    D3D11_MAPPED_SUBRESOURCE at{};
    check(context_->Map(here.Get(), 0, D3D11_MAP_READ, 0, &at), "pick");
    const int out = *static_cast<const int*>(at.pData);
    context_->Unmap(here.Get(), 0);
    return out;
}

}  // namespace catalog
