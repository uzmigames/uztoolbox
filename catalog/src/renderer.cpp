#include "renderer_tools.hpp"
#include "hues.hpp"

#include "shaders/PSBlur.hpp"
#include "shaders/PSContact.hpp"
#include "shaders/PSCloth.hpp"
#include "shaders/PSCutout.hpp"
#include "shaders/PSEasu.hpp"
#include "shaders/PSFloor.hpp"
#include "shaders/PSLine.hpp"
#include "shaders/PSLit.hpp"
#include "shaders/PSLitRelief.hpp"
#include "shaders/PSFade.hpp"
#include "shaders/PSMany.hpp"
#include "shaders/PSManyCloth.hpp"
#include "shaders/PSManyCut.hpp"
#include "shaders/PSManyRelief.hpp"
#include "shaders/PSManyReliefCut.hpp"
#include "shaders/PSManyTorn.hpp"
#include "shaders/PSManyUnder.hpp"
#include "shaders/PSMomentsH.hpp"
#include "shaders/PSMomentsV.hpp"
#include "shaders/PSPicture.hpp"
#include "shaders/PSPictureUi.hpp"
#include "shaders/PSPortrait.hpp"
#include "shaders/PSPortraitShares.hpp"
#include "shaders/PSDepth.hpp"
#include "shaders/PSDot.hpp"
#include "shaders/PSDotsMoving.hpp"
#include "shaders/PSDotsStill.hpp"
#include "shaders/PSSpread.hpp"
#include "shaders/PSStudio.hpp"
#include "shaders/PSUnder.hpp"
#include "shaders/PSRcas.hpp"
#include "shaders/VSDepth.hpp"
#include "shaders/VSFloor.hpp"
#include "shaders/VSLine.hpp"
#include "shaders/VSLit.hpp"
#include "shaders/VSPicture.hpp"
#include "shaders/VSPlace.hpp"
#include "shaders/VSScreen.hpp"
#include "shaders/VSUv.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <unordered_set>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadowSize = 2048, kContactSize = 1024;
constexpr float kBackground[4] = {0x25 / 255.f, 0x26 / 255.f, 0x28 / 255.f, 1};
constexpr float kBackdrop[4] = {141 / 255.f, 142 / 255.f, 148 / 255.f, 1};   // the middle of the ref_match backdrop
// ref_match (Render-Comparison-Standard.json): key 6 degrees to the left of the camera and 45 degrees up, Gaussian of
// 20 degrees and peak 13.0627; fill radiance of the sky and of the floor.
constexpr float kKeyIrradiance = 13.0627f * XM_PI * (20 * XM_PI / 180) * (20 * XM_PI / 180);
constexpr float kSharpness = .87f;   // of FSR, in halvings: 0 is its sharpest
constexpr float kSky = 0.050415f, kFloor = 0.028787f, kFrameFill = 0.96f;

}  // namespace

void Camera::frame(const Box& box, Side side) {
    const float width = box.hi.x - box.lo.x, height = box.hi.y - box.lo.y, depth = box.hi.z - box.lo.z;
    yaw = side == Side::Front ? 0 : side == Side::Back ? XM_PI : side == Side::Profile ? XM_PIDIV2 : XM_PI / 6;
    pitch = 6 * XM_PI / 180;   // slightly above the horizon
    zoom = 1;
    target = {(box.lo.x + box.hi.x) / 2, (box.lo.y + box.hi.y) / 2, (box.lo.z + box.hi.z) / 2};
    const float x = std::abs(std::sin(yaw)), z = std::abs(std::cos(yaw));
    half_width = std::max(1e-3f, (z * width + x * depth) / 2 / kFrameFill);
    half_height = std::max(1e-3f, (height * std::cos(pitch) + (x * width + z * depth) * std::sin(pitch)) / 2 / kFrameFill);
}

void Camera::fit(const Model& model, int clip, float time, int only) {
    const auto toward = camera_direction(*this);
    const XMMATRIX turn = XMMatrixLookToRH(XMVectorZero(), -XMLoadFloat3(&toward), to_world(*this, 0, 1, 0));
    const Box seen = pose_box(model, clip, time, turn, only);
    half_width = std::max(1e-3f, (seen.hi.x - seen.lo.x) / 2 / kFrameFill);
    half_height = std::max(1e-3f, (seen.hi.y - seen.lo.y) / 2 / kFrameFill);
    zoom = 1;
    XMStoreFloat3(&target, XMVector3TransformNormal((XMLoadFloat3(&seen.lo) + XMLoadFloat3(&seen.hi)) / 2, XMMatrixTranspose(turn)));
}

XMFLOAT2 Camera::place(const XMFLOAT3& point, float aspect) const {
    const XMVECTOR d = XMLoadFloat3(&point) - XMLoadFloat3(&target);
    float half = extent(aspect);
    const float x = XMVectorGetX(XMVector3Dot(d, to_world(*this, 1, 0, 0))), y = XMVectorGetX(XMVector3Dot(d, to_world(*this, 0, 1, 0)));
    if (perspective) {   // half of what is seen as far away as the point; behind the eye it is seen nowhere
        const auto back = camera_direction(*this);
        const float off = away(aspect);
        half *= std::max(1e-6f, 1 - XMVectorGetX(XMVector3Dot(d, XMLoadFloat3(&back))) / off);
    }
    return {.5f + x / (2 * half * aspect), .5f - y / (2 * half)};
}

void XM_CALLCONV Camera::ray(float x, float y, float aspect, XMVECTOR& from, XMVECTOR& direction) const {
    const float half = extent(aspect);
    const auto back = camera_direction(*this);
    if (perspective) {
        const float off = away(aspect);
        from = XMLoadFloat3(&target) + XMLoadFloat3(&back) * off;
        direction = XMVector3Normalize(to_world(*this, 1, 0, 0) * ((x - .5f) * 2 * half * aspect) + to_world(*this, 0, 1, 0) * ((.5f - y) * 2 * half) - XMLoadFloat3(&back) * off);
        return;
    }
    direction = -XMLoadFloat3(&back);
    from = XMLoadFloat3(&target) + to_world(*this, 1, 0, 0) * ((x - .5f) * 2 * half * aspect) + to_world(*this, 0, 1, 0) * ((.5f - y) * 2 * half) - direction * 1000;
}

Renderer::Renderer() {
    hues_ = std::make_unique<HueCard>();
    auto card = wanted;
    card.onError = fall::card;
    try {
        device_ = std::make_unique<gpu::Device>(card);
    } catch (const std::runtime_error& e) {   // no Shader Model 6.6 here: Direct3D 11 draws the same picture
        if (card.backend != uz::RHIBackend::DX12) throw;
        fall::note("Direct3D 11 in place of 12: %s", e.what());
        std::fprintf(stderr, "UzCatalog: Direct3D 11 in place of 12: %s\n", e.what());
        card.backend = uz::RHIBackend::DX11;
        device_ = std::make_unique<gpu::Device>(card);
    }
    context_ = &device_->context();
    fall::card_of(&device_->rhi());

#define SHADER(kind, member, name) member = device_->shader(shader_##name, uz::RHIShaderStages::kind, #name)
    SHADER(Vertex, vs_lit_, VSLit); SHADER(Vertex, vs_depth_, VSDepth); SHADER(Vertex, vs_screen_, VSScreen);
    SHADER(Vertex, vs_floor_, VSFloor); SHADER(Vertex, vs_line_, VSLine); SHADER(Vertex, vs_uv_, VSUv); SHADER(Vertex, vs_picture_, VSPicture);
    SHADER(Pixel, ps_lit_, PSLit); SHADER(Pixel, ps_lit_relief_, PSLitRelief); SHADER(Pixel, ps_many_relief_, PSManyRelief); SHADER(Pixel, ps_many_relief_cut_, PSManyReliefCut); SHADER(Pixel, ps_cloth_, PSCloth); SHADER(Pixel, ps_cutout_, PSCutout); SHADER(Pixel, ps_contact_, PSContact);
    SHADER(Pixel, ps_moments_v_, PSMomentsV); SHADER(Pixel, ps_moments_h_, PSMomentsH); SHADER(Pixel, ps_blur_, PSBlur);
    SHADER(Pixel, ps_floor_, PSFloor); SHADER(Pixel, ps_line_, PSLine); SHADER(Pixel, ps_picture_, PSPicture); SHADER(Pixel, ps_picture_ui_, PSPictureUi); SHADER(Pixel, ps_depth_, PSDepth);
    SHADER(Pixel, ps_fade_, PSFade); SHADER(Pixel, ps_many_, PSMany); SHADER(Pixel, ps_many_cloth_, PSManyCloth); SHADER(Pixel, ps_many_under_, PSManyUnder); SHADER(Pixel, ps_many_torn_, PSManyTorn); SHADER(Pixel, ps_many_cut_, PSManyCut); SHADER(Pixel, ps_dot_, PSDot); SHADER(Pixel, ps_dots_moving_, PSDotsMoving); SHADER(Pixel, ps_dots_still_, PSDotsStill); SHADER(Vertex, vs_place_, VSPlace);
    SHADER(Pixel, ps_under_, PSUnder); SHADER(Pixel, ps_gather_, PSStudio); SHADER(Pixel, ps_portrait_, PSPortrait); SHADER(Pixel, ps_portrait_shares_, PSPortraitShares); SHADER(Pixel, ps_spread_, PSSpread); SHADER(Pixel, ps_easu_, PSEasu); SHADER(Pixel, ps_rcas_, PSRcas);
#undef SHADER
    mesh_layout_ = device_->layout({{"POSITION", 0, gpu::Format::RGB32Float, offsetof(Vertex, position)}, {"NORMAL", 0, gpu::Format::RGB32Float, offsetof(Vertex, normal)},
                                    {"TANGENT", 0, gpu::Format::RGBA32Float, offsetof(Vertex, tangent)}, {"TEXCOORD", 0, gpu::Format::RG32Float, offsetof(Vertex, uv)},
                                    {"JOINTS", 0, gpu::Format::RGBA16Uint, offsetof(Vertex, joints)}, {"WEIGHTS", 0, gpu::Format::RGBA16Unorm, offsetof(Vertex, weights)}});
    line_layout_ = device_->layout({{"POSITION", 0, gpu::Format::RGB32Float, 0}});
    frame_ = device_->constants(sizeof(FrameData));
    object_ = device_->constants(sizeof(ObjectData));

    shadow_depth_ = device_->texture(picture_of(kShadowSize, kShadowSize, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the shadow map"));
    shadow_dsv_ = device_->view(shadow_depth_, gpu::Usage::DepthStencil);
    shadow_srv_ = device_->view(shadow_depth_, gpu::Usage::ShaderResource);
    moments_ = target(kShadowSize, kShadowSize, gpu::Format::RG16Unorm);
    moments_temp_ = target(kShadowSize, kShadowSize, gpu::Format::RG16Unorm);
    contact_ = target(kContactSize, kContactSize, gpu::Format::R8Unorm);
    contact_temp_ = target(kContactSize, kContactSize, gpu::Format::R8Unorm);
}

Renderer::Target Renderer::target(int width, int height, gpu::Format format, int samples, bool read) {
    auto d = picture_of(width, height, format, samples > 1 && !read ? gpu::Usage::RenderTarget : gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "a picture");
    d.sampleCount = static_cast<std::uint8_t>(samples);
    Target out;
    out.texture = device_->texture(d);
    out.rtv = device_->view(out.texture, gpu::Usage::RenderTarget);
    if (samples == 1 || read) out.srv = device_->view(out.texture, gpu::Usage::ShaderResource);
    return out;
}

void Renderer::resize(Canvas& canvas, int width, int height) {
    if (width == canvas.width && height == canvas.height && (!effect || canvas.depth_srv)) return;
    canvas = {};
    canvas.color = target(width, height, gpu::Format::RGBA8Unorm, kSamples);
    auto d = picture_of(width, height, gpu::Format::D32Float, effect ? gpu::Usage::DepthStencil | gpu::Usage::ShaderResource : gpu::Usage::DepthStencil, "the depth");
    d.sampleCount = kSamples;
    canvas.depth = device_->texture(d);
    if (effect) canvas.depth_srv = device_->view(canvas.depth, gpu::Usage::ShaderResource);
    canvas.dsv = device_->view(canvas.depth, gpu::Usage::DepthStencil);
    canvas.shown = target(width, height, gpu::Format::RGBA8Unorm);
    canvas.width = width;
    canvas.height = height;
}

Texture Renderer::upload(const Picture& picture, Texel texel, bool mipmaps, bool beside) {
    Texture out;
    out.width = picture.width;
    out.height = picture.height;
    out.texel = texel;
    const bool normal = texel == Texel::Normal;
    std::vector<std::uint16_t> xy;
    if (normal) {   // z is rebuilt in the shader: half the memory, the same normal
        xy.resize(std::size_t(picture.width) * picture.height);
        const auto* from = picture.rgba.data();
        for (std::size_t i = 0; i < xy.size(); ++i) xy[i] = static_cast<std::uint16_t>(from[i * 4] | from[i * 4 + 1] << 8);
    }
    const void* texels = normal ? static_cast<const void*>(xy.data()) : picture.rgba.data();
    auto d = picture_of(picture.width, picture.height, normal ? gpu::Format::RG8Unorm : texel == Texel::Height ? gpu::Format::RG16Unorm : gpu::Format::RGBA8Unorm, mipmaps ? gpu::Usage::ShaderResource | gpu::Usage::RenderTarget : gpu::Usage::ShaderResource, "a texture");
    d.alsoSrgb = !normal && texel != Texel::Height;
    if (mipmaps) d.mipLevels = levels_of(picture.width, picture.height);
    const uz::RHISubresourceData first{texels, d.width * (normal ? 2 : 4)};
    out.texture = device_->texture(d, {&first, 1});
    out.picture = device_->view(out.texture, gpu::Usage::ShaderResource);
    out.view = texel == Texel::Color ? device_->view(out.texture, gpu::Usage::ShaderResource, {}, gpu::Format::RGBA8Srgb) : out.picture;
    if (mipmaps && !beside) context_->generate_mips(out.view);
    return out;
}

void Renderer::dye(const std::vector<Dyeing>& materials) {
    dyed_.clear();
    dyed_ = hues_->lay(*this, materials);
}

Renderer::~Renderer() { fall::card_of(nullptr); }

void Renderer::close() {
    dots_.reset();
    loaded_ = timing_ = away_ = false;
    frame_ms_ = 0;
    wardrobe_.reset();
    dressed_.reset();
    model_ = {};
    own_look_.reset();
    fresh_.clear();
    whole_mesh_.reset();
    maps_.clear();
    dyed_.clear();
    shifts_.clear();
    vertices_.reset(); indices_.reset(); bones_.reset(); bones_view_.reset(); lines_.reset(); uv_edges_.reset();
    uv_edge_count_ = 0;
    forget_mesh();
    available_ = 0;
    posed_clip_ = -2;
    context_->reset();
    context_->finish();   // released resources leave the card now, before the next model arrives, and so does what the driver keeps of them for later
}

void Renderer::forget_mesh() {   // what out of doors knows of the mesh that was open: its shadows, and the list of what stands in it, with its draws and materials
    if (!day_) return;
    day_->box_clip = -2;
    day_->rounds = 0;
    day_->outdoors.reset();
}

std::uint64_t Renderer::weight(const Model& model) {
    std::uint64_t bytes = model.vertices.size() * sizeof(Vertex) + model.indices.size() * 4;
    for (const auto& image : model.images) bytes += image.picture.rgba.size() / (image.texel == Texel::Normal ? 2 : 1) * 4 / 3;   // with its smaller levels
    return bytes;
}

void Renderer::give_way() {
    dots_.reset();
    away_ = true;
    vertices_.reset(); indices_.reset();
    for (auto& map : maps_) map = {};
    context_->reset();
    context_->finish();
}

void Renderer::rest() {
    dots_.reset();
    leave_day();
    away_ = true;
    vertices_.reset(); indices_.reset(); bones_.reset(); bones_view_.reset(); lines_.reset(); uv_edges_.reset();
    for (auto& map : maps_) map = {};
    wardrobe_.reset();
    dressed_.reset();
    dyed_.clear();
    shifts_.clear();
    uv_edge_count_ = 0;
    posed_clip_ = -2;
    full_ = small_ = {};
    enlarged_ = large_ = {};
    large_width_ = large_height_ = 0;
    in_portrait_ = false;
    portrait_.reset(); swift_.reset();
    shown_.reset();
    context_->reset();
    context_->finish();
}

std::optional<Renderer::Brought> Renderer::bring(Model& model) {
    try {
        Brought out;
        for (const auto& image : model.images) out.maps.push_back(image.picture.rgba.empty() ? Texture{} : upload(image.picture, image.texel, true, true));
        out.vertices = device_->buffer(model.vertices.size() * sizeof(Vertex), uz::RHIBufferUsage::VertexBuffer, model.vertices.data());
        out.indices = device_->buffer(model.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, model.indices.data());
        device_->rhi().WaitForCopies();
        for (auto& image : model.images) image.picture = {};
        return out;
    } catch (const std::exception&) { return {}; }
}

static constexpr std::uint32_t kManyBones = 1024;

void Renderer::upload_mesh(Brought* brought) {
    dots_.reset();
    vertices_ = brought ? std::move(brought->vertices) : device_->buffer(model_.vertices.size() * sizeof(Vertex), uz::RHIBufferUsage::VertexBuffer, model_.vertices.data());
    indices_ = brought ? std::move(brought->indices) : device_->buffer(model_.indices.size() * 4, uz::RHIBufferUsage::IndexBuffer, model_.indices.data());
    wardrobe_ = model_.sheets.empty() ? nullptr : std::make_unique<Wardrobe>(model_);
    dressed_ = wardrobe_ ? device_->written(wardrobe_->vertices() * sizeof(Vertex), uz::RHIBufferUsage::VertexBuffer) : nullptr;
    const std::size_t bones = (model_.palette_size + (wardrobe_ ? 1 : 0)) * sizeof(XMFLOAT3X4);   // those of a map are many, change seldom and are read by every corner: they lie on the card
    bones_ = model_.palette_size > kManyBones ? device_->buffer(bones, uz::RHIBufferUsage::StructuredBuffer, nullptr, sizeof(XMFLOAT3X4), "the places") : device_->written(bones, uz::RHIBufferUsage::StructuredBuffer, sizeof(XMFLOAT3X4));
    bones_view_ = device_->view(bones_);
    uv_edges_.reset();
    uv_edge_count_ = 0;
    posed_clip_ = -2;
    forget_mesh();
    timing_ = false;
    first_time_ = true;
    frame_ms_ = 0;
}

void Renderer::show_level(Model&& level) {
    dots_.reset();
    Mesh mesh = fit_level(std::move(level), model_);
    if (!whole_mesh_) whole_mesh_ = std::move(static_cast<Mesh&>(model_));
    static_cast<Mesh&>(model_) = std::move(mesh);
    upload_mesh();
}

void Renderer::show_whole() {
    if (!whole_mesh_) return;
    dots_.reset();
    static_cast<Mesh&>(model_) = std::move(*whole_mesh_);
    whole_mesh_.reset();
    upload_mesh();
}

bool Renderer::wear(const Worn& worn) {
    auto unworn = unworn_of(model_, worn);
    if (unworn == model_.unworn) return false;
    model_.unworn = std::move(unworn);
    model_.box = pose_box(model_, -1, 0);
    uv_edges_.reset();
    if (day_) {
        day_->box_clip = -2;   // what throws the shadows is measured again
        day_->left = kSides;
        day_->ready = day_->next = 0;
        day_->sun_drawn = false;
    }
    shadow_key_.w = -1;
    return true;
}

void Renderer::shift(std::vector<XMFLOAT4X4> by_object) {
    shifts_ = std::move(by_object);
    posed_clip_ = -2;
    if (day_) {   // what throws the shadows stands elsewhere
        day_->box_clip = -2;
        day_->left = kSides;
        day_->ready = day_->next = 0;
        day_->sun_drawn = false;
    }
    shadow_key_.w = -1;
}

double Renderer::frame_ms() {
    std::vector<uz::GpuTimingResult> parts;
    double ms = 0;
    if (timing_ && device_->rhi().GpuProfilerReadCompletedFrame(parts, ms)) {
        timing_ = false;
        laps_.clear();
        for (auto& p : parts) laps_.push_back({std::move(p.name), p.milliseconds});
        if (!std::exchange(first_time_, false) && ms > 0) frame_ms_ = ms;
    }
    return frame_ms_;
}

void Renderer::open(Model&& model, bool painted, std::optional<Brought> brought) {
    close();
    model_ = std::move(model);
    painted_ = painted;
    upload_mesh(brought ? &*brought : nullptr);
    if (brought) {
        maps_ = std::move(brought->maps);
        for (const auto& map : maps_) if (map.view) context_->generate_mips(map.view);
    } else for (auto& image : model_.images) {
        maps_.push_back(image.picture.rgba.empty() ? Texture{} : upload(image.picture, image.texel, true));
        image.picture = {};
    }
    for (const auto& m : model_.materials)
        available_ |= (m.base >= 0 ? MapColor : 0) | (m.normal >= 0 ? MapNormal : 0) | (m.orm >= 0 ? MapOrm : 0) | (m.ao >= 0 ? MapAo : 0) | (m.glow >= 0 ? MapGlow : 0) | (m.relief.height >= 0 ? MapHeight : 0);
    loaded_ = true;
}

const Texture* Renderer::map_picture(const std::string& kind, const std::string& set, XMFLOAT4& mask) const {
    const Material* found = nullptr;   // the exporter names a material preview_<set>, the live build of a creature may name it <set>
    for (const auto& m : model_.materials)
        if (m.name == "preview_" + set || m.name == set || (!found && m.name.rfind("preview_", 0) == 0)) found = &m;
    if (!found) return nullptr;
    mask = {1, 1, 1, kind == "normal" ? 2.f : 1.f};
    int at = kind == "basecolor" ? found->base : kind == "normal" ? found->normal : kind == "orm" ? found->orm : kind == "emissive" ? found->glow : -1;
    if (kind == "ao") {
        at = found->ao >= 0 ? found->ao : painted_ ? -1 : found->base;   // an unpainted piece carries its occlusion as colour
        mask = {1, 0, 0, 1};
    } else if (kind == "opacity" && found->cutoff > 0) {
        at = found->base;
        mask = {-1, 0, 0, 1};
    }
    return at >= 0 && maps_[at].texture ? &maps_[at] : nullptr;
}

bool Renderer::move_cloth(View& view, float seconds, float rate) {
    view.cloth_state = 0;
    if (!wardrobe_ || !view.cloth || view.mode == Mode::Uv || like_a_photograph(view)) return false;
    const bool moves = wardrobe_->follow(view.clip, view.time, seconds, rate, view.wind);
    view.cloth_state = wardrobe_->state();
    return moves;
}

void Renderer::settle_cloth(View& view) {
    view.cloth_state = 0;
    if (!wardrobe_ || !view.cloth) return;
    wardrobe_->begin(view.clip, view.time, view.wind);
    view.cloth_state = wardrobe_->state();
}

bool Renderer::lights_skin(const Material& m) const { return m.skin && (m.all_skin || skin_of_all) && skin_in_studio; }

bool Renderer::spreads(const View& view) const {
    if (!skin_spreads || !painted_ || !painted(view.mode) || !(view.maps & MapColor)) return false;
    return std::any_of(model_.draws.begin(), model_.draws.end(), [&](const auto& d) { return (view.only < 0 || d.object == view.only) && !left_out(view.hidden, model_, d) && lights_skin(model_.materials[d.material]) && model_.materials[d.material].base >= 0; });
}

// The light that goes into the skin, into a picture of its own, then spread across and down. The constants of the picture are in frame_ already.
void Renderer::draw_under(const View& view, Canvas& canvas, int width, int height, gpu::View* shadow, gpu::Shader* shader) {
    if (!canvas.under.texture) {
        canvas.under = target(width, height, gpu::Format::RGBA16Float);
        canvas.under_temp = target(width, height, gpu::Format::RGBA16Float);
        canvas.under_depth = device_->texture(picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the depth of the skin"));
        canvas.under_dsv = device_->view(canvas.under_depth, gpu::Usage::DepthStencil);
    }
    const float none[4] = {0, 0, 0, -1000};
    context_->no_resources(23, 1);
    context_->viewport(width, height);
    context_->targets(canvas.under.rtv, canvas.under_dsv);
    context_->clear(canvas.under.rtv, none);
    context_->clear_depth(canvas.under_dsv);
    context_->blend(opaque_);
    context_->depth(depth_on_);
    context_->pixel_shader(shader ? shader : ps_under_.get());
    context_->resources(6, {shadow});
    context_->resources(24, {thin_srv_});
    draw_model(PassUnder, view);
    for (const bool down : {false, true}) {
        ObjectData o;
        o.line = {down ? 0.f : 1.f, down ? 1.f : 0.f, 0, 0};
        context_->write(object_, &o, sizeof o);
        fill(ps_spread_, down ? canvas.under : canvas.under_temp, down ? canvas.under_temp.srv : canvas.under.srv, width, height);
    }
}

void Renderer::draw_blended(const View& view) {
    if (!painted_ || !painted(view.mode) || std::none_of(model_.draws.begin(), model_.draws.end(), [&](const Draw& d) { return model_.materials[d.material].blended; })) return;
    context_->blend(glazed_);
    context_->depth(depth_read_);
    draw_model(PassOver, view);
    context_->blend(opaque_);
    context_->depth(depth_on_);
}

void Renderer::draw_model(unsigned pass, const View& view) {
    constexpr unsigned stride = sizeof(Vertex);
    context_->layout(mesh_layout_);
    context_->vertices(vertices_, stride);
    context_->indices(indices_);
    context_->topology(gpu::Topology::TriangleList);
    const bool day = pass == PassFirst || pass == PassDay || pass == PassDayBacks, backs = pass == PassBacks || pass == PassDayBacks;
    context_->vertex_shader(day ? sunny_.model : pass == PassLit || pass == PassUnder || pass == PassOver || pass == PassOpen ? vs_lit_ : vs_depth_);
    context_->resources(0, {bones_view_});
    for (const auto& d : model_.draws) {
        if ((view.only >= 0 && d.object != view.only) || left_out(view.hidden, model_, d)) continue;
        if (!dotted_.empty() && dotted_[&d - model_.draws.data()] && (pass == PassLit || pass == PassOpen || pass == PassShadow)) continue;   // renderer_dots.cpp
        const auto& m = model_.materials[d.material];
        if ((pass == PassUnder || pass == PassThin) && (!lights_skin(m) || m.base < 0)) continue;
        if (m.blended ? pass != PassOver && pass != PassWire : pass == PassOver) continue;
        ObjectData o;
        const bool moves = posed_cloth_ && d.sheet >= 0;   // cloth: its vertices are where they belong already
        o.bone_base = moves ? model_.palette_size : d.bone_base;
        gpu::View* maps[5] = {};
        bool relief = false;
        if (pass == PassBehindWire) {
            o.line = XMFLOAT4(kBackground);
        } else if (pass == PassWire) {
            o.line = {0x8a / 255.f, 0x8b / 255.f, 0x90 / 255.f, 1};
        } else if (view.mode == Mode::Clay) {
            o.color = {kUnpainted, kUnpainted, kUnpainted, 1};
            o.roughness = .9f;
        } else {
            const auto bind = [&](int image, unsigned flag, int slot) {
                if (image < 0 || !(view.maps & flag)) return;
                o.maps |= flag;
                maps[slot] = maps_[image].view;
            };
            o.color = painted_ ? m.color : XMFLOAT4(kUnpainted, kUnpainted, kUnpainted, 1);
            o.cutoff = m.cutoff;
            // the occlusion of an unpainted piece is its colour: that switch turns it off as well
            if (painted_ || view.maps & MapAo) bind(m.base, MapColor, 0);
            if (m.base >= 0 && !(o.maps & MapColor)) o.color = {kUnpainted, kUnpainted, kUnpainted, m.color.w};
            bind(m.normal, MapNormal, 1);
            const bool orm = m.orm < 0 || view.maps & MapOrm;
            o.roughness = orm ? m.roughness : .75f;
            o.metallic = orm ? m.metallic : 0;
            bind(m.orm, MapOrm, 2);
            bind(m.ao, MapAo, 3);
            if (view.maps & MapGlow) o.emissive = m.emissive;
            bind(m.glow, MapGlow, 4);
            if (m.skin && o.maps & MapColor && (day || lights_skin(m))) {   // its colour tells which of it is skin; the studio lights only what is skin as a whole
                o.maps |= kSkin;
                o.line = {m.all_skin ? 1.f : 0.f, m.fine.repeats, m.fine.normal >= 0 ? m.fine.strength : 0, m.fine.parts >= 0 ? 1 + m.fine.cavity : 0};
                if (m.fine.parts >= 0) context_->resources(22, {maps_[m.fine.parts].view});
                if (m.fine.normal >= 0) context_->resources(21, {maps_[m.fine.normal].view});
            }
            if (m.fabric && painted_ && o.maps & MapColor) o.maps |= kFabric;
            if (m.hair && o.maps & MapColor) o.maps |= kHair;
            if (m.strand && o.maps & kHair && o.maps & MapOrm) {
                o.maps |= kStrand;
                o.line = {m.hair_look[0], m.hair_look[1], m.hair_look[2], m.hair_look[3]};
            }
            if (m.eye > 0 && o.maps & MapColor) {
                o.maps |= kEye;
                o.line.x = m.eye;
            }
            if (m.leaf > 0 && o.maps & MapColor && day) {
                o.maps |= kLeaf;
                o.line.x = m.leaf;
            }
            if (const auto& t = m.tiling; t.repeat > 0 && o.maps && painted_) {
                o.maps |= kTiled;
                o.line = {t.repeat, t.fine, t.normal_strength, t.fine_strength};
                gpu::View* stone[] = {maps_[t.colour].view, maps_[t.normal].view, maps_[t.orm].view};
                context_->resources(20, stone);
            }
            if (const auto& r = m.relief; r.height >= 0 && view.maps & MapHeight && !(o.maps & (kHair | kEye | kTiled))) {
                relief = true;
                o.relief[0] = r.depth, o.relief[1] = r.fewest, o.relief[2] = r.most, o.relief[3] = r.shade;
                o.relief_of[0] = r.cut ? 4 : 0;   // the channel was chosen when the picture was read
                context_->resources(19, {maps_[r.height].view});
            }
            if (static_cast<std::size_t>(d.material) < dyed_.size() && dyed_[d.material].mask && painted_ && view.maps & MapColor && !(o.maps & kEye)) {
                const auto& dye = dyed_[d.material];
                o.maps |= kDye;
                std::copy(dye.hues.begin(), dye.hues.end(), o.hues);
                std::copy(dye.middles.begin(), dye.middles.end(), o.middles);
                context_->resources(25, {dye.mask, hues_->strips()});
            }
        }
        if (pass == PassLit && in_portrait_ && !(o.maps & (kSkin | kTiled | kEye | kHair)))
            for (const auto& [name, much] : studio->thin) if (name == m.name) { o.maps |= kMembrane; o.line.x = much; }
        if (pass == PassOver) {
            if (m.base >= 0 && !(o.maps & MapColor)) continue;   // its alpha is switched off with its colour
            o.maps |= kOver;
        }
        const bool cutout = o.cutoff > 0;
        if (backs && (!relief || cutout)) continue;
        context_->write(object_, &o, sizeof o);
        context_->resources(1, maps);
        if (pass == PassLit || pass == PassOver || pass == PassUnder || pass == PassThin || pass == PassOpen || day) context_->raster(m.two_sided ? cull_none_ : cull_back_);
        if (backs) context_->raster(cull_front_);
        if (pass == PassCast || pass == PassFirst) context_->pixel_shader(!cutout ? nullptr : day ? sunny_.cut : ps_cutout_);
        if (pass == PassShadow) {   // opaque pieces cast from their back faces: from the front ones they would shade themselves
            context_->raster(cutout ? cull_none_ : cull_front_);
            context_->pixel_shader(cutout ? ps_cutout_ : nullptr);
        }
        const bool torn = (pass == PassLit || pass == PassOpen) && (d.sheet >= 0 || ((hair_by_sample || m.strand) && o.maps & kHair)) && cutout && o.maps & MapColor;
        const bool swift = in_portrait_ && portrait_ && portrait_->swift;
        relief = relief && !cutout && !backs && (pass == PassLit || pass == PassOpen || day);
        if (pass == PassOpen) context_->pixel_shader(torn ? ps_many_torn_ : cutout ? ps_many_cut_ : relief ? ps_many_relief_cut_ : nullptr);
        else if (torn) context_->pixel_shader(swift ? ps_many_cloth_ : ps_cloth_);
        else if (relief) context_->pixel_shader(pass == PassFirst ? sunny_.relief_cut : day ? sunny_.lit_relief : swift ? ps_many_relief_ : ps_lit_relief_);
        if (moves) context_->vertices(dressed_, stride);
        context_->draw_indexed(d.index_count, d.instances, d.first_index, static_cast<int>(moves ? wardrobe_->first(d.sheet) : d.base_vertex));
        if (moves) context_->vertices(vertices_, stride);
        if ((torn || relief) && pass == PassLit) context_->pixel_shader(swift ? ps_many_ : ps_lit_);
        if (relief && pass == PassDay) context_->pixel_shader(sunny_.lit);
    }
}

void Renderer::draw_backs(const View& view, int width, int height, bool day) {
    if (!(view.maps & MapHeight) || std::none_of(model_.materials.begin(), model_.materials.end(), [](const auto& m) { return m.relief.height >= 0; })) return;
    context_->no_resources(27, 1);
    if (width > backs_width_ || height > backs_height_) {
        backs_width_ = std::max(width, backs_width_), backs_height_ = std::max(height, backs_height_);
        backs_ = device_->texture(picture_of(backs_width_, backs_height_, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the backs under a relief"));
        backs_dsv_ = device_->view(backs_, gpu::Usage::DepthStencil);
        backs_srv_ = device_->view(backs_, gpu::Usage::ShaderResource);
    }
    context_->viewport(width, height);
    context_->targets(nullptr, backs_dsv_);
    context_->clear_depth(backs_dsv_);
    context_->blend(opaque_);
    context_->depth(depth_on_);
    context_->pixel_shader(nullptr);
    draw_model(day ? PassDayBacks : PassBacks, view);
    context_->no_targets();
    context_->resources(27, {backs_srv_});
}

void Renderer::fill(gpu::Shader* shader, const Target& to, gpu::View* from, int width, int height, const gpu::Blend& blend) {
    context_->no_resources(7, 1);
    context_->viewport(width, height);
    context_->targets(to.rtv);
    context_->blend(blend);
    context_->depth(depth_off_);
    context_->raster(cull_none_);
    context_->layout(nullptr);
    context_->topology(gpu::Topology::TriangleList);
    context_->vertex_shader(vs_screen_);
    context_->pixel_shader(shader);
    context_->resources(7, {from});
    context_->draw(3);
    context_->no_resources(7, 1);
}

void Renderer::enlarge(const Canvas& from, int width, int height) {
    if (width != large_width_ || height != large_height_) {
        enlarged_ = target(width, height, gpu::Format::RGBA8Unorm);
        large_ = target(width, height, gpu::Format::RGBA8Unorm);
        large_width_ = width;
        large_height_ = height;
    }
    ObjectData o;   // as fsr.hlsl reads it
    o.color = {static_cast<float>(from.width), static_cast<float>(from.height), static_cast<float>(width), static_cast<float>(height)};
    o.emissive.x = kSharpness;
    context_->write(object_, &o, sizeof o);
    fill(ps_easu_, enlarged_, from.shown.srv, width, height);
    fill(ps_rcas_, large_, enlarged_.srv, width, height);
    context_->no_targets();
}

void Renderer::thin_map() {
    if (thin_depth_) return;
    thin_depth_ = device_->texture(picture_of(kShadowSize, kShadowSize, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the skin before the lamp"));
    thin_dsv_ = device_->view(thin_depth_, gpu::Usage::DepthStencil);
    thin_srv_ = device_->view(thin_depth_, gpu::Usage::ShaderResource);
}

void Renderer::draw_shadows(const View& view) {   // both follow the camera's angle and the pose, never its zoom or target
    const auto& box = shown_box(view);
    const XMFLOAT3 size{box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z};
    const float radius = std::max({size.x, size.y, size.z, 1e-3f}) / 2;
    const XMVECTOR centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2;

    const XMVECTOR key = to_world(view.camera, -.074f, .707f, .703f);
    const XMMATRIX light = XMMatrixLookToRH(centre + key * radius * 4, -key, to_world(view.camera, 0, 1, 0)) *
                           XMMatrixOrthographicRH(radius * 2.6f, radius * 2.6f, radius * .1f, radius * 8);
    XMStoreFloat4x4(&light_, light);
    FrameData f{};
    f.view_proj = light_;
    f.shadow_texel = 1.f / kShadowSize;
    context_->write(frame_, &f, sizeof f);
    context_->no_resources(6, 1);
    context_->targets(nullptr, shadow_dsv_);
    context_->clear_depth(shadow_dsv_);
    context_->depth(depth_on_);
    context_->viewport(kShadowSize, kShadowSize);
    draw_model(PassShadow, view);
    if (spreads(view)) {   // the skin alone, from its near side: how thick a part is that the light goes through
        thin_map();
        context_->no_resources(24, 1);
        context_->targets(nullptr, thin_dsv_);
        context_->clear_depth(thin_dsv_);
        context_->pixel_shader(nullptr);
        draw_model(PassThin, view);
    }
    fill(ps_moments_v_, moments_temp_, shadow_srv_, kShadowSize, kShadowSize);
    fill(ps_moments_h_, moments_, moments_temp_.srv, kShadowSize, kShadowSize);

    // contact shadow: the slab above the floor, projected along a light almost overhead, darkest where it touches
    XMFLOAT3 over;
    XMVECTOR l = to_world(view.camera, -.35f, .92f, -.12f);
    l = XMVector3Normalize(XMVectorSetY(l, std::max(XMVectorGetY(l), .25f)));
    XMStoreFloat3(&over, l);
    const float slab = std::min(size.y, std::max(.45f, size.y * .3f)), lean_x = over.x / over.y, lean_z = over.z / over.y;
    const float width = std::max(size.x, size.z) * 1.6f + 2 * slab * std::hypot(lean_x, lean_z);
    const float cx = (box.lo.x + box.hi.x) / 2, cz = (box.lo.z + box.hi.z) / 2, low = model_.stands_on(box) - .0005f;
    floor_ = {cx, cz, low, width};
    const float k = 2 / width;
    f.view_proj = {k, 0, 0, 0,
                   -lean_x * k, lean_z * k, 1 / std::max(slab, 1e-4f), 0,
                   0, -k, 0, 0,
                   (lean_x * low - cx) * k, (cz - lean_z * low) * k, -low / std::max(slab, 1e-4f), 1};
    context_->write(frame_, &f, sizeof f);
    const float clear[4] = {};
    context_->clear(contact_.rtv, clear);
    context_->targets(contact_.rtv);
    context_->blend(darkest_);
    context_->depth(depth_off_);
    context_->viewport(kContactSize, kContactSize);
    context_->raster(cull_none_);
    context_->pixel_shader(ps_contact_);
    draw_model(PassContact, view);
    for (const float spread : {3.f, 1.2f}) {
        ObjectData o;
        o.line = {spread / 256, 0, 0, 0};
        context_->write(object_, &o, sizeof o);
        fill(ps_blur_, contact_temp_, contact_.srv, kContactSize, kContactSize);
        o.line = {0, spread / 256, 0, 0};
        context_->write(object_, &o, sizeof o);
        fill(ps_blur_, contact_, contact_temp_.srv, kContactSize, kContactSize);
    }
}

void Renderer::draw_lines(const std::vector<XMFLOAT3>& points, const XMFLOAT4& color) {
    if (points.empty()) return;
    if (!lines_ || lines_->size() < points.size() * sizeof(XMFLOAT3)) lines_ = device_->written(points.size() * sizeof(XMFLOAT3), uz::RHIBufferUsage::VertexBuffer);
    context_->write(lines_, points.data(), points.size() * sizeof(XMFLOAT3));
    ObjectData o;
    o.line = color;
    context_->write(object_, &o, sizeof o);
    context_->layout(line_layout_);
    context_->vertices(lines_, sizeof(XMFLOAT3));
    context_->topology(gpu::Topology::LineList);
    context_->vertex_shader(vs_line_);
    context_->pixel_shader(ps_line_);
    context_->draw(static_cast<unsigned>(points.size()));
}

void Renderer::draw_uv(const View& view, int width, int height) {
    if (!uv_edges_ || view.hidden != uv_hidden_) {   // every edge once, for the whole model
        std::vector<std::uint32_t> edges;
        std::unordered_set<std::uint64_t> seen;
        seen.reserve(model_.indices.size());
        for (const auto& d : model_.draws)
            for (std::uint32_t i = 0; i < d.index_count && !left_out(view.hidden, model_, d); ++i) {
                const auto a = d.base_vertex + model_.indices[d.first_index + i], b = d.base_vertex + model_.indices[d.first_index + (i % 3 == 2 ? i - 2 : i + 1)];
                if (seen.insert(std::uint64_t{std::min(a, b)} << 32 | std::max(a, b)).second) { edges.push_back(a); edges.push_back(b); }
            }
        uv_hidden_ = view.hidden;
        uv_edge_count_ = static_cast<unsigned>(edges.size());
        if (edges.empty()) edges.push_back(0);   // a buffer has at least one number
        uv_edges_ = device_->buffer(edges.size() * 4, uz::RHIBufferUsage::IndexBuffer, edges.data());
    }
    const float side = std::max(64.f, std::min(width, height) - 30.f) * view.uv_zoom;
    const float sx = side / width * 2, sy = side / height * 2;
    FrameData f{};   // 0..1 with the origin at the top left, as the texture is stored
    f.view_proj = {sx, 0, 0, 0, 0, -sy, 0, 0, 0, 0, 1, 0, -sx * view.uv_centre.x, sy * view.uv_centre.y, 0, 1};
    context_->write(frame_, &f, sizeof f);
    const Material* shown = nullptr;
    for (const auto& m : model_.materials)
        if (!shown && (m.base >= 0 || m.normal >= 0)) shown = &m;
    const Texture* map = shown ? &maps_[shown->base >= 0 ? shown->base : shown->normal] : nullptr;
    context_->blend(over_);
    context_->depth(depth_off_);
    context_->raster(cull_none_);
    context_->layout(nullptr);
    context_->topology(gpu::Topology::TriangleStrip);
    context_->vertex_shader(vs_picture_);
    ObjectData o;
    o.line = {0x16 / 255.f, 0x16 / 255.f, 0x16 / 255.f, 1};
    context_->write(object_, &o, sizeof o);
    context_->pixel_shader(ps_line_);
    context_->draw(4);
    if (map && map->texture) {
        o.color = {1, 1, 1, .55f};
        o.line = {1, 1, 1, map->texel == Texel::Normal ? 2.f : 1.f};
        context_->write(object_, &o, sizeof o);
        context_->pixel_shader(ps_picture_);
        context_->resources(7, {map->picture});
        context_->draw(4);
    }
    o.line = {1, 196 / 255.f, 90 / 255.f, .75f};
    context_->write(object_, &o, sizeof o);
    context_->layout(mesh_layout_);
    context_->vertices(vertices_, sizeof(Vertex));
    context_->indices(uv_edges_);
    context_->topology(gpu::Topology::LineList);
    context_->vertex_shader(vs_uv_);
    context_->pixel_shader(ps_line_);
    context_->draw_indexed(uv_edge_count_, 1, 0, 0);
    draw_lines({{0, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 0, 0}}, {.53f, .53f, .53f, 1});
}

bool Renderer::begin_clock() {
    frame_ms();
    if (!loaded_ || timing_) return false;   // one measurement at a time: the card is never waited for
    device_->rhi().GpuProfilerBeginFrame();
    return ticking_ = true;
}

void Renderer::lap(const char* name) {
    if (ticking_) device_->rhi().GpuProfilerEndTimestamp(name);
}

void Renderer::end_clock() {
    ticking_ = false;
    device_->rhi().GpuProfilerEndFrame();
    timing_ = true;
}

void Renderer::pose(const View& view) {
    const unsigned cloth = view.cloth && wardrobe_ && wardrobe_->at(view.clip, view.time) ? wardrobe_->state() : 0;
    if (view.clip == posed_clip_ && view.time == posed_time_ && cloth == posed_cloth_) return;
    pose_nodes(model_, view.clip, view.time, world_);
    palette(model_, world_, palette_);
    std::uint32_t moved = 0;   // meshes of one node share their place
    for (const auto& d : model_.draws) {
        if (d.skin >= 0 || d.bone_base < moved || d.object < 0 || static_cast<std::size_t>(d.object) >= shifts_.size()) continue;
        const std::uint32_t many = d.placed ? d.instances : 1;
        for (std::uint32_t i = 0; i < many; ++i) XMStoreFloat3x4(&palette_[d.bone_base + i], XMLoadFloat3x4(&palette_[d.bone_base + i]) * XMLoadFloat4x4(&shifts_[d.object]));
        moved = d.bone_base + many;
    }
    if (wardrobe_) palette_.push_back({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});   // the bone of what is in its place already
    if (cloth) {
        wardrobe_->dress(static_cast<Vertex*>(context_->begin_write(dressed_, dressed_->size())));
        context_->end_write(dressed_);
    }
    posed_cloth_ = cloth;
    const auto bytes = palette_.size() * sizeof(XMFLOAT3X4);
    if (model_.palette_size > kManyBones) context_->update(bones_, 0, palette_.data(), bytes);
    else context_->write(bones_, palette_.data(), bytes);
    posed_clip_ = view.clip;
    posed_time_ = view.time;
    shadow_key_.w = -1;
    if (day_) {
        day_->left = kSides;
        day_->sun_drawn = false;
    }
}

// A portrait of something that moves is never done: with a clip playing, the picture that the assistant asked for was drawn for ever, and the window hung (2027-01-01).
gpu::View* Renderer::draw_done(const View& view, int width, int height) {
    struct Still {
        Renderer& r;
        bool moved = std::exchange(r.studio_moves, false);
        ~Still() { r.studio_moves = moved; }
    } still{*this};
    gpu::View* last;
    do last = draw(view, width, height); while (unfinished());
    return last;
}

gpu::View* Renderer::draw(const View& view, int full_width, int full_height, float scale) {
    full_width = std::clamp(full_width, 16, 8192);
    full_height = std::clamp(full_height, 16, 8192);
    in_portrait_ = studio && loaded_ && view.mode == Mode::Cinematic;
    if (!in_portrait_) { portrait_.reset(); swift_.reset(); }   // its pictures are large
    if (loaded_ && view.mode == Mode::Render) return draw_day(view, full_width, full_height, scale);
    leave_day();
    if (in_portrait_) {
        auto* seen = studio_moves ? draw_swift(view, full_width, full_height, scale) : draw_studio(view, full_width, full_height);
        return effect ? with_effect(view, portrait_canvas(), seen, full_width, full_height) : seen;
    }
    const bool reduced = scale < 1 && !effect;
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width;
    const int height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    auto& canvas = reduced ? small_ : full_;
    resize(canvas, width, height);
    const bool measure = begin_clock();
    context_->constants(0, {frame_, object_});

    const bool model = loaded_ && view.mode != Mode::Uv, lit = model && view.mode != Mode::Wire;
    if (model) {
        pose(view);
        const XMFLOAT4 key{view.camera.yaw, view.camera.pitch, static_cast<float>(view.only), static_cast<float>(1 + (view.mode == Mode::Clay) * 64 + (view.maps & MapColor))};
        if (lit && (std::memcmp(&key, &shadow_key_, sizeof key) || view.hidden != shadow_hidden_)) {
            draw_shadows(view);
            shadow_key_ = key;
            shadow_hidden_ = view.hidden;
        }
    }
    lap("shadows");
    context_->viewport(width, height);
    context_->targets(canvas.color.rtv, canvas.dsv);
    context_->clear(canvas.color.rtv, view.backdrop ? kBackdrop : kBackground);
    context_->clear_depth(canvas.dsv);

    if (loaded_ && view.mode == Mode::Uv) {
        draw_uv(view, width, height);
    } else if (model) {
        const auto& box = shown_box(view);
        const float radius = std::max({box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z, 1e-3f}) / 2;
        const XMVECTOR centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2, target = XMLoadFloat3(&view.camera.target);
        const float reach = radius * 6 + XMVectorGetX(XMVector3Length(target - centre)), aspect = static_cast<float>(full_width) / full_height, half = view.camera.extent(aspect);
        FrameData f{};
        const auto back = camera_direction(view.camera);
        XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(target + XMLoadFloat3(&back) * reach, -XMLoadFloat3(&back), to_world(view.camera, 0, 1, 0)) *
                                          XMMatrixOrthographicRH(half * 2 * aspect, half * 2, 0, reach * 2));
        f.light = light_;
        XMStoreFloat3(&f.key_dir, to_world(view.camera, -.074f, .707f, .703f));
        f.key = kKeyIrradiance;
        f.view_dir = back;
        f.sky = kSky;
        f.floor_fill = kFloor;
        f.normal_bias = .004f * radius;
        f.shadow_bias = -.0004f;
        f.shadow_texel = 1.f / kShadowSize;
        f.floor_rect = floor_;
        const bool under = lit && spreads(view);
        if (under) f.skin_spread = {half * 2 / height, XMVectorGetX(XMVector3Dot(target, XMLoadFloat3(&back))), 1, 0};
        context_->write(frame_, &f, sizeof f);
        if (lit) draw_backs(view, width, height);
        if (under) {
            draw_under(view, canvas, width, height, moments_.srv);
            lap("skin");
        }
        context_->viewport(width, height);
        context_->targets(canvas.color.rtv, canvas.dsv);
        if (under) context_->resources(23, {canvas.under.srv});

        context_->blend(opaque_);
        context_->depth(depth_on_);
        if (lit) {
            context_->pixel_shader(ps_lit_);
            context_->resources(6, {moments_.srv});
            draw_model(PassLit, view);
            draw_blended(view);
        } else {
            context_->pixel_shader(ps_line_);
            context_->raster(behind_);   // the faces hide the edges behind them
            draw_model(PassBehindWire, view);
            context_->raster(wire_);
            draw_model(PassWire, view);
        }
        context_->raster(cull_none_);
        if (view.grid) {
            const float cell = radius < .5f ? .1f : 1.f, end = cell * 10, y = box.lo.y;
            std::vector<XMFLOAT3> thin;
            for (int i = -10; i <= 10; ++i)
                if (i) for (const auto& p : {XMFLOAT3{i * cell, y, -end}, XMFLOAT3{i * cell, y, end}, XMFLOAT3{-end, y, i * cell}, XMFLOAT3{end, y, i * cell}}) thin.push_back(p);
            draw_lines(thin, {0x3a / 255.f, 0x3b / 255.f, 0x3e / 255.f, 1});
            draw_lines({{0, y, -end}, {0, y, end}, {-end, y, 0}, {end, y, 0}}, {0x5b / 255.f, 0x5c / 255.f, 0x61 / 255.f, 1});
        }
        context_->blend(over_);
        if (lit && back.y > 0) {   // the contact shadow is not seen from below
            context_->depth(depth_read_);
            context_->layout(nullptr);
            context_->topology(gpu::Topology::TriangleStrip);
            context_->vertex_shader(vs_floor_);
            context_->pixel_shader(ps_floor_);
            context_->resources(7, {contact_.srv});
            context_->draw(4);
        }
        if (view.skeleton) {
            std::vector<char> joint(model_.nodes.size());
            for (const auto& s : model_.skins) for (const int j : s.joints) joint[j] = 1;
            std::vector<XMFLOAT3> points;
            for (std::size_t i = 0; i < model_.nodes.size(); ++i)
                if (const int p = model_.nodes[i].parent; joint[i] && p >= 0 && joint[p])
                    for (const auto* w : {&world_[p], &world_[i]}) points.push_back({w->_41, w->_42, w->_43});
            context_->depth(depth_off_);
            draw_lines(points, {1, 0xb0 / 255.f, 0x30 / 255.f, 1});
        }
    }
    lap("model");
    context_->no_resources(0, 8);
    context_->no_targets();
    context_->resolve(canvas.shown.texture, canvas.color.texture);
    if (reduced) enlarge(canvas, full_width, full_height);
    const auto& shown = reduced ? large_ : canvas.shown;
    shown_ = shown.texture;
    lap("resolve");
    if (measure) end_clock();
    if (effect) return with_effect(view, canvas, shown.srv, full_width, full_height);
    return shown.srv;
}

void Renderer::begin_picture_ui(gpu::View* source, const XMFLOAT4& mask) {
    ObjectData o;
    o.line = mask;
    context_->write(object_, &o, sizeof o);
    context_->pixel_shader(ps_picture_ui_);
    context_->constants(1, {object_});
    context_->resources(7, {source});
}

Picture Renderer::read_back(gpu::Texture* texture) {
    const int width = static_cast<int>(texture->desc().width), height = static_cast<int>(texture->desc().height);
    return {width, height, context_->read(texture, 0, 0, width, height)};
}

std::optional<float> Renderer::distance_at(float x, float y) {
    if (!day_ || !day_->depth_srv || day_->rounds == 0 || x < 0 || y < 0 || x >= 1 || y >= 1) return {};
    const Target one = target(1, 1, gpu::Format::R32Float);
    ObjectData o;
    o.line = {std::floor(x * day_->view_width), std::floor(y * day_->view_height), 0, 0};
    context_->write(object_, &o, sizeof o);
    context_->constants(1, {object_});
    fill(ps_depth_, one, day_->depth_srv, 1, 1);
    context_->no_targets();
    float depth = 1;
    std::memcpy(&depth, context_->read(one.texture, 0, 0, 1, 1).data(), sizeof depth);
    const float near_ = day_->planes.x, far_ = day_->planes.y;
    if (depth >= 1) return {};
    return near_ * far_ / (far_ - depth * (far_ - near_));
}

std::uint64_t Renderer::video_memory() const { return device_->rhi().GetMemoryBudget().usageBytes; }

}  // namespace catalog
