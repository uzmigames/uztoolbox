#include "arena.hpp"
#include "renderer_tools.hpp"

#include "shaders/PSBehind.hpp"
#include "shaders/PSBody.hpp"
#include "shaders/PSFigure.hpp"
#include "shaders/PSFigureShadow.hpp"
#include "shaders/PSNear.hpp"
#include "shaders/PSShow.hpp"
#include "shaders/PSWorld.hpp"
#include "shaders/VSAll.hpp"
#include "shaders/VSBody.hpp"
#include "shaders/VSBodyShadow.hpp"
#include "shaders/VSFigureShadow.hpp"
#include "shaders/VSWorld.hpp"
#include "shaders/VSWorldShadow.hpp"

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadow = 2048;
struct ArenaPart { float tint[4]; float cutoff, strands, metal, rough; float has_normal, has_orm, dyed, spare; unsigned hues[4]; float middles[4]; float glow[4]; };
constexpr float kNearReachWide = 3.6f;   // with a horse in it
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

constexpr gpu::Raster kOpen{.cullMode = gpu::RHICullMode::None};
constexpr gpu::Raster kSolid{}, kCasting{.cullMode = gpu::RHICullMode::None, .depthBias = 40, .slopeScaledDepthBias = 2, .depthClip = false};
constexpr gpu::Raster kWhole{.frontCounterClockwise = false};   // it goes round the other way than the blocks
constexpr gpu::Depth kNearest{.depthFunc = gpu::RHICompareFunc::Less}, kLast{.depthWrite = false}, kNone{.depthEnable = false, .depthWrite = false};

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
#define SHADER(kind, member, name) member = d->shader(shader_##name, uz::RHIShaderStages::kind, #name)
    SHADER(Vertex, vs_world_, VSWorld); SHADER(Vertex, vs_world_shadow_, VSWorldShadow); SHADER(Vertex, vs_body_, VSBody); SHADER(Vertex, vs_body_shadow_, VSBodyShadow); SHADER(Vertex, vs_all_, VSAll);
    SHADER(Vertex, vs_figure_shadow_, VSFigureShadow); SHADER(Pixel, ps_figure_shadow_, PSFigureShadow); SHADER(Pixel, ps_figure_, PSFigure);
    SHADER(Pixel, ps_world_, PSWorld); SHADER(Pixel, ps_body_, PSBody); SHADER(Pixel, ps_behind_, PSBehind); SHADER(Pixel, ps_near_, PSNear); SHADER(Pixel, ps_show_, PSShow);
#undef SHADER
    static_assert(sizeof(BodyMesh::Vertex) == 40 && sizeof(Blockout::Vertex) == 36);
    world_layout_ = d->layout({{"PLACE", 0, gpu::Format::RGB32Float, 0}, {"NORMAL", 0, gpu::Format::RGB32Float, 12}, {"COLOUR", 0, gpu::Format::RGB32Float, 24}});
    body_layout_ = d->layout({{"PLACE", 0, gpu::Format::RGB32Float, 0}, {"NORMAL", 0, gpu::Format::RGBA16Snorm, 12}, {"UV", 0, gpu::Format::RG32Float, 20},
                              {"BONES", 0, gpu::Format::RGBA16Uint, 28}, {"WEIGHTS", 0, gpu::Format::RGBA8Unorm, 36}});
    frame_ = d->constants(sizeof(ArenaFrame));

    auto shadow = picture_of(kShadow, kShadow, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the shadows");
    shadow.depthOrArraySize = 2;
    shadow_ = d->texture(shadow);
    for (unsigned i = 0; i < 2; ++i) shadow_to_[i] = d->view(shadow_, gpu::Usage::DepthStencil, {.mips = 1, .slice = i, .slices = 1, .array = true});
    shadow_view_ = d->view(shadow_, gpu::Usage::ShaderResource, {.array = true});
}

void Arena::set_body(const Skeleton& skeleton, const BodyMesh& body, const std::map<std::string, Picture>& maps) {
    auto* d = renderer_->device();
    body_vertices_ = d->buffer(body.vertices.size() * sizeof(BodyMesh::Vertex), uz::RHIBufferUsage::VertexBuffer, body.vertices.data());
    body_indices_ = d->buffer(body.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, body.indices.data());
    body_count_ = static_cast<unsigned>(body.indices.size());
    bones_ = d->written(skeleton.names.size() * sizeof(Matrix34), uz::RHIBufferUsage::StructuredBuffer, sizeof(Matrix34));
    bones_view_ = d->view(bones_);
    colour_ = renderer_->upload(maps.at("colour"), Texel::Color, true);
    normal_ = renderer_->upload(maps.at("normal"), Texel::Normal, true);
    orm_ = renderer_->upload(maps.at("orm"), Texel::Data, true);
}

void Arena::show_body(const std::vector<std::uint32_t>& indices) {
    body_count_ = static_cast<unsigned>(indices.size());
    if (body_count_) body_indices_ = renderer_->device()->buffer(indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, indices.data());
}

void Arena::set_figure(const std::string& name, const FigureMesh& mesh, std::size_t bones) {
    auto* d = renderer_->device();
    OnCard f;
    f.vertices = d->buffer(mesh.vertices.size() * sizeof(BodyMesh::Vertex), uz::RHIBufferUsage::VertexBuffer, mesh.vertices.data());
    f.indices = d->buffer(mesh.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, mesh.indices.data());
    f.bones = d->written(bones * sizeof(Matrix34), uz::RHIBufferUsage::StructuredBuffer, sizeof(Matrix34));
    f.bones_view = d->view(f.bones);
    for (const auto& image : mesh.images) f.maps.push_back(renderer_->upload(image.picture, image.texel, true));
    f.parts = mesh.parts;
    if (!part_) part_ = d->constants(sizeof(ArenaPart));
    dress(f);
    figures_[name] = std::move(f);
}

void Arena::wear(const std::string& name, const std::map<std::string, std::string>& worn) {
    if (const auto it = figures_.find(name); it != figures_.end()) it->second.worn = worn, dress(it->second);
}

void Arena::paint(const std::string& name, const std::map<std::string, std::array<int, 3>>& coat, std::vector<Texture> maps) {
    const auto it = figures_.find(name);
    if (it == figures_.end()) return;
    it->second.coat = coat;
    it->second.coat_maps = std::move(maps);
    dress(it->second);
}

void Arena::dye(const std::string& name, const std::vector<Dyeing>& parts) {
    const auto it = figures_.find(name);
    if (it == figures_.end()) return;
    it->second.dyed.clear();
    it->second.dyed = renderer_->hues().lay(*renderer_, parts);
}

void Arena::dress(OnCard& card) {
    card.drawn.clear();
    for (std::size_t i = 0; i < card.parts.size(); ++i) {
        const auto& p = card.parts[i];
        if (!p.choice.empty()) {
            const auto worn = card.worn.find(p.choice);
            const bool there = worn != card.worn.end() && (worn->second.empty() || std::any_of(card.parts.begin(), card.parts.end(), [&](const auto& q) { return q.choice == p.choice && q.label == worn->second; }));
            if (there ? p.label != worn->second : !p.by_default) continue;
        }
        OnCard::Drawn d{.part = i};
        const int own[] = {p.colour, p.normal, p.orm};
        gpu::View* const none[] = {static_cast<gpu::View*>(colour_.view), static_cast<gpu::View*>(normal_.view), static_cast<gpu::View*>(orm_.view)};
        const auto coat = card.coat.find(p.material);
        for (int k = 0; k < 3; ++k) {
            const int other = coat == card.coat.end() ? -1 : coat->second[k];
            d.maps[k] = other >= 0 ? static_cast<gpu::View*>(card.coat_maps[other].view) : own[k] >= 0 ? static_cast<gpu::View*>(card.maps[own[k]].view) : none[k];
        }
        if (p.glow >= 0) d.glow = static_cast<gpu::View*>(card.maps[p.glow].view);
        card.drawn.push_back(d);
    }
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
    world_vertices_ = d->buffer(v.size() * sizeof v[0], uz::RHIBufferUsage::VertexBuffer, v.data());
    world_indices_ = d->buffer(i.size() * 4, uz::RHIBufferUsage::IndexBuffer, i.data());
    world_count_ = static_cast<unsigned>(i.size());
    edge_ = world.edge;
}

Arena::Target Arena::target(int width, int height, gpu::Format format, int samples) {
    Target t;
    auto* device = renderer_->device();
    auto d = picture_of(width, height, format, gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "a picture");
    d.sampleCount = static_cast<std::uint8_t>(samples);
    t.texture = device->texture(d);
    t.rtv = device->view(t.texture, gpu::Usage::RenderTarget);
    t.srv = device->view(t.texture, gpu::Usage::ShaderResource);
    return t;
}

void Arena::resize(int width, int height) {
    if (width == width_ && height == height_) return;
    width_ = width; height_ = height;
    light_ = target(width, height, gpu::Format::RG11B10Float, kSamples);
    resolved_ = target(width, height, gpu::Format::RG11B10Float, 1);
    near_ = target((width + 1) / 2, (height + 1) / 2, gpu::Format::RG16Float, 1);
    shown_ = target(width, height, gpu::Format::RGBA8Unorm, 1);
    auto* d = renderer_->device();
    auto depth = picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the depth");
    depth.sampleCount = kSamples;
    depth_ = d->texture(depth);
    depth_to_ = d->view(depth_, gpu::Usage::DepthStencil);
    depth_view_ = d->view(depth_, gpu::Usage::ShaderResource);
}

gpu::View* Arena::draw(const Shot& shot, const std::vector<Matrix34>& bones, int width, int height) {
    resize(width, height);
    auto* c = renderer_->context();
    c->reset();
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
    const float near_reach = std::ranges::all_of(shot.figures, &Shown::held) ? kNearReach : kNearReachWide;
    XMStoreFloat4x4(&f.sun_near, light(near_reach));
    XMStoreFloat4x4(&f.sun_far, light(kFarReach));
    f.eye = shot.eye.at;
    f.stage = shot.stage ? 1.f : 0.f;
    f.edge = edge_;
    f.right = {b.right.x, b.right.y, b.right.z, wide};
    f.up = {b.up.x, b.up.y, b.up.z, tall};
    f.ahead = {b.ahead.x, b.ahead.y, b.ahead.z, 0};
    f.size = {static_cast<float>(width), static_cast<float>(height)};
    f.near_reach = near_reach; f.far_reach = kFarReach;
    f.focus = shot.focus;
    f.near_plane = kNear; f.far_plane = kFar;
    f.normal_way = 1; f.ao_reach = .5f;
    const bool body = shot.body && body_count_ && !bones.empty();
    if (body) c->write(bones_, bones.data(), bones.size() * sizeof(Matrix34));

    c->constants(0, {frame_});
    c->resources(0, {bones_view_});
    c->topology(gpu::Topology::TriangleList);
    for (const auto& s : shot.figures)
        if (const auto it = figures_.find(s.name); it != figures_.end()) c->write(it->second.bones, s.bones->data(), s.bones->size() * sizeof(Matrix34));
    const auto draw_world = [&](gpu::Shader* vs) {
        c->layout(world_layout_);
        c->vertices(world_vertices_, sizeof(Blockout::Vertex));
        c->indices(world_indices_);
        c->vertex_shader(vs);
        c->draw_indexed(world_count_, 1, 0, 0);
    };
    const auto draw_body = [&](gpu::Shader* vs) {
        if (!body) return;
        c->layout(body_layout_);
        c->vertices(body_vertices_, sizeof(BodyMesh::Vertex));
        c->indices(body_indices_);
        c->vertex_shader(vs);
        c->draw_indexed(body_count_, 1, 0, 0);
    };
    const auto draw_figures = [&](bool shadow) {   // after it the shaders, the maps and the bones have to be bound again
        for (const auto& s : shot.figures) {
            const auto it = figures_.find(s.name);
            if (it == figures_.end()) continue;
            const auto& card = it->second;
            c->layout(body_layout_);
            c->vertices(card.vertices, sizeof(BodyMesh::Vertex));
            c->indices(card.indices);
            c->resources(0, {card.bones_view});
            c->constants(1, {part_});
            c->vertex_shader(shadow ? vs_figure_shadow_ : vs_body_);
            for (const auto& d : card.drawn) {
                const auto& p = card.parts[d.part];
                ArenaPart set{{p.tint[0], p.tint[1], p.tint[2], p.tint[3]}, p.cutoff, p.strands, p.metal, p.rough, p.normal >= 0 ? 1.f : 0.f, p.orm >= 0 ? 1.f : 0.f};
                if (d.part < card.dyed.size() && card.dyed[d.part].mask) {
                    const auto& dye = card.dyed[d.part];
                    set.dyed = 1;
                    std::copy(dye.hues.begin(), dye.hues.end(), set.hues);
                    std::copy(dye.middles.begin(), dye.middles.end(), set.middles);
                    c->resources(25, {dye.mask, renderer_->hues().strips()});
                }
                if (d.glow) {
                    std::copy(std::begin(p.emissive), std::end(p.emissive), set.glow);
                    c->resources(27, {d.glow});
                }
                c->write(part_, &set, sizeof set);
                c->resources(1, d.maps);
                c->pixel_shader(shadow ? p.cutoff > 0 ? static_cast<gpu::Shader*>(ps_figure_shadow_) : nullptr : static_cast<gpu::Shader*>(ps_figure_));
                if (!shadow) c->raster(p.two_sided ? kOpen : kSolid);
                c->draw_indexed(p.count, 1, p.first, 0);
            }
        }
        if (shot.figures.empty()) return;
        c->resources(0, {bones_view_});
        if (shadow) c->pixel_shader(nullptr); else c->raster(kSolid);
    };

    c->viewport(kShadow, kShadow);
    c->raster(kCasting);
    c->depth(kNearest);
    for (int i = 0; i < 2; ++i) {   // near, then far
        f.body_only = i ? 0.f : 1.f;
        c->write(frame_, &f, sizeof f);
        c->targets(nullptr, shadow_to_[i]);
        c->clear_depth(shadow_to_[i]);
        draw_world(vs_world_shadow_);
        draw_body(vs_body_shadow_);
        draw_figures(true);
    }

    renderer_->lap("shadows");
    c->viewport(width, height);
    c->raster(kSolid);
    c->targets(light_.rtv, depth_to_);
    c->clear_depth(depth_to_);
    gpu::View* const maps[] = {colour_.view, normal_.view, orm_.view, shadow_view_};
    c->resources(1, maps);
    draw_figures(false);
    c->resources(1, maps);
    c->pixel_shader(ps_body_);
    draw_body(vs_body_);
    c->pixel_shader(ps_world_);
    draw_world(vs_world_);
    const auto whole = [&](gpu::Shader* ps) {
        c->layout(nullptr);
        c->raster(kWhole);
        c->vertex_shader(vs_all_);
        c->pixel_shader(ps);
        c->draw(3);
    };
    c->depth(kLast);
    whole(ps_behind_);

    renderer_->lap("light");
    c->no_targets();
    c->resolve(resolved_.texture, light_.texture);
    gpu::View* light_seen = resolved_.srv;
    if (!shot.effects.empty()) {
        const auto as = [](const Vec3& v) { return XMFLOAT3{v.x, v.y, v.z}; };
        EffectView from{.width = width, .height = height, .eye = as(shot.eye.at), .right = as(b.right), .up = as(b.up), .forward = as(b.ahead), .half_width = wide, .half_height = tall, .perspective = true, .near_plane = kNear, .far_plane = kFar};
        const EffectLight by = shot.stage   // sun_light and sky_light of arena.hlsl
            ? EffectLight{as(Vec3{4.3f, 3.85f, 3.3f} * (1 / XM_PI)), as(f.sun), as(Vec3{.30f, .32f, .37f} * .62f), as(Vec3{.12f, .105f, .09f} * .62f)}
            : EffectLight{as(Vec3{4.1f, 3.55f, 2.8f} * (1 / XM_PI)), as(f.sun), as(Vec3{.62f, .74f, .95f} * .50f), as(Vec3{.30f, .27f, .23f} * .50f)};
        for (auto* e : shot.effects) light_seen = e->within(light_seen, depth_view_, from, by);
        c->constants(0, {frame_});
        c->topology(gpu::Topology::TriangleList);
        renderer_->lap("effect");
    }
    c->depth(kNone);
    c->resources(5, {depth_view_});
    c->viewport((width + 1) / 2, (height + 1) / 2);
    c->targets(near_.rtv);
    whole(ps_near_);
    c->viewport(width, height);
    c->targets(shown_.rtv);
    c->resources(6, {light_seen});
    c->resources(7, {near_.srv});
    whole(ps_show_);
    renderer_->lap("show");
    c->reset();
    return shown_.srv;
}

}  // namespace catalog
