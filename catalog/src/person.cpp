#include "person.hpp"
#include "arms.hpp"
#include "renderer_tools.hpp"

#include "shaders/PSPerson.hpp"
#include "shaders/VSPerson.hpp"

#include <algorithm>

using namespace DirectX;

namespace catalog {
namespace {

struct PersonBlock {
    XMFLOAT3 right; float half_wide;       // what the picture shows as far away as the target, half of it
    XMFLOAT3 up; float half_high;
    XMFLOAT3 back; float off;              // of the eye from the target; 0: it sees without perspective
    XMFLOAT3 target; float reach;          // from the target to the nearest and to the farthest that is drawn
    XMFLOAT3 foot; float cosine;
    XMFLOAT3 clay; float sine;
};
static_assert(sizeof(PersonBlock) % 16 == 0);

constexpr float kClay[4] = {.60f, .57f, .53f, 0};   // as stored; the ground has the same colour and is clear, so that the edge has no dark rim
constexpr float kAside = .25f;                      // a quarter of a metre between the two, and a little more beside something large

float middle(float a, float b) { return (a + b) / 2; }

}  // namespace

Person::Person(Renderer& renderer, const std::filesystem::path& glb) : renderer_(&renderer) {
    const auto mesh = load_arm(glb);
    if (mesh.indices.empty()) throw std::runtime_error("nobody is in " + glb.filename().string());
    float low = 1e9f, high = -1e9f;
    half_ = 0;
    for (const auto& v : mesh.vertices) {
        const auto* p = reinterpret_cast<const float*>(&v);   // the place is the first of it (arena.cpp says so to the card)
        low = std::min(low, p[1]), high = std::max(high, p[1]);
        half_ = std::max({half_, std::abs(p[0]), std::abs(p[2])});
    }
    height_ = high - low;
    low_ = low;
    auto* d = renderer.device();
    vertices_ = d->buffer(mesh.vertices.size() * sizeof(mesh.vertices[0]), uz::RHIBufferUsage::VertexBuffer, mesh.vertices.data());
    indices_ = d->buffer(mesh.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, mesh.indices.data());
    count_ = static_cast<unsigned>(mesh.indices.size());
    block_ = d->constants(sizeof(PersonBlock));
    layout_ = d->layout({{"PLACE", 0, gpu::Format::RGB32Float, 0}, {"NORMAL", 0, gpu::Format::RGBA16Snorm, 12}});
    vs_ = d->shader(shader_VSPerson, uz::RHIShaderStages::Vertex, "VSPerson");
    ps_ = d->shader(shader_PSPerson, uz::RHIShaderStages::Pixel, "PSPerson");
}

XMFLOAT3 Person::beside(const Camera& camera, const Box& model) const {
    const float cosine = std::cos(camera.yaw), sine = std::sin(camera.yaw);   // the right of the picture, over the ground: (cosine, -sine)
    const float half = (std::abs(cosine) * (model.hi.x - model.lo.x) + std::abs(sine) * (model.hi.z - model.lo.z)) / 2;
    const float way = half + half_ + std::max(kAside, half * .12f);
    return {middle(model.lo.x, model.hi.x) + cosine * way, model.lo.y, middle(model.lo.z, model.hi.z) - sine * way};
}

float Person::room(const Camera& camera, const Box& model, float aspect) const {
    const auto foot = beside(camera, model);
    Camera wider = camera;
    for (int round = 0; round < 6; ++round) {   // with perspective the eye goes back with it, and what is near changes more than what is far
        float most = 1;
        for (const float side : {-half_, half_})
            for (const float up : {0.f, height_}) {
                const auto at = wider.place({foot.x + std::cos(camera.yaw) * side, foot.y + up, foot.z - std::sin(camera.yaw) * side}, aspect);
                most = std::max({most, std::abs(at.x - .5f) / .47f, (up > 0 ? .5f - at.y : at.y - .5f) / (up > 0 ? .41f : .47f)});   // over the head three lines are written
            }
        if (most <= 1.001f) break;
        wider.zoom /= most;
    }
    return camera.zoom / wider.zoom;
}

gpu::View* Person::draw(const Camera& camera, const Box& model, int width, int height) {
    width = std::clamp(width, 16, 8192), height = std::clamp(height, 16, 8192);
    const bool fits = width == width_ && height == height_px_;
    if (fits && camera == drawn_camera_ && std::memcmp(&model, &drawn_box_, sizeof model) == 0) return seen_;
    auto* d = renderer_->device();
    auto* c = renderer_->context();
    if (!fits) {
        auto colour = picture_of(width, height, gpu::Format::RGBA8Unorm, gpu::Usage::RenderTarget, "the person");
        auto depth = picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the depth of the person");
        colour.sampleCount = depth.sampleCount = kSamples;
        colour_ = d->texture(colour), to_ = d->view(colour_, gpu::Usage::RenderTarget);
        depth_ = d->texture(depth), deep_ = d->view(depth_, gpu::Usage::DepthStencil);
        shown_ = d->texture(picture_of(width, height, gpu::Format::RGBA8Unorm, gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "the person, as it is shown"));
        seen_ = d->view(shown_, gpu::Usage::ShaderResource);
        width_ = width, height_px_ = height;
    }
    drawn_camera_ = camera;
    drawn_box_ = model;

    const float aspect = static_cast<float>(width) / static_cast<float>(height), half = camera.extent(aspect);
    PersonBlock b{};
    XMStoreFloat3(&b.right, to_world(camera, 1, 0, 0));
    XMStoreFloat3(&b.up, to_world(camera, 0, 1, 0));
    b.back = camera_direction(camera);
    b.target = camera.target;
    b.half_wide = half * aspect, b.half_high = half;
    b.off = camera.perspective ? camera.away(aspect) : 0;
    b.foot = beside(camera, model);
    b.foot.y -= low_;
    const float far_away = std::abs(b.foot.x - b.target.x) + std::abs(b.foot.y - b.target.y) + std::abs(b.foot.z - b.target.z);
    b.reach = far_away + height_ * 2;
    const float turn = camera.yaw - .35f;   // not straight at the camera: a body is read better a little from the side
    b.cosine = std::cos(turn), b.sine = std::sin(turn);
    b.clay = {kClay[0], kClay[1], kClay[2]};

    c->write(block_, &b, sizeof b);
    c->constants(0, {block_});
    c->viewport(width, height);
    c->targets(to_, deep_);
    c->clear(to_, kClay);
    c->clear_depth(deep_);
    c->blend(opaque_);
    c->depth(depth_on_);
    c->raster(cull_none_);
    c->layout(layout_);
    c->vertices(vertices_, sizeof(BodyMesh::Vertex));
    c->indices(indices_);
    c->topology(gpu::Topology::TriangleList);
    c->vertex_shader(vs_);
    c->pixel_shader(ps_);
    c->draw_indexed(count_, 1, 0, 0);
    c->no_targets();
    c->resolve(shown_, colour_);
    return seen_;
}

}  // namespace catalog
