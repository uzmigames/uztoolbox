// The light of a live set. Round after round every lamp shines from another point of its face, with a shadow of its own, and a few of
// its rays go on from where they land; the shaders add up what falls on every corner (stage.hlsl). Watts as in Blender: a lamp of P
// watts and area A shines with P / (pi A), narrowed by its spread as Cycles does it; a flame with P / (4 pi) to all sides.
#include "stage_data.hpp"

#include "shaders/CSBounce.hpp"
#include "shaders/CSForget.hpp"
#include "shaders/CSGather.hpp"
#include "shaders/PSAir.hpp"
#include "shaders/PSPick.hpp"
#include "shaders/PSRound.hpp"
#include "shaders/PSRough.hpp"
#include "shaders/PSSmaller.hpp"
#include "shaders/VSCast.hpp"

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

struct Planes { XMFLOAT4 of[5]; };   // what a lamp sees: its four sides and what lies before it, all looking inwards
Planes planes_of(const Cast& c) {
    const XMVECTOR at = XMLoadFloat3(&c.at), dir = XMLoadFloat3(&c.dir), right = XMLoadFloat3(&c.right) * c.reach, up = XMLoadFloat3(&c.up) * c.reach;
    const XMVECTOR way[5] = {dir - right, dir + right, dir - up, dir + up, dir};
    Planes out;
    for (int k = 0; k < 5; ++k) {
        const XMVECTOR n = XMVector3Normalize(way[k]);
        XMStoreFloat4(&out.of[k], XMVectorSetW(n, -XMVectorGetX(XMVector3Dot(n, at))));
    }
    return out;
}

template <class T> gpu::Ref<gpu::Buffer> list(gpu::Device* device, std::size_t count, const T* data, uz::RHIBufferUsage usage = uz::RHIBufferUsage::StructuredBuffer) {   // one that can change
    return device->buffer(count * sizeof(T), usage, data, sizeof(T), "the light");
}
template <class T> void put(gpu::Context* context, gpu::Buffer* to, std::size_t first, std::size_t count, const T* data) {
    if (count) context->update(to, first * sizeof(T), data, count * sizeof(T));
}

}  // namespace

void Stage::prepare_light() {
#define SHADER(kind, member, name) member = device_->shader(shader_##name, uz::RHIShaderStages::kind, #name)
    SHADER(Vertex, vs_cast_, VSCast);
    SHADER(Compute, cs_gather_, CSGather); SHADER(Compute, cs_bounce_, CSBounce); SHADER(Compute, cs_forget_, CSForget);
    SHADER(Pixel, ps_round_, PSRound); SHADER(Pixel, ps_smaller_, PSSmaller); SHADER(Pixel, ps_rough_, PSRough); SHADER(Pixel, ps_pick_, PSPick);
    SHADER(Pixel, ps_air_, PSAir);
#undef SHADER
    cast_layout_ = device_->layout({{"POSITION", 0, gpu::Format::RGB32Float, 0}, {"NORMAL", 0, gpu::Format::RGBA16Snorm, 12}, {"TEXCOORD", 0, gpu::Format::RG16Unorm, 20},
                                   {"COLOR", 0, gpu::Format::RGBA16Float, 24}, {"COLOR", 1, gpu::Format::RGBA8Unorm, 32}, {"COLOR", 2, gpu::Format::RGBA8Unorm, 36}});
    round_data_ = device_->constants(sizeof(RoundData));
    look_data_ = device_->constants(sizeof(LookData));
    air_data_ = device_->constants(sizeof(AirData));
}

void Stage::forget_light() {
    casts_.reset(); places_.reset(); points_.reset(); gathered_.reset(); shining_.reset();
    casts_view_.reset(); places_view_.reset(); points_view_.reset(); gathered_view_.reset(); shining_view_.reset(); sides_view_.reset();
    casts_to_.reset(); gathered_to_.reset();
    shadow_ = small_shadow_ = {};
    for (auto& s : beam_shadows_) s = {};
    beams_.reset();
    beams_view_.reset();
    beam_count_ = air_count_ = 0;
    sides_.clear();
    sides_depth_.reset();
    mirrors_.clear();
    few_ = {};
    lamps_.clear();
    rounds_ = chosen_ = 0;
}

Stage::Shadow Stage::shadow(int side) {
    const auto t = device_->texture(picture_of(side, side, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the shadows"));
    return {device_->view(t, gpu::Usage::DepthStencil), device_->view(t, gpu::Usage::ShaderResource), side};
}

void Stage::open_live() {
    auto& l = *set_.live;
    vertices_ = device_->buffer(l.vertices.size() * sizeof(SetVertex), uz::RHIBufferUsage::VertexBuffer, l.vertices.data(), 0, "the set");
    indices_ = device_->buffer(l.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, l.indices.data(), 0, "the set");
    std::vector<Place> at;
    for (const auto& p : l.placed) at.push_back({p.part, p.light, l.of_piece[p.part]});
    constexpr auto both = uz::RHIBufferUsage::StructuredBuffer | uz::RHIBufferUsage::UnorderedAccess;
    parts_ = list(device_, l.parts.size(), l.parts.data());
    places_ = list(device_, at.size(), at.data());
    points_ = list(device_, l.points.size(), l.points.data());
    casts_ = list<Cast>(device_, 2, nullptr, both);
    gathered_ = list<Gathered>(device_, l.points.size(), nullptr, both);
    shining_ = list<Shining>(device_, kMostLamps, nullptr);
    beams_ = list<Cast>(device_, kMostLamps, nullptr);
    parts_view_ = device_->view(parts_);
    places_view_ = device_->view(places_);
    points_view_ = device_->view(points_);
    casts_view_ = device_->view(casts_);
    gathered_view_ = device_->view(gathered_);
    shining_view_ = device_->view(shining_);
    beams_view_ = device_->view(beams_);
    casts_to_ = device_->view(casts_, gpu::Usage::UnorderedAccess);
    gathered_to_ = device_->view(gathered_, gpu::Usage::UnorderedAccess);
    balls_ = l.balls();
    shadow_ = shadow(kShadow);
    small_shadow_ = shadow(kSmallShadow);

    auto six = picture_of(kSide, kSide, gpu::Format::RGBA16Float, gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "the reflections");
    six.depthOrArraySize = 6;
    const auto sides = device_->texture(six);
    sides_view_ = device_->view(sides, gpu::Usage::ShaderResource, {.array = true});
    for (unsigned k = 0; k < 6; ++k) sides_.push_back(device_->view(sides, gpu::Usage::RenderTarget, {.mips = 1, .slice = k, .slices = 1, .array = true}));
    sides_depth_ = device_->view(device_->texture(picture_of(kSide, kSide, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the reflections")), gpu::Usage::DepthStencil);
    auto all = picture_of(set_.round[0][0], set_.round[0][1], gpu::Format::RGBA16Float, gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "the reflections");
    all.mipLevels = static_cast<std::uint16_t>(set_.round.size());
    const auto flat = device_->texture(all);
    round_ = device_->view(flat, gpu::Usage::ShaderResource);
    for (unsigned k = 0; k < all.mipLevels; ++k) {
        Target t;
        t.texture = flat;
        t.width = set_.round[k][0];
        t.height = set_.round[k][1];
        t.rtv = device_->view(flat, gpu::Usage::RenderTarget, {.mip = k, .mips = 1});
        t.srv = device_->view(flat, gpu::Usage::ShaderResource, {.mip = k, .mips = 1});
        mirrors_.push_back(t);
    }
    few_ = target(128, 64, gpu::Format::RGBA16Float);
}

void Stage::changed() {
    if (!is_open() || !set_.live) return;
    auto& l = *set_.live;
    for (const auto& s : l.new_vertices) put(context_, vertices_, s.first, s.count, l.vertices.data() + s.first);
    for (const auto& s : l.new_points) put(context_, points_, s.first, s.count, l.points.data() + s.first);
    put(context_, parts_, 0, l.parts.size(), l.parts.data());
    l.clean();
    balls_ = l.balls();
    rounds_ = 0;
}

void Stage::cast(unsigned which, const Shadow& s, bool open, const XMFLOAT4* sees) {   // the shadows as that one sees them; open: the walls of a house let it through
    context_->no_compute_resources(14, 1);
    context_->targets(nullptr, s.dsv);
    context_->clear_depth(s.dsv);
    context_->viewport(s.side, s.side);
    RoundData r;
    r.which = which;
    context_->write(round_data_, &r, sizeof r);
    context_->constants(0, {frame_, draw_, round_data_});
    gpu::View* in[] = {places_view_, nullptr, casts_view_};
    context_->resources(0, {parts_view_});
    context_->resources(10, in);
    context_->layout(cast_layout_);
    context_->vertices(vertices_, kVertex);
    context_->indices(indices_);
    context_->topology(gpu::Topology::TriangleList);
    context_->vertex_shader(vs_cast_);
    context_->pixel_shader(nullptr);
    context_->raster(both_sides_);
    context_->depth(depth_on_);
    for (const auto& b : set_.live->batches) {
        if (b.kind == 5 || b.kind == 7 || b.kind == 8 || (open && b.shell)) continue;   // melt, embers and ash throw no shadow
        const auto seen = [&](std::uint32_t k) {
            const auto& o = balls_[k];
            for (int n = 0; sees && n < 5; ++n) if (sees[n].x * o.x + sees[n].y * o.y + sees[n].z * o.z + sees[n].w < -o.w * 1.001f - .001f) return false;
            return true;
        };
        for (std::uint32_t k = b.first, end = b.first + b.count; k < end;) {   // those side by side that it sees, in one go
            if (!seen(k)) { ++k; continue; }
            DrawData d;
            d.first = k;
            while (k < end && seen(k)) ++k;
            context_->write(draw_, &d, sizeof d);
            context_->draw_indexed(b.range.count, k - d.first, b.range.first, static_cast<int>(b.range.base));
        }
    }
    context_->no_targets();
    context_->no_resources(12, 1);
}

void Stage::gather(unsigned which, const Shadow& s) {   // adds its light to every corner it reaches
    RoundData r;
    r.which = which;
    r.count = static_cast<unsigned>(set_.live->points.size());
    r.side = static_cast<unsigned>(s.side);
    context_->write(round_data_, &r, sizeof r);
    gpu::View* in[] = {casts_view_, points_view_, s.srv};
    context_->constants(2, {round_data_});
    context_->compute_resources(12, in);
    context_->compute_writes(0, {gathered_to_});
    context_->compute_shader(cs_gather_);
    context_->dispatch((r.count + 63) / 64, 1, 1);
    context_->no_compute_writes();
    context_->no_compute_resources(12, 3);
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
    context_->write(round_data_, &r, sizeof r);
    context_->constants(2, {round_data_});
    context_->compute_resources(14, {shadow_.srv});
    context_->compute_writes(1, {casts_to_});
    context_->compute_shader(cs_bounce_);
    context_->dispatch(1, 1, 1);
    context_->no_compute_writes();
    context_->no_compute_resources(14, 1);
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
        put(context_, casts_, 0, 1, &c);
        cast(0, shadow_, l.kind == "lights" || l.kind == "footlights", planes_of(c).of);
        renderer_.lap("shadows of the lamps");
        gather(0, shadow_);
        renderer_.lap("light of the lamps");
        for (int m = 0; m < static_cast<int>(goes_on.size()); ++m) {
            if (goes_on[m] != i) continue;
            bounce(i, m, all, c.reach);
            cast(1, small_shadow_);
            gather(1, small_shadow_);
            renderer_.lap("rays that go on");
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
            context_->write(round_data_, &r, sizeof r);
            context_->constants(2, {round_data_});
            context_->compute_writes(0, {gathered_to_});
            context_->compute_shader(cs_forget_);
            context_->dispatch((r.count + 63) / 64, 1, 1);
            context_->no_compute_writes();
            light_beams();
        }
        one_round();
        ++rounds_;
        renderer_.lap("a round of light");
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
        put(context_, casts_, 0, 1, &all.back());
        cast(0, s, l.kind == "lights" || l.kind == "footlights", planes_of(all.back()).of);
    }
    for (const auto& l : lamps_) if (l.round() && l.haze > 0) add(l);
    air_count_ = static_cast<int>(all.size());
    put(context_, beams_, 0, all.size(), all.data());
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
    context_->write(air_data_, &a, sizeof a);
    gpu::View* in[std::size(beam_shadows_)];
    for (std::size_t k = 0; k < std::size(beam_shadows_); ++k) in[k] = beam_shadows_[k].srv;
    context_->constants(3, {air_data_});
    context_->resources(12, {beams_view_});
    context_->resources(15, in);
    pass(ps_air_, air_, folded_);
    context_->no_resources(12, 1);
    context_->no_resources(15, static_cast<unsigned>(std::size(beam_shadows_)));
}

void Stage::look_round() {   // what the smooth surfaces mirror, seen from the middle of the picture without the model
    const auto& l = *set_.live;
    FrameData f{};
    f.eye = l.target;
    f.steep = set_.steep;
    f.melt_edge = set_.melt_edge;
    static constexpr float ahead[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}, above[6][3] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};   // as in stage.hlsl
    context_->no_resources(6, 1);
    context_->no_resources(15, 1);
    for (int k = 0; k < 6; ++k) {
        XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(XMLoadFloat3(&f.eye), XMVectorSet(ahead[k][0], ahead[k][1], ahead[k][2], 0), XMVectorSet(above[k][0], above[k][1], above[k][2], 0)) * XMMatrixPerspectiveRH(.04f, .04f, .02f, 60));
        context_->viewport(kSide, kSide);
        const float empty[4] = {0, 0, 0, 60};
        context_->targets(sides_[k], sides_depth_);
        context_->clear(sides_[k], empty);
        context_->clear_depth(sides_depth_);
        context_->pixel_shader(ps_set_);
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
    put(context_, shining_, 0, all.size(), all.data());
    LookData o;
    o.middle = {l.target.x, l.target.y, l.target.z, 0};
    o.shinings = static_cast<unsigned>(all.size());
    context_->layout(nullptr);
    context_->vertex_shader(vs_whole_);
    context_->depth(depth_off_);
    context_->no_targets();
    context_->constants(3, {look_data_});
    context_->resources(12, {shining_view_});
    context_->resources(15, {sides_view_});
    const auto fill = [&](const gpu::Ref<gpu::Shader>& shader, const Target& to, const Target& from, float rough) {
        o.rough = rough;
        context_->write(look_data_, &o, sizeof o);
        pass(shader, to, from);
    };
    fill(ps_round_, mirrors_[0], few_, 0);
    fill(ps_smaller_, few_, mirrors_[0], 8);
    fill(ps_smaller_, mirrors_[1], mirrors_[0], 2);
    for (std::size_t k = 2; k < mirrors_.size(); ++k) fill(ps_rough_, mirrors_[k], few_, kRough[k]);
    context_->no_resources(7, 2);
    context_->no_resources(12, 4);
    context_->no_targets();

    // the light a matt surface gets, by its direction (nine numbers a colour), as realtime.py has them
    const auto here = context_->read(few_.texture, 0, 0, 128, 64);
    double sum[9][3]{};
    for (int y = 0; y < 64; ++y) {
        const auto* row = reinterpret_cast<const PackedVector::HALF*>(here.data()) + std::size_t(y) * 128 * 4;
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
    const Target one = target(1, 1, gpu::Format::R32Sint);
    const auto dsv = device_->view(device_->texture(picture_of(1, 1, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the depth")), gpu::Usage::DepthStencil);
    FrameData f{};
    f.eye = lens.at;
    f.view_proj = seen_through(lens, width, height);
    context_->viewport(-std::floor(x * width), -std::floor(y * height), static_cast<float>(width), static_cast<float>(height));   // the picture, moved until that pixel is the only one
    context_->targets(one.rtv, dsv);
    const float empty[4] = {-1, 0, 0, 0};
    context_->clear(one.rtv, empty);
    context_->clear_depth(dsv);
    context_->pixel_shader(ps_pick_);
    draw_pieces(f, true, 0);
    context_->no_targets();
    int out = -1;
    std::memcpy(&out, context_->read(one.texture, 0, 0, 1, 1).data(), sizeof out);
    return out;
}

}  // namespace catalog
