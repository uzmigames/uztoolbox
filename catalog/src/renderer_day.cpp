// Mode::Render: the model out of doors, with a sun and a sky that throw shadows (render.hlsl). What it needs on the card is made with its first picture and given back when it is left.
#include "daylight.hpp"
#include "renderer_tools.hpp"

#include "shaders/PSAverage.hpp"
#include "shaders/PSDay.hpp"
#include "shaders/PSDayCut.hpp"
#include "shaders/PSDayRelief.hpp"
#include "shaders/PSDayReliefCut.hpp"
#include "shaders/PSDevelop.hpp"
#include "shaders/PSGlare.hpp"
#include "shaders/PSGlareWide.hpp"
#include "shaders/PSGrass.hpp"
#include "shaders/PSGround.hpp"
#include "shaders/PSSky.hpp"
#include "shaders/VSDay.hpp"
#include "shaders/VSGrass.hpp"
#include "shaders/VSGround.hpp"
#include "shaders/VSSky.hpp"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <future>

using namespace DirectX;

namespace catalog {
namespace {

using namespace daylight;

constexpr int kSunSize = 4096, kSkySize = 1024, kUnderSize = 2048, kAirWide = 128, kAirHigh = 64, kGround = 1024;
constexpr std::int64_t kAtOnce = 24'000'000;   // triangles for the maps of the sky in one picture: of a large scene they come over several, so that the window never stands still
constexpr int kFirst = 8;                      // but never fewer sides than this in the first one

// The three skies. What a sun of `power` makes of the air is worked out (scattered()); only the closed sky is given. A matt white surface that gets pi is white in the picture.
constexpr Air kAir[] = {
    {38, .012f, 6.2f, 1.6f, .42f, {0, 0, 0}, 2.05f},
    {13, .016f, 8.0f, 1.3f, .50f, {0, 0, 0}, 2.0f},
    {55, .02f, 0, 0, 1, {.60f, .64f, .70f}, 2.9f},
};
constexpr XMFLOAT3 kEarth{.150f, .122f, .096f}, kMeadow{.105f, .115f, .058f}, kTrodden{.098f, .074f, .054f};   // bare; with our photographs: with grass and without
constexpr float kGlow = 4;                     // what shines by itself, against a white in the studio
constexpr float kSwing = .25f;                 // metres that cloth may swing out of the clip: the maps of the shadows leave room for it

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
};
static_assert(sizeof(DayData) % 16 == 0);

// The sides of the sky: spread evenly over the upper half, and in such an order that the first few are spread as well.
XMVECTOR sky_way(int i) {
    const int k = (i * 13 + 5) % 32;
    const float y = (k + .5f) / 32, turn = k * 2.3999632f, r = std::sqrt(1 - y * y);
    return XMVectorSet(r * std::cos(turn), y, r * std::sin(turn), 0);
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
    shown_.reset();
    context_->reset();
    context_->finish();
    return true;
}

Renderer::Depths Renderer::depths(int size, int count) {
    Depths out;
    auto d = picture_of(size, size, gpu::Format::D16Unorm, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the shadows");
    d.depthOrArraySize = static_cast<std::uint16_t>(count);
    out.texture = device_->texture(d);
    for (unsigned i = 0; i < static_cast<unsigned>(count); ++i) out.dsv.push_back(device_->view(out.texture, gpu::Usage::DepthStencil, {.mips = 1, .slice = i, .slices = 1, .array = count > 1}));
    out.srv = device_->view(out.texture, gpu::Usage::ShaderResource, {.array = count > 1});
    return out;
}

void Renderer::set_ground(const std::filesystem::path& pictures, bool meadow) {
    if (day_ && pictures != ground_pictures_) day_->ground_asked = false;
    if (day_) day_->rounds = 0;
    ground_pictures_ = pictures;
    meadow_ = meadow;
}

gpu::Ref<gpu::View> Renderer::pictures(const std::vector<Picture>& layers, bool colour) {
    const int side = layers[0].width;
    auto d = picture_of(side, side, gpu::Format::RGBA8Unorm, gpu::Usage::ShaderResource | gpu::Usage::RenderTarget, "the ground");
    d.depthOrArraySize = static_cast<std::uint16_t>(layers.size());
    d.mipLevels = levels_of(side, side);
    d.alsoSrgb = true;
    std::vector<uz::RHISubresourceData> first;
    for (const auto& l : layers) first.push_back({l.rgba.data(), d.width * 4, 0, 0, static_cast<std::uint16_t>(first.size())});
    const auto texture = device_->texture(d, first);
    auto out = device_->view(texture, gpu::Usage::ShaderResource, {.array = true}, colour ? gpu::Format::RGBA8Srgb : gpu::Format::RGBA8Unorm);
    context_->generate_mips(out);
    return out;
}

void Renderer::load_ground() {   // grass, earth, gravel: the colour, and from its height the slope to the two sides
    auto& day = *day_;
    day.ground_asked = true;
    day.ground_colour.reset();
    day.ground_shape.reset();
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
        day.ground_colour.reset();
        day.ground_shape.reset();
    }
}

void Renderer::enter_day(int width, int height) {
    if (!sunny_.model) {
#define SHADER(kind, member, name) sunny_.member = device_->shader(shader_##name, uz::RHIShaderStages::kind, #name)
        SHADER(Vertex, model, VSDay); SHADER(Vertex, ground, VSGround); SHADER(Vertex, sky, VSSky); SHADER(Vertex, grass, VSGrass); SHADER(Pixel, blade, PSGrass);
        SHADER(Pixel, cut, PSDayCut); SHADER(Pixel, lit, PSDay); SHADER(Pixel, lit_relief, PSDayRelief); SHADER(Pixel, relief_cut, PSDayReliefCut); SHADER(Pixel, earth, PSGround); SHADER(Pixel, behind, PSSky);
        SHADER(Pixel, average, PSAverage); SHADER(Pixel, glare, PSGlare); SHADER(Pixel, glare_wide, PSGlareWide); SHADER(Pixel, develop, PSDevelop);
#undef SHADER
        sunny_.constants = device_->constants(sizeof(DayData));
    }
    if (!day_ || day_->sky.dsv.empty()) {
        day_canvas(width, height);
        day_->sky = depths(kSkySize, kSides);
        day_->under = depths(kUnderSize, 1);
    }
    if (!day_->ground_asked) load_ground();
    if (auto& d = *day_; !d.sun_size) {
        d.sun = depths(kSunSize, 1);
        d.sun_size = kSunSize;
        d.sun_drawn = false;
    }
    day_canvas(width, height);
}

void Renderer::day_canvas(int width, int height) {   // the pictures of the mode, of this size
    if (!day_) {
        full_ = {};   // the pictures of the studio make room; they are made again with its next one
        small_ = {};
        enlarged_ = large_ = {};
        large_width_ = large_height_ = 0;
        day_ = std::make_unique<Day>();
    }
    auto& d = *day_;
    if (d.width == width && d.height == height) return;
    d.width = d.height = d.part_width = d.part_height = d.rounds = 0;
    d.light.reset(); d.light_rtv.reset(); d.light_srv.reset(); d.depth.reset(); d.depth_dsv.reset(); d.depth_kept.reset(); d.depth_srv.reset();
    d.sum = d.halo = d.halo_temp = d.whole = d.part = {};
    auto t = picture_of(width, height, gpu::Format::RGBA16Float, gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "a picture");
    t.sampleCount = kSamples;
    d.light = device_->texture(t);
    d.light_rtv = device_->view(d.light, gpu::Usage::RenderTarget);
    d.light_srv = device_->view(d.light, gpu::Usage::ShaderResource);
    t = picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the depth");
    t.sampleCount = kSamples;
    d.depth = device_->texture(t);
    d.depth_dsv = device_->view(d.depth, gpu::Usage::DepthStencil);
    d.depth_kept = device_->view(d.depth, gpu::Usage::DepthStencil, {}, gpu::Format::Unknown, true);
    d.depth_srv = device_->view(d.depth, gpu::Usage::ShaderResource);
    d.sum = target(width, height, gpu::Format::RGBA16Float);
    d.halo = target((width + 3) / 4, (height + 3) / 4, gpu::Format::RG11B10Float);
    d.halo_temp = target((width + 3) / 4, (height + 3) / 4, gpu::Format::RG11B10Float);
    d.whole = target(width, height, gpu::Format::RGBA8Unorm);
    d.width = width;
    d.height = height;
}

gpu::View* Renderer::draw_day(const View& asked, int full_width, int full_height, float scale) {
    View view = asked;
    stand(view);
    if (like_a_photograph(view)) return draw_photo(view, full_width, full_height, scale);
    enter_day(full_width, full_height);
    auto& day = *day_;
    day.wanted = kRounds;
    const bool reduced = scale < 1, measure = begin_clock();
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width;
    const int height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    context_->constants(0, {frame_, object_, sunny_.constants});

    // what throws the shadows: the open clip as a whole, so that the maps stay where they are while it plays
    const unsigned looks = view.maps & MapColor;   // its transparency
    if (view.clip != day.box_clip || view.only != day.box_only || looks != day.box_maps) {
        day.box = shown_box(view);
        for (int i = 0; view.clip >= 0 && i < 8; ++i) day.box = together(day.box, pose_box(model_, view.clip, model_.clips[view.clip].duration * i / 8, XMMatrixIdentity(), view.only));
        if (wardrobe_) day.box = {{day.box.lo.x - kSwing, day.box.lo.y, day.box.lo.z - kSwing}, {day.box.hi.x + kSwing, day.box.hi.y + kSwing, day.box.hi.z + kSwing}};
        day.box_clip = view.clip;
        day.box_only = view.only;
        day.box_maps = looks;
        day.left = kSides;
        day.ready = day.next = 0;
        day.sun_drawn = false;
    }
    if (view.hidden != day.hidden) {   // what is hidden throws no shadow; the maps lie where they lay
        day.hidden = view.hidden;
        day.left = kSides;
        day.ready = day.next = 0;
        day.sun_drawn = false;
    }
    pose(view);

    const Air& air = kAir[static_cast<int>(view.weather)];
    const float high = air.height * XM_PI / 180, round = view.sun * XM_PI / 180 + view.sun_from;
    const XMVECTOR sun = XMVectorSet(std::sin(round) * std::cos(high), std::sin(high), std::cos(round) * std::cos(high), 0);
    const bool shines = air.power > 0;
    const bool same = view == day.view && width == day.view_width && height == day.view_height;
    if (same && day.left == 0 && day.rounds >= kRounds) {   // it does not get better any more
        if (measure) end_clock();
        return day.shown;
    }
    if (view.sun != day.view.sun || view.sun_from != day.view.sun_from || view.weather != day.view.weather) day.sun_drawn = false;

    DayData c{};
    FrameData f{};
    const auto cast = [&](const Fit& map, gpu::View* into, int size) {
        f.view_proj = map.clip;
        context_->write(frame_, &f, sizeof f);
        context_->viewport(size, size);
        context_->targets(nullptr, into);
        context_->clear_depth(into);
        draw_model(PassCast, view);
    };
    context_->depth(depth_on_);
    context_->blend(opaque_);
    context_->raster(cull_none_);
    const auto keep = [](const Fit& map, XMFLOAT4* u, XMFLOAT4* v, XMFLOAT4* d, XMFLOAT4* span) { *u = map.u; *v = map.v; *d = map.d; *span = map.span; };
    const Fit sun_fit = fit(sun, day.box, day.sun_size);
    keep(sun_fit, &c.sun_map[0], &c.sun_map[1], &c.sun_map[2], &c.sun_map[3]);
    if (shines && !day.sun_drawn) {
        cast(sun_fit, day.sun.dsv[0], day.sun_size);
        day.sun_drawn = true;
    }
    const Fit under_fit = fit(XMVectorSet(0, -1, 0, 0), day.box, kUnderSize);
    keep(under_fit, &c.under_map[0], &c.under_map[1], &c.under_map[2], &c.under_map[3]);
    if (day.left == kSides) cast(under_fit, day.under.dsv[0], kUnderSize);
    Fit sides[kSides];
    for (int i = 0; i < kSides; ++i) {
        sides[i] = fit(sky_way(i), day.box, kSkySize);
        keep(sides[i], &c.sky_map[0][i], &c.sky_map[1][i], &c.sky_map[2][i], &c.sky_map[3][i]);
    }
    if (day.left > 0) {
        const auto each = static_cast<std::int64_t>(std::max<std::size_t>(1, view.only >= 0 ? model_.objects[view.only].triangles : model_.triangles()));
        const int some = std::min(day.left, std::max(static_cast<int>(std::clamp<std::int64_t>(kAtOnce / each, 1, kSides)), day.ready ? 1 : kFirst));
        for (int i = 0; i < some; ++i, day.next = (day.next + 1) % kSides) cast(sides[day.next], day.sky.dsv[day.next], kSkySize);
        day.left -= some;
        day.ready = std::min(kSides, day.ready + some);
        day.rounds = 0;
    }
    lap("maps");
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
        const uz::RHISubresourceData from{sky.data(), static_cast<std::uint32_t>(kAirWide * sizeof(sky[0]))};
        day.air = device_->view(device_->texture(picture_of(kAirWide, kAirHigh, gpu::Format::RGBA16Float, gpu::Usage::ShaderResource, "the sky"), {&from, 1}), gpu::Usage::ShaderResource);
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
    const XMVECTOR eye = XMLoadFloat3(&view.camera.target) + toward * away;
    XMStoreFloat3(&c.eye, eye);
    XMStoreFloat3(&c.ahead, -toward);
    XMStoreFloat3(&c.across, to_world(view.camera, 1, 0, 0) * half * aspect);
    XMStoreFloat3(&c.upward, up * half);
    const float near_ = away * .02f, far_ = away + std::max(reach * 400, 9000.f);
    c.planes = day.planes = {near_, far_};
    c.haze_far = std::max(reach * 14, 900.f) / air_haze;
    context_->write(sunny_.constants, &c, sizeof c);
    f = {};
    XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(eye, -toward, up) * XMMatrixPerspectiveRH(2 * half * aspect * near_, 2 * half * near_, near_, far_));
    if (day.rounds > 0) {   // each round looks through another part of the pixel
        const float x = (halton(day.rounds, 2) - .5f) * 2 / width, y = (halton(day.rounds, 3) - .5f) * 2 / height;
        for (int i = 0; i < 4; ++i) {
            f.view_proj.m[i][0] += x * f.view_proj.m[i][3];
            f.view_proj.m[i][1] += y * f.view_proj.m[i][3];
        }
    }
    context_->write(frame_, &f, sizeof f);

    draw_backs(view, width, height, true);
    context_->viewport(width, height);
    const float black[4] = {};
    context_->targets(day.light_rtv, day.depth_dsv);
    context_->clear(day.light_rtv, black);
    context_->clear_depth(day.depth_dsv);
    gpu::View* seen[] = {day.sun.srv, day.sky.srv, nullptr, nullptr, nullptr, nullptr, day.sum.srv, day.air, day.ground_colour, day.ground_shape, day.under.srv};
    context_->resources(8, seen);
    const auto ground = [&](gpu::Shader* shader) {
        context_->raster(cull_none_);
        context_->layout(nullptr);
        context_->topology(gpu::Topology::TriangleStrip);
        if (XMVectorGetY(eye) <= c.ground) return;
        context_->vertex_shader(sunny_.ground);
        context_->pixel_shader(shader);
        context_->draw(4);
    };
    // the grass that is in the picture: rings round the eye, each twice as wide as the one before, and of each what the picture shows of it
    const auto grass = [&](gpu::Shader* shader) {
        const float high_ = XMVectorGetY(eye) - c.ground;
        if (c.meadow <= 0 || high_ < .03f) return;
        context_->vertex_shader(sunny_.grass);
        context_->pixel_shader(shader);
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
            const unsigned across = static_cast<unsigned>(std::ceil(hi_x / cell) - first_x), rows = static_cast<unsigned>(std::ceil(hi_z / cell) - first_z);
            ObjectData o;
            o.line = {first_x, first_z, static_cast<float>(across), cell};
            o.color = {inner, 0, 0, 0};
            context_->write(object_, &o, sizeof o);
            context_->draw(7, across * rows);
        }
    };
    draw_model(PassFirst, view);   // the depth first: the light is worked out only for what is seen, and out of what is seen
    ground(nullptr);
    grass(nullptr);
    lap("depth");
    context_->targets(day.light_rtv, day.depth_kept);
    context_->depth(depth_read_);
    context_->resources(13, {day.depth_srv});
    context_->pixel_shader(sunny_.lit);
    draw_model(PassDay, view);
    ground(sunny_.earth);
    grass(sunny_.blade);
    context_->topology(gpu::Topology::TriangleList);
    context_->vertex_shader(sunny_.sky);
    context_->pixel_shader(sunny_.behind);
    context_->draw(3);
    context_->no_targets();
    context_->no_resources(8, 11);

    lap("light");
    // from the light to the picture
    const auto pass = [&](gpu::Shader* shader, const Target& to, unsigned slot, gpu::View* from, int w, int h, const XMFLOAT4& what, float share = 1) {
        ObjectData o;
        o.line = what;
        context_->write(object_, &o, sizeof o);
        context_->viewport(w, h);
        context_->targets(to.rtv);
        context_->blend(share < 1 ? mix_ : opaque_, share);
        context_->depth(depth_off_);
        context_->vertex_shader(vs_screen_);
        context_->pixel_shader(shader);
        context_->resources(slot, {from});
        context_->draw(3);
        context_->no_targets();
        if (slot == 12) context_->no_resources(12, 1);
    };
    pass(sunny_.average, day.sum, 10, day.light_srv, width, height, {}, 1.f / (day.rounds + 1));
    ++day.rounds;
    const int across = (width + 3) / 4, down = (height + 3) / 4;
    pass(sunny_.glare, day.halo, 11, day.sum.srv, across, down, {static_cast<float>(width), static_cast<float>(height), 0, 0});
    for (const float step : {1.f, 3.f}) {
        pass(sunny_.glare_wide, day.halo_temp, 12, day.halo.srv, across, down, {step, 0, across - 1.f, down - 1.f});
        pass(sunny_.glare_wide, day.halo, 12, day.halo_temp.srv, across, down, {0, step, across - 1.f, down - 1.f});
    }
    const auto& made = day_picture(reduced, width, height);
    context_->resources(12, {day.halo.srv});
    const float all_x = static_cast<float>((full_width + 3) / 4 * 4), all_y = static_cast<float>((full_height + 3) / 4 * 4);
    pass(sunny_.develop, made, 11, day.sum.srv, width, height, {width / all_x, height / all_y, (across * 4 - 2) / all_x, (down * 4 - 2) / all_y});
    context_->no_resources(0, 13);
    return show_day(reduced, width, height, full_width, full_height, measure);
}

const Renderer::Target& Renderer::day_picture(bool reduced, int width, int height) {   // where the finished picture is drawn
    auto& day = *day_;
    if (reduced && (width != day.part_width || height != day.part_height)) {
        day.part = target(width, height, gpu::Format::RGBA8Unorm);
        day.part_width = width;
        day.part_height = height;
    }
    return reduced ? day.part : day.whole;
}

gpu::View* Renderer::show_day(bool reduced, int width, int height, int full_width, int full_height, bool measure) {
    auto& day = *day_;
    const auto& made = reduced ? day.part : day.whole;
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
    lap("develop");
    if (measure) end_clock();
    return shown.srv;
}

}  // namespace catalog
