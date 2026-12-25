#include "renderer_tools.hpp"

#include "shaders/PSBlur.h"
#include "shaders/PSContact.h"
#include "shaders/PSCloth.h"
#include "shaders/PSCutout.h"
#include "shaders/PSEasu.h"
#include "shaders/PSFloor.h"
#include "shaders/PSLine.h"
#include "shaders/PSLit.h"
#include "shaders/PSMomentsH.h"
#include "shaders/PSMomentsV.h"
#include "shaders/PSPicture.h"
#include "shaders/PSPictureUi.h"
#include "shaders/PSDepth.h"
#include "shaders/PSRcas.h"
#include "shaders/VSDepth.h"
#include "shaders/VSFloor.h"
#include "shaders/VSLine.h"
#include "shaders/VSLit.h"
#include "shaders/VSPicture.h"
#include "shaders/VSScreen.h"
#include "shaders/VSUv.h"

#include <algorithm>
#include <cmath>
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
    const D3D_FEATURE_LEVEL wanted[] = {D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, wanted, 1,
                                   D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(hr))   // no usable card (a remote session, a test machine): the software renderer draws the same picture
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, wanted, 1, D3D11_SDK_VERSION,
                               &device_, nullptr, &context_);
    check(hr, "no Direct3D 11 device");
    fall::card_of(device_.Get());
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    if (SUCCEEDED(device_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter))) adapter.As(&adapter_);

#define SHADER(kind, member, name) check(device_->Create##kind##Shader(g_##name, sizeof(g_##name), nullptr, &member), "shader " #name)
    SHADER(Vertex, vs_lit_, VSLit); SHADER(Vertex, vs_depth_, VSDepth); SHADER(Vertex, vs_screen_, VSScreen);
    SHADER(Vertex, vs_floor_, VSFloor); SHADER(Vertex, vs_line_, VSLine); SHADER(Vertex, vs_uv_, VSUv); SHADER(Vertex, vs_picture_, VSPicture);
    SHADER(Pixel, ps_lit_, PSLit); SHADER(Pixel, ps_cloth_, PSCloth); SHADER(Pixel, ps_cutout_, PSCutout); SHADER(Pixel, ps_contact_, PSContact);
    SHADER(Pixel, ps_moments_v_, PSMomentsV); SHADER(Pixel, ps_moments_h_, PSMomentsH); SHADER(Pixel, ps_blur_, PSBlur);
    SHADER(Pixel, ps_floor_, PSFloor); SHADER(Pixel, ps_line_, PSLine); SHADER(Pixel, ps_picture_, PSPicture); SHADER(Pixel, ps_picture_ui_, PSPictureUi); SHADER(Pixel, ps_depth_, PSDepth);
    SHADER(Pixel, ps_easu_, PSEasu); SHADER(Pixel, ps_rcas_, PSRcas);
#undef SHADER
    const D3D11_INPUT_ELEMENT_DESC mesh[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, tangent), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"JOINTS", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, offsetof(Vertex, joints), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"WEIGHTS", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, offsetof(Vertex, weights), D3D11_INPUT_PER_VERTEX_DATA, 0}};
    check(device_->CreateInputLayout(mesh, ARRAYSIZE(mesh), g_VSLit, sizeof(g_VSLit), &mesh_layout_), "mesh layout");
    check(device_->CreateInputLayout(mesh, 1, g_VSLine, sizeof(g_VSLine), &line_layout_), "line layout");
    frame_ = buffer(device_.Get(), sizeof(FrameData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
    object_ = buffer(device_.Get(), sizeof(ObjectData), D3D11_BIND_CONSTANT_BUFFER, nullptr);

    D3D11_SAMPLER_DESC s{D3D11_FILTER_ANISOTROPIC, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP,
                         0, 8, D3D11_COMPARISON_NEVER, {}, 0, D3D11_FLOAT32_MAX};
    check(device_->CreateSamplerState(&s, &aniso_), "sampler");
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    check(device_->CreateSamplerState(&s, &bilinear_), "sampler");

    D3D11_RASTERIZER_DESC r{D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, 0, 0, 0, TRUE, FALSE, TRUE, FALSE};   // glTF faces turn counter-clockwise
    check(device_->CreateRasterizerState(&r, &cull_back_), "rasterizer");
    r.CullMode = D3D11_CULL_FRONT;
    check(device_->CreateRasterizerState(&r, &cull_front_), "rasterizer");
    r.CullMode = D3D11_CULL_NONE;
    check(device_->CreateRasterizerState(&r, &cull_none_), "rasterizer");
    r.DepthBias = 64;
    r.SlopeScaledDepthBias = 1.5f;
    check(device_->CreateRasterizerState(&r, &behind_), "rasterizer");
    r.DepthBias = 0;
    r.SlopeScaledDepthBias = 0;
    r.FillMode = D3D11_FILL_WIREFRAME;
    check(device_->CreateRasterizerState(&r, &wire_), "rasterizer");

    D3D11_BLEND_DESC b{};
    auto& t = b.RenderTarget[0];
    t = {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    check(device_->CreateBlendState(&b, &opaque_), "blend");
    t = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    check(device_->CreateBlendState(&b, &over_), "blend");
    t.SrcBlend = t.DestBlend = t.SrcBlendAlpha = t.DestBlendAlpha = D3D11_BLEND_ONE;
    t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_MAX;
    check(device_->CreateBlendState(&b, &darkest_), "blend");

    D3D11_DEPTH_STENCIL_DESC d{};
    d.DepthEnable = TRUE;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    d.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    check(device_->CreateDepthStencilState(&d, &depth_on_), "depth");
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    check(device_->CreateDepthStencilState(&d, &depth_read_), "depth");
    d.DepthEnable = FALSE;
    check(device_->CreateDepthStencilState(&d, &depth_off_), "depth");

    const D3D11_TEXTURE2D_DESC depth{kShadowSize, kShadowSize, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                     D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    check(device_->CreateTexture2D(&depth, nullptr, &shadow_depth_), "shadow map");
    const CD3D11_DEPTH_STENCIL_VIEW_DESC dsv(D3D11_DSV_DIMENSION_TEXTURE2D, DXGI_FORMAT_D32_FLOAT);
    check(device_->CreateDepthStencilView(shadow_depth_.Get(), &dsv, &shadow_dsv_), "shadow map");
    const CD3D11_SHADER_RESOURCE_VIEW_DESC srv(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1);
    check(device_->CreateShaderResourceView(shadow_depth_.Get(), &srv, &shadow_srv_), "shadow map");
    for (auto* query : {std::addressof(clock_), std::addressof(clock_start_), std::addressof(clock_end_)}) {
        const D3D11_QUERY_DESC q{query == std::addressof(clock_) ? D3D11_QUERY_TIMESTAMP_DISJOINT : D3D11_QUERY_TIMESTAMP, 0};
        check(device_->CreateQuery(&q, query->GetAddressOf()), "clock");
    }
    moments_ = target(kShadowSize, kShadowSize, DXGI_FORMAT_R16G16_UNORM);
    moments_temp_ = target(kShadowSize, kShadowSize, DXGI_FORMAT_R16G16_UNORM);
    contact_ = target(kContactSize, kContactSize, DXGI_FORMAT_R8_UNORM);
    contact_temp_ = target(kContactSize, kContactSize, DXGI_FORMAT_R8_UNORM);
}

Renderer::Target Renderer::target(int width, int height, DXGI_FORMAT format, int samples) {
    const D3D11_TEXTURE2D_DESC d{static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, format, {static_cast<UINT>(samples), 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET | (samples > 1 ? 0u : D3D11_BIND_SHADER_RESOURCE), 0, 0};
    Target out;
    check(device_->CreateTexture2D(&d, nullptr, &out.texture), "no memory for a picture");
    check(device_->CreateRenderTargetView(out.texture.Get(), nullptr, &out.rtv), "render target");
    if (samples == 1) check(device_->CreateShaderResourceView(out.texture.Get(), nullptr, &out.srv), "render target");
    return out;
}

void Renderer::resize(Canvas& canvas, int width, int height) {
    if (width == canvas.width && height == canvas.height) return;
    canvas = {};
    canvas.color = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, kSamples);
    const D3D11_TEXTURE2D_DESC d{static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, DXGI_FORMAT_D32_FLOAT, {kSamples, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
    check(device_->CreateTexture2D(&d, nullptr, &canvas.depth), "no memory for the depth");
    check(device_->CreateDepthStencilView(canvas.depth.Get(), nullptr, &canvas.dsv), "depth");
    canvas.shown = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
    canvas.width = width;
    canvas.height = height;
}

Texture Renderer::upload(const Picture& picture, Texel texel, bool mipmaps, bool beside) {
    Texture out;
    out.width = picture.width;
    out.height = picture.height;
    out.texel = texel;
    const bool normal = texel == Texel::Normal;
    D3D11_TEXTURE2D_DESC d{static_cast<UINT>(picture.width), static_cast<UINT>(picture.height), mipmaps ? 0u : 1u, 1,
                           normal ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                           D3D11_BIND_SHADER_RESOURCE | (mipmaps ? D3D11_BIND_RENDER_TARGET : 0u), 0, mipmaps ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0u};
    std::vector<std::uint16_t> xy;
    if (normal) {   // z is rebuilt in the shader: half the memory, the same normal
        xy.resize(std::size_t(picture.width) * picture.height);
        const auto* from = picture.rgba.data();
        for (std::size_t i = 0; i < xy.size(); ++i) xy[i] = static_cast<std::uint16_t>(from[i * 4] | from[i * 4 + 1] << 8);
    }
    const void* texels = normal ? static_cast<const void*>(xy.data()) : picture.rgba.data();
    const UINT texel_bytes = normal ? 2 : 4;
    if (beside) {   // the card wants every level at once: the smaller ones get anything, open() makes them
        std::vector<D3D11_SUBRESOURCE_DATA> levels;
        for (UINT side = std::max(d.Width, d.Height), width = d.Width; side; side /= 2, width = std::max(1u, width / 2)) levels.push_back({texels, width * texel_bytes, 0});
        if (mipmaps) d.MipLevels = static_cast<UINT>(levels.size());
        check(device_->CreateTexture2D(&d, levels.data(), &out.texture), "no memory for a texture");
    } else {
        check(device_->CreateTexture2D(&d, nullptr, &out.texture), "no memory for a texture");
        context_->UpdateSubresource(out.texture.Get(), 0, nullptr, texels, d.Width * texel_bytes, 0);
    }
    const auto look = [&](DXGI_FORMAT format) {
        const CD3D11_SHADER_RESOURCE_VIEW_DESC v(D3D11_SRV_DIMENSION_TEXTURE2D, format, 0, static_cast<UINT>(-1));
        Com<ID3D11ShaderResourceView> made;
        check(device_->CreateShaderResourceView(out.texture.Get(), &v, &made), "texture view");
        return made;
    };
    out.picture = look(normal ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM);
    out.view = texel == Texel::Color ? look(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) : out.picture;
    if (mipmaps && !beside) context_->GenerateMips(out.view.Get());
    return out;
}

Renderer::~Renderer() { fall::card_of(nullptr); }

void Renderer::close() {
    loaded_ = timing_ = away_ = false;
    frame_ms_ = 0;
    wardrobe_.reset();
    dressed_.Reset();
    model_ = {};
    whole_mesh_.reset();
    maps_.clear();
    vertices_.Reset(); indices_.Reset(); bones_.Reset(); bones_view_.Reset(); lines_.Reset(); uv_edges_.Reset();
    uv_edge_count_ = 0;
    forget_mesh();
    available_ = 0;
    posed_clip_ = -2;
    context_->ClearState();
    context_->Flush();   // released resources leave the card now, before the next model arrives
    Com<IDXGIDevice3> driver;
    if (SUCCEEDED(device_.As(&driver))) driver->Trim();   // and so does what the driver keeps of them for later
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
    away_ = true;
    vertices_.Reset(); indices_.Reset();
    for (auto& map : maps_) map = {};
    context_->ClearState();
    context_->Flush();
    Com<IDXGIDevice3> driver;
    if (SUCCEEDED(device_.As(&driver))) driver->Trim();
}

std::optional<Renderer::Brought> Renderer::bring(Model& model) {
    try {
        Brought out;
        for (const auto& image : model.images) out.maps.push_back(image.picture.rgba.empty() ? Texture{} : upload(image.picture, image.texel, true, true));
        out.vertices = buffer(device_.Get(), model.vertices.size() * sizeof(Vertex), D3D11_BIND_VERTEX_BUFFER, model.vertices.data());
        out.indices = buffer(device_.Get(), model.indices.size() * 4, D3D11_BIND_INDEX_BUFFER, model.indices.data());
        for (auto& image : model.images) image.picture = {};
        return out;
    } catch (const std::exception&) { return {}; }
}

void Renderer::upload_mesh(Brought* brought) {
    vertices_ = brought ? std::move(brought->vertices) : buffer(device_.Get(), model_.vertices.size() * sizeof(Vertex), D3D11_BIND_VERTEX_BUFFER, model_.vertices.data());
    indices_ = brought ? std::move(brought->indices) : buffer(device_.Get(), model_.indices.size() * 4, D3D11_BIND_INDEX_BUFFER, model_.indices.data());
    wardrobe_ = model_.sheets.empty() ? nullptr : std::make_unique<Wardrobe>(model_);
    dressed_ = wardrobe_ ? buffer(device_.Get(), wardrobe_->vertices() * sizeof(Vertex), D3D11_BIND_VERTEX_BUFFER, nullptr) : nullptr;
    bones_ = buffer(device_.Get(), (model_.palette_size + (wardrobe_ ? 1 : 0)) * sizeof(XMFLOAT3X4), D3D11_BIND_SHADER_RESOURCE, nullptr, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(XMFLOAT3X4));
    check(device_->CreateShaderResourceView(bones_.Get(), nullptr, &bones_view_), "bones");
    uv_edges_.Reset();
    uv_edge_count_ = 0;
    posed_clip_ = -2;
    forget_mesh();
    timing_ = false;
    first_time_ = true;
    frame_ms_ = 0;
}

void Renderer::show_level(Model&& level) {
    Mesh mesh = fit_level(std::move(level), model_);
    if (!whole_mesh_) whole_mesh_ = std::move(static_cast<Mesh&>(model_));
    static_cast<Mesh&>(model_) = std::move(mesh);
    upload_mesh();
}

void Renderer::show_whole() {
    if (!whole_mesh_) return;
    static_cast<Mesh&>(model_) = std::move(*whole_mesh_);
    whole_mesh_.reset();
    upload_mesh();
}

double Renderer::frame_ms() {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT rate{};
    UINT64 from = 0, to = 0;
    const auto read = [this](ID3D11Query* q, void* out, UINT size) { return context_->GetData(q, out, size, 0) == S_OK; };
    if (timing_ && read(clock_.Get(), &rate, sizeof rate) && read(clock_start_.Get(), &from, sizeof from) && read(clock_end_.Get(), &to, sizeof to)) {
        timing_ = false;
        if (std::exchange(first_time_, false)) return frame_ms_;
        if (!rate.Disjoint && rate.Frequency) frame_ms_ = static_cast<double>(to - from) * 1000 / static_cast<double>(rate.Frequency);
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
        for (const auto& map : maps_) if (map.view) context_->GenerateMips(map.view.Get());
    } else for (auto& image : model_.images) {
        maps_.push_back(image.picture.rgba.empty() ? Texture{} : upload(image.picture, image.texel, true));
        image.picture = {};
    }
    for (const auto& m : model_.materials)
        available_ |= (m.base >= 0 ? MapColor : 0) | (m.normal >= 0 ? MapNormal : 0) | (m.orm >= 0 ? MapOrm : 0) | (m.ao >= 0 ? MapAo : 0) | (m.glow >= 0 ? MapGlow : 0);
    loaded_ = true;
}

const Texture* Renderer::map_picture(const std::string& kind, const std::string& set, XMFLOAT4& mask) const {
    const Material* found = nullptr;   // the exporter names a material preview_<set>
    for (const auto& m : model_.materials)
        if (m.name == "preview_" + set || (!found && m.name.rfind("preview_", 0) == 0)) found = &m;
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

void Renderer::draw_model(unsigned pass, const View& view) {
    const UINT stride = sizeof(Vertex), offset = 0;
    context_->IASetInputLayout(mesh_layout_.Get());
    context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context_->IASetIndexBuffer(indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const bool day = pass == PassFirst || pass == PassDay;
    context_->VSSetShader(day ? sunny_.model.Get() : pass == PassLit ? vs_lit_.Get() : vs_depth_.Get(), nullptr, 0);
    context_->VSSetShaderResources(0, 1, bones_view_.GetAddressOf());
    for (const auto& d : model_.draws) {
        if (view.only >= 0 && d.object != view.only) continue;
        const auto& m = model_.materials[d.material];
        ObjectData o;
        const bool moves = posed_cloth_ && d.sheet >= 0;   // cloth: its vertices are where they belong already
        o.bone_base = moves ? model_.palette_size : d.bone_base;
        ID3D11ShaderResourceView* maps[5] = {};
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
                maps[slot] = maps_[image].view.Get();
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
            if (m.skin && o.maps & MapColor) o.maps |= kSkin;   // its colour tells which of it is skin
            if (m.hair && o.maps & MapColor) o.maps |= kHair;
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
                ID3D11ShaderResourceView* stone[] = {maps_[t.colour].view.Get(), maps_[t.normal].view.Get(), maps_[t.orm].view.Get()};
                context_->PSSetShaderResources(20, 3, stone);
            }
        }
        put(context_.Get(), object_.Get(), &o, 1);
        context_->PSSetShaderResources(1, 5, maps);
        const bool cutout = o.cutoff > 0;
        if (pass == PassLit || day) context_->RSSetState(m.two_sided ? cull_none_.Get() : cull_back_.Get());
        if (pass == PassCast || pass == PassFirst) context_->PSSetShader(!cutout ? nullptr : day ? sunny_.cut.Get() : ps_cutout_.Get(), nullptr, 0);
        if (pass == PassShadow) {   // opaque pieces cast from their back faces: from the front ones they would shade themselves
            context_->RSSetState(cutout ? cull_none_.Get() : cull_front_.Get());
            context_->PSSetShader(cutout ? ps_cutout_.Get() : nullptr, nullptr, 0);
        }
        const bool torn = pass == PassLit && d.sheet >= 0 && cutout && o.maps & MapColor;
        if (torn) context_->PSSetShader(ps_cloth_.Get(), nullptr, 0);
        if (moves) context_->IASetVertexBuffers(0, 1, dressed_.GetAddressOf(), &stride, &offset);
        context_->DrawIndexedInstanced(d.index_count, d.instances, d.first_index, static_cast<INT>(moves ? wardrobe_->first(d.sheet) : d.base_vertex), 0);
        if (moves) context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
        if (torn) context_->PSSetShader(ps_lit_.Get(), nullptr, 0);
    }
}

void Renderer::fill(ID3D11PixelShader* shader, const Target& to, ID3D11ShaderResourceView* from, int width, int height) {
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(7, 1, &none);
    const D3D11_VIEWPORT port{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context_->OMSetRenderTargets(1, to.rtv.GetAddressOf(), nullptr);
    context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
    context_->OMSetDepthStencilState(depth_off_.Get(), 0);
    context_->RSSetViewports(1, &port);
    context_->RSSetState(cull_none_.Get());
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vs_screen_.Get(), nullptr, 0);
    context_->PSSetShader(shader, nullptr, 0);
    context_->PSSetShaderResources(7, 1, &from);
    context_->Draw(3, 0);
    context_->PSSetShaderResources(7, 1, &none);
}

void Renderer::enlarge(const Canvas& from, int width, int height) {
    if (width != large_width_ || height != large_height_) {
        enlarged_ = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
        large_ = target(width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
        large_width_ = width;
        large_height_ = height;
    }
    ObjectData o;   // as fsr.hlsl reads it
    o.color = {static_cast<float>(from.width), static_cast<float>(from.height), static_cast<float>(width), static_cast<float>(height)};
    o.emissive.x = kSharpness;
    put(context_.Get(), object_.Get(), &o, 1);
    fill(ps_easu_.Get(), enlarged_, from.shown.srv.Get(), width, height);
    fill(ps_rcas_.Get(), large_, enlarged_.srv.Get(), width, height);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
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
    put(context_.Get(), frame_.Get(), &f, 1);
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(6, 1, &none);
    context_->OMSetRenderTargets(0, nullptr, shadow_dsv_.Get());
    context_->ClearDepthStencilView(shadow_dsv_.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    D3D11_VIEWPORT port{0, 0, kShadowSize, kShadowSize, 0, 1};
    context_->RSSetViewports(1, &port);
    draw_model(PassShadow, view);
    fill(ps_moments_v_.Get(), moments_temp_, shadow_srv_.Get(), kShadowSize, kShadowSize);
    fill(ps_moments_h_.Get(), moments_, moments_temp_.srv.Get(), kShadowSize, kShadowSize);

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
    put(context_.Get(), frame_.Get(), &f, 1);
    const float clear[4] = {};
    context_->ClearRenderTargetView(contact_.rtv.Get(), clear);
    context_->OMSetRenderTargets(1, contact_.rtv.GetAddressOf(), nullptr);
    context_->OMSetBlendState(darkest_.Get(), nullptr, ~0u);
    context_->OMSetDepthStencilState(depth_off_.Get(), 0);
    port.Width = port.Height = kContactSize;
    context_->RSSetViewports(1, &port);
    context_->RSSetState(cull_none_.Get());
    context_->PSSetShader(ps_contact_.Get(), nullptr, 0);
    draw_model(PassContact, view);
    for (const float spread : {3.f, 1.2f}) {
        ObjectData o;
        o.line = {spread / 256, 0, 0, 0};
        put(context_.Get(), object_.Get(), &o, 1);
        fill(ps_blur_.Get(), contact_temp_, contact_.srv.Get(), kContactSize, kContactSize);
        o.line = {0, spread / 256, 0, 0};
        put(context_.Get(), object_.Get(), &o, 1);
        fill(ps_blur_.Get(), contact_, contact_temp_.srv.Get(), kContactSize, kContactSize);
    }
}

void Renderer::draw_lines(const std::vector<XMFLOAT3>& points, const XMFLOAT4& color) {
    if (points.empty()) return;
    D3D11_BUFFER_DESC have{};
    if (lines_) lines_->GetDesc(&have);
    if (have.ByteWidth < points.size() * sizeof(XMFLOAT3)) lines_ = buffer(device_.Get(), points.size() * sizeof(XMFLOAT3), D3D11_BIND_VERTEX_BUFFER, nullptr);
    put(context_.Get(), lines_.Get(), points.data(), points.size());
    ObjectData o;
    o.line = color;
    put(context_.Get(), object_.Get(), &o, 1);
    const UINT stride = sizeof(XMFLOAT3), offset = 0;
    context_->IASetInputLayout(line_layout_.Get());
    context_->IASetVertexBuffers(0, 1, lines_.GetAddressOf(), &stride, &offset);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    context_->VSSetShader(vs_line_.Get(), nullptr, 0);
    context_->PSSetShader(ps_line_.Get(), nullptr, 0);
    context_->Draw(static_cast<UINT>(points.size()), 0);
}

void Renderer::draw_uv(const View& view, int width, int height) {
    if (!uv_edges_) {   // every edge once, for the whole model
        std::vector<std::uint32_t> edges;
        std::unordered_set<std::uint64_t> seen;
        seen.reserve(model_.indices.size());
        for (const auto& d : model_.draws)
            for (std::uint32_t i = 0; i < d.index_count; ++i) {
                const auto a = d.base_vertex + model_.indices[d.first_index + i], b = d.base_vertex + model_.indices[d.first_index + (i % 3 == 2 ? i - 2 : i + 1)];
                if (seen.insert(std::uint64_t{std::min(a, b)} << 32 | std::max(a, b)).second) { edges.push_back(a); edges.push_back(b); }
            }
        uv_edge_count_ = static_cast<UINT>(edges.size());
        uv_edges_ = buffer(device_.Get(), edges.size() * 4, D3D11_BIND_INDEX_BUFFER, edges.data());
    }
    const float side = std::max(64.f, std::min(width, height) - 30.f) * view.uv_zoom;
    const float sx = side / width * 2, sy = side / height * 2;
    FrameData f{};   // 0..1 with the origin at the top left, as the texture is stored
    f.view_proj = {sx, 0, 0, 0, 0, -sy, 0, 0, 0, 0, 1, 0, -sx * view.uv_centre.x, sy * view.uv_centre.y, 0, 1};
    put(context_.Get(), frame_.Get(), &f, 1);
    const Material* shown = nullptr;
    for (const auto& m : model_.materials)
        if (!shown && (m.base >= 0 || m.normal >= 0)) shown = &m;
    const Texture* map = shown ? &maps_[shown->base >= 0 ? shown->base : shown->normal] : nullptr;
    context_->OMSetBlendState(over_.Get(), nullptr, ~0u);
    context_->OMSetDepthStencilState(depth_off_.Get(), 0);
    context_->RSSetState(cull_none_.Get());
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vs_picture_.Get(), nullptr, 0);
    ObjectData o;
    o.line = {0x16 / 255.f, 0x16 / 255.f, 0x16 / 255.f, 1};
    put(context_.Get(), object_.Get(), &o, 1);
    context_->PSSetShader(ps_line_.Get(), nullptr, 0);
    context_->Draw(4, 0);
    if (map && map->texture) {
        o.color = {1, 1, 1, .55f};
        o.line = {1, 1, 1, map->texel == Texel::Normal ? 2.f : 1.f};
        put(context_.Get(), object_.Get(), &o, 1);
        context_->PSSetShader(ps_picture_.Get(), nullptr, 0);
        context_->PSSetShaderResources(7, 1, map->picture.GetAddressOf());
        context_->Draw(4, 0);
    }
    o.line = {1, 196 / 255.f, 90 / 255.f, .75f};
    put(context_.Get(), object_.Get(), &o, 1);
    const UINT stride = sizeof(Vertex), offset = 0;
    context_->IASetInputLayout(mesh_layout_.Get());
    context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context_->IASetIndexBuffer(uv_edges_.Get(), DXGI_FORMAT_R32_UINT, 0);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    context_->VSSetShader(vs_uv_.Get(), nullptr, 0);
    context_->PSSetShader(ps_line_.Get(), nullptr, 0);
    context_->DrawIndexed(uv_edge_count_, 0, 0);
    draw_lines({{0, 0, 0}, {1, 0, 0}, {1, 0, 0}, {1, 1, 0}, {1, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 0, 0}}, {.53f, .53f, .53f, 1});
}

bool Renderer::begin_clock() {
    frame_ms();
    if (!loaded_ || timing_) return false;   // one measurement at a time: the card is never waited for
    context_->Begin(clock_.Get());
    context_->End(clock_start_.Get());
    return true;
}

void Renderer::end_clock() {
    context_->End(clock_end_.Get());
    context_->End(clock_.Get());
    timing_ = true;
}

void Renderer::pose(const View& view) {
    const unsigned cloth = view.cloth && wardrobe_ && wardrobe_->at(view.clip, view.time) ? wardrobe_->state() : 0;
    if (view.clip == posed_clip_ && view.time == posed_time_ && cloth == posed_cloth_) return;
    pose_nodes(model_, view.clip, view.time, world_);
    palette(model_, world_, palette_);
    if (wardrobe_) palette_.push_back({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});   // the bone of what is in its place already
    if (cloth) {
        D3D11_MAPPED_SUBRESOURCE at{};
        check(context_->Map(dressed_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &at), "cloth");
        wardrobe_->dress(static_cast<Vertex*>(at.pData));
        context_->Unmap(dressed_.Get(), 0);
    }
    posed_cloth_ = cloth;
    put(context_.Get(), bones_.Get(), palette_.data(), palette_.size());
    posed_clip_ = view.clip;
    posed_time_ = view.time;
    shadow_key_.w = -1;
    if (day_) {
        day_->left = kSides;
        day_->sun_drawn = false;
    }
}

ID3D11ShaderResourceView* Renderer::draw(const View& view, int full_width, int full_height, float scale) {
    full_width = std::clamp(full_width, 16, 8192);
    full_height = std::clamp(full_height, 16, 8192);
    if (loaded_ && view.mode == Mode::Render) return draw_day(view, full_width, full_height, scale);
    leave_day();
    const bool reduced = scale < 1;
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width;
    const int height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    auto& canvas = reduced ? small_ : full_;
    resize(canvas, width, height);
    const bool measure = begin_clock();
    ID3D11Buffer* constants[] = {frame_.Get(), object_.Get()};
    ID3D11SamplerState* samplers[] = {aniso_.Get(), bilinear_.Get()};
    context_->VSSetConstantBuffers(0, 2, constants);
    context_->PSSetConstantBuffers(0, 2, constants);
    context_->PSSetSamplers(0, 2, samplers);
    context_->GSSetShader(nullptr, nullptr, 0);

    const bool model = loaded_ && view.mode != Mode::Uv, lit = model && view.mode != Mode::Wire;
    if (model) {
        pose(view);
        const XMFLOAT4 key{view.camera.yaw, view.camera.pitch, static_cast<float>(view.only), static_cast<float>(1 + (view.mode == Mode::Clay) * 64 + (view.maps & MapColor))};
        if (lit && std::memcmp(&key, &shadow_key_, sizeof key)) {
            draw_shadows(view);
            shadow_key_ = key;
        }
    }
    const D3D11_VIEWPORT port{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context_->RSSetViewports(1, &port);
    context_->OMSetRenderTargets(1, canvas.color.rtv.GetAddressOf(), canvas.dsv.Get());
    context_->ClearRenderTargetView(canvas.color.rtv.Get(), view.backdrop ? kBackdrop : kBackground);
    context_->ClearDepthStencilView(canvas.dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);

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
        put(context_.Get(), frame_.Get(), &f, 1);

        context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
        context_->OMSetDepthStencilState(depth_on_.Get(), 0);
        if (lit) {
            context_->PSSetShader(ps_lit_.Get(), nullptr, 0);
            context_->PSSetShaderResources(6, 1, moments_.srv.GetAddressOf());
            draw_model(PassLit, view);
        } else {
            context_->PSSetShader(ps_line_.Get(), nullptr, 0);
            context_->RSSetState(behind_.Get());   // the faces hide the edges behind them
            draw_model(PassBehindWire, view);
            context_->RSSetState(wire_.Get());
            draw_model(PassWire, view);
        }
        context_->RSSetState(cull_none_.Get());
        if (view.grid) {
            const float cell = radius < .5f ? .1f : 1.f, end = cell * 10, y = box.lo.y;
            std::vector<XMFLOAT3> thin;
            for (int i = -10; i <= 10; ++i)
                if (i) for (const auto& p : {XMFLOAT3{i * cell, y, -end}, XMFLOAT3{i * cell, y, end}, XMFLOAT3{-end, y, i * cell}, XMFLOAT3{end, y, i * cell}}) thin.push_back(p);
            draw_lines(thin, {0x3a / 255.f, 0x3b / 255.f, 0x3e / 255.f, 1});
            draw_lines({{0, y, -end}, {0, y, end}, {-end, y, 0}, {end, y, 0}}, {0x5b / 255.f, 0x5c / 255.f, 0x61 / 255.f, 1});
        }
        context_->OMSetBlendState(over_.Get(), nullptr, ~0u);
        if (lit && back.y > 0) {   // the contact shadow is not seen from below
            context_->OMSetDepthStencilState(depth_read_.Get(), 0);
            context_->IASetInputLayout(nullptr);
            context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            context_->VSSetShader(vs_floor_.Get(), nullptr, 0);
            context_->PSSetShader(ps_floor_.Get(), nullptr, 0);
            context_->PSSetShaderResources(7, 1, contact_.srv.GetAddressOf());
            context_->Draw(4, 0);
        }
        if (view.skeleton) {
            std::vector<char> joint(model_.nodes.size());
            for (const auto& s : model_.skins) for (const int j : s.joints) joint[j] = 1;
            std::vector<XMFLOAT3> points;
            for (std::size_t i = 0; i < model_.nodes.size(); ++i)
                if (const int p = model_.nodes[i].parent; joint[i] && p >= 0 && joint[p])
                    for (const auto* w : {&world_[p], &world_[i]}) points.push_back({w->_41, w->_42, w->_43});
            context_->OMSetDepthStencilState(depth_off_.Get(), 0);
            draw_lines(points, {1, 0xb0 / 255.f, 0x30 / 255.f, 1});
        }
    }
    ID3D11ShaderResourceView* none[8] = {};
    context_->PSSetShaderResources(0, 8, none);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->ResolveSubresource(canvas.shown.texture.Get(), 0, canvas.color.texture.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    if (reduced) enlarge(canvas, full_width, full_height);
    const auto& shown = reduced ? large_ : canvas.shown;
    shown_ = shown.texture;
    if (measure) end_clock();
    return shown.srv.Get();
}

void Renderer::begin_picture_ui(ID3D11ShaderResourceView* source, const XMFLOAT4& mask) {
    ObjectData o;
    o.line = mask;
    put(context_.Get(), object_.Get(), &o, 1);
    context_->PSSetShader(ps_picture_ui_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(1, 1, object_.GetAddressOf());
    context_->PSSetShaderResources(7, 1, &source);
    context_->PSSetSamplers(0, 1, aniso_.GetAddressOf());
}

Picture Renderer::read_back(ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC d{};
    texture->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> copy;
    check(device_->CreateTexture2D(&d, nullptr, &copy), "read back");
    context_->CopyResource(copy.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE at{};
    check(context_->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &at), "read back");
    Picture out{static_cast<int>(d.Width), static_cast<int>(d.Height), std::vector<std::uint8_t>(std::size_t{d.Width} * d.Height * 4)};
    for (UINT y = 0; y < d.Height; ++y) std::memcpy(out.rgba.data() + std::size_t{y} * d.Width * 4, static_cast<const std::uint8_t*>(at.pData) + std::size_t{y} * at.RowPitch, d.Width * 4);
    context_->Unmap(copy.Get(), 0);
    return out;
}

std::optional<float> Renderer::distance_at(float x, float y) {
    if (!day_ || !day_->depth_srv || day_->rounds == 0 || x < 0 || y < 0 || x >= 1 || y >= 1) return {};
    const Target one = target(1, 1, DXGI_FORMAT_R32_FLOAT);
    ObjectData o;
    o.line = {std::floor(x * day_->view_width), std::floor(y * day_->view_height), 0, 0};
    put(context_.Get(), object_.Get(), &o, 1);
    context_->PSSetConstantBuffers(1, 1, object_.GetAddressOf());
    fill(ps_depth_.Get(), one, day_->depth_srv.Get(), 1, 1);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    const CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R32_FLOAT, 1, 1, 1, 1, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
    Com<ID3D11Texture2D> copy;
    check(device_->CreateTexture2D(&d, nullptr, &copy), "read back");
    context_->CopyResource(copy.Get(), one.texture.Get());
    D3D11_MAPPED_SUBRESOURCE at{};
    check(context_->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &at), "read back");
    const float depth = *static_cast<const float*>(at.pData), near_ = day_->planes.x, far_ = day_->planes.y;
    context_->Unmap(copy.Get(), 0);
    if (depth >= 1) return {};
    return near_ * far_ / (far_ - depth * (far_ - near_));
}

std::uint64_t Renderer::video_memory() const {
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (adapter_) adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
    return info.CurrentUsage;
}

}  // namespace catalog
