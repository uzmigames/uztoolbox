#include "gpu.hpp"

#include "fall.hpp"
#include "shaders/PSSmallerLevel.hpp"
#include "shaders/VSScreen.hpp"

#include <algorithm>
#include <stdexcept>

namespace catalog::gpu {

using State = uz::RHIResourceState;

Texture::~Texture() { if (device_ && own_) device_->rhi().DestroyTexture(handle_); }
Buffer::~Buffer() { if (device_ && handle_.IsValid()) device_->rhi().DestroyBuffer(handle_); }
View::~View() { if (device_) device_->rhi().DestroyView(handle_); }
bool View::touches(const View& o) const {
    return texture_ ? texture_.get() == o.texture_.get() && mip_ < o.mip_ + o.mips_ && o.mip_ < mip_ + mips_ && slice_ < o.slice_ + o.slices_ && o.slice_ < slice_ + slices_ : buffer_.get() == o.buffer_.get();
}

// ---- the things

Device::Device(const uz::RHIDeviceDesc& desc) : rhi_(uz::CreateRHIDevice(desc)), context_(std::make_unique<Context>(*this)) {}
Device::~Device() { context_.reset(); }

Ref<Texture> Device::texture(uz::RHITextureDesc desc, std::span<const uz::RHISubresourceData> data) {
    Ref<Texture> out(new Texture);
    out->handle_ = rhi_->CreateTexture(desc, data);
    out->device_ = this;
    out->desc_ = desc;
    return out;
}

Ref<View> Device::view(Texture* of, Usage usage, Part part, Format format, bool read_only) {
    const auto& d = of->desc_;
    Ref<View> out(new View);
    uz::RHIViewDesc v;
    v.texture = of->handle_;
    v.usage = usage;
    v.format = format;
    v.mipLevel = static_cast<std::uint16_t>(part.mip);
    v.mipLevels = static_cast<std::uint16_t>(part.mips);
    v.arraySlice = static_cast<std::uint16_t>(part.slice);
    v.arraySize = static_cast<std::uint16_t>(part.slices);
    v.isArray = part.array;
    v.readOnly = read_only;
    out->handle_ = rhi_->CreateView(v);
    out->device_ = this;
    out->texture_ = of;
    out->usage_ = usage;
    out->format_ = format == Format::Unknown ? d.format : format;
    out->read_only_ = read_only;
    out->mip_ = part.mip;
    out->mips_ = usage != Usage::ShaderResource ? 1 : part.mips ? part.mips : d.mipLevels - part.mip;
    out->slice_ = part.slice;
    out->slices_ = d.is3D ? 1 : part.slices ? part.slices : d.depthOrArraySize - part.slice;
    return out;
}

Ref<View> Device::view(Buffer* of, Usage usage) {
    Ref<View> out(new View);
    uz::RHIViewDesc v;
    v.buffer = of->handle_;
    v.usage = usage;
    out->handle_ = rhi_->CreateView(v);
    out->device_ = this;
    out->buffer_ = of;
    out->usage_ = usage;
    return out;
}

Ref<Buffer> Device::constants(std::size_t bytes) {
    Ref<Buffer> out(new Buffer);
    out->constants_.resize(bytes);
    out->desc_.sizeBytes = bytes;
    return out;
}
Ref<Buffer> Device::buffer(std::size_t bytes, uz::RHIBufferUsage usage, const void* data, std::uint32_t stride, const char* name) {
    Ref<Buffer> out(new Buffer);
    out->desc_ = {.sizeBytes = bytes, .stride = stride, .usage = usage, .debugName = name};
    out->handle_ = rhi_->CreateBuffer(out->desc_, data);
    out->device_ = this;
    return out;
}
Ref<Buffer> Device::written(std::size_t bytes, uz::RHIBufferUsage usage, std::uint32_t stride) {
    Ref<Buffer> out(new Buffer);
    out->desc_ = {.sizeBytes = bytes, .stride = stride, .usage = usage, .memory = uz::RHIMemoryType::Upload};
    out->handle_ = rhi_->CreateBuffer(out->desc_);
    out->device_ = this;
    return out;
}
Ref<Shader> Device::shader(const Code& code, uz::RHIShaderStages stage, const char* name) {
    const bool old = rhi_->GetBackend() == uz::RHIBackend::DX11;
    Ref<Shader> out(new Shader);
    out->handle_ = rhi_->CreateShader({old ? code.dxbc : code.dxil, old ? code.dxbc_size : code.dxil_size, stage, name});
    return out;
}
Ref<Layout> Device::layout(std::initializer_list<uz::RHIInputElementDesc> elements) {
    Ref<Layout> out(new Layout);
    out->elements_ = elements;
    out->number_ = ++layouts_;
    return out;
}

// ---- what is bound

Context::Context(Device& device) : device_(device), list_(device.rhi().GetCommandList()) {}

std::size_t Context::Hash::operator()(const Key& k) const {
    std::uint64_t words[sizeof(Key) / 8], h = 0xcbf29ce484222325;
    std::memcpy(words, &k, sizeof k);
    for (const auto w : words) h = (h ^ w) * 0x9e3779b97f4a7c15, h ^= h >> 32;
    return h;
}

void Context::vertices(Buffer* buffer, std::uint32_t stride) {
    if (vertices_.get() == buffer && stride_ == stride) return;
    vertices_ = buffer;
    stride_ = stride;
    vertices_new_ = true;
}
void Context::indices(Buffer* buffer) {
    if (indices_.get() == buffer) return;
    indices_ = buffer;
    indices_new_ = true;
}
void Context::raster(const Raster& r) {
    change(key_.cull, r.cullMode); change(key_.filled, r.fillMode); change(key_.counter, r.frontCounterClockwise);
    change(key_.bias, r.depthBias); change(key_.slope, r.slopeScaledDepthBias); change(key_.clip, r.depthClip);
}
void Context::depth(const Depth& d) { change(key_.depth, d.depthEnable); change(key_.deep, d.depthWrite); change(key_.compare, d.depthFunc); }
void Context::blend(const Blend& b, float factor) {
    change(key_.blend, b.blendEnable);
    change(key_.from, b.srcColor); change(key_.to, b.dstColor); change(key_.op, b.colorOp);
    change(key_.from_alpha, b.srcAlpha); change(key_.to_alpha, b.dstAlpha); change(key_.op_alpha, b.alphaOp);
    if (factor != factor_) factor_new_ = true;
    factor_ = factor;
}
void Context::viewport(float x, float y, float width, float height) { port_ = {x, y, width, height, 0, 1}; port_new_ = true; }
void Context::scissor(int left, int top, int right, int bottom) { scissor_ = {left, top, right, bottom}; scissor_new_ = true; }
void Context::constants(unsigned slot, std::initializer_list<Buffer*> buffers) {
    for (auto* b : buffers) {
        if (constants_[slot].get() != b) { constants_[slot] = b; sent_[slot] = 0; }
        ++slot;
    }
}
void Context::bind(bool compute, unsigned slot, std::span<View* const> views) {
    auto& s = slots_[compute];
    for (auto* v : views) {
        if (v && ((color_ && color_->touches(*v)) || (depth_ && !depth_->read_only_ && depth_->touches(*v)))) v = nullptr;   // it is being drawn into
        if (s.at[slot].get() != v) {
            s.at[slot] = v;
            s.fresh |= 1u << slot;
            s.used = v ? s.used | 1u << slot : s.used & ~(1u << slot);
            check_ = true;
        }
        ++slot;
    }
}
void Context::no_resources(unsigned slot, unsigned count) { View* none[uz::kResourceSlots]{}; bind(false, slot, {none, count}); }
void Context::no_compute_resources(unsigned slot, unsigned count) { View* none[uz::kResourceSlots]{}; bind(true, slot, {none, count}); }
void Context::compute_writes(unsigned slot, std::initializer_list<View*> views) { compute_writes(slot, std::span<View* const>(views.begin(), views.size())); }
void Context::compute_writes(unsigned slot, std::span<View* const> views) {
    for (auto* v : views) writes_[slot++] = v;
    writes_new_ = true;
}
void Context::no_compute_writes() { for (auto& w : writes_) w.reset(); writes_new_ = true; }

void Context::targets(View* color, View* depth) {
    if (color_.get() == color && depth_.get() == depth && !pixel_write_) return;
    color_ = color;
    depth_ = depth;
    pixel_write_.reset();
    targets_new_ = check_ = true;
    change(key_.color, color ? color->format_ : Format::Unknown);
    change(key_.stencil, depth ? depth->format_ : Format::Unknown);
    change(key_.samples, color ? color->texture_->desc_.sampleCount : depth ? depth->texture_->desc_.sampleCount : std::uint8_t{1});
    for (auto& s : slots_)
        for (unsigned i = 0; i < uz::kResourceSlots; ++i)
            if (auto& at = s.at[i]; at && at->texture_ && ((color && color->touches(*at)) || (depth && !depth->read_only_ && depth->touches(*at)))) {
                at.reset();
                s.fresh |= 1u << i;
                s.used &= ~(1u << i);
            }
}
void Context::pixel_writes(unsigned slot, View* view) {
    targets(nullptr);
    pixel_write_ = view;
    pixel_slot_ = slot;
    targets_new_ = check_ = true;
}

void Context::reset() {
    key_ = {};
    layout_.reset(); vs_.reset(); hs_.reset(); ds_.reset(); ps_.reset(); cs_.reset();
    vertices_.reset(); indices_.reset(); color_.reset(); depth_.reset(); pixel_write_.reset();
    for (auto& c : constants_) c.reset();
    for (auto& s : slots_) { for (auto& v : s.at) v.reset(); s.used = 0; }
    for (auto& w : writes_) w.reset();
    factor_ = 1;
    scissor_ = {0, 0, 16384, 16384};
    forget();
}
void Context::forget() {
    pipeline_new_ = port_new_ = scissor_new_ = factor_new_ = vertices_new_ = indices_new_ = targets_new_ = check_ = writes_new_ = true;
    for (auto& s : slots_) s.fresh = ~0u;
    for (auto& s : sent_) s = 0;
}

// ---- made ready

void Context::want(Texture& t, std::uint32_t mip, std::uint32_t mips, std::uint32_t slice, std::uint32_t slices, State state) {
    const auto levels = t.desc_.mipLevels;
    const std::uint32_t layers = t.desc_.is3D ? 1 : t.desc_.depthOrArraySize, all = levels * layers;
    if (t.states_.size() == 1) {
        if (t.states_[0] == state && state != State::UnorderedAccess) return;
        if (mips * slices == all) {
            barriers_.push_back({.texture = t.handle_, .stateBefore = t.states_[0], .stateAfter = state});
            t.states_[0] = state;
            return;
        }
        t.states_.assign(all, t.states_[0]);
    }
    for (auto s = slice; s < slice + slices; ++s)
        for (auto m = mip; m < mip + mips; ++m) {
            auto& is = t.states_[s * levels + m];
            if (is == state) continue;
            barriers_.push_back({.texture = t.handle_, .stateBefore = is, .stateAfter = state, .subresource = s * levels + m});
            is = state;
        }
    if (std::all_of(t.states_.begin(), t.states_.end(), [&](State s) { return s == t.states_[0]; })) t.states_.resize(1);
}

void Context::want(Buffer& b, State state) {
    if (b.desc_.memory == uz::RHIMemoryType::Upload || !b.handle_.IsValid()) return;
    if (state == State::ShaderResource) {   // to be read: in all the ways it can be
        state = State{};
        if (uz::HasFlag(b.desc_.usage, uz::RHIBufferUsage::VertexBuffer)) state = state | State::VertexBuffer;
        if (uz::HasFlag(b.desc_.usage, uz::RHIBufferUsage::IndexBuffer)) state = state | State::IndexBuffer;
        if (uz::HasFlag(b.desc_.usage, uz::RHIBufferUsage::StructuredBuffer)) state = state | State::ShaderResource;
    }
    const auto now = list_.GetSubmitCount();
    if (b.state_of_ != now) b.state_ = State::Common;
    b.state_of_ = now;
    if (b.state_ == state && state != State::UnorderedAccess) return;
    barriers_.push_back({.buffer = b.handle_, .stateBefore = b.state_, .stateAfter = state});
    b.state_ = state;
}

void Context::want(const View& v) {
    if (v.buffer_) return want(*v.buffer_, v.usage_ == Usage::UnorderedAccess ? State::UnorderedAccess : State::ShaderResource);
    auto state = State::ShaderResource;
    if (v.usage_ == Usage::RenderTarget) state = State::RenderTarget;
    else if (v.usage_ == Usage::UnorderedAccess) state = State::UnorderedAccess;
    else if (v.usage_ == Usage::DepthStencil) state = v.read_only_ ? State::DepthStencilRead | State::ShaderResource : State::DepthStencilWrite;
    else if (depth_ && depth_->read_only_ && depth_->touches(v)) state = State::DepthStencilRead | State::ShaderResource;
    want(*v.texture_, v.mip_, v.mips_, v.slice_, v.slices_, state);
}

void Context::ready() {
    if (barriers_.empty()) return;
    list_.ResourceBarrier(barriers_);
    barriers_.clear();
}

void Context::send_constants() {
    for (unsigned i = 0; i < uz::kConstantSlots; ++i)
        if (const auto& b = constants_[i]; b && sent_[i] != b->version_) {
            list_.SetRootCBV(i, b->constants_.data(), static_cast<std::uint32_t>(b->constants_.size()));
            sent_[i] = b->version_;
        }
}

void Context::send(bool compute) {
    auto& s = slots_[compute];
    uz::RHIViewHandle views[uz::kResourceSlots];
    for (unsigned i = 0; i < uz::kResourceSlots;) {
        if (!(s.fresh >> i & 1)) { ++i; continue; }
        unsigned n = 0;
        for (; i + n < uz::kResourceSlots && s.fresh >> (i + n) & 1; ++n) views[n] = s.at[i + n] ? s.at[i + n]->handle_ : uz::RHIViewHandle{};
        list_.SetShaderResources(compute ? uz::RHIShaderStages::Compute : uz::RHIShaderStages::Graphics, i, {views, n});
        i += n;
    }
    s.fresh = 0;
}

void Context::send_outputs() {   // before what is read: Direct3D 11 takes nothing to read that is still being written to
    if (writes_new_) {
        uz::RHIViewHandle views[uz::kWriteSlots];
        for (unsigned i = 0; i < uz::kWriteSlots; ++i) if (writes_[i]) views[i] = writes_[i]->handle_;
        list_.SetUnorderedAccess(uz::RHIShaderStages::Compute, 0, views);
        writes_new_ = false;
    }
    if (targets_new_) {
        if (pixel_write_) list_.SetUnorderedAccess(uz::RHIShaderStages::Pixel, pixel_slot_, {&pixel_write_->handle_, 1});
        else list_.BeginRenderPass({color_ ? color_->handle_ : uz::RHIViewHandle{}, depth_ ? depth_->handle_ : uz::RHIViewHandle{}});
        targets_new_ = false;
    }
}

void Context::prepare() {
    if (check_) {   // only then can anything have to be made ready
        for (unsigned used = slots_[0].used, i = 0; used; used >>= 1, ++i) if (used & 1) want(*slots_[0].at[i]);
        if (color_) want(*color_);
        if (depth_) want(*depth_);
        if (pixel_write_) want(*pixel_write_);
        if (vertices_) want(*vertices_, State::ShaderResource);
        if (indices_) want(*indices_, State::ShaderResource);
        ready();
        check_ = false;
    } else if (vertices_new_ || indices_new_) {
        if (vertices_) want(*vertices_, State::ShaderResource);
        if (indices_) want(*indices_, State::ShaderResource);
        ready();
    }
    send_outputs();
    if (pipeline_new_) {
        auto& p = pipelines_[key_];
        if (!p.IsValid()) {
            uz::RHIGraphicsPipelineDesc d;
            const auto handle = [](const Ref<Shader>& s) { return s ? s->handle_ : uz::RHIShaderHandle{}; };
            d.vertexShader = handle(vs_); d.hullShader = handle(hs_); d.domainShader = handle(ds_); d.pixelShader = handle(ps_);
            d.topology = key_.topology;
            d.rasterizer = {key_.cull, key_.filled, key_.counter, key_.bias, key_.slope, key_.clip};
            d.depthStencil = {key_.depth, key_.deep, key_.compare};
            d.renderTargetBlend = {key_.blend, key_.from, key_.to, key_.op, key_.from_alpha, key_.to_alpha, key_.op_alpha};
            d.renderTargetFormat = key_.color;
            d.depthStencilFormat = key_.stencil;
            d.sampleCount = key_.samples;
            if (layout_) d.inputElements = layout_->elements_;
            p = device_.rhi().CreateGraphicsPipeline(d);
        }
        list_.SetPipeline(p);
        pipeline_new_ = false;
    }
    if (port_new_) { list_.SetViewport(port_); port_new_ = false; }
    if (scissor_new_) { list_.SetScissor(scissor_); scissor_new_ = false; }
    if (factor_new_) { list_.SetBlendFactor(factor_); factor_new_ = false; }
    if (vertices_new_) { if (vertices_) list_.SetVertexBuffer(0, vertices_->handle_, stride_); vertices_new_ = false; }
    if (indices_new_) { if (indices_) list_.SetIndexBuffer(indices_->handle_); indices_new_ = false; }
    send_constants();
    if (slots_[0].fresh) send(false);
}

void Context::ended_drawing() {
    if (++draws_ >= 3000) flush();   // the card begins before all of a large picture is written down
}

void Context::draw(std::uint32_t count, std::uint32_t instances) {
    if (!count || !instances) return;
    prepare();
    list_.Draw(count, instances);
    ended_drawing();
}
void Context::draw_indexed(std::uint32_t count, std::uint32_t instances, std::uint32_t first, std::int32_t base) {
    if (!count || !instances) return;
    prepare();
    list_.DrawIndexed(count, instances, first, base);
    ended_drawing();
}

void Context::prepare_compute() {
    for (unsigned used = slots_[1].used, i = 0; used; used >>= 1, ++i) if (used & 1) want(*slots_[1].at[i]);
    for (const auto& w : writes_) if (w) want(*w);
    ready();
    check_ = true;   // of what is drawn next
    auto& p = compute_[cs_->handle_.index];
    if (!p.IsValid()) p = device_.rhi().CreateComputePipeline({cs_->handle_});
    list_.SetPipeline(p);
    pipeline_new_ = true;
    send_outputs();
    send_constants();
    if (slots_[1].fresh) send(true);
}
void Context::dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    prepare_compute();
    list_.Dispatch(x, y, z);
}

void Context::clear(View* color, const float (&to)[4]) {
    want(*color);
    ready();
    check_ = true;
    list_.ClearRenderTarget(color->handle_, to);
}
void Context::clear_depth(View* depth) {
    want(*depth);
    ready();
    check_ = true;
    list_.ClearDepthStencil(depth->handle_, 1);
}
void Context::resolve(Texture* to, Texture* from) {
    want(*from, 0, from->desc_.mipLevels, 0, 1, State::ResolveSrc);
    want(*to, 0, to->desc_.mipLevels, 0, 1, State::ResolveDst);
    ready();
    check_ = true;
    list_.ResolveTexture(from->handle_, to->handle_);
}

void Context::generate_mips(View* view) {
    if (list_.GenerateMips(view->handle_)) return;
    auto& t = *view->texture_;
    if (!vs_smaller_) {
        vs_smaller_ = device_.shader(shader_VSScreen, uz::RHIShaderStages::Vertex, "VSScreen");
        ps_smaller_ = device_.shader(shader_PSSmallerLevel, uz::RHIShaderStages::Pixel, "PSSmallerLevel");
    }
    const Bound before = *this;   // Direct3D 11 does it without touching what is bound, and so it is here
    reset();
    vertex_shader(vs_smaller_);
    pixel_shader(ps_smaller_);
    raster({.cullMode = RHICullMode::None});
    depth({false, false});
    for (auto slice = view->slice_; slice < view->slice_ + view->slices_; ++slice)
        for (std::uint32_t mip = 1; mip < t.desc_.mipLevels; ++mip) {
            const auto to = device_.view(&t, Usage::RenderTarget, {mip, 1, slice, 1}, view->format_), from = device_.view(&t, Usage::ShaderResource, {mip - 1, 1, slice, 1, true}, view->format_);
            targets(to);
            resources(8, {from});
            viewport(static_cast<int>(std::max(1u, t.desc_.width >> mip)), static_cast<int>(std::max(1u, t.desc_.height >> mip)));
            draw(3);
        }
    static_cast<Bound&>(*this) = before;
    forget();
}

// ---- what the program writes

void Context::write(Buffer* b, const void* data, std::size_t bytes) {
    if (!b->constants_.empty()) {
        std::memcpy(b->constants_.data(), data, bytes);
        ++b->version_;
        return;
    }
    std::memcpy(begin_write(b, bytes), data, bytes);
    end_write(b);
}
void* Context::begin_write(Buffer* b, std::size_t bytes) { return device_.rhi().MapBuffer(b->handle_, bytes); }
void Context::end_write(Buffer* b) {   // it lies somewhere else now
    device_.rhi().UnmapBuffer(b->handle_);
    if (vertices_.get() == b) vertices_new_ = true;
    if (indices_.get() == b) indices_new_ = true;
    for (auto& s : slots_)
        for (unsigned i = 0; i < uz::kResourceSlots; ++i)
            if (s.at[i] && s.at[i]->buffer_.get() == b) s.fresh |= 1u << i;
}
void Context::update(Buffer* b, std::size_t first, const void* data, std::size_t bytes) {
    if (!bytes) return;
    if (!b->constants_.empty()) return write(b, data, bytes);
    want(*b, State::CopyDst);
    ready();
    check_ = true;
    list_.UpdateBuffer(b->handle_, first, data, bytes);
}
void Context::update(Texture* t, int x, int y, int width, int height, const void* data, std::uint32_t row) {
    want(*t, 0, t->desc_.mipLevels, 0, 1, State::CopyDst);
    ready();
    check_ = true;
    list_.UpdateTexture(t->handle_, x, y, width, height, data, row);
}
std::vector<std::uint8_t> Context::read(Texture* t, int x, int y, int width, int height) {
    want(*t, 0, t->desc_.mipLevels, 0, 1, State::CopySrc);
    ready();
    forget();   // it sends the list to the card
    draws_ = 0;
    return device_.rhi().ReadTexture(t->handle_, x, y, width, height);
}

void Context::flush() {
    list_.End();
    list_.Execute();
    list_.Begin();
    draws_ = 0;
    forget();
}
void Context::finish() {
    flush();
    device_.rhi().WaitIdle();
    device_.rhi().Trim();
}

// ---- the window

Window::Window(Device& device, void* window, int width, int height)
    : device_(device), chain_(device.rhi().CreateSwapChain({.windowHandle = window, .width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height)})) {}
Window::~Window() {
    device_.context().reset();
    views_.clear();
}
View* Window::picture() {
    const auto handle = chain_->GetCurrentBackBuffer();
    for (const auto& v : views_) if (v->texture()->handle_ == handle) return v;
    Ref<Texture> t(new Texture);
    t->device_ = &device_;
    t->handle_ = handle;
    t->own_ = false;
    t->desc_.usage = Usage::RenderTarget;
    return views_.emplace_back(device_.view(t, Usage::RenderTarget));
}
long Window::present(int screens) {
    auto& c = device_.context();
    if (auto* v = picture()) c.want(*v->texture(), 0, 1, 0, 1, State::Present);
    c.ready();
    c.flush();
    return chain_->Present(static_cast<std::uint32_t>(screens));
}
void Window::resize(int width, int height) {
    auto& c = device_.context();
    c.reset();
    c.flush();
    views_.clear();
    chain_->Resize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
}

}  // namespace catalog::gpu
