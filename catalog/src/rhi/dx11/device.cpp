// The seam on Direct3D 11.
#include "../dxgi.hpp"

#include <d3d11_1.h>

#include <algorithm>
#include <cstring>
#include <optional>

namespace uz {
namespace {

struct Buffer { ComPtr<ID3D11Buffer> buffer; RHIBufferDesc desc; };
struct Tex { ComPtr<ID3D11Resource> texture; RHITextureDesc desc; };
struct View { ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11UnorderedAccessView> uav; ComPtr<ID3D11RenderTargetView> rtv; ComPtr<ID3D11DepthStencilView> dsv; };
struct Shader {
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11HullShader> hs; ComPtr<ID3D11DomainShader> ds; ComPtr<ID3D11PixelShader> ps; ComPtr<ID3D11ComputeShader> cs;
    const void* code = nullptr;
    size_t size = 0;
};
struct Pipeline {
    Shader vs, hs, ds, ps, cs;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depth;
    ComPtr<ID3D11BlendState> blend;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
};

D3D11_BLEND ToBlend(RHIBlendFactor f) {
    switch (f) {
        case RHIBlendFactor::Zero: return D3D11_BLEND_ZERO;
        case RHIBlendFactor::SrcAlpha: return D3D11_BLEND_SRC_ALPHA;
        case RHIBlendFactor::InvSrcAlpha: return D3D11_BLEND_INV_SRC_ALPHA;
        case RHIBlendFactor::Constant: return D3D11_BLEND_BLEND_FACTOR;
        case RHIBlendFactor::InvConstant: return D3D11_BLEND_INV_BLEND_FACTOR;
        default: return D3D11_BLEND_ONE;
    }
}
D3D11_COMPARISON_FUNC ToCompare(RHICompareFunc f) {
    constexpr D3D11_COMPARISON_FUNC all[] = {D3D11_COMPARISON_NEVER, D3D11_COMPARISON_LESS, D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_ALWAYS};
    return all[static_cast<int>(f)];
}

class Device;

class CommandList final : public IRHICommandList {
public:
    explicit CommandList(Device& device) : d(device) {}
    void Begin() override;
    void End() override {}
    void Execute() override;
    uint64_t GetSubmitCount() const override { return submits_; }
    uint64_t GetCompletedCount() const override { return submits_ - 1; }   // the driver keeps what it needs
    void SetPipeline(RHIPipelineHandle pipeline) override;
    void SetVertexBuffer(uint32_t slot, RHIBufferHandle buffer, uint32_t stride, uint64_t offset) override;
    void SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset) override;
    void SetViewport(const RHIViewport& v) override;
    void SetScissor(const RHIScissorRect& r) override;
    void SetBlendFactor(float factor) override;
    void SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) override;
    void SetShaderResources(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) override;
    void SetUnorderedAccess(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) override;
    void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset) override;
    void Draw(uint32_t vertexCount, uint32_t instanceCount) override;
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
    void ResourceBarrier(std::span<const RHIBarrierDesc>) override {}   // the driver finds them itself
    void BeginRenderPass(const RHIRenderPassDesc& desc) override;
    void EndRenderPass() override;
    void ClearRenderTarget(RHIViewHandle view, const float color[4]) override;
    void ClearDepthStencil(RHIViewHandle view, float depth) override;
    void ResolveTexture(RHITextureHandle src, RHITextureHandle dst) override;
    void UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) override;
    void UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) override;
    bool GenerateMips(RHIViewHandle view) override;

private:
    Device& d;
    uint64_t submits_ = 1;
    ComPtr<ID3D11Buffer> constants_[kConstantSlots];
    uint32_t constants_size_[kConstantSlots]{};
    ID3D11BlendState* blend_ = nullptr;
    float factor_ = 1;
};

class SwapChain final : public IRHISwapChain {
public:
    SwapChain(Device& device, const RHISwapChainDesc& desc);
    ~SwapChain() override;
    RHITextureHandle GetCurrentBackBuffer() override;
    long Present(uint32_t syncInterval) override { return chain_->Present(syncInterval, 0); }
    void Resize(uint32_t width, uint32_t height) override;

private:
    Device& d;
    RHISwapChainDesc desc_;
    ComPtr<IDXGISwapChain1> chain_;
    RHITextureHandle back_;
};

class Device final : public IRHIDevice, public Checked {
public:
    explicit Device(const RHIDeviceDesc& desc) {
        onError = desc.onError;
        const D3D_FEATURE_LEVEL wanted[] = {D3D_FEATURE_LEVEL_11_0};
        const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | (desc.debug ? D3D11_CREATE_DEVICE_DEBUG : 0u);
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, wanted, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
        if (FAILED(hr)) hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, wanted, 1, D3D11_SDK_VERSION, &device, nullptr, &context);   // no usable card (a remote session, a test machine): the software renderer draws the same picture
        Check(hr, "no Direct3D 11 device");
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> own;
        if (SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&own))) own.As(&adapter);
        for (UINT i = 0; i < std::size(kSamplers); ++i) {
            const auto& s = kSamplers[i];
            constexpr D3D11_TEXTURE_ADDRESS_MODE modes[] = {D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_BORDER};
            const auto filter = s.compare ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT : s.filter == RHIFilterMode::Point ? D3D11_FILTER_MIN_MAG_MIP_POINT : s.filter == RHIFilterMode::Linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_ANISOTROPIC;
            const D3D11_SAMPLER_DESC made{filter, modes[int(s.addressU)], modes[int(s.addressV)], modes[int(s.addressW)], 0, s.filter == RHIFilterMode::Anisotropic ? kMaxAnisotropy : 1,
                                          s.compare ? D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_NEVER, {1, 1, 1, 1}, 0, D3D11_FLOAT32_MAX};
            Check(device->CreateSamplerState(&made, &samplers[i]), "sampler");
        }
        list.emplace(*this);
        list->Begin();
    }

    RHIBufferHandle CreateBuffer(const RHIBufferDesc& b, const void* data) override {
        D3D11_BUFFER_DESC m{static_cast<UINT>(b.sizeBytes)};
        if (b.memory == RHIMemoryType::Upload) { m.Usage = D3D11_USAGE_DYNAMIC; m.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; }
        if (HasFlag(b.usage, RHIBufferUsage::VertexBuffer)) m.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
        if (HasFlag(b.usage, RHIBufferUsage::IndexBuffer)) m.BindFlags |= D3D11_BIND_INDEX_BUFFER;
        if (HasFlag(b.usage, RHIBufferUsage::UnorderedAccess)) m.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        if (HasFlag(b.usage, RHIBufferUsage::StructuredBuffer)) {
            m.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            m.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            m.StructureByteStride = b.stride;
        }
        std::vector<uint8_t> zeros;
        if (!data && HasFlag(b.usage, RHIBufferUsage::UnorderedAccess)) { zeros.resize(b.sizeBytes); data = zeros.data(); }
        const D3D11_SUBRESOURCE_DATA from{data, 0, 0};
        Buffer out;
        out.desc = b;
        Check(device->CreateBuffer(&m, data ? &from : nullptr, &out.buffer), NoMemory(b.debugName));
        return buffers.Add(std::move(out));
    }

    RHITextureHandle CreateTexture(const RHITextureDesc& t, std::span<const RHISubresourceData> data) override {
        UINT bind = 0;
        if (HasFlag(t.usage, RHITextureUsage::ShaderResource)) bind |= D3D11_BIND_SHADER_RESOURCE;
        if (HasFlag(t.usage, RHITextureUsage::RenderTarget)) bind |= D3D11_BIND_RENDER_TARGET;
        if (HasFlag(t.usage, RHITextureUsage::DepthStencil)) bind |= D3D11_BIND_DEPTH_STENCIL;
        if (HasFlag(t.usage, RHITextureUsage::UnorderedAccess)) bind |= D3D11_BIND_UNORDERED_ACCESS;
        const bool levels = t.mipLevels > 1 && (bind & 40) == 40 && !t.is3D;   // to read and to draw into
        std::vector<D3D11_SUBRESOURCE_DATA> from;
        std::vector<uint8_t> zeros;
        if (!data.empty()) {   // the card wants every level at once: those that are not given get anything
            const UINT layers = t.is3D ? 1 : t.depthOrArraySize;
            for (UINT slice = 0; slice < layers; ++slice)
                for (UINT mip = 0; mip < t.mipLevels; ++mip) {
                    const RHISubresourceData* best = &data[0];
                    for (const auto& one : data) if (one.arraySlice == slice && (one.mipLevel == mip || one.mipLevel == 0)) best = &one;
                    from.push_back({best->data, best->rowPitch, best->slicePitch});
                }
        } else if (bind & D3D11_BIND_UNORDERED_ACCESS) {
            const UINT row = t.width * BytesPerTexel(t.format);
            zeros.resize(size_t(row) * t.height * t.depthOrArraySize);
            from.push_back({zeros.data(), row, row * t.height});
        }
        Tex out;
        out.desc = t;
        if (t.is3D) {
            const D3D11_TEXTURE3D_DESC m{t.width, t.height, t.depthOrArraySize, t.mipLevels, ResourceFormat(t), D3D11_USAGE_DEFAULT, bind, 0, 0};
            ComPtr<ID3D11Texture3D> made;
            Check(device->CreateTexture3D(&m, from.empty() ? nullptr : from.data(), &made), NoMemory(t.debugName));
            out.texture = made;
        } else {
            const D3D11_TEXTURE2D_DESC m{t.width, t.height, t.mipLevels, t.depthOrArraySize, ResourceFormat(t), {t.sampleCount, 0}, D3D11_USAGE_DEFAULT, bind, 0, levels ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0u};
            ComPtr<ID3D11Texture2D> made;
            Check(device->CreateTexture2D(&m, from.empty() ? nullptr : from.data(), &made), NoMemory(t.debugName));
            out.texture = made;
        }
        return textures.Add(std::move(out));
    }

    RHIViewHandle CreateView(const RHIViewDesc& v) override {
        View out;
        if (v.buffer.IsValid()) {
            auto* b = buffers[v.buffer].buffer.Get();
            if (v.usage == RHITextureUsage::UnorderedAccess) Check(device->CreateUnorderedAccessView(b, nullptr, &out.uav), "a view");
            else Check(device->CreateShaderResourceView(b, nullptr, &out.srv), "a view");
            return views.Add(std::move(out));
        }
        const Tex& t = textures[v.texture];
        const auto r = RangeOf(t.desc, v);
        const auto format = ViewFormat(t.desc, v);
        const bool ms = t.desc.sampleCount > 1, one = v.arraySize == 1 && t.desc.depthOrArraySize > 1;
        switch (v.usage) {
        case RHITextureUsage::ShaderResource: {
            const CD3D11_SHADER_RESOURCE_VIEW_DESC m(t.desc.is3D ? D3D11_SRV_DIMENSION_TEXTURE3D : ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : v.isArray ? D3D11_SRV_DIMENSION_TEXTURE2DARRAY : D3D11_SRV_DIMENSION_TEXTURE2D, format, r.mip, r.mips, r.slice, r.slices);
            Check(device->CreateShaderResourceView(t.texture.Get(), &m, &out.srv), "a view");
            break;
        }
        case RHITextureUsage::RenderTarget: {
            const CD3D11_RENDER_TARGET_VIEW_DESC m(ms ? D3D11_RTV_DIMENSION_TEXTURE2DMS : one ? D3D11_RTV_DIMENSION_TEXTURE2DARRAY : D3D11_RTV_DIMENSION_TEXTURE2D, format, r.mip, r.slice, r.slices);
            Check(device->CreateRenderTargetView(t.texture.Get(), &m, &out.rtv), "a view");
            break;
        }
        case RHITextureUsage::DepthStencil: {
            const CD3D11_DEPTH_STENCIL_VIEW_DESC m(ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : one ? D3D11_DSV_DIMENSION_TEXTURE2DARRAY : D3D11_DSV_DIMENSION_TEXTURE2D, format, r.mip, r.slice, r.slices, v.readOnly ? D3D11_DSV_READ_ONLY_DEPTH : 0);
            Check(device->CreateDepthStencilView(t.texture.Get(), &m, &out.dsv), "a view");
            break;
        }
        default: Check(device->CreateUnorderedAccessView(t.texture.Get(), nullptr, &out.uav), "a view");
        }
        return views.Add(std::move(out));
    }
    void DestroyBuffer(RHIBufferHandle h) override { buffers.Take(h); }
    void DestroyTexture(RHITextureHandle h) override { textures.Take(h); }
    void DestroyView(RHIViewHandle h) override { views.Take(h); }
    void WaitForCopies() override {}

    void* MapBuffer(RHIBufferHandle h, uint64_t) override {
        D3D11_MAPPED_SUBRESOURCE at{};
        Check(context->Map(buffers[h].buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &at), "cannot write a buffer");
        return at.pData;
    }
    void UnmapBuffer(RHIBufferHandle h) override { context->Unmap(buffers[h].buffer.Get(), 0); }

    RHIShaderHandle CreateShader(const RHIShaderDesc& s) override {
        Shader out;
        out.code = s.bytecode;
        out.size = s.bytecodeSize;
        const std::string what = std::string("shader ") + s.debugName;
        switch (s.stage) {
            case RHIShaderStages::Vertex: Check(device->CreateVertexShader(out.code, out.size, nullptr, &out.vs), what); break;
            case RHIShaderStages::Hull: Check(device->CreateHullShader(out.code, out.size, nullptr, &out.hs), what); break;
            case RHIShaderStages::Domain: Check(device->CreateDomainShader(out.code, out.size, nullptr, &out.ds), what); break;
            case RHIShaderStages::Pixel: Check(device->CreatePixelShader(out.code, out.size, nullptr, &out.ps), what); break;
            default: Check(device->CreateComputeShader(out.code, out.size, nullptr, &out.cs), what);
        }
        return shaders.Add(std::move(out));
    }
    RHIPipelineHandle CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& p) override {
        Pipeline out;
        const auto shader = [&](RHIShaderHandle h, Shader& to) { if (h.IsValid()) to = shaders[h]; };
        shader(p.vertexShader, out.vs); shader(p.hullShader, out.hs); shader(p.domainShader, out.ds); shader(p.pixelShader, out.ps);
        std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
        for (const auto& e : p.inputElements) elements.push_back({e.semantic, e.semanticIndex, ToDxgi(e.format), 0, e.byteOffset, D3D11_INPUT_PER_VERTEX_DATA, 0});
        if (!elements.empty()) Check(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), out.vs.code, out.vs.size, &out.layout), "input layout");
        const auto& r = p.rasterizer;
        const D3D11_RASTERIZER_DESC raster{r.fillMode == RHIFillMode::Solid ? D3D11_FILL_SOLID : D3D11_FILL_WIREFRAME, r.cullMode == RHICullMode::None ? D3D11_CULL_NONE : r.cullMode == RHICullMode::Front ? D3D11_CULL_FRONT : D3D11_CULL_BACK,
                                           r.frontCounterClockwise, static_cast<INT>(r.depthBias), 0, r.slopeScaledDepthBias, r.depthClip, TRUE, TRUE, FALSE};
        Check(device->CreateRasterizerState(&raster, &out.raster), "rasterizer");
        D3D11_DEPTH_STENCIL_DESC depth{};
        depth.DepthEnable = p.depthStencil.depthEnable;
        depth.DepthWriteMask = p.depthStencil.depthWrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        depth.DepthFunc = ToCompare(p.depthStencil.depthFunc);
        Check(device->CreateDepthStencilState(&depth, &out.depth), "depth");
        const auto& b = p.renderTargetBlend;
        const auto op = [](RHIBlendOp o) { return o == RHIBlendOp::Max ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD; };
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0] = {b.blendEnable, ToBlend(b.srcColor), ToBlend(b.dstColor), op(b.colorOp), ToBlend(b.srcAlpha), ToBlend(b.dstAlpha), op(b.alphaOp), D3D11_COLOR_WRITE_ENABLE_ALL};
        Check(device->CreateBlendState(&blend, &out.blend), "blend");
        constexpr D3D11_PRIMITIVE_TOPOLOGY all[] = {D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST};
        out.topology = all[static_cast<int>(p.topology)];
        return pipelines.Add(std::move(out));
    }
    RHIPipelineHandle CreateComputePipeline(const RHIComputePipelineDesc& p) override {
        Pipeline out;
        out.cs = shaders[p.computeShader];
        return pipelines.Add(std::move(out));
    }
    IRHICommandList& GetCommandList() override { return *list; }
    std::unique_ptr<IRHISwapChain> CreateSwapChain(const RHISwapChainDesc& s) override { return std::make_unique<SwapChain>(*this, s); }

    std::vector<uint8_t> ReadTexture(RHITextureHandle h, uint32_t x, uint32_t y, uint32_t width, uint32_t height) override {
        const Tex& t = textures[h];
        const D3D11_TEXTURE2D_DESC m{width, height, 1, 1, ToDxgi(t.desc.format), {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        ComPtr<ID3D11Texture2D> copy;
        Check(device->CreateTexture2D(&m, nullptr, &copy), "read back");
        const D3D11_BOX there{x, y, 0, x + width, y + height, 1};
        context->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, t.texture.Get(), 0, &there);
        D3D11_MAPPED_SUBRESOURCE at{};
        Check(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &at), "read back");
        const size_t row = size_t(width) * BytesPerTexel(t.desc.format);
        std::vector<uint8_t> out(row * height);
        for (uint32_t i = 0; i < height; ++i) std::memcpy(out.data() + i * row, static_cast<const uint8_t*>(at.pData) + size_t(i) * at.RowPitch, row);
        context->Unmap(copy.Get(), 0);
        return out;
    }
    void WaitIdle() override { context->Flush(); }
    void Trim() override {
        ComPtr<IDXGIDevice3> driver;
        if (SUCCEEDED(device.As(&driver))) driver->Trim();
    }

    std::string GetAdapterName() const override {
        DXGI_ADAPTER_DESC a{};
        if (adapter) adapter->GetDesc(&a);
        char name[256]{};
        WideCharToMultiByte(CP_UTF8, 0, a.Description, -1, name, sizeof name - 1, nullptr, nullptr);
        return name;
    }
    const char* GetFeatureLevel() const override { return "Direct3D 11, Shader Model 5.0"; }
    RHIBackend GetBackend() const override { return RHIBackend::DX11; }
    RHIMemoryBudget GetMemoryBudget() const override {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (adapter) adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        return {info.Budget, info.CurrentUsage};
    }
    long GetRemovedReason() const override { return device->GetDeviceRemovedReason(); }

    void GpuProfilerBeginFrame() override {
        if (!disjoint) disjoint = Query(D3D11_QUERY_TIMESTAMP_DISJOINT);
        context->Begin(disjoint.Get());
        marks.clear();
        GpuProfilerEndTimestamp("");
    }
    void GpuProfilerEndTimestamp(const char* name) override {
        const size_t n = marks.size();
        if (queries.size() <= n) queries.push_back(Query(D3D11_QUERY_TIMESTAMP));
        context->End(queries[n].Get());
        marks.emplace_back(name);
    }
    void GpuProfilerEndFrame() override {
        GpuProfilerEndTimestamp("");
        context->End(disjoint.Get());
    }
    bool GpuProfilerReadCompletedFrame(std::vector<GpuTimingResult>& parts, double& milliseconds) override {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT rate{};
        UINT64 first = 0, last = 0;
        const auto read = [&](ID3D11Query* q, void* to, UINT size) { return context->GetData(q, to, size, 0) == S_OK; };
        if (marks.size() < 2 || !read(disjoint.Get(), &rate, sizeof rate) || !read(queries[marks.size() - 1].Get(), &last, sizeof last)) return false;
        parts.clear();
        milliseconds = 0;
        UINT64 before = 0;
        for (size_t i = 0; i < marks.size(); ++i) {
            UINT64 at = 0;
            while (context->GetData(queries[i].Get(), &at, sizeof at, 0) == S_FALSE) {}
            if (!i) first = at;
            else if (i + 1 < marks.size() && rate.Frequency) parts.push_back({marks[i], static_cast<double>(at - before) * 1000 / static_cast<double>(rate.Frequency)});
            before = at;
        }
        if (!rate.Disjoint && rate.Frequency) milliseconds = static_cast<double>(last - first) * 1000 / static_cast<double>(rate.Frequency);
        return true;
    }
    ComPtr<ID3D11Query> Query(D3D11_QUERY kind) {
        const D3D11_QUERY_DESC q{kind, 0};
        ComPtr<ID3D11Query> out;
        Check(device->CreateQuery(&q, &out), "clock");
        return out;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIAdapter3> adapter;
    ComPtr<ID3D11SamplerState> samplers[std::size(kSamplers)];
    Pool<Buffer, RHIBufferHandle> buffers;
    Pool<Tex, RHITextureHandle> textures;
    Pool<View, RHIViewHandle> views;
    Pool<Shader, RHIShaderHandle> shaders;
    Pool<Pipeline, RHIPipelineHandle> pipelines;
    std::optional<CommandList> list;
    ComPtr<ID3D11Query> disjoint;
    std::vector<ComPtr<ID3D11Query>> queries;
    std::vector<std::string> marks;
};

void CommandList::Begin() {
    auto& c = *d.context.Get();
    ID3D11SamplerState* all[std::size(kSamplers)];
    for (size_t i = 0; i < std::size(all); ++i) all[i] = d.samplers[i].Get();
    constexpr UINT n = static_cast<UINT>(std::size(kSamplers));
    c.VSSetSamplers(0, n, all); c.HSSetSamplers(0, n, all); c.DSSetSamplers(0, n, all); c.PSSetSamplers(0, n, all); c.CSSetSamplers(0, n, all);
}
void CommandList::Execute() {
    d.context->ClearState();   // nothing of what was bound is kept alive by it
    d.context->Flush();
    blend_ = nullptr;
    ++submits_;
}
void CommandList::SetPipeline(RHIPipelineHandle h) {
    auto& c = *d.context.Get();
    const auto& p = d.pipelines[h];
    if (p.cs.cs) return c.CSSetShader(p.cs.cs.Get(), nullptr, 0);
    c.IASetInputLayout(p.layout.Get());
    c.IASetPrimitiveTopology(p.topology);
    c.VSSetShader(p.vs.vs.Get(), nullptr, 0);
    c.HSSetShader(p.hs.hs.Get(), nullptr, 0);
    c.DSSetShader(p.ds.ds.Get(), nullptr, 0);
    c.PSSetShader(p.ps.ps.Get(), nullptr, 0);
    c.RSSetState(p.raster.Get());
    c.OMSetDepthStencilState(p.depth.Get(), 0);
    blend_ = p.blend.Get();
    const float factor[4] = {factor_, factor_, factor_, factor_};
    c.OMSetBlendState(blend_, factor, ~0u);
}
void CommandList::SetVertexBuffer(uint32_t slot, RHIBufferHandle buffer, uint32_t stride, uint64_t offset) {
    const UINT s = stride, o = static_cast<UINT>(offset);
    d.context->IASetVertexBuffers(slot, 1, d.buffers[buffer].buffer.GetAddressOf(), &s, &o);
}
void CommandList::SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset) { d.context->IASetIndexBuffer(d.buffers[buffer].buffer.Get(), DXGI_FORMAT_R32_UINT, static_cast<UINT>(offset)); }
void CommandList::SetViewport(const RHIViewport& v) {
    const D3D11_VIEWPORT port{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
    d.context->RSSetViewports(1, &port);
}
void CommandList::SetScissor(const RHIScissorRect& r) {
    const D3D11_RECT rect{r.left, r.top, r.right, r.bottom};
    d.context->RSSetScissorRects(1, &rect);
}
void CommandList::SetBlendFactor(float factor) {
    factor_ = factor;
    const float all[4] = {factor, factor, factor, factor};
    d.context->OMSetBlendState(blend_, all, ~0u);
}
void CommandList::SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) {
    auto& c = *d.context.Get();
    if (constants_size_[slot] < dataSize) {
        constants_size_[slot] = (dataSize + 255) / 256 * 256;
        const D3D11_BUFFER_DESC m{constants_size_[slot], D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        constants_[slot].Reset();
        d.Check(d.device->CreateBuffer(&m, nullptr, &constants_[slot]), "no memory for a buffer");
    }
    D3D11_MAPPED_SUBRESOURCE at{};
    d.Check(c.Map(constants_[slot].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &at), "cannot write a buffer");
    std::memcpy(at.pData, cpuData, dataSize);
    c.Unmap(constants_[slot].Get(), 0);
    auto* const* one = constants_[slot].GetAddressOf();
    c.VSSetConstantBuffers(slot, 1, one); c.HSSetConstantBuffers(slot, 1, one); c.DSSetConstantBuffers(slot, 1, one); c.PSSetConstantBuffers(slot, 1, one); c.CSSetConstantBuffers(slot, 1, one);
}
void CommandList::SetShaderResources(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) {
    auto& c = *d.context.Get();
    ID3D11ShaderResourceView* all[kResourceSlots];
    const auto n = static_cast<UINT>(views.size());
    for (UINT i = 0; i < n; ++i) all[i] = views[i].IsValid() ? d.views[views[i]].srv.Get() : nullptr;
    if (HasFlag(stage, RHIShaderStages::Vertex)) c.VSSetShaderResources(slot, n, all);
    if (HasFlag(stage, RHIShaderStages::Domain)) c.DSSetShaderResources(slot, n, all);
    if (HasFlag(stage, RHIShaderStages::Pixel)) c.PSSetShaderResources(slot, n, all);
    if (HasFlag(stage, RHIShaderStages::Compute)) c.CSSetShaderResources(slot, n, all);
}
void CommandList::SetUnorderedAccess(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) {
    ID3D11UnorderedAccessView* all[kWriteSlots];
    UINT keep[kWriteSlots];
    const auto n = static_cast<UINT>(views.size());
    for (UINT i = 0; i < n; ++i) { all[i] = views[i].IsValid() ? d.views[views[i]].uav.Get() : nullptr; keep[i] = ~0u; }
    if (stage == RHIShaderStages::Compute) d.context->CSSetUnorderedAccessViews(slot, n, all, keep);
    else d.context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, slot, n, all, keep);
}
void CommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset) { d.context->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, vertexOffset, 0); }
void CommandList::Draw(uint32_t vertexCount, uint32_t instanceCount) { d.context->DrawInstanced(vertexCount, instanceCount, 0, 0); }
void CommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) { d.context->Dispatch(x, y, z); }
void CommandList::BeginRenderPass(const RHIRenderPassDesc& p) {
    ID3D11RenderTargetView* color = p.color.IsValid() ? d.views[p.color].rtv.Get() : nullptr;
    d.context->OMSetRenderTargets(color ? 1 : 0, &color, p.depth.IsValid() ? d.views[p.depth].dsv.Get() : nullptr);
}
void CommandList::EndRenderPass() { d.context->OMSetRenderTargets(0, nullptr, nullptr); }
void CommandList::ClearRenderTarget(RHIViewHandle view, const float color[4]) { d.context->ClearRenderTargetView(d.views[view].rtv.Get(), color); }
void CommandList::ClearDepthStencil(RHIViewHandle view, float depth) { d.context->ClearDepthStencilView(d.views[view].dsv.Get(), D3D11_CLEAR_DEPTH, depth, 0); }
void CommandList::ResolveTexture(RHITextureHandle src, RHITextureHandle dst) {
    const Tex& to = d.textures[dst];
    d.context->ResolveSubresource(to.texture.Get(), 0, d.textures[src].texture.Get(), 0, ToDxgi(to.desc.format));
}
void CommandList::UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) {
    const Buffer& b = d.buffers[dst];
    const D3D11_BOX box{static_cast<UINT>(dstOffset), 0, 0, static_cast<UINT>(dstOffset + size), 1, 1};
    d.context->UpdateSubresource(b.buffer.Get(), 0, size == b.desc.sizeBytes ? nullptr : &box, data, 0, 0);
}
void CommandList::UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) {
    const D3D11_BOX box{x, y, 0, x + width, y + height, 1};
    d.context->UpdateSubresource(d.textures[dst].texture.Get(), 0, &box, data, rowPitch, 0);
}
bool CommandList::GenerateMips(RHIViewHandle view) {
    d.context->GenerateMips(d.views[view].srv.Get());
    return true;
}

SwapChain::SwapChain(Device& device, const RHISwapChainDesc& desc) : d(device), desc_(desc) {
    ComPtr<IDXGIDevice1> own;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    d.Check(d.device.As(&own), "no window support");
    d.Check(own->GetAdapter(&adapter), "no window support");
    d.Check(adapter->GetParent(IID_PPV_ARGS(&factory)), "no window support");
    own->SetMaximumFrameLatency(1);
    const DXGI_SWAP_CHAIN_DESC1 m{desc.width, desc.height, ToDxgi(desc.format), FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, desc.bufferCount, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_UNSPECIFIED, 0};
    const auto window = static_cast<HWND>(desc.windowHandle);
    d.Check(factory->CreateSwapChainForHwnd(d.device.Get(), window, &m, nullptr, nullptr, &chain_), "no picture for the window");
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
}
SwapChain::~SwapChain() { if (back_.IsValid()) d.DestroyTexture(back_); }
RHITextureHandle SwapChain::GetCurrentBackBuffer() {
    if (!back_.IsValid()) {
        ComPtr<ID3D11Texture2D> buffer;
        d.Check(chain_->GetBuffer(0, IID_PPV_ARGS(&buffer)), "no picture for the window");
        Tex t;
        t.texture = buffer;
        t.desc = {.width = desc_.width, .height = desc_.height, .format = desc_.format, .usage = RHITextureUsage::RenderTarget};
        back_ = d.textures.Add(std::move(t));
    }
    return back_;
}
void SwapChain::Resize(uint32_t width, uint32_t height) {
    if (back_.IsValid()) d.DestroyTexture(back_);
    back_ = {};
    desc_.width = width;
    desc_.height = height;
    d.context->ClearState();
    d.Check(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "the window could not be resized");
    d.list->Begin();
}

}  // namespace

std::unique_ptr<IRHIDevice> CreateDX11Device(const RHIDeviceDesc& desc) { return std::make_unique<Device>(desc); }

}  // namespace uz
