#include "ui_draw.hpp"

#include "shaders/PSUi.hpp"
#include "shaders/VSUi.hpp"

#include <imgui.h>

namespace catalog {
namespace {

constexpr gpu::Blend kOver{true, gpu::RHIBlendFactor::SrcAlpha, gpu::RHIBlendFactor::InvSrcAlpha, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::InvSrcAlpha, gpu::RHIBlendOp::Add};
constexpr gpu::Raster kFlat{.cullMode = gpu::RHICullMode::None};
constexpr gpu::Depth kNone{.depthEnable = false, .depthWrite = false};
static_assert(sizeof(ImDrawIdx) == 4);

struct Kept { gpu::Ref<gpu::Texture> texture; gpu::Ref<gpu::View> view; };   // of a texture that ImGui has made

void ready_again(const ImDrawList*, const ImDrawCmd*) {}   // only a sign for draw()

}  // namespace

UiDraw::UiDraw(gpu::Device& device) : device_(device), context_(device.context()) {
    corner_ = device_.shader(shader_VSUi, uz::RHIShaderStages::Vertex, "VSUi");
    colour_ = device_.shader(shader_PSUi, uz::RHIShaderStages::Pixel, "PSUi");
    layout_ = device_.layout({{"POSITION", 0, gpu::Format::RG32Float, offsetof(ImDrawVert, pos)}, {"TEXCOORD", 0, gpu::Format::RG32Float, offsetof(ImDrawVert, uv)}, {"COLOR", 0, gpu::Format::RGBA8Unorm, offsetof(ImDrawVert, col)}});
    seen_ = device_.constants(sizeof(float[4][4]));
    auto& io = ImGui::GetIO();
    io.BackendRendererName = "catalogue";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures;
    auto& platform = ImGui::GetPlatformIO();
    platform.Renderer_TextureMaxWidth = platform.Renderer_TextureMaxHeight = 16384;
    platform.DrawCallback_ResetRenderState = ready_again;
}

UiDraw::~UiDraw() {
    for (auto* t : ImGui::GetPlatformIO().Textures) if (t->RefCount == 1) drop(*t);
    ImGui::GetIO().BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
    ImGui::GetIO().BackendRendererName = nullptr;
    ImGui::GetPlatformIO().ClearRendererHandlers();
}

void UiDraw::drop(ImTextureData& t) {
    delete static_cast<Kept*>(t.BackendUserData);
    t.SetTexID(ImTextureID_Invalid);
    t.BackendUserData = nullptr;
    t.SetStatus(ImTextureStatus_Destroyed);
}

void UiDraw::bring(ImTextureData& t) {
    if (t.Status == ImTextureStatus_WantCreate) {
        auto kept = std::make_unique<Kept>();
        const uz::RHISubresourceData all{t.GetPixels(), static_cast<std::uint32_t>(t.GetPitch())};
        kept->texture = device_.texture({.width = static_cast<std::uint32_t>(t.Width), .height = static_cast<std::uint32_t>(t.Height), .debugName = "the letters"}, {&all, 1});
        kept->view = device_.view(kept->texture, gpu::Usage::ShaderResource);
        t.SetTexID(reinterpret_cast<ImTextureID>(kept->view.get()));
        t.BackendUserData = kept.release();
        t.SetStatus(ImTextureStatus_OK);
    } else if (t.Status == ImTextureStatus_WantUpdates) {
        for (const auto& r : t.Updates) context_.update(static_cast<Kept*>(t.BackendUserData)->texture, r.x, r.y, r.w, r.h, t.GetPixelsAt(r.x, r.y), static_cast<std::uint32_t>(t.GetPitch()));
        t.SetStatus(ImTextureStatus_OK);
    }
    if (t.Status == ImTextureStatus_WantDestroy && t.UnusedFrames > 0) drop(t);
}

void UiDraw::ready(const ImDrawData& d) {
    context_.viewport(static_cast<int>(d.DisplaySize.x * d.FramebufferScale.x + .5f), static_cast<int>(d.DisplaySize.y * d.FramebufferScale.y + .5f));
    context_.layout(layout_);
    context_.vertices(vertices_, sizeof(ImDrawVert));
    context_.indices(indices_);
    context_.topology(gpu::Topology::TriangleList);
    context_.vertex_shader(corner_);
    context_.hull_shader(nullptr);
    context_.domain_shader(nullptr);
    context_.pixel_shader(colour_);
    context_.constants(0, {seen_});
    context_.blend(kOver);
    context_.depth(kNone);
    context_.raster(kFlat);
}

void UiDraw::draw(ImDrawData* d) {
    if (d->DisplaySize.x <= 0 || d->DisplaySize.y <= 0) return;
    if (d->Textures) for (auto* t : *d->Textures) if (t->Status != ImTextureStatus_OK) bring(*t);
    if (d->TotalVtxCount == 0) return;
    const auto corners = static_cast<std::size_t>(d->TotalVtxCount), turns = static_cast<std::size_t>(d->TotalIdxCount);
    if (!vertices_ || vertices_->size() < corners * sizeof(ImDrawVert)) vertices_ = device_.written((corners + 5000) * sizeof(ImDrawVert), uz::RHIBufferUsage::VertexBuffer);
    if (!indices_ || indices_->size() < turns * 4) indices_ = device_.written((turns + 10000) * 4, uz::RHIBufferUsage::IndexBuffer);
    auto* v = static_cast<ImDrawVert*>(context_.begin_write(vertices_, corners * sizeof(ImDrawVert)));
    auto* i = static_cast<ImDrawIdx*>(context_.begin_write(indices_, turns * 4));
    for (const auto* l : d->CmdLists) {
        std::memcpy(v, l->VtxBuffer.Data, l->VtxBuffer.Size * sizeof(ImDrawVert));
        std::memcpy(i, l->IdxBuffer.Data, l->IdxBuffer.Size * sizeof(ImDrawIdx));
        v += l->VtxBuffer.Size;
        i += l->IdxBuffer.Size;
    }
    context_.end_write(vertices_);
    context_.end_write(indices_);
    const float left = d->DisplayPos.x, right = left + d->DisplaySize.x, top = d->DisplayPos.y, bottom = top + d->DisplaySize.y;
    const float seen[4][4] = {{2 / (right - left), 0, 0, 0}, {0, 2 / (top - bottom), 0, 0}, {0, 0, .5f, 0}, {(right + left) / (left - right), (top + bottom) / (bottom - top), .5f, 1}};
    context_.write(seen_, seen, sizeof seen);
    ready(*d);
    std::uint32_t first = 0;
    std::int32_t base = 0;
    for (const auto* l : d->CmdLists) {
        for (const auto& c : l->CmdBuffer) {
            if (c.UserCallback) {
                if (c.UserCallback == ready_again) ready(*d);
                else c.UserCallback(l, &c);
                continue;
            }
            const auto place = [&](float x, float from, float scale) { return static_cast<int>((x - from) * scale); };
            const int x0 = place(c.ClipRect.x, left, d->FramebufferScale.x), y0 = place(c.ClipRect.y, top, d->FramebufferScale.y), x1 = place(c.ClipRect.z, left, d->FramebufferScale.x), y1 = place(c.ClipRect.w, top, d->FramebufferScale.y);
            if (x1 <= x0 || y1 <= y0) continue;
            context_.scissor(x0, y0, x1, y1);
            context_.resources(7, {reinterpret_cast<gpu::View*>(c.GetTexID())});
            context_.draw_indexed(c.ElemCount, 1, c.IdxOffset + first, static_cast<std::int32_t>(c.VtxOffset) + base);
        }
        first += static_cast<std::uint32_t>(l->IdxBuffer.Size);
        base += l->VtxBuffer.Size;
    }
    context_.scissor(0, 0, 16384, 16384);
    context_.no_resources(7, 1);
}

}  // namespace catalog
