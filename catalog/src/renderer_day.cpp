// Mode::Render: the model out of doors, with a sun and a sky that throw shadows (render.hlsl). What it needs on the card is made with its first picture and given back when it is left.
#include "renderer_tools.hpp"

#include "shaders/PSAverage.h"
#include "shaders/PSDay.h"
#include "shaders/PSDayCut.h"
#include "shaders/PSDevelop.h"
#include "shaders/PSGlare.h"
#include "shaders/PSGlareWide.h"
#include "shaders/PSGround.h"
#include "shaders/PSSky.h"
#include "shaders/VSDay.h"
#include "shaders/VSGround.h"
#include "shaders/VSSky.h"

#include <algorithm>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kSunSize = 4096, kSkySize = 1024;
constexpr std::int64_t kAtOnce = 24'000'000;   // triangles for the maps of the sky in one picture: of a large scene they come over several, so that the window never stands still
constexpr int kFirst = 8;                      // but never fewer sides than this in the first one

// The three skies. The sun as it falls on a surface that faces it, the sky as it is seen; a matt white surface that gets pi is white in the picture.
struct Air {
    XMFLOAT3 sun; float height, width;         // degrees above the horizon; the tangent of half the angle it is wide
    XMFLOAT3 zenith, horizon, glare; float glare_power;
    float exposure;
};
constexpr Air kAir[] = {
    {{4.3f, 3.75f, 3.0f}, 42, .018f, {.12f, .24f, .50f}, {.31f, .41f, .54f}, {.55f, .47f, .34f}, 7, 2.f},
    {{4.6f, 2.45f, 1.05f}, 15, .022f, {.10f, .15f, .30f}, {.40f, .30f, .24f}, {1.5f, .62f, .18f}, 5, 1.9f},
    {{0, 0, 0}, 55, .02f, {.62f, .66f, .71f}, {.36f, .38f, .41f}, {.12f, .12f, .11f}, 2, 1.6f},
};
constexpr XMFLOAT3 kEarth{.150f, .122f, .096f};
constexpr float kGlow = 4;                     // what shines by itself, against a white in the studio

struct DayData {   // as cbuffer Day
    XMFLOAT3 eye; float sun_width;
    XMFLOAT3 sun_way; float turn;
    XMFLOAT3 sun_light; float skies;
    XMFLOAT3 zenith; float ground;
    XMFLOAT3 horizon; float reach;
    XMFLOAT3 glare; float glare_power;
    XMFLOAT3 earth; float own_ground;
    XMFLOAT3 open_sky; float exposure;
    XMFLOAT3 across; float middle_x;
    XMFLOAT3 upward; float middle_z;
    XMFLOAT3 ahead; float glow;
    XMFLOAT4 sun_map[4];
    XMFLOAT4 sky_map[4][32], sky_light[32];
};
static_assert(sizeof(DayData) % 16 == 0);

XMVECTOR XM_CALLCONV sky_at(const Air& air, FXMVECTOR sun, FXMVECTOR d) {   // as sky_at of render.hlsl
    const float up = std::clamp(XMVectorGetY(d), 0.f, 1.f);
    const XMVECTOR colour = XMVectorLerp(XMLoadFloat3(&air.horizon), XMLoadFloat3(&air.zenith), up * up / (up + .15f) * 1.15f);
    return colour + XMLoadFloat3(&air.glare) * std::pow(std::clamp(XMVectorGetX(XMVector3Dot(d, sun)), 0.f, 1.f), air.glare_power);
}

// The sides of the sky: spread evenly over the upper half, and in such an order that the first few are spread as well.
XMVECTOR sky_way(int i) {
    const int k = (i * 13 + 5) % 32;
    const float y = (k + .5f) / 32, turn = k * 2.3999632f, r = std::sqrt(1 - y * y);
    return XMVectorSet(r * std::cos(turn), y, r * std::sin(turn), 0);
}

struct Fit { XMFLOAT4 u, v, d, span; XMFLOAT4X4 clip; };   // of a map to what it has to see: as sunU, sunV, sunD and sunSpan of the shader; the same for drawing it
Fit XM_CALLCONV fit(FXMVECTOR way, const Box& box, int size) {
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(std::abs(XMVectorGetY(way)) > .99f ? XMVectorSet(1, 0, 0, 0) : XMVectorSet(0, 1, 0, 0), way)), up = XMVector3Cross(way, right);
    XMVECTOR lo = XMVectorReplicate(1e30f), hi = -lo;
    for (int i = 0; i < 8; ++i) {
        const XMVECTOR p = XMVectorSet(i & 1 ? box.hi.x : box.lo.x, i & 2 ? box.hi.y : box.lo.y, i & 4 ? box.hi.z : box.lo.z, 0);
        const XMVECTOR q = XMVectorSet(XMVectorGetX(XMVector3Dot(p, right)), XMVectorGetX(XMVector3Dot(p, up)), XMVectorGetX(XMVector3Dot(p, way)), 0);
        lo = XMVectorMin(lo, q);
        hi = XMVectorMax(hi, q);
    }
    XMFLOAT3 a, b;
    XMStoreFloat3(&a, lo);
    XMStoreFloat3(&b, hi);
    const float edge = 1 + 6.f / size, least = std::max({b.x - a.x, b.y - a.y, b.z - a.z, 1e-3f}) * .01f;   // two texels round it stay empty
    const float width = std::max(b.x - a.x, least) * edge, height = std::max(b.y - a.y, least) * edge, depth = std::max(b.z - a.z, least) * 1.02f;
    const float left = (a.x + b.x - width) / 2, top = (a.y + b.y + height) / 2, front = (a.z + b.z + depth) / 2;
    const auto row = [](FXMVECTOR way_, float by, float more) { XMFLOAT4 o; XMStoreFloat4(&o, XMVectorSetW(way_ * by, more)); return o; };
    Fit o;
    o.u = row(right, 1 / width, -left / width);
    o.v = row(up, -1 / height, top / height);
    o.d = row(way, -1, front);
    o.span = {1 / width, 1 / height, depth, std::max(width, height) / size};
    const XMFLOAT4 x = row(right, 2 / width, -2 * left / width - 1), y = row(up, 2 / height, 1 - 2 * top / height), z = row(way, -1 / depth, front / depth);
    o.clip = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0, x.w, y.w, z.w, 1};
    return o;
}

float halton(int i, int base) {
    float out = 0, part = 1;
    for (; i > 0; i /= base) out += (part /= base) * (i % base);
    return out;
}

Box together(const Box& a, const Box& b) {
    return {{std::min(a.lo.x, b.lo.x), std::min(a.lo.y, b.lo.y), std::min(a.lo.z, b.lo.z)}, {std::max(a.hi.x, b.hi.x), std::max(a.hi.y, b.hi.y), std::max(a.hi.z, b.hi.z)}};
}
float half_diagonal(const Box& b) { return std::max(1e-3f, std::hypot(b.hi.x - b.lo.x, b.hi.y - b.lo.y, b.hi.z - b.lo.z) / 2); }

}  // namespace

void Renderer::stand(View& view) const {
    auto& c = view.camera;
    c.perspective = view.mode == Mode::Render && loaded_;
    c.least = 0;
    if (!c.perspective || (view.only < 0 && model_.objects.size() > 1)) return;   // one walks into a scene, but never into a body
    const auto& box = shown_box(view);
    const XMVECTOR middle = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2;
    c.least = half_diagonal(box) * 2.4f + XMVectorGetX(XMVector3Length(XMLoadFloat3(&c.target) - middle));
}

bool Renderer::leave_day() {
    if (!day_) return false;
    day_.reset();
    shown_.Reset();
    context_->ClearState();
    context_->Flush();
    return true;
}

Renderer::Depths Renderer::depths(int size, int count) {
    Depths out;
    const D3D11_TEXTURE2D_DESC d{static_cast<UINT>(size), static_cast<UINT>(size), 1, static_cast<UINT>(count), DXGI_FORMAT_R16_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    check(device_->CreateTexture2D(&d, nullptr, &out.texture), "no memory for the shadows");
    for (int i = 0; i < count; ++i) {
        const auto v = count == 1 ? CD3D11_DEPTH_STENCIL_VIEW_DESC(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D16_UNORM)
                                  : CD3D11_DEPTH_STENCIL_VIEW_DESC(D3D11_DSV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_D16_UNORM, 0, i, 1);
        check(device_->CreateDepthStencilView(out.texture.Get(), &v, &out.dsv.emplace_back()), "shadows");
    }
    const auto v = count == 1 ? CD3D11_SHADER_RESOURCE_VIEW_DESC(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R16_UNORM, 0, 1)
                              : CD3D11_SHADER_RESOURCE_VIEW_DESC(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, DXGI_FORMAT_R16_UNORM, 0, 1, 0, count);
    check(device_->CreateShaderResourceView(out.texture.Get(), &v, &out.srv), "shadows");
    return out;
}

void Renderer::enter_day(int width, int height) {
    if (!sunny_.model) {
#define SHADER(kind, member, name) check(device_->Create##kind##Shader(g_##name, sizeof(g_##name), nullptr, &sunny_.member), "shader " #name)
        SHADER(Vertex, model, VSDay); SHADER(Vertex, ground, VSGround); SHADER(Vertex, sky, VSSky);
        SHADER(Pixel, cut, PSDayCut); SHADER(Pixel, lit, PSDay); SHADER(Pixel, earth, PSGround); SHADER(Pixel, behind, PSSky);
        SHADER(Pixel, average, PSAverage); SHADER(Pixel, glare, PSGlare); SHADER(Pixel, glare_wide, PSGlareWide); SHADER(Pixel, develop, PSDevelop);
#undef SHADER
        sunny_.constants = buffer(device_.Get(), sizeof(DayData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
        const D3D11_SAMPLER_DESC s{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {1, 1, 1, 1}, 0, D3D11_FLOAT32_MAX};
        check(device_->CreateSamplerState(&s, &sunny_.outside), "sampler");
        D3D11_BLEND_DESC b{};
        b.RenderTarget[0] = {TRUE, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        check(device_->CreateBlendState(&b, &sunny_.mix), "blend");
    }
    if (!day_) {
        full_ = {};   // the pictures of the studio make room; they are made again with its next one
        small_ = {};
        enlarged_ = large_ = {};
        large_width_ = large_height_ = 0;
        auto day = std::make_unique<Day>();
        day->sun = depths(kSunSize, 1);
        day->sky = depths(kSkySize, kSides);
        day_ = std::move(day);
    }
    auto& d = *day_;
    if (d.width == width && d.height == height) return;
    d.width = d.height = d.part_width = d.part_height = d.rounds = 0;
    d.light.Reset(); d.light_rtv.Reset(); d.light_srv.Reset(); d.depth.Reset(); d.depth_dsv.Reset();
    d.sum = d.halo = d.halo_temp = d.whole = d.part = {};
    D3D11_TEXTURE2D_DESC t{static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {kSamples, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    check(device_->CreateTexture2D(&t, nullptr, &d.light), "no memory for a picture");
    check(device_->CreateRenderTargetView(d.light.Get(), nullptr, &d.light_rtv), "render target");
    check(device_->CreateShaderResourceView(d.light.Get(), nullptr, &d.light_srv), "render target");
    t.Format = DXGI_FORMAT_D32_FLOAT;
    t.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    check(device_->CreateTexture2D(&t, nullptr, &d.depth), "no memory for the depth");
    check(device_->CreateDepthStencilView(d.depth.Get(), nullptr, &d.depth_dsv), "depth");
    d.sum = target(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    d.halo = target((width + 3) / 4, (height + 3) / 4, DXGI_FORMAT_R11G11B10_FLOAT);
    d.halo_temp = target((width + 3) / 4, (height + 3) / 4, DXGI_FORMAT_R11G11B10_FLOAT);
    d.whole = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
    d.width = width;
    d.height = height;
}

ID3D11ShaderResourceView* Renderer::draw_day(const View& asked, int full_width, int full_height, float scale) {
    View view = asked;
    stand(view);
    enter_day(full_width, full_height);
    auto& day = *day_;
    const bool reduced = scale < 1, measure = begin_clock();
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width;
    const int height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    ID3D11ShaderResourceView* nothing[5] = {};
    ID3D11Buffer* constants[] = {frame_.Get(), object_.Get(), sunny_.constants.Get()};
    ID3D11SamplerState* samplers[] = {aniso_.Get(), bilinear_.Get(), sunny_.outside.Get()};
    context_->VSSetConstantBuffers(0, 3, constants);
    context_->PSSetConstantBuffers(0, 3, constants);
    context_->PSSetSamplers(0, 3, samplers);
    context_->GSSetShader(nullptr, nullptr, 0);

    // what throws the shadows: the open clip as a whole, so that the maps stay where they are while it plays
    const unsigned looks = view.maps & MapColor;   // its transparency
    if (view.clip != day.box_clip || view.only != day.box_only || looks != day.box_maps) {
        day.box = shown_box(view);
        for (int i = 0; view.clip >= 0 && i < 8; ++i) day.box = together(day.box, pose_box(model_, view.clip, model_.clips[view.clip].duration * i / 8, XMMatrixIdentity(), view.only));
        day.box_clip = view.clip;
        day.box_only = view.only;
        day.box_maps = looks;
        day.left = kSides;
        day.ready = day.next = 0;
        day.sun_drawn = false;
    }
    pose(view);

    const auto& air = kAir[static_cast<int>(view.weather)];
    const float high = air.height * XM_PI / 180, round = view.sun * XM_PI / 180 + view.sun_from;
    const XMVECTOR sun = XMVectorSet(std::sin(round) * std::cos(high), std::sin(high), std::cos(round) * std::cos(high), 0);
    const bool shines = air.sun.x > 0;
    const bool same = view == day.view && width == day.view_width && height == day.view_height;
    if (same && day.left == 0 && day.rounds >= kRounds) {   // it does not get better any more
        if (measure) end_clock();
        return day.shown.Get();
    }
    if (view.sun != day.view.sun || view.sun_from != day.view.sun_from || view.weather != day.view.weather) day.sun_drawn = false;

    DayData c{};
    FrameData f{};
    const auto cast = [&](const Fit& map, ID3D11DepthStencilView* into, int size) {
        f.view_proj = map.clip;
        put(context_.Get(), frame_.Get(), &f, 1);
        const D3D11_VIEWPORT port{0, 0, static_cast<float>(size), static_cast<float>(size), 0, 1};
        context_->OMSetRenderTargets(0, nullptr, into);
        context_->ClearDepthStencilView(into, D3D11_CLEAR_DEPTH, 1, 0);
        context_->RSSetViewports(1, &port);
        draw_model(PassCast, view);
    };
    context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
    context_->RSSetState(cull_none_.Get());
    const auto keep = [](const Fit& map, XMFLOAT4* u, XMFLOAT4* v, XMFLOAT4* d, XMFLOAT4* span) { *u = map.u; *v = map.v; *d = map.d; *span = map.span; };
    const Fit sun_fit = fit(sun, day.box, kSunSize);
    keep(sun_fit, &c.sun_map[0], &c.sun_map[1], &c.sun_map[2], &c.sun_map[3]);
    if (shines && !day.sun_drawn) {
        cast(sun_fit, day.sun.dsv[0].Get(), kSunSize);
        day.sun_drawn = true;
    }
    Fit sides[kSides];
    for (int i = 0; i < kSides; ++i) {
        sides[i] = fit(sky_way(i), day.box, kSkySize);
        keep(sides[i], &c.sky_map[0][i], &c.sky_map[1][i], &c.sky_map[2][i], &c.sky_map[3][i]);
    }
    if (day.left > 0) {
        const auto each = static_cast<std::int64_t>(std::max<std::size_t>(1, view.only >= 0 ? model_.objects[view.only].triangles : model_.triangles()));
        const int some = std::min(day.left, std::max(static_cast<int>(std::clamp<std::int64_t>(kAtOnce / each, 1, kSides)), day.ready ? 1 : kFirst));
        for (int i = 0; i < some; ++i, day.next = (day.next + 1) % kSides) cast(sides[day.next], day.sky.dsv[day.next].Get(), kSkySize);
        day.left -= some;
        day.ready = std::min(kSides, day.ready + some);
        day.rounds = 0;
    }
    if (!same) day.rounds = 0;
    day.view = view;
    day.view_width = width;
    day.view_height = height;

    // the light
    XMVECTOR level = XMVectorZero();
    for (int i = 0; i < kSides; ++i) {
        const XMVECTOR way = sky_way(i), light = sky_at(air, sun, way) * (2 * XM_PI / kSides);
        XMStoreFloat4(&c.sky_light[i], XMVectorSetW(light, 0));
        level += light * XMVectorGetY(way);
    }
    XMStoreFloat3(&c.open_sky, level);
    XMStoreFloat3(&c.sun_way, sun);
    c.sun_width = air.width;
    c.sun_light = air.sun;
    c.zenith = air.zenith;
    c.horizon = air.horizon;
    c.glare = air.glare;
    c.glare_power = air.glare_power;
    c.exposure = air.exposure;
    c.earth = kEarth;
    c.glow = kGlow;
    c.skies = static_cast<float>(day.ready);
    c.turn = static_cast<float>(day.rounds);

    // the camera, and the ground below what stands there
    const auto& box = shown_box(view);
    const float reach = half_diagonal(box), aspect = static_cast<float>(full_width) / full_height, away = view.camera.away(aspect), half = view.camera.extent(aspect) / away;
    const XMFLOAT3 size{box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z};
    const bool own = view.only < 0 && model_.objects.size() > 1 && std::any_of(model_.objects.begin(), model_.objects.end(), [&](const Object& o) {   // one of its objects lies under all others
        return o.box.hi.x - o.box.lo.x > size.x * .8f && o.box.hi.z - o.box.lo.z > size.z * .8f;
    });
    c.own_ground = own;
    c.ground = box.lo.y - (own ? size.y * .01f : .0005f);
    c.reach = reach;
    c.middle_x = (box.lo.x + box.hi.x) / 2;
    c.middle_z = (box.lo.z + box.hi.z) / 2;
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back), eye = XMLoadFloat3(&view.camera.target) + toward * away, up = to_world(view.camera, 0, 1, 0);
    XMStoreFloat3(&c.eye, eye);
    XMStoreFloat3(&c.ahead, -toward);
    XMStoreFloat3(&c.across, to_world(view.camera, 1, 0, 0) * half * aspect);
    XMStoreFloat3(&c.upward, up * half);
    put(context_.Get(), sunny_.constants.Get(), &c, 1);
    const float near_ = away * .02f, far_ = away + reach * 400;
    f = {};
    XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(eye, -toward, up) * XMMatrixPerspectiveRH(2 * half * aspect * near_, 2 * half * near_, near_, far_));
    if (day.rounds > 0) {   // each round looks through another part of the pixel
        const float x = (halton(day.rounds, 2) - .5f) * 2 / width, y = (halton(day.rounds, 3) - .5f) * 2 / height;
        for (int i = 0; i < 4; ++i) {
            f.view_proj.m[i][0] += x * f.view_proj.m[i][3];
            f.view_proj.m[i][1] += y * f.view_proj.m[i][3];
        }
    }
    put(context_.Get(), frame_.Get(), &f, 1);

    const D3D11_VIEWPORT port{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const float black[4] = {};
    context_->RSSetViewports(1, &port);
    context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), day.depth_dsv.Get());
    context_->ClearRenderTargetView(day.light_rtv.Get(), black);
    context_->ClearDepthStencilView(day.depth_dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    ID3D11ShaderResourceView* shadows[] = {day.sun.srv.Get(), day.sky.srv.Get()};
    context_->PSSetShaderResources(8, 2, shadows);
    draw_model(PassFirst, view);   // its depth first: the light is worked out only for what is seen
    context_->PSSetShader(sunny_.lit.Get(), nullptr, 0);
    draw_model(PassDay, view);
    context_->RSSetState(cull_none_.Get());
    context_->IASetInputLayout(nullptr);
    if (XMVectorGetY(eye) > c.ground) {
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        context_->VSSetShader(sunny_.ground.Get(), nullptr, 0);
        context_->PSSetShader(sunny_.earth.Get(), nullptr, 0);
        context_->Draw(4, 0);
    }
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(sunny_.sky.Get(), nullptr, 0);
    context_->PSSetShader(sunny_.behind.Get(), nullptr, 0);
    context_->Draw(3, 0);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->PSSetShaderResources(8, 5, nothing);

    // from the light to the picture
    const auto pass = [&](ID3D11PixelShader* shader, const Target& to, UINT slot, ID3D11ShaderResourceView* from, int w, int h, const XMFLOAT4& what, float share = 1) {
        ObjectData o;
        o.line = what;
        put(context_.Get(), object_.Get(), &o, 1);
        const D3D11_VIEWPORT place{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        const float factor[4] = {share, share, share, share};
        context_->OMSetRenderTargets(1, to.rtv.GetAddressOf(), nullptr);
        context_->OMSetBlendState(share < 1 ? sunny_.mix.Get() : opaque_.Get(), factor, ~0u);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->RSSetViewports(1, &place);
        context_->VSSetShader(vs_screen_.Get(), nullptr, 0);
        context_->PSSetShader(shader, nullptr, 0);
        context_->PSSetShaderResources(slot, 1, &from);
        context_->Draw(3, 0);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        if (slot == 12) context_->PSSetShaderResources(12, 1, nothing);
    };
    pass(sunny_.average.Get(), day.sum, 10, day.light_srv.Get(), width, height, {}, 1.f / (day.rounds + 1));
    ++day.rounds;
    const int across = (width + 3) / 4, down = (height + 3) / 4;
    pass(sunny_.glare.Get(), day.halo, 11, day.sum.srv.Get(), across, down, {static_cast<float>(width), static_cast<float>(height), 0, 0});
    for (const float step : {1.f, 3.f}) {
        pass(sunny_.glare_wide.Get(), day.halo_temp, 12, day.halo.srv.Get(), across, down, {step, 0, across - 1.f, down - 1.f});
        pass(sunny_.glare_wide.Get(), day.halo, 12, day.halo_temp.srv.Get(), across, down, {0, step, across - 1.f, down - 1.f});
    }
    if (reduced && (width != day.part_width || height != day.part_height)) {
        day.part = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
        day.part_width = width;
        day.part_height = height;
    }
    const auto& made = reduced ? day.part : day.whole;
    context_->PSSetShaderResources(12, 1, day.halo.srv.GetAddressOf());
    const float all_x = static_cast<float>((full_width + 3) / 4 * 4), all_y = static_cast<float>((full_height + 3) / 4 * 4);
    pass(sunny_.develop.Get(), made, 11, day.sum.srv.Get(), width, height, {width / all_x, height / all_y, (across * 4 - 2) / all_x, (down * 4 - 2) / all_y});
    ID3D11ShaderResourceView* none[13] = {};
    context_->PSSetShaderResources(0, 13, none);
    if (reduced) {
        Canvas little;
        little.width = width;
        little.height = height;
        little.shown = made;
        enlarge(little, full_width, full_height);
    }
    const auto& shown = reduced ? large_ : made;
    shown_ = shown.texture;
    day.shown = shown.srv;
    if (measure) end_clock();
    return shown.srv.Get();
}

}  // namespace catalog
