// Mode::Render: the model out of doors, with a sun and a sky that throw shadows (render.hlsl). What it needs on the card is made with its first picture and given back when it is left.
#include "renderer_tools.hpp"

#include "shaders/PSDayAir.h"
#include "shaders/PSAverage.h"
#include "shaders/PSDay.h"
#include "shaders/PSDayCut.h"
#include "shaders/PSDevelop.h"
#include "shaders/PSGlare.h"
#include "shaders/PSGlareWide.h"
#include "shaders/PSGrass.h"
#include "shaders/PSGround.h"
#include "shaders/PSSky.h"
#include "shaders/VSDay.h"
#include "shaders/VSGrass.h"
#include "shaders/VSGround.h"
#include "shaders/VSSky.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <future>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kSunSize = 4096, kSunLarge = 8192, kSkySize = 1024, kUnderSize = 2048, kAirWide = 128, kAirHigh = 64, kGround = 1024;
constexpr std::int64_t kAtOnce = 24'000'000;   // triangles for the maps of the sky in one picture: of a large scene they come over several, so that the window never stands still
constexpr int kFirst = 8;                      // but never fewer sides than this in the first one

// The three skies. What a sun of `power` makes of the air is worked out (scattered()); only the closed sky is given. A matt white surface that gets pi is white in the picture.
struct Air {
    float height, width;        // of the sun: degrees above the horizon; the tangent of half the angle it is wide
    float power, haze;          // before the air took its part; dust and damp in the air, 1: a very clear day
    float cover;                // of clouds, 0 to 1
    XMFLOAT3 closed;            // the sky overhead behind closed clouds; then there is no sun
    float exposure;
};
constexpr Air kAir[] = {
    {38, .012f, 6.2f, 1.6f, .42f, {0, 0, 0}, 2.05f},
    {13, .016f, 8.0f, 1.3f, .50f, {0, 0, 0}, 2.0f},
    {55, .02f, 0, 0, 1, {.60f, .64f, .70f}, 2.9f},
};
constexpr XMFLOAT3 kEarth{.150f, .122f, .096f}, kMeadow{.105f, .115f, .058f}, kTrodden{.098f, .074f, .054f};   // bare; with our photographs: with grass and without
constexpr float kGlow = 4;                     // what shines by itself, against a white in the studio

// The air round the earth: one bounce of the sunlight, worked out along the way, and a share for all the later ones. Metres; Bruneton's numbers for what the air takes.
constexpr float kEarthRadius = 6360e3f, kAirRadius = 6420e3f;
XMVECTOR XM_CALLCONV taken(FXMVECTOR at, float haze, XMVECTOR& thrown_air, float& thrown_dust) {   // by a metre of air; and what of it is thrown another way
    const float high = std::max(0.f, XMVectorGetX(XMVector3Length(at)) - kEarthRadius);
    const float air = std::exp(-high / 8000), dust = std::exp(-high / 1200) * haze, ozone = std::max(0.f, 1 - std::abs(high - 25000) / 15000);
    thrown_air = XMVectorSet(5.802e-6f, 13.558e-6f, 33.1e-6f, 0) * air;
    thrown_dust = 3.996e-6f * dust;
    return thrown_air + XMVectorReplicate(4.44e-6f * dust) + XMVectorSet(.65e-6f, 1.881e-6f, .085e-6f, 0) * ozone;
}
float XM_CALLCONV way_out(FXMVECTOR at, FXMVECTOR way) {
    const float b = XMVectorGetX(XMVector3Dot(at, way)), c = XMVectorGetX(XMVector3Dot(at, at)) - kAirRadius * kAirRadius;
    return -b + std::sqrt(std::max(0.f, b * b - c));
}
XMVECTOR XM_CALLCONV let_through(FXMVECTOR at, FXMVECTOR way, float haze) {
    constexpr int steps = 10;
    const float far_ = way_out(at, way);
    XMVECTOR sum = XMVectorZero(), air;
    float dust;
    for (int i = 0; i < steps; ++i) {
        const float a = static_cast<float>(i) / steps, b = (i + 1.f) / steps, t = (a * a + b * b) / 2 * far_;
        sum += taken(at + way * t, haze, air, dust) * ((b * b - a * a) * far_);
    }
    return XMVectorExpE(-sum);
}
const XMVECTORF32 kStands{{{0, kEarthRadius + 300, 0, 0}}};
XMVECTOR XM_CALLCONV scattered(const Air& air, FXMVECTOR sun, FXMVECTOR way) {   // the light of the sky where one looks
    if (air.power <= 0) {
        const float up = std::clamp(XMVectorGetY(way), 0.f, 1.f);
        return XMLoadFloat3(&air.closed) * ((1 + 2 * up) / 3);
    }
    constexpr int steps = 20;
    const XMVECTOR d = XMVector3Normalize(XMVectorSetY(way, std::max(XMVectorGetY(way), .004f)));
    const float turn = XMVectorGetX(XMVector3Dot(d, sun)), g = .76f, far_ = way_out(kStands, d);
    const float round_air = 3 / (16 * XM_PI) * (1 + turn * turn);
    const float round_dust = 3 / (8 * XM_PI) * (1 - g * g) * (1 + turn * turn) / ((2 + g * g) * std::pow(1 + g * g - 2 * g * turn, 1.5f));
    XMVECTOR depth = XMVectorZero(), sum = XMVectorZero();
    for (int i = 0; i < steps; ++i) {
        const float a = static_cast<float>(i) / steps, b = (i + 1.f) / steps, t = (a * a + b * b) / 2 * far_, length = (b * b - a * a) * far_;
        const XMVECTOR at = kStands + d * t;
        XMVECTOR thrown;
        float dust;
        const XMVECTOR lost = taken(at, air.haze, thrown, dust) * length, light = let_through(at, sun, air.haze), seen = XMVectorExpE(-(depth + lost * .5f));
        sum += seen * light * (thrown * round_air + XMVectorReplicate(dust * round_dust)) * length;
        sum += seen * (light * .7f + XMVectorReplicate(.3f * XMVectorGetY(light))) * (thrown + XMVectorReplicate(dust)) * (length * .055f);   // the later bounces: from all sides alike
        depth += lost;
    }
    return sum * air.power;
}

struct DayData {   // as cbuffer Day
    XMFLOAT3 eye; float sun_width;
    XMFLOAT3 sun_way; float turn;
    XMFLOAT3 sun_light; float skies;
    XMFLOAT2 size; float haze_far, ground;
    XMFLOAT2 planes; float meadow, reach;
    float cover, pictures, before, nothing;
    XMFLOAT3 earth; float own_ground;
    XMFLOAT3 open_sky; float exposure;
    XMFLOAT3 across; float middle_x;
    XMFLOAT3 upward; float middle_z;
    XMFLOAT3 ahead; float glow;
    XMFLOAT4 sun_map[4], under_map[4];
    XMFLOAT4 sky_map[4][32], sky_light[32];
    XMFLOAT4 photo;
};
static_assert(sizeof(DayData) % 16 == 0);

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

void Renderer::set_ground(const std::filesystem::path& pictures, bool meadow) {
    if (day_ && pictures != ground_pictures_) day_->ground_asked = false;
    if (day_) day_->rounds = 0;
    ground_pictures_ = pictures;
    meadow_ = meadow;
}

Com<ID3D11ShaderResourceView> Renderer::pictures(const std::vector<Picture>& layers, bool colour) {
    const UINT side = layers[0].width, count = static_cast<UINT>(layers.size());
    const D3D11_TEXTURE2D_DESC d{side, side, 0, count, DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS};
    Com<ID3D11Texture2D> texture;
    check(device_->CreateTexture2D(&d, nullptr, &texture), "no memory for the ground");
    texture->GetDesc(const_cast<D3D11_TEXTURE2D_DESC*>(&d));
    for (UINT i = 0; i < count; ++i) context_->UpdateSubresource(texture.Get(), D3D11CalcSubresource(0, i, d.MipLevels), nullptr, layers[i].rgba.data(), side * 4, 0);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC v(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, colour ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM, 0, static_cast<UINT>(-1), 0, count);
    Com<ID3D11ShaderResourceView> out;
    check(device_->CreateShaderResourceView(texture.Get(), &v, &out), "ground");
    context_->GenerateMips(out.Get());
    return out;
}

void Renderer::load_ground() {   // grass, earth, gravel: the colour, and from its height the slope to the two sides
    auto& day = *day_;
    day.ground_asked = true;
    day.ground_colour.Reset();
    day.ground_shape.Reset();
    if (ground_pictures_.empty()) return;
    struct Layer { Picture colour, shape; };
    const auto read = [folder = ground_pictures_](const char* name) {
        const auto part = [&](const char* kind) { return read_picture(folder / (std::string("ground_") + name + '_' + kind + ".png"), kGround); };
        Layer out{part("tile"), {}};
        const auto height = part("height"), rough = part("rough");
        out.shape = height;
        const int n = height.width;
        if (n != kGround || height.height != n || rough.width != n || rough.height != n || out.colour.width != n || out.colour.height != n) throw std::runtime_error("a picture of the ground is not square or too small");
        const auto high = [&](int x, int y) { return static_cast<int>(height.rgba[(std::size_t((y + n) % n) * n + (x + n) % n) * 4]); };
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) {
            const int across = high(x - 1, y - 1) + 2 * high(x - 1, y) + high(x - 1, y + 1) - high(x + 1, y - 1) - 2 * high(x + 1, y) - high(x + 1, y + 1);
            const int down = high(x - 1, y - 1) + 2 * high(x, y - 1) + high(x + 1, y - 1) - high(x - 1, y + 1) - 2 * high(x, y + 1) - high(x + 1, y + 1);
            auto* to = &out.shape.rgba[(std::size_t(y) * n + x) * 4];
            to[2] = static_cast<std::uint8_t>(high(x, y));
            to[0] = static_cast<std::uint8_t>(std::clamp(128 + across * .45f, 0.f, 255.f));
            to[1] = static_cast<std::uint8_t>(std::clamp(128 + down * .45f, 0.f, 255.f));
            to[3] = rough.rgba[(std::size_t(y) * n + x) * 4];
        }
        return out;
    };
    try {
        std::vector<std::future<Layer>> coming;
        for (const char* name : {"grass", "soil", "road"}) coming.push_back(std::async(std::launch::async, read, name));
        std::vector<Picture> colour, shape;
        for (auto& f : coming) {
            auto l = f.get();
            colour.push_back(std::move(l.colour));
            shape.push_back(std::move(l.shape));
        }
        day.ground_shape = pictures(shape, false);
        day.ground_colour = pictures(colour, true);
    } catch (const std::runtime_error&) {   // they lie only on the machine where they were made: bare earth without them
        day.ground_colour.Reset();
        day.ground_shape.Reset();
    }
}

void Renderer::enter_day(int width, int height) {
    if (!sunny_.model) {
#define SHADER(kind, member, name) check(device_->Create##kind##Shader(g_##name, sizeof(g_##name), nullptr, &sunny_.member), "shader " #name)
        SHADER(Vertex, model, VSDay); SHADER(Vertex, ground, VSGround); SHADER(Vertex, sky, VSSky); SHADER(Vertex, grass, VSGrass); SHADER(Pixel, blade, PSGrass);
        SHADER(Pixel, cut, PSDayCut); SHADER(Pixel, lit, PSDay); SHADER(Pixel, earth, PSGround); SHADER(Pixel, behind, PSSky);
        SHADER(Pixel, average, PSAverage); SHADER(Pixel, glare, PSGlare); SHADER(Pixel, glare_wide, PSGlareWide); SHADER(Pixel, develop, PSDevelop);
#undef SHADER
        sunny_.constants = buffer(device_.Get(), sizeof(DayData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
        const D3D11_SAMPLER_DESC s{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, {1, 1, 1, 1}, 0, D3D11_FLOAT32_MAX};
        check(device_->CreateSamplerState(&s, &sunny_.outside), "sampler");
        D3D11_BLEND_DESC b{};
        b.RenderTarget[0] = {TRUE, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        check(device_->CreateBlendState(&b, &sunny_.mix), "blend");
        check(device_->CreatePixelShader(g_PSDayAir, sizeof(g_PSDayAir), nullptr, &sunny_.air), "shader PSDayAir");
        b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        b.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
        check(device_->CreateBlendState(&b, &sunny_.thin), "blend");
    }
    if (!day_) {
        full_ = {};   // the pictures of the studio make room; they are made again with its next one
        small_ = {};
        enlarged_ = large_ = {};
        large_width_ = large_height_ = 0;
        auto day = std::make_unique<Day>();
        day->sky = depths(kSkySize, kSides);
        day->under = depths(kUnderSize, 1);
        day_ = std::move(day);
    }
    if (!day_->ground_asked) load_ground();
    auto& d = *day_;
    if (const int wanted = model_.photo ? kSunLarge : kSunSize; d.sun_size != wanted) {   // a whole piece of country, and still the shadow of a leaf
        d.sun = {};
        d.sun = depths(wanted, 1);
        d.sun_size = wanted;
        d.sun_drawn = false;
    }
    if (d.width == width && d.height == height) return;
    d.width = d.height = d.part_width = d.part_height = d.rounds = 0;
    d.light.Reset(); d.light_rtv.Reset(); d.light_srv.Reset(); d.depth.Reset(); d.depth_dsv.Reset(); d.depth_kept.Reset(); d.depth_srv.Reset();
    d.sum = d.halo = d.halo_temp = d.whole = d.part = {};
    D3D11_TEXTURE2D_DESC t{static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, {kSamples, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    check(device_->CreateTexture2D(&t, nullptr, &d.light), "no memory for a picture");
    check(device_->CreateRenderTargetView(d.light.Get(), nullptr, &d.light_rtv), "render target");
    check(device_->CreateShaderResourceView(d.light.Get(), nullptr, &d.light_srv), "render target");
    t.Format = DXGI_FORMAT_R32_TYPELESS;
    t.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    check(device_->CreateTexture2D(&t, nullptr, &d.depth), "no memory for the depth");
    const CD3D11_DEPTH_STENCIL_VIEW_DESC written(D3D11_DSV_DIMENSION_TEXTURE2DMS, DXGI_FORMAT_D32_FLOAT), kept(D3D11_DSV_DIMENSION_TEXTURE2DMS, DXGI_FORMAT_D32_FLOAT, 0, 0, 0, D3D11_DSV_READ_ONLY_DEPTH);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC read(D3D11_SRV_DIMENSION_TEXTURE2DMS, DXGI_FORMAT_R32_FLOAT);
    check(device_->CreateDepthStencilView(d.depth.Get(), &written, &d.depth_dsv), "depth");
    check(device_->CreateDepthStencilView(d.depth.Get(), &kept, &d.depth_kept), "depth");
    check(device_->CreateShaderResourceView(d.depth.Get(), &read, &d.depth_srv), "depth");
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
    ID3D11ShaderResourceView* nothing[11] = {};
    ID3D11Buffer* constants[] = {frame_.Get(), object_.Get(), sunny_.constants.Get()};
    ID3D11SamplerState* samplers[] = {aniso_.Get(), bilinear_.Get(), sunny_.outside.Get()};
    context_->VSSetConstantBuffers(0, 3, constants);
    context_->PSSetConstantBuffers(0, 3, constants);
    context_->PSSetSamplers(0, 3, samplers);
    context_->VSSetSamplers(0, 3, samplers);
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

    Air air = kAir[static_cast<int>(view.weather)];
    const Photo* photo = model_.photo ? &*model_.photo : nullptr;
    if (photo) {
        air.exposure *= photo->exposure / kAir[0].exposure;
        if (view.weather == Weather::Sun) {
            air.height = photo->sun_height;
            air.haze = photo->haze;
            air.cover = photo->cover;
        }
    }
    const float high = air.height * XM_PI / 180, round = view.sun * XM_PI / 180 + view.sun_from;
    const XMVECTOR sun = XMVectorSet(std::sin(round) * std::cos(high), std::sin(high), std::cos(round) * std::cos(high), 0);
    const bool shines = air.power > 0;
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
    const Fit sun_fit = fit(sun, day.box, day.sun_size);
    keep(sun_fit, &c.sun_map[0], &c.sun_map[1], &c.sun_map[2], &c.sun_map[3]);
    if (shines && !day.sun_drawn) {
        cast(sun_fit, day.sun.dsv[0].Get(), day.sun_size);
        day.sun_drawn = true;
    }
    const Fit under_fit = fit(XMVectorSet(0, -1, 0, 0), day.box, kUnderSize);
    keep(under_fit, &c.under_map[0], &c.under_map[1], &c.under_map[2], &c.under_map[3]);
    if (day.left == kSides) cast(under_fit, day.under.dsv[0].Get(), kUnderSize);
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
    const XMVECTOR sunlight = shines ? let_through(kStands, sun, air.haze) * air.power : XMVectorZero(), cloud = shines ? sunlight * .20f + scattered(air, sun, XMVectorSet(0, 1, 0, 0)) * .5f : XMLoadFloat3(&air.closed);
    const int air_of = static_cast<int>(view.weather) + 8 * static_cast<int>(std::lround(air.height * 10)) + 16384 * static_cast<int>(std::lround(air.haze * 20));
    if (day.air_of != air_of) {   // the sky as a picture: the same round the sun, wherever it stands
        std::vector<PackedVector::XMHALF4> sky(std::size_t(kAirWide) * kAirHigh);
        const XMVECTOR to = XMVectorSet(0, std::sin(high), std::cos(high), 0);
        for (int y = 0; y < kAirHigh; ++y) for (int x = 0; x < kAirWide; ++x) {
            const float up = std::pow(y / (kAirHigh - 1.f), 2.f), flat = std::sqrt(1 - up * up), turn = x * XM_PI / (kAirWide - 1);
            PackedVector::XMStoreHalf4(&sky[std::size_t(y) * kAirWide + x], scattered(air, to, XMVectorSet(std::sin(turn) * flat, up, std::cos(turn) * flat, 0)));
        }
        const CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R16G16B16A16_FLOAT, kAirWide, kAirHigh, 1, 1);
        const D3D11_SUBRESOURCE_DATA from{sky.data(), kAirWide * sizeof(sky[0]), 0};
        Com<ID3D11Texture2D> texture;
        check(device_->CreateTexture2D(&d, &from, &texture), "no memory for the sky");
        check(device_->CreateShaderResourceView(texture.Get(), nullptr, &day.air), "sky");
        day.air_of = air_of;
    }
    XMVECTOR level = XMVectorZero();
    for (int i = 0; i < kSides; ++i) {
        const XMVECTOR way = sky_way(i), light = XMVectorLerp(scattered(air, sun, way), cloud, air.cover * .45f) * (2 * XM_PI / kSides);
        XMStoreFloat4(&c.sky_light[i], XMVectorSetW(light, 0));
        level += light * XMVectorGetY(way);
    }
    XMStoreFloat3(&c.open_sky, level);
    XMStoreFloat3(&c.sun_way, sun);
    c.sun_width = air.width;
    XMStoreFloat3(&c.sun_light, sunlight);
    c.cover = air.cover;
    c.exposure = air.exposure;
    c.pictures = day.ground_colour != nullptr;
    c.meadow = meadow_ && day.ground_colour;
    c.earth = !day.ground_colour ? kEarth : meadow_ ? kMeadow : kTrodden;
    c.before = static_cast<float>(day.rounds);
    c.size = {static_cast<float>(width), static_cast<float>(height)};
    c.glow = kGlow;
    const float air_haze = shines ? std::sqrt(air.haze) : 1.6f;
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
    c.ground = own ? box.lo.y - size.y * .01f : model_.stands_on(box) - .0005f;
    c.reach = reach;
    c.middle_x = (box.lo.x + box.hi.x) / 2;
    c.middle_z = (box.lo.z + box.hi.z) / 2;
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back), up = to_world(view.camera, 0, 1, 0);
    XMVECTOR eye = XMLoadFloat3(&view.camera.target) + toward * away;
    float lens_x = 0, lens_y = 0;   // each round looks through another place of the lens; what is as far away as the target stays where it is in the picture
    if (photo && view.only < 0) {
        const float r = std::sqrt((day.rounds + .5f) / kRounds) * std::min(photo->lens, away * .004f), x = r * std::cos(day.rounds * 2.3999632f), y = r * std::sin(day.rounds * 2.3999632f);
        eye += to_world(view.camera, 1, 0, 0) * x + up * y;
        lens_x = x / (away * half * aspect);
        lens_y = y / (away * half);
    }
    if (photo) c.photo = {1, view.only < 0 ? photo->mist : 0, photo->mist_height, photo->corners};
    XMStoreFloat3(&c.eye, eye);
    XMStoreFloat3(&c.ahead, -toward - to_world(view.camera, 1, 0, 0) * (half * aspect * lens_x) - up * (half * lens_y));
    XMStoreFloat3(&c.across, to_world(view.camera, 1, 0, 0) * half * aspect);
    XMStoreFloat3(&c.upward, up * half);
    const float near_ = away * .02f, far_ = away + std::max(reach * 400, 9000.f);
    c.planes = {near_, far_};
    c.haze_far = std::max(reach * 14, 900.f) / air_haze;
    put(context_.Get(), sunny_.constants.Get(), &c, 1);
    f = {};
    XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(eye, -toward, up) * XMMatrixPerspectiveRH(2 * half * aspect * near_, 2 * half * near_, near_, far_));
    if (day.rounds > 0 || photo) {   // each round looks through another part of the pixel
        const float x = (day.rounds ? halton(day.rounds, 2) - .5f : 0) * 2 / width + lens_x, y = (day.rounds ? halton(day.rounds, 3) - .5f : 0) * 2 / height + lens_y;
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
    ID3D11ShaderResourceView* seen[] = {day.sun.srv.Get(), day.sky.srv.Get(), nullptr, nullptr, nullptr, nullptr, day.sum.srv.Get(), day.air.Get(), day.ground_colour.Get(), day.ground_shape.Get(), day.under.srv.Get()};
    context_->VSSetShaderResources(8, 11, seen);
    context_->PSSetShaderResources(8, 11, seen);
    const auto ground = [&](ID3D11PixelShader* shader) {
        context_->RSSetState(cull_none_.Get());
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        if (XMVectorGetY(eye) <= c.ground) return;
        context_->VSSetShader(sunny_.ground.Get(), nullptr, 0);
        context_->PSSetShader(shader, nullptr, 0);
        context_->Draw(4, 0);
    };
    // the grass that is in the picture: rings round the eye, each twice as wide as the one before, and of each what the picture shows of it
    const auto grass = [&](ID3D11PixelShader* shader) {
        const float high_ = XMVectorGetY(eye) - c.ground;
        if (c.meadow <= 0 || high_ < .03f) return;
        context_->VSSetShader(sunny_.grass.Get(), nullptr, 0);
        context_->PSSetShader(shader, nullptr, 0);
        const float least = std::max(high_ * 1.3f, 2.f), end = std::min(140.f, .1f * height / (2 * half) / 1.2f), foot_x = XMVectorGetX(eye), foot_z = XMVectorGetZ(eye);
        float inner = 0;
        for (float outer = least; inner < end; inner = outer, outer *= 2) {
            float lo_x = 1e9f, lo_z = 1e9f, hi_x = -1e9f, hi_z = -1e9f;
            for (int i = 0; i < 4; ++i) {
                const XMVECTOR d = XMLoadFloat3(&c.ahead) + XMLoadFloat3(&c.across) * (i & 1 ? 1.05f : -1.05f) + XMLoadFloat3(&c.upward) * (i & 2 ? 1.05f : -1.05f);
                const float flat = std::max(1e-4f, std::hypot(XMVectorGetX(d), XMVectorGetZ(d))), down = -XMVectorGetY(d);
                const float to = std::min(down > 1e-4f ? high_ / down * flat : 1e9f, outer * 1.5f) / flat, x = foot_x + XMVectorGetX(d) * to, z = foot_z + XMVectorGetZ(d) * to;
                lo_x = std::min(lo_x, x); hi_x = std::max(hi_x, x);
                lo_z = std::min(lo_z, z); hi_z = std::max(hi_z, z);
            }
            lo_x = std::max(lo_x, foot_x - outer); hi_x = std::min(hi_x, foot_x + outer);
            lo_z = std::max(lo_z, foot_z - outer); hi_z = std::min(hi_z, foot_z + outer);
            if (lo_x >= hi_x || lo_z >= hi_z) continue;
            const float cell = outer / 270, first_x = std::floor(lo_x / cell), first_z = std::floor(lo_z / cell);
            const UINT across = static_cast<UINT>(std::ceil(hi_x / cell) - first_x), rows = static_cast<UINT>(std::ceil(hi_z / cell) - first_z);
            ObjectData o;
            o.line = {first_x, first_z, static_cast<float>(across), cell};
            o.color = {inner, 0, 0, 0};
            put(context_.Get(), object_.Get(), &o, 1);
            context_->DrawInstanced(7, across * rows, 0, 0);
        }
    };
    draw_model(PassFirst, view);   // the depth first: the light is worked out only for what is seen, and out of what is seen
    ground(nullptr);
    grass(nullptr);
    context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), day.depth_kept.Get());
    context_->OMSetDepthStencilState(depth_read_.Get(), 0);
    context_->PSSetShaderResources(13, 1, day.depth_srv.GetAddressOf());
    context_->PSSetShader(sunny_.lit.Get(), nullptr, 0);
    draw_model(PassDay, view);
    ground(sunny_.earth.Get());
    grass(sunny_.blade.Get());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(sunny_.sky.Get(), nullptr, 0);
    context_->PSSetShader(sunny_.behind.Get(), nullptr, 0);
    context_->Draw(3, 0);
    if (c.photo.y > 0) {
        context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), nullptr);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->OMSetBlendState(sunny_.thin.Get(), nullptr, ~0u);
        context_->PSSetShader(sunny_.air.Get(), nullptr, 0);
        context_->Draw(3, 0);
        context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
    }
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->PSSetShaderResources(8, 11, nothing);
    context_->VSSetShaderResources(8, 11, nothing);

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
