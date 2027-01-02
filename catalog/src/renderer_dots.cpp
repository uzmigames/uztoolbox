// A model of very many triangles in a portrait. The way of renderer_studio.cpp draws them again for every lamp, which is right for a model of a game and far too slow for a high of twenty million. Here they are
// drawn once for a picture, into dots that keep what the surface is there (dots.hlsl), and the lamps light the dots. The way of working is that of the view of UzMesh (docs/view.md there); the formulas are ours,
// so that the picture is the one that was approved. What else the lamps need is shadows:
//   at rest they come from the whole mesh, of which the card reads the places alone;
//   in motion from a mesh whose details are as large as a texel of the shadow map (coarse.hpp), and the bias of the shadow is never smaller than the way from one surface to the other.
// Skin, eyes, hair, cloth and what has a map of its relief stay with renderer_studio.cpp, in the same picture.
#include "fall.hpp"
#include "hues.hpp"
#include "renderer_tools.hpp"

#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kMovingTile = 1024;              // ManyData::kTile

bool by_one_bone(const Draw& d) { return d.skin < 0 && d.sheet < 0 && !d.placed && d.instances == 1; }

}  // namespace

// Which draws of this picture go through dots; none when it is not worth it, or when something is seen through.
void Renderer::find_dotted(const View& view) {
    dotted_.clear();
    beside_dots_ = by_dots_ = false;
    if (!dots || model_.draws.empty() || spreads(view)) return;
    std::vector<char> is(model_.draws.size(), 0);
    std::size_t triangles = 0;
    bool beside = false;
    for (std::size_t n = 0; n < is.size(); ++n) {
        const auto& d = model_.draws[n];
        if ((view.only >= 0 && d.object != view.only) || left_out(view.hidden, model_, d)) continue;
        const auto& m = model_.materials[d.material];
        if (m.blended) return;
        const bool coloured = m.base >= 0 && view.maps & MapColor;
        const bool dyed = static_cast<std::size_t>(d.material) < dyed_.size() && dyed_[d.material].mask;
        const bool thin = std::any_of(studio->thin.begin(), studio->thin.end(), [&](const auto& t) { return t.first == m.name; });
        const bool glows = view.maps & MapGlow && (m.glow >= 0 || m.emissive.x > 0 || m.emissive.y > 0 || m.emissive.z > 0);
        is[n] = by_one_bone(d) && !thin && m.cutoff <= 0 && !(m.normal >= 0 && view.maps & MapNormal) && !(m.relief.height >= 0 && view.maps & MapHeight) && !glows && !dyed && m.tiling.repeat <= 0
                                                     && !(coloured && (m.skin || m.fabric || m.hair || m.strand || m.eye > 0));
        if (is[n]) triangles += d.index_count / 3;
        else beside = true;
    }
    if (triangles < dots_from) return;
    dotted_ = std::move(is);
    beside_dots_ = beside;
    by_dots_ = true;
    if (!dots_) begin_dots();
}

void Renderer::begin_dots() {
    dots_ = std::make_unique<Dots>();
    auto& own = *dots_;
    own.block = device_->constants(sizeof(XMFLOAT4X4) + sizeof(XMFLOAT4));
    std::vector<float> scales(model_.draws.size(), 0);
    for (std::size_t n = 0; n < scales.size(); ++n) {
        const auto& d = model_.draws[n];
        if (!by_one_bone(d) || d.bone_base >= palette_.size()) continue;
        const auto& b = palette_[d.bone_base];
        scales[n] = std::sqrt(b._11 * b._11 + b._21 * b._21 + b._31 * b._31);
    }
    const float radius = std::max({model_.box.hi.x - model_.box.lo.x, model_.box.hi.y - model_.box.lo.y, model_.box.hi.z - model_.box.lo.z, 1e-3f}) / 2;
    own.work = std::thread([this, &own, scales = std::move(scales), cell = radius * 2.6f / kMovingTile] {
        try {
            const auto& mesh = static_cast<const Mesh&>(model_);
            {
                std::vector<XMFLOAT3> places(mesh.vertices.size());
                for (std::size_t i = 0; i < places.size(); ++i) places[i] = mesh.vertices[i].position;
                own.places = device_->buffer(places.size() * sizeof(XMFLOAT3), uz::RHIBufferUsage::VertexBuffer, places.data());
                device_->rhi().WaitForCopies();
                own.ready = 1;
            }
            for (int i = 0; i < 3 && !own.stop; ++i) {
                auto& level = own.levels[i];
                level.mesh = coarser(mesh, scales, cell / static_cast<float>(1 << i), own.stop);
                if (own.stop || level.mesh.corners.empty()) break;
                level.places = device_->buffer(level.mesh.places.size() * sizeof(XMFLOAT3), uz::RHIBufferUsage::VertexBuffer, level.mesh.places.data());
                level.corners = device_->buffer(level.mesh.corners.size() * 4, uz::RHIBufferUsage::IndexBuffer, level.mesh.corners.data());
                device_->rhi().WaitForCopies();
                fall::note("shadows in motion: %zu of %zu triangles, %.2f mm from the whole mesh", level.mesh.corners.size() / 3, mesh.indices.size() / 3, level.mesh.away * 1000);
                level.mesh.places = {};
                level.mesh.corners = {};
                own.ready = 2 + i;
            }
        } catch (const std::exception& e) { fall::note("shadows in motion: %s", e.what()); }   // the whole mesh does it too
        own.done = true;
    });
}

// The mesh for the shadows of a picture in motion whose maps are so wide, in metres; none when the whole one is needed.
const Dots::Level* Renderer::dots_level(float across) const {
    const float radius = std::max({model_.box.hi.x - model_.box.lo.x, model_.box.hi.y - model_.box.lo.y, model_.box.hi.z - model_.box.lo.z, 1e-3f}) / 2, part = across / (radius * 2.6f);
    const int ready = dots_ ? dots_->ready.load() : 0;
    const int i = part > .99f ? 0 : part > .495f ? 1 : 2;   // no map is narrower than .3 of it (draw_swift())
    return ready >= i + 2 ? &dots_->levels[i] : nullptr;
}

// Their shadow into the map that is the target, with the camera of the lamp in the frame.
void Renderer::cast_dotted(const Dots::Level* level) {
    if (dotted_.empty()) return;
    const bool places = dots_->ready >= 1;
    context_->topology(gpu::Topology::TriangleList);
    context_->pixel_shader(nullptr);
    context_->raster(cull_front_);   // as all opaque pieces
    context_->resources(0, {bones_view_});
    const auto whole = [&] {
        context_->layout(places ? line_layout_ : mesh_layout_);
        context_->vertex_shader(places ? vs_place_ : vs_depth_);
        context_->vertices(places ? dots_->places : vertices_, places ? sizeof(XMFLOAT3) : sizeof(Vertex));
        context_->indices(indices_);
    };
    if (level) {
        context_->layout(line_layout_);
        context_->vertex_shader(vs_place_);
        context_->vertices(level->places, sizeof(XMFLOAT3));
        context_->indices(level->corners);
    } else whole();
    for (std::size_t n = 0; n < dotted_.size(); ++n) {
        if (!dotted_[n]) continue;
        const auto& d = model_.draws[n];
        ObjectData o;
        o.bone_base = d.bone_base;
        context_->write(object_, &o, sizeof o);
        if (!level) context_->draw_indexed(d.index_count, 1, d.first_index, static_cast<int>(d.base_vertex));
        else if (const auto& part = level->mesh.parts[n]; part.count) context_->draw_indexed(part.count, 1, part.first, part.base);
    }
}

// Once for a picture: everything into dots. depth: of the picture, with what stands beside them in it already; view_proj: the one in the frame.
void Renderer::draw_dots(const View& view, gpu::View* depth, const XMFLOAT4X4& view_proj, int width, int height) {
    auto& own = *dots_;
    if (own.width != width || own.height != height) {
        own.srv = {}, own.rtv = {}, own.texture = {};
        auto t = target(width, height, gpu::Format::RGBA32Uint, kSamples, true);
        own.texture = t.texture, own.rtv = t.rtv, own.srv = t.srv;
        own.width = width, own.height = height;
    }
    struct { XMFLOAT4X4 back; XMFLOAT4 size; } block;
    XMStoreFloat4x4(&block.back, XMMatrixInverse(nullptr, XMLoadFloat4x4(&view_proj)));
    block.size = {static_cast<float>(width), static_cast<float>(height), 0, 0};
    context_->write(own.block, &block, sizeof block);
    context_->constants(3, {own.block});
    context_->no_resources(7, 1);
    context_->viewport(width, height);
    context_->targets(own.rtv, depth);
    context_->clear(own.rtv, {0, 0, 0, 0});
    context_->blend(opaque_);
    context_->depth(depth_on_);
    context_->layout(mesh_layout_);
    context_->vertices(vertices_, sizeof(Vertex));
    context_->indices(indices_);
    context_->topology(gpu::Topology::TriangleList);
    context_->vertex_shader(vs_lit_);
    context_->pixel_shader(ps_dot_);
    context_->resources(0, {bones_view_});
    for (std::size_t n = 0; n < dotted_.size(); ++n) {
        if (!dotted_[n]) continue;
        const auto& d = model_.draws[n];
        const auto& m = model_.materials[d.material];
        ObjectData o;   // as draw_model() has it, without what does not come here
        o.bone_base = d.bone_base;
        gpu::View* maps[5] = {};
        const auto bind = [&](int image, unsigned flag, int slot) {
            if (image < 0 || !(view.maps & flag)) return;
            o.maps |= flag;
            maps[slot] = maps_[image].view;
        };
        o.color = painted_ ? m.color : XMFLOAT4(kUnpainted, kUnpainted, kUnpainted, 1);
        if (painted_ || view.maps & MapAo) bind(m.base, MapColor, 0);
        if (m.base >= 0 && !(o.maps & MapColor)) o.color = {kUnpainted, kUnpainted, kUnpainted, m.color.w};
        const bool orm = m.orm < 0 || view.maps & MapOrm;
        o.roughness = orm ? m.roughness : .75f;
        o.metallic = orm ? m.metallic : 0;
        bind(m.orm, MapOrm, 2);
        bind(m.ao, MapAo, 3);
        context_->write(object_, &o, sizeof o);
        context_->resources(1, maps);
        context_->raster(m.two_sided ? cull_none_ : cull_back_);
        context_->draw_indexed(d.index_count, 1, d.first_index, static_cast<int>(d.base_vertex));
    }
    context_->no_targets();
}

void Renderer::finish_dots() {
    if (dots_ && dots_->work.joinable()) dots_->work.join();
}

}  // namespace catalog
