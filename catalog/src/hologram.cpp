#include "hologram.hpp"

#include <DirectXMath.h>
#include <cgltf.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <numbers>
#include <random>
#include <span>
#include <stdexcept>
#include <string>

#include "shaders/PSHoloBody.hpp"
#include "shaders/PSHoloDown.hpp"
#include "shaders/PSHoloFinal.hpp"
#include "shaders/PSHoloPoint.hpp"
#include "shaders/PSHoloScene.hpp"
#include "shaders/PSHoloStrand.hpp"
#include "shaders/PSHoloUp.hpp"
#include "shaders/VSHoloBody.hpp"
#include "shaders/VSHoloMote.hpp"
#include "shaders/VSHoloPoint.hpp"
#include "shaders/VSHoloScreen.hpp"
#include "shaders/VSHoloStrand.hpp"

namespace catalog {
using namespace DirectX;
namespace {

constexpr int kPoints = 60000, kMotes = 420, kLevels = 6, kBeside = 5, kBesideMirrored = 2, kSamples = 4;
constexpr float kHigh = 1.86f, kAcross = .98f;   // metres that it may have over the disc
constexpr float kPitch = .135f;

struct Told {   // as the shaders read it
    XMFLOAT3 eye; float time;
    XMFLOAT3 right; float wide;
    XMFLOAT3 up; float tall;
    XMFLOAT3 forward; float mirror;
    float size[2], turn[2];
    float sweep, side, high, sweeping;
    float gather, grow, colour, children;
    XMFLOAT3 back; float count;
    float texel[2], first, power;
    float feet[8][4];
    float moved[2], spare[2];
};

Told looking(float pitch, float zoom, int width, int height) {
    Told t{};
    const float away = 5.6f / zoom, sp = std::sin(pitch), cp = std::cos(pitch), middle = .84f + (zoom > 1 ? (zoom - 1) * .22f : 0);
    t.eye = {0, middle + away * sp, away * cp};
    t.right = {1, 0, 0}, t.up = {0, cp, -sp}, t.forward = {0, -sp, -cp};
    t.tall = .245f * std::max(1.f, .95f * static_cast<float>(height) / static_cast<float>(width));
    t.wide = t.tall * static_cast<float>(width) / static_cast<float>(height);
    return t;
}

Seen2 seen_at(const Told& t, float x, float y, float z, int width, int height) {   // pixels: beside the axis, and from the top
    const float ry = y - t.eye.y, rz = z - t.eye.z, away = ry * t.forward.y + rz * t.forward.z;
    return {x / t.wide / away * static_cast<float>(width) / 2, (1 - (ry * t.up.y + rz * t.up.z) / t.tall / away) * static_cast<float>(height) / 2};
}

float eased(double v) {
    const auto t = static_cast<float>(std::clamp(v, 0., 1.));
    return t * t * (3 - 2 * t);
}

XMFLOAT3 minus(const float* a, const float* b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
XMFLOAT3 crossed(XMFLOAT3 a, XMFLOAT3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(XMFLOAT3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

const cgltf_accessor* found(const cgltf_primitive& part, cgltf_attribute_type kind) {
    for (const auto& a : std::span(part.attributes, part.attributes_count))
        if (a.type == kind && a.index == 0) return a.data;
    return nullptr;
}

int strand_of(const cgltf_data& file, const cgltf_mesh& mesh) {   // points to each, 0: it is no wool
    const auto& e = mesh.extras;
    if (!file.json || e.end_offset <= e.start_offset || e.end_offset > file.json_size) return 0;
    const auto told = nlohmann::json::parse(file.json + e.start_offset, file.json + e.end_offset, nullptr, false);
    return told.is_object() && told.contains("strand") && told["strand"].is_number() ? told["strand"].get<int>() : 0;
}

}

// Whatever of it comes near the disc, in groups as wide as a hoof or a paw. A body that lies has more of them than are shown: the largest.
static std::vector<std::array<float, 4>> feet_of(const std::vector<HoloShape::Vertex>& body) {
    constexpr float kNear = .075f, kApart = .13f;   // metres over the disc
    struct Foot { double x = 0, z = 0; std::size_t n = 0; float low = 1; std::vector<std::array<float, 2>> at; };
    std::vector<Foot> all;
    for (const auto& v : body) {
        if (v.at[1] > kNear) continue;
        auto f = std::ranges::find_if(all, [&](const Foot& f) { return std::hypot(f.x / f.n - v.at[0], f.z / f.n - v.at[2]) < kApart; });
        if (f == all.end()) f = all.insert(all.end(), Foot{});
        f->x += v.at[0], f->z += v.at[2], ++f->n;
        f->low = std::min(f->low, v.at[1]);
        f->at.push_back({v.at[0], v.at[2]});
    }
    std::ranges::sort(all, [](const Foot& a, const Foot& b) { return a.n > b.n; });
    if (all.size() > 8) all.resize(8);
    std::vector<std::array<float, 4>> out;
    for (const auto& f : all) {
        const float x = static_cast<float>(f.x / f.n), z = static_cast<float>(f.z / f.n);
        float wide = 0;
        for (const auto& p : f.at) wide = std::max(wide, std::hypot(p[0] - x, p[1] - z));
        out.push_back({x, z, std::clamp(wide, .03f, .2f), f.low});
    }
    return out;
}

std::shared_ptr<const HoloShape> read_hologram(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<char> bytes{std::istreambuf_iterator<char>(in), {}};
    cgltf_options options{};
    cgltf_data* opened = nullptr;
    if (bytes.empty() || cgltf_parse(&options, bytes.data(), bytes.size(), &opened) != cgltf_result_success) throw std::runtime_error("the hologram cannot be read");
    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(opened, cgltf_free);
    if (cgltf_load_buffers(&options, data.get(), nullptr) != cgltf_result_success || cgltf_validate(data.get()) != cgltf_result_success) throw std::runtime_error("the hologram is broken");

    auto out = std::make_shared<HoloShape>();
    for (const auto& node : std::span(data->nodes, data->nodes_count)) {
        if (!node.mesh) continue;
        float m[16];
        cgltf_node_transform_world(&node, m);
        const int each = strand_of(*opened, *node.mesh);
        for (const auto& part : std::span(node.mesh->primitives, node.mesh->primitives_count)) {
            const auto* at = found(part, cgltf_attribute_type_position);
            const auto* normal = found(part, cgltf_attribute_type_normal);
            const auto* colour = found(part, cgltf_attribute_type_color);
            if (!at || (each ? each != HoloShape::kPerStrand : part.type != cgltf_primitive_type_triangles)) continue;
            auto& to = each ? out->strands : out->body;
            const auto base = static_cast<std::uint32_t>(to.size());
            for (cgltf_size i = 0; i < at->count; ++i) {
                HoloShape::Vertex v{};
                float p[3]{}, n[3]{}, c[4]{.80f, .74f, .66f, 1};
                cgltf_accessor_read_float(at, i, p, 3);
                if (normal) cgltf_accessor_read_float(normal, i, n, 3);
                if (colour) cgltf_accessor_read_float(colour, i, c, colour->type == cgltf_type_vec4 ? 4 : 3);
                for (int k = 0; k < 3; ++k) {
                    v.at[k] = m[k] * p[0] + m[4 + k] * p[1] + m[8 + k] * p[2] + m[12 + k];
                    v.normal[k] = m[k] * n[0] + m[4 + k] * n[1] + m[8 + k] * n[2];
                    v.colour |= static_cast<std::uint32_t>(std::clamp(c[k], 0.f, 1.f) * 255 + .5f) << (8 * k);
                }
                to.push_back(v);
            }
            if (each) {
                to.resize(to.size() / each * each);
                continue;
            }
            const auto count = part.indices ? part.indices->count : at->count;
            for (cgltf_size i = 0; i + 2 < count; i += 3) {
                std::uint32_t t[3];
                for (int k = 0; k < 3; ++k) t[k] = base + static_cast<std::uint32_t>(part.indices ? cgltf_accessor_read_index(part.indices, i + k) : i + k);
                out->indices.insert(out->indices.end(), t, t + 3);
                if (normal) continue;
                const auto n = crossed(minus(to[t[1]].at, to[t[0]].at), minus(to[t[2]].at, to[t[0]].at));
                for (const auto k : t) to[k].normal[0] += n.x, to[k].normal[1] += n.y, to[k].normal[2] += n.z;
            }
        }
    }
    if (out->indices.empty()) throw std::runtime_error("the hologram holds no triangles");

    float least = out->body.front().at[1], high = least, across = 0;
    for (const auto* all : {&out->body, &out->strands}) for (const auto& v : *all) {
        if (all == &out->body) least = std::min(least, v.at[1]);   // it stands on its feet, not on the ends of its wool
        high = std::max(high, v.at[1]);
        across = std::max(across, std::hypot(v.at[0], v.at[2]));
    }
    const float scale = std::min(kHigh / std::max(high - least, 1e-4f), kAcross / std::max(across, 1e-4f));
    for (auto* all : {&out->body, &out->strands}) for (auto& v : *all) {
        v.at[0] *= scale, v.at[1] = std::max(0.f, (v.at[1] - least) * scale), v.at[2] *= scale;
        const float l = std::max(length({v.normal[0], v.normal[1], v.normal[2]}), 1e-9f);
        for (auto& n : v.normal) n /= l;
    }
    for (std::size_t i = 0; i < out->strands.size(); ++i) {   // hair that does not tell where its skin looks: away from the middle
        auto& v = out->strands[i];
        if (std::abs(v.normal[0]) + std::abs(v.normal[1]) + std::abs(v.normal[2]) > .5f) continue;
        const auto& root = out->strands[i / HoloShape::kPerStrand * HoloShape::kPerStrand];
        const float l = std::max(std::hypot(root.at[0], .1f), 1e-4f);
        v.normal[0] = root.at[0] / l, v.normal[1] = .1f / l, v.normal[2] = 0;
    }
    out->high = (high - least) * scale;
    constexpr int kRings = 96;
    out->round.assign(kRings, {0, 0});
    for (const auto* all : {&out->body, &out->strands})
        for (const auto& v : *all) {
            auto& ring = out->round[std::clamp(static_cast<int>(v.at[1] / std::max(out->high, 1e-6f) * kRings), 0, kRings - 1)];
            ring = {std::max(ring[0], std::hypot(v.at[0], v.at[2])), std::max(ring[1], v.at[1])};
        }
    std::erase_if(out->round, [](const auto& ring) { return ring[0] <= 0; });
    out->feet = feet_of(out->body);

    // points all over it, as many to every patch of skin; a part of them on the wool
    std::vector<float> until(out->indices.size() / 3);
    float all = 0;
    for (std::size_t i = 0; i < until.size(); ++i) {
        const auto* t = &out->indices[i * 3];
        until[i] = all += length(crossed(minus(out->body[t[1]].at, out->body[t[0]].at), minus(out->body[t[2]].at, out->body[t[0]].at)));
    }
    std::mt19937 any(7);
    const auto part = [&] { return static_cast<float>(any() % 65536) / 65536; };
    out->points.reserve(kPoints);
    for (int i = 0; i < kPoints; ++i) {
        if (!out->strands.empty() && i % 5 < 2) {
            out->points.push_back(out->strands[any() % (out->strands.size() / HoloShape::kPerStrand) * HoloShape::kPerStrand + 2 + any() % 3]);
            continue;
        }
        const auto found = std::min<std::size_t>(std::ranges::lower_bound(until, part() * all) - until.begin(), until.size() - 1);
        const auto* t = &out->indices[found * 3];
        float u = part(), w = part();
        if (u + w > 1) u = 1 - u, w = 1 - w;
        auto v = out->body[t[0]];
        for (int k = 0; k < 3; ++k) v.at[k] += (out->body[t[1]].at[k] - v.at[k]) * u + (out->body[t[2]].at[k] - v.at[k]) * w;
        out->points.push_back(v);
    }
    return out;
}

struct Hologram::Inside {
    struct Target {
        gpu::Ref<gpu::Texture> texture;
        gpu::Ref<gpu::View> to, from;
        int width = 0, height = 0;
    };
    struct Creature { Target many, one; gpu::Ref<gpu::View> depth; };   // many: samples

    gpu::Device& device;
    struct Form { std::shared_ptr<const HoloShape> shape; gpu::Ref<gpu::Buffer> indices; gpu::Ref<gpu::View> body, strands, points; };
    Form now, before;                        // before: what it was, while the plane of light goes up
    std::shared_ptr<const HoloShape> next;   // it waits until what goes on is over
    gpu::Ref<gpu::Buffer> told;
    gpu::Ref<gpu::Shader> vs_body, ps_body, vs_strand, ps_strand, vs_point, vs_mote, ps_point, vs_screen, ps_scene, ps_down, ps_up, ps_final;
    Creature seen, mirrored;
    Target room, shown;
    std::array<Target, kLevels> glow;
    int width = 0, height = 0;

    Form form(std::shared_ptr<const HoloShape> shape) const {
        const auto held = [&](const auto& all) -> gpu::Ref<gpu::View> {
            if (all.empty()) return {};
            const auto b = device.buffer(all.size() * sizeof(all[0]), uz::RHIBufferUsage::StructuredBuffer, all.data(), sizeof(all[0]), "a hologram");
            return device.view(b.get());
        };
        Form f{shape, {}, held(shape->body), held(shape->strands), held(shape->points)};
        if (!shape->indices.empty()) f.indices = device.buffer(shape->indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, shape->indices.data(), 4, "a hologram");
        return f;
    }
    bool loose() const { return !now.body; }

    Inside(gpu::Device& d, std::shared_ptr<const HoloShape> s) : device(d) {
        now = form(std::move(s));
        told = device.constants(sizeof(Told));
        using enum uz::RHIShaderStages;
        vs_body = device.shader(shader_VSHoloBody, Vertex, "VSHoloBody"), ps_body = device.shader(shader_PSHoloBody, Pixel, "PSHoloBody");
        vs_strand = device.shader(shader_VSHoloStrand, Vertex, "VSHoloStrand"), ps_strand = device.shader(shader_PSHoloStrand, Pixel, "PSHoloStrand");
        vs_point = device.shader(shader_VSHoloPoint, Vertex, "VSHoloPoint"), vs_mote = device.shader(shader_VSHoloMote, Vertex, "VSHoloMote");
        ps_point = device.shader(shader_PSHoloPoint, Pixel, "PSHoloPoint"), vs_screen = device.shader(shader_VSHoloScreen, Vertex, "VSHoloScreen");
        ps_scene = device.shader(shader_PSHoloScene, Pixel, "PSHoloScene"), ps_down = device.shader(shader_PSHoloDown, Pixel, "PSHoloDown");
        ps_up = device.shader(shader_PSHoloUp, Pixel, "PSHoloUp"), ps_final = device.shader(shader_PSHoloFinal, Pixel, "PSHoloFinal");
    }

    Target target(int w, int h, gpu::Format format, int samples = 1) const {
        Target t;
        t.width = std::max(w, 1), t.height = std::max(h, 1);
        t.texture = device.texture({.width = static_cast<std::uint32_t>(t.width), .height = static_cast<std::uint32_t>(t.height), .format = format,
            .usage = samples > 1 ? gpu::Usage::RenderTarget : gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, .sampleCount = static_cast<std::uint8_t>(samples)});
        t.to = device.view(t.texture.get(), gpu::Usage::RenderTarget);
        if (samples == 1) t.from = device.view(t.texture.get(), gpu::Usage::ShaderResource);
        return t;
    }
    Creature creature(int w, int h) const {
        Creature c{target(w, h, gpu::Format::RGBA16Float, kSamples), target(w, h, gpu::Format::RGBA16Float), {}};
        const auto depth = device.texture({.width = static_cast<std::uint32_t>(c.one.width), .height = static_cast<std::uint32_t>(c.one.height), .format = gpu::Format::D32Float,
            .usage = gpu::Usage::DepthStencil, .sampleCount = kSamples});
        c.depth = device.view(depth.get(), gpu::Usage::DepthStencil);
        return c;
    }
    void fit(int w, int h) {
        if (w == width && h == height) return;
        width = w, height = h;
        seen = creature(w, h), mirrored = creature(w / 2, h / 2);
        room = target(w, h, gpu::Format::RGBA16Float), shown = target(w, h, gpu::Format::RGBA8Unorm);
        for (int i = 0; i < kLevels; ++i) glow[i] = target(w >> (i + 1), h >> (i + 1), gpu::Format::RGBA16Float);
    }

    void tell(gpu::Context& c, const Told& t) { c.write(told.get(), &t, sizeof t); c.constants(0, {told.get()}); }

    // How it stands at a moment of its arrival: the points find its shape; a plane of light goes up, below it the volume, above it still the points; the wool grows.
    void people(gpu::Context& c, const Creature& to, Told t, double time, bool mirror) {
        c.no_resources(0, 2);
        c.targets(to.many.to.get(), to.depth.get());
        c.clear(to.many.to.get(), {0, 0, 0, 0});
        c.clear_depth(to.depth.get());
        c.viewport(to.one.width, to.one.height);
        c.layout(nullptr);
        c.raster({.cullMode = gpu::RHICullMode::None});
        c.depth({});
        c.blend({});
        t.size[0] = static_cast<float>(to.one.width), t.size[1] = static_cast<float>(to.one.height);
        t.mirror = mirror ? -1.f : 1.f;
        t.children = static_cast<float>(mirror ? kBesideMirrored : kBeside);
        const bool sweeps = t.sweeping > 0, solid = time > kSweepAt && !loose();
        const auto whole = [&](const Form& f, float side) {
            t.side = side;
            tell(c, t);
            c.topology(gpu::Topology::TriangleList);
            c.indices(f.indices.get());
            c.resources(0, {f.body.get()});
            c.vertex_shader(vs_body.get());
            c.pixel_shader(ps_body.get());
            c.draw_indexed(static_cast<unsigned>(f.shape->indices.size()), 1, 0, 0);
            if (f.strands && t.grow > 0) {
                c.topology(gpu::Topology::TriangleStrip);
                c.resources(0, {f.strands.get()});
                c.vertex_shader(vs_strand.get());
                c.pixel_shader(ps_strand.get());
                c.draw(static_cast<unsigned>(f.shape->strands.size() / HoloShape::kPerStrand * 12 * (mirror ? kBesideMirrored : kBeside)), 1);
            }
        };
        if (solid && before.body) whole(before, -1);
        if (solid) whole(now, sweeps || before.body ? 1.f : 0.f);
        c.depth({.depthEnable = true, .depthWrite = false});
        c.blend({.blendEnable = true, .dstColor = gpu::RHIBlendFactor::One, .dstAlpha = gpu::RHIBlendFactor::One});
        c.topology(gpu::Topology::TriangleList);
        c.pixel_shader(ps_point.get());
        t.side = 0;
        tell(c, t);
        if (now.points && !before.body && (!solid || sweeps)) {
            c.resources(0, {now.points.get()});
            c.vertex_shader(vs_point.get());
            c.draw(kPoints * 6, 1);
        }
        if (!mirror) {
            c.vertex_shader(vs_mote.get());
            c.draw(kMotes * 6, 1);
        }
        c.no_targets();
        c.no_resources(0, 2);
        c.resolve(to.one.texture.get(), to.many.texture.get());
    }

    void screen(gpu::Context& c, const Target& to, gpu::Shader* shader, std::initializer_list<gpu::View*> from, bool added = false) {
        c.no_resources(0, 2);
        c.viewport(to.width, to.height);
        c.targets(to.to.get());
        c.layout(nullptr);
        c.raster({.cullMode = gpu::RHICullMode::None});
        c.depth({.depthEnable = false, .depthWrite = false});
        if (added) c.blend({.blendEnable = true, .dstColor = gpu::RHIBlendFactor::One, .dstAlpha = gpu::RHIBlendFactor::One});
        else c.blend({});
        c.topology(gpu::Topology::TriangleList);
        c.resources(0, from);
        c.vertex_shader(vs_screen.get());
        c.pixel_shader(shader);
        c.draw(3, 1);
        c.no_targets();
        c.no_resources(0, 2);
    }

    static constexpr double kSweepAt = 3.1, kSweepTakes = 2.1, kGrowAt = 4.9, kGrowTakes = 3.4;
};

namespace { constexpr double kLoose = .12; }   // of the way to its shape: so far the sparks shine and none has gone home

std::shared_ptr<const HoloShape> HoloShape::loose() {
    static const auto one = [] {
        auto s = std::make_shared<HoloShape>();
        s->high = 1.86f;
        s->points.assign(kPoints, Vertex{{0, 1.86f, 0}, 0xffb0b0b0u, {0, 1, 0}, 0});
        return s;
    }();
    return one;
}

Hologram::Hologram(gpu::Device& device, std::shared_ptr<const HoloShape> shape) : in_(std::make_unique<Inside>(device, std::move(shape))) {}
Hologram::~Hologram() = default;

void Hologram::turn(float yaw, float pitch) {
    yaw_ += yaw;
    pitch_ = std::clamp(pitch_ + pitch, -.10f, .75f);
}
void Hologram::change(std::shared_ptr<const HoloShape> shape) {
    in_->next = std::move(shape);
    begin();
}

void Hologram::advance(float seconds) {
    time_ += seconds, age_ += seconds;
    begin();
}

void Hologram::begin() {
    auto& in = *in_;
    if (in.before.body && age_ >= Inside::kSweepAt + Inside::kSweepTakes) in.before = {}, age_ = std::max(age_, kArrival);
    if (!in.next) return;
    if (in.loose()) {   // the sparks that are there find their places
        in.now = in.form(std::move(in.next));
        age_ = kLoose * Inside::kSweepAt;
    } else if (!in.before.body && age_ < Inside::kSweepAt) {
        in.now = in.form(std::move(in.next));
    } else if (!in.before.body && age_ >= kArrival) {
        in.before = std::move(in.now);
        in.now = in.form(std::move(in.next));
        age_ = Inside::kSweepAt + .001;
    }
    in.next.reset();
}

void Hologram::nearer(float by) { zoom_ = std::clamp(zoom_ * by, .8f, 3.5f); }

std::vector<Seen2> Hologram::outline(int width, int height) const {
    std::vector<Seen2> out;
    const auto t = looking(kPitch + pitch_, zoom_, width, height);
    for (const auto* shape : {in_->now.shape.get(), in_->before.body ? in_->before.shape.get() : nullptr}) {
        if (!shape) continue;
        for (const auto& [far, y] : shape->round)
            for (const float angle : {-1.4f, -.9f, -.45f, 0.f, .45f, .9f, 1.4f}) out.push_back(seen_at(t, far * std::cos(angle), y, far * std::sin(angle), width, height));
    }
    return out;
}

float Hologram::foot(int width, int height) const { return seen_at(looking(kPitch + pitch_, zoom_, width, height), 0, 0, 0, width, height).y; }
float Hologram::disc(int width, int height) const { return seen_at(looking(kPitch + pitch_, zoom_, width, height), 1.08f, 0, 0, width, height).x; }

gpu::View* Hologram::draw(int width, int height) {
    auto& in = *in_;
    auto& c = in.device.context();
    in.fit(width, height);

    auto t = looking(kPitch + pitch_, zoom_, width, height);
    t.moved[0] = -2 * left_ / static_cast<float>(width);
    t.moved[1] = (1 - 2 * foot(width, height) / static_cast<float>(height)) * (1 - scale_);
    t.tall /= scale_, t.wide /= scale_;
    t.time = static_cast<float>(std::fmod(time_, 3600));
    // it turns by itself: at the end of the arrival it looks past the camera, three quarters to it
    const float angle = yaw_ + static_cast<float>(std::fmod(.72 + (time_ - kArrival) * .21, 2 * std::numbers::pi));
    t.turn[0] = std::cos(angle), t.turn[1] = std::sin(angle);
    const bool loose = in.loose(), changes = static_cast<bool>(in.before.body);
    t.high = std::max(in.now.shape->high, changes ? in.before.shape->high : 0);
    t.gather = static_cast<float>(std::clamp(age_ / Inside::kSweepAt, 0., loose ? kLoose : 1.));
    const double swept = loose ? 0 : (age_ - Inside::kSweepAt) / Inside::kSweepTakes;
    t.sweep = -.03f + eased(swept) * (t.high + .10f);
    t.sweeping = swept > 0 && swept < 1 ? std::min(1.f, static_cast<float>(std::min(swept, 1 - swept)) * 12) : 0;
    t.grow = changes ? 1.f : loose ? 0.f : eased((age_ - Inside::kGrowAt) / Inside::kGrowTakes);
    t.colour = .30f + .50f * t.grow;
    const float stands = loose ? 0 : eased((t.gather - .75) / .25);
    for (std::size_t i = 0; i < std::min<std::size_t>(in.now.shape->feet.size(), 8); ++i) {
        const auto& [x, z, wide, low] = in.now.shape->feet[i];
        const float to[4] = {x * t.turn[0] + z * t.turn[1], z * t.turn[0] - x * t.turn[1], wide, stands * std::exp(-low / .05f)};
        std::ranges::copy(to, t.feet[i]);
    }
    t.back = {.0125f, .0118f, .0118f};
    t.power = 1;

    in.people(c, in.mirrored, t, age_, true);
    in.people(c, in.seen, t, age_, false);

    t.mirror = 1;
    t.size[0] = static_cast<float>(width), t.size[1] = static_cast<float>(height);
    in.tell(c, t);
    in.screen(c, in.room, in.ps_scene.get(), {in.seen.one.from.get(), in.mirrored.one.from.get()});

    const auto pass = [&](const Inside::Target& to, const Inside::Target& from, gpu::Shader* shader, bool added) {
        t.size[0] = static_cast<float>(to.width), t.size[1] = static_cast<float>(to.height);
        t.texel[0] = 1.f / static_cast<float>(from.width), t.texel[1] = 1.f / static_cast<float>(from.height);
        in.tell(c, t);
        in.screen(c, to, shader, {from.from.get()}, added);
    };
    for (int i = 0; i < kLevels; ++i) {
        t.first = i ? 0.f : 1.f;
        pass(in.glow[i], i ? in.glow[i - 1] : in.room, in.ps_down.get(), false);
    }
    for (int i = kLevels - 1; i > 0; --i) pass(in.glow[i - 1], in.glow[i], in.ps_up.get(), true);
    t.size[0] = static_cast<float>(width), t.size[1] = static_cast<float>(height);
    in.tell(c, t);
    in.screen(c, in.shown, in.ps_final.get(), {in.room.from.get(), in.glow[0].from.get()});
    return in.shown.from.get();
}

}
