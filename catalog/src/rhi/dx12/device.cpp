// The seam on Direct3D 12, bound as UzEngine's bindless path: one heap with a place for every texture and buffer, and root constants that tell the shaders where (bindless.hlsli).
#include "../dxgi.hpp"

#include <d3d12.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>

namespace uz {
namespace {

constexpr UINT kViews = 65536, kTargets = 4096, kDepths = 1024, kStamps = 1024;
constexpr uint64_t kPage = 4ull << 20, kAhead = 3;          // of the memory for what the program writes; how many submissions the program may be ahead of the card
constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;

struct Page {   // of memory the program writes and the card reads
    ComPtr<ID3D12Resource> memory;
    uint8_t* at = nullptr;
    uint64_t size = 0, used = 0, until = 0;                 // until: the submission after which nothing reads it
    int kept = 0;                                           // buffers whose contents lie here
};
struct Piece { Page* page = nullptr; uint8_t* at = nullptr; uint64_t offset = 0; D3D12_GPU_VIRTUAL_ADDRESS address = 0; };

struct Buffer {
    ComPtr<ID3D12Resource> buffer;                          // none: written by the program, in `piece`
    RHIBufferDesc desc;
    Piece piece;
    uint64_t size = 0;                                      // of what is in the piece
    std::vector<RHIViewHandle> views;                       // that go with the piece
};
struct Tex { ComPtr<ID3D12Resource> texture; RHITextureDesc desc; };
struct View { RHITextureUsage usage = RHITextureUsage::None; UINT at = 0; RHIBufferHandle buffer; };
struct Shader { const void* code = nullptr; size_t size = 0; };
struct Pipeline { ComPtr<ID3D12PipelineState> state; D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; bool compute = false; };

D3D12_BLEND ToBlend(RHIBlendFactor f) {
    switch (f) {
        case RHIBlendFactor::Zero: return D3D12_BLEND_ZERO;
        case RHIBlendFactor::SrcAlpha: return D3D12_BLEND_SRC_ALPHA;
        case RHIBlendFactor::InvSrcAlpha: return D3D12_BLEND_INV_SRC_ALPHA;
        case RHIBlendFactor::Constant: return D3D12_BLEND_BLEND_FACTOR;
        case RHIBlendFactor::InvConstant: return D3D12_BLEND_INV_BLEND_FACTOR;
        default: return D3D12_BLEND_ONE;
    }
}
D3D12_COMPARISON_FUNC ToCompare(RHICompareFunc f) {
    constexpr D3D12_COMPARISON_FUNC all[] = {D3D12_COMPARISON_FUNC_NEVER, D3D12_COMPARISON_FUNC_LESS, D3D12_COMPARISON_FUNC_EQUAL, D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_COMPARISON_FUNC_ALWAYS};
    return all[static_cast<int>(f)];
}
D3D12_RESOURCE_STATES ToState(RHIResourceState s) {
    D3D12_RESOURCE_STATES out = D3D12_RESOURCE_STATE_COMMON;   // and Present
    if (HasFlag(s, RHIResourceState::VertexBuffer)) out |= D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    if (HasFlag(s, RHIResourceState::IndexBuffer)) out |= D3D12_RESOURCE_STATE_INDEX_BUFFER;
    if (HasFlag(s, RHIResourceState::ShaderResource)) out |= kRead;
    if (HasFlag(s, RHIResourceState::UnorderedAccess)) out |= D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (HasFlag(s, RHIResourceState::RenderTarget)) out |= D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (HasFlag(s, RHIResourceState::DepthStencilWrite)) out |= D3D12_RESOURCE_STATE_DEPTH_WRITE;
    if (HasFlag(s, RHIResourceState::DepthStencilRead)) out |= D3D12_RESOURCE_STATE_DEPTH_READ;
    if (HasFlag(s, RHIResourceState::CopySrc)) out |= D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (HasFlag(s, RHIResourceState::CopyDst)) out |= D3D12_RESOURCE_STATE_COPY_DEST;
    if (HasFlag(s, RHIResourceState::ResolveSrc)) out |= D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    if (HasFlag(s, RHIResourceState::ResolveDst)) out |= D3D12_RESOURCE_STATE_RESOLVE_DEST;
    if (HasFlag(s, RHIResourceState::IndirectArgument)) out |= D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    return out;
}
constexpr D3D12_HEAP_PROPERTIES HeapOf(D3D12_HEAP_TYPE type) { return {type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0}; }
constexpr D3D12_RESOURCE_DESC BytesOf(uint64_t size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
}
constexpr uint64_t Up(uint64_t x, uint64_t to) { return (x + to - 1) / to * to; }

struct Heap {   // of places for views
    ComPtr<ID3D12DescriptorHeap> heap;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    UINT step = 0, next = 0, all = 0;
    std::vector<UINT> free;
    std::mutex lock;
    void Make(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count, bool seen, const Checked& c) {
        const D3D12_DESCRIPTOR_HEAP_DESC m{type, count, seen ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        c.Check(device->CreateDescriptorHeap(&m, IID_PPV_ARGS(&heap)), "no room for views");
        cpu = heap->GetCPUDescriptorHandleForHeapStart();
        step = device->GetDescriptorHandleIncrementSize(type);
        all = count;
    }
    UINT Take() {
        const std::lock_guard hold(lock);
        if (!free.empty()) { const UINT at = free.back(); free.pop_back(); return at; }
        if (next == all) throw std::runtime_error("Direct3D: too many views");
        return next++;
    }
    void Give(UINT at) { const std::lock_guard hold(lock); free.push_back(at); }
    D3D12_CPU_DESCRIPTOR_HANDLE operator[](UINT at) const { return {cpu.ptr + SIZE_T(at) * step}; }
};

class Device;

class CommandList final : public IRHICommandList {
public:
    explicit CommandList(Device& device) : d(device) {}
    void Begin() override;
    void End() override;
    void Execute() override;
    uint64_t GetSubmitCount() const override;
    uint64_t GetCompletedCount() const override;
    void SetPipeline(RHIPipelineHandle pipeline) override;
    void SetVertexBuffer(uint32_t slot, RHIBufferHandle buffer, uint32_t stride, uint64_t offset) override;
    void SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset) override;
    void SetViewport(const RHIViewport& v) override;
    void SetScissor(const RHIScissorRect& r) override;
    void SetBlendFactor(float factor) override;
    void SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) override;
    void SetShaderResources(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) override { Bind(stage, slot, views); }
    void SetUnorderedAccess(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) override {
        if (stage != RHIShaderStages::Compute) list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        Bind(stage, kResourceSlots + slot, views);
    }
    void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset) override { Tell(false); list->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, vertexOffset, 0); }
    void Draw(uint32_t vertexCount, uint32_t instanceCount) override { Tell(false); list->DrawInstanced(vertexCount, instanceCount, 0, 0); }
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override { Tell(true); list->Dispatch(x, y, z); }
    void ResourceBarrier(std::span<const RHIBarrierDesc> barriers) override;
    void BeginRenderPass(const RHIRenderPassDesc& desc) override;
    void EndRenderPass() override {}
    void ClearRenderTarget(RHIViewHandle view, const float color[4]) override;
    void ClearDepthStencil(RHIViewHandle view, float depth) override;
    void ResolveTexture(RHITextureHandle src, RHITextureHandle dst) override;
    void UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) override;
    void UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) override;

    ComPtr<ID3D12GraphicsCommandList> list;

private:
    static constexpr UINT kNumbers = (kResourceSlots + kWriteSlots + 1) / 2;
    struct Places { uint16_t at[kNumbers * 2]{}; UINT from = 0, to = kNumbers; };   // from, to: the numbers that are not told yet
    void Bind(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views);
    void Tell(bool compute);

    Device& d;
    struct Allocator { ComPtr<ID3D12CommandAllocator> memory; uint64_t until = 0; };
    std::vector<Allocator> allocators_;
    size_t now_ = 0;
    Places places_[2];
    const ID3D12PipelineState* pipeline_ = nullptr;
    D3D12_PRIMITIVE_TOPOLOGY topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    std::vector<D3D12_RESOURCE_BARRIER> barriers_;
};

class SwapChain final : public IRHISwapChain {
public:
    SwapChain(Device& device, const RHISwapChainDesc& desc);
    ~SwapChain() override;
    RHITextureHandle GetCurrentBackBuffer() override;
    long Present(uint32_t syncInterval) override;
    void Resize(uint32_t width, uint32_t height) override;

private:
    void Give();
    void WaitForPresents();
    Device& d;
    RHISwapChainDesc desc_;
    ComPtr<IDXGISwapChain3> chain_;
    HANDLE shown_ = nullptr;                                // set when the picture before is on the screen
    ComPtr<ID3D12Fence> presented_;
    uint64_t presents_ = 0;
    std::vector<RHITextureHandle> back_;
};

class Device final : public IRHIDevice, public Checked {
public:
    explicit Device(const RHIDeviceDesc& desc);
    ~Device() override;

    RHIBufferHandle CreateBuffer(const RHIBufferDesc& b, const void* data) override;
    RHITextureHandle CreateTexture(const RHITextureDesc& t, std::span<const RHISubresourceData> data) override;
    RHIViewHandle CreateView(const RHIViewDesc& v) override;
    void DestroyBuffer(RHIBufferHandle h) override;
    void DestroyTexture(RHITextureHandle h) override { Later(textures.Take(h).texture); }
    void DestroyView(RHIViewHandle h) override;
    void WaitForCopies() override { Wait(copied.Get(), copies); }
    void* MapBuffer(RHIBufferHandle h, uint64_t size) override;
    void UnmapBuffer(RHIBufferHandle) override {}
    RHIShaderHandle CreateShader(const RHIShaderDesc& s) override { return shaders.Add({s.bytecode, s.bytecodeSize}); }
    RHIPipelineHandle CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& p) override;
    RHIPipelineHandle CreateComputePipeline(const RHIComputePipelineDesc& p) override;
    IRHICommandList& GetCommandList() override { return *list; }
    std::unique_ptr<IRHISwapChain> CreateSwapChain(const RHISwapChainDesc& s) override { return std::make_unique<SwapChain>(*this, s); }
    std::vector<uint8_t> ReadTexture(RHITextureHandle h, uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
    void WaitIdle() override { Wait(done.Get(), submits - 1); WaitForCopies(); Collect(); }
    void Trim() override {
        const std::lock_guard hold(pages_lock);
        std::erase_if(pages, [&](const auto& p) { return p.get() != page && p.get() != kept_page && !p->kept && p->until < submits; });
    }
    std::string GetAdapterName() const override {
        DXGI_ADAPTER_DESC a{};
        adapter->GetDesc(&a);
        char name[256]{};
        WideCharToMultiByte(CP_UTF8, 0, a.Description, -1, name, sizeof name - 1, nullptr, nullptr);
        return name;
    }
    const char* GetFeatureLevel() const override { return "Direct3D 12, Shader Model 6.6"; }
    RHIBackend GetBackend() const override { return RHIBackend::DX12; }
    RHIMemoryBudget GetMemoryBudget() const override {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        return {info.Budget, info.CurrentUsage};
    }
    long GetRemovedReason() const override { return device->GetDeviceRemovedReason(); }
    uint32_t GetErrorCount() const override { return errors; }

    void GpuProfilerBeginFrame() override { marks.clear(); GpuProfilerEndTimestamp(""); }
    void GpuProfilerEndTimestamp(const char* name) override {
        if (marks.size() == kStamps) return;
        list->list->EndQuery(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(marks.size()));
        marks.emplace_back(name);
    }
    void GpuProfilerEndFrame() override {
        if (marks.size() == kStamps) marks.pop_back();
        GpuProfilerEndTimestamp("");
        list->list->ResolveQueryData(stamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, static_cast<UINT>(marks.size()), stamps_read.Get(), 0);
        stamps_of = submits;
    }
    bool GpuProfilerReadCompletedFrame(std::vector<GpuTimingResult>& parts, double& milliseconds) override {
        if (marks.size() < 2 || done->GetCompletedValue() < stamps_of) return false;
        UINT64 rate = 0;
        queue->GetTimestampFrequency(&rate);
        const auto ms = [&](size_t from, size_t to) { return static_cast<double>(stamps_at[to] - stamps_at[from]) * 1000 / static_cast<double>(rate); };
        parts.clear();
        for (size_t i = 1; i + 1 < marks.size(); ++i) parts.push_back({marks[i], ms(i - 1, i)});
        milliseconds = ms(0, marks.size() - 1);
        return true;
    }

    // ---- inside
    Piece Room(uint64_t size, uint64_t align, bool keep);
    void Leave(Piece& piece) { if (piece.page) { const std::lock_guard hold(pages_lock); --piece.page->kept; piece.page->until = submits; piece = {}; } }
    void Later(ComPtr<IUnknown> thing) { if (thing) { const std::lock_guard hold(gone_lock); gone.push_back({submits, std::move(thing), 0}); } }
    void Later(UINT view) { const std::lock_guard hold(gone_lock); gone.push_back({submits, nullptr, view + 1}); }
    void Collect();
    void Wait(ID3D12Fence* fence, uint64_t value) const {
        if (fence->GetCompletedValue() < value) Check(fence->SetEventOnCompletion(value, nullptr), "the card does not come to its end");   // no event: it returns when it is there
    }
    void Place(View& view, const Buffer& b, UINT at);
    void Copy(ID3D12Resource* staging, const std::function<void(ID3D12GraphicsCommandList*)>& what);
    ComPtr<ID3D12Resource> Staging(uint64_t size, uint8_t*& at) const;
    void Say();

    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter3> adapter;
    ComPtr<ID3D12Device2> device;
    ComPtr<ID3D12InfoQueue> said;
    ComPtr<ID3D12CommandQueue> queue, copy_queue;
    ComPtr<ID3D12Fence> done, copied;
    std::atomic<uint64_t> submits{1}, copies{0};            // the number of the one that is recorded; of the last copy
    uint64_t waited = 0;                                    // for this copy
    ComPtr<ID3D12RootSignature> root;
    Heap views_heap, targets_heap, depths_heap;
    Pool<Buffer, RHIBufferHandle> buffers;
    Pool<Tex, RHITextureHandle> textures;
    Pool<View, RHIViewHandle> views;
    Pool<Shader, RHIShaderHandle> shaders;
    Pool<Pipeline, RHIPipelineHandle> pipelines;
    std::optional<CommandList> list;
    std::mutex pages_lock, gone_lock, copy_lock;
    std::vector<std::unique_ptr<Page>> pages;
    Page *page = nullptr, *kept_page = nullptr;
    struct Gone { uint64_t of; ComPtr<IUnknown> thing; UINT view; };
    std::deque<Gone> gone;
    struct Copier { ComPtr<ID3D12CommandAllocator> memory; ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Resource> staging; uint64_t until = 0; };
    std::vector<Copier> copiers;
    ComPtr<ID3D12QueryHeap> stamps;
    ComPtr<ID3D12Resource> stamps_read;
    const UINT64* stamps_at = nullptr;
    uint64_t stamps_of = 0;
    std::vector<std::string> marks;
    uint32_t errors = 0;
};

Device::Device(const RHIDeviceDesc& desc) {
    onError = desc.onError;
    if (desc.debug) {
        ComPtr<ID3D12Debug1> layer;
        Check(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)), "the debug layer of Direct3D 12 is not installed");
        layer->EnableDebugLayer();
        if (desc.validate) layer->SetEnableGPUBasedValidation(TRUE);
    }
    Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "no DXGI");
    const auto fits = [&](IDXGIAdapter1* a) {
        if (FAILED(D3D12CreateDevice(a, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(device.ReleaseAndGetAddressOf())))) return false;
        D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_6};
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof model)) && model.HighestShaderModel >= D3D_SHADER_MODEL_6_6 &&
               SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options)) && options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    };
    ComPtr<IDXGIAdapter1> own;
    if (FAILED(factory->EnumAdapters1(0, &own)) || !fits(own.Get())) {   // no usable card: the software renderer draws the same picture
        own.Reset();
        if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&own))) || !fits(own.Get())) Check(E_NOINTERFACE, "no card with Direct3D 12 and Shader Model 6.6");
    }
    Check(own.As(&adapter), "no DXGI");
    if (desc.debug && SUCCEEDED(device.As(&said))) {
        D3D12_MESSAGE_ID quiet[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE, D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_RENDERTARGETVIEW_NOT_SET};   // slower, not wrong
        D3D12_INFO_QUEUE_FILTER filter{};
        filter.DenyList.NumIDs = static_cast<UINT>(std::size(quiet));
        filter.DenyList.pIDList = quiet;
        said->PushStorageFilter(&filter);
    }
    D3D12_COMMAND_QUEUE_DESC q{D3D12_COMMAND_LIST_TYPE_DIRECT};
    Check(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "no Direct3D 12 device");
    q.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    Check(device->CreateCommandQueue(&q, IID_PPV_ARGS(&copy_queue)), "no Direct3D 12 device");
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done)), "no Direct3D 12 device");
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copied)), "no Direct3D 12 device");
    views_heap.Make(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViews, true, *this);
    targets_heap.Make(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTargets, false, *this);
    depths_heap.Make(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDepths, false, *this);
    D3D12_SHADER_RESOURCE_VIEW_DESC none{DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    none.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &none, views_heap[views_heap.Take()]);   // place 0: what is not there reads as nothing

    D3D12_ROOT_PARAMETER1 params[1 + kConstantSlots]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 20};
    for (UINT i = 0; i < kConstantSlots; ++i) {
        params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1 + i].Descriptor = {1 + i, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC};
    }
    D3D12_STATIC_SAMPLER_DESC samplers[std::size(kSamplers)]{};
    for (UINT i = 0; i < std::size(kSamplers); ++i) {
        const auto& s = kSamplers[i];
        constexpr D3D12_TEXTURE_ADDRESS_MODE modes[] = {D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_BORDER};
        const auto filter = s.compare ? D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT : s.filter == RHIFilterMode::Point ? D3D12_FILTER_MIN_MAG_MIP_POINT : s.filter == RHIFilterMode::Linear ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_ANISOTROPIC;
        samplers[i] = {filter, modes[int(s.addressU)], modes[int(s.addressV)], modes[int(s.addressW)], 0, s.filter == RHIFilterMode::Anisotropic ? kMaxAnisotropy : 1,
                       s.compare ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_NEVER, D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE, 0, D3D12_FLOAT32_MAX, i, 0, D3D12_SHADER_VISIBILITY_ALL};
    }
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC signature{D3D_ROOT_SIGNATURE_VERSION_1_1};
    signature.Desc_1_1 = {static_cast<UINT>(std::size(params)), params, static_cast<UINT>(std::size(samplers)), samplers,
                          D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED};
    ComPtr<ID3DBlob> bytes, why;
    Check(D3D12SerializeVersionedRootSignature(&signature, &bytes, &why), "root signature");
    Check(device->CreateRootSignature(0, bytes->GetBufferPointer(), bytes->GetBufferSize(), IID_PPV_ARGS(&root)), "root signature");

    const D3D12_QUERY_HEAP_DESC times{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kStamps, 0};
    Check(device->CreateQueryHeap(&times, IID_PPV_ARGS(&stamps)), "clock");
    const auto back = HeapOf(D3D12_HEAP_TYPE_READBACK);
    const auto room = BytesOf(kStamps * 8);
    Check(device->CreateCommittedResource(&back, D3D12_HEAP_FLAG_NONE, &room, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&stamps_read)), "clock");
    Check(stamps_read->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT64**>(&stamps_at))), "clock");
    list.emplace(*this);
    list->Begin();
}

Device::~Device() {
    if (SUCCEEDED(device->GetDeviceRemovedReason())) {
        if (done->GetCompletedValue() < submits - 1) done->SetEventOnCompletion(submits - 1, nullptr);
        if (copied->GetCompletedValue() < copies) copied->SetEventOnCompletion(copies, nullptr);
    }
    Say();
}

void Device::Say() {   // what the debug layer has found
    if (!said) return;
    for (UINT64 i = 0; i < said->GetNumStoredMessages(); ++i) {
        SIZE_T size = 0;
        said->GetMessage(i, nullptr, &size);
        std::vector<uint8_t> bytes(size);
        auto* m = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        if (FAILED(said->GetMessage(i, m, &size)) || m->Severity > D3D12_MESSAGE_SEVERITY_WARNING) continue;
        if (++errors <= 200) std::fprintf(stderr, "Direct3D 12 %s %d: %s\n", m->Severity == D3D12_MESSAGE_SEVERITY_WARNING ? "warning" : "error", m->ID, m->pDescription);
    }
    said->ClearStoredMessages();
    std::fflush(stderr);
}

Piece Device::Room(uint64_t size, uint64_t align, bool keep) {
    const std::lock_guard hold(pages_lock);
    Page*& now = keep ? kept_page : page;
    if (!now || Up(now->used, align) + size > now->size) {
        const auto finished = done->GetCompletedValue();
        now = nullptr;
        for (const auto& p : pages)
            if (p.get() != page && p.get() != kept_page && !p->kept && p->until <= finished && p->size >= size && p->size <= std::max(kPage, size * 4)) { now = p.get(); now->used = 0; break; }
        if (!now) {
            auto p = std::make_unique<Page>();
            p->size = std::max(kPage, Up(size, 65536));
            const auto heap = HeapOf(D3D12_HEAP_TYPE_UPLOAD);
            const auto bytes = BytesOf(p->size);
            Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &bytes, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&p->memory)), "no memory for a buffer");
            Check(p->memory->Map(0, nullptr, reinterpret_cast<void**>(&p->at)), "cannot write a buffer");
            now = pages.emplace_back(std::move(p)).get();
        }
    }
    const uint64_t at = Up(now->used, align);
    now->used = at + size;
    now->until = submits;
    now->kept += keep;
    return {now, now->at + at, at, now->memory->GetGPUVirtualAddress() + at};
}

void Device::Collect() {
    const auto finished = done->GetCompletedValue();
    std::vector<Gone> out;
    {
        const std::lock_guard hold(gone_lock);
        while (!gone.empty() && gone.front().of <= finished) { out.push_back(std::move(gone.front())); gone.pop_front(); }
    }
    for (const auto& g : out) if (g.view) views_heap.Give(g.view - 1);
    const std::lock_guard hold(copy_lock);
    const auto brought = copied->GetCompletedValue();
    for (auto& c : copiers) if (c.staging && c.until <= brought) c.staging.Reset();
}

ComPtr<ID3D12Resource> Device::Staging(uint64_t size, uint8_t*& at) const {
    const auto heap = HeapOf(D3D12_HEAP_TYPE_UPLOAD);
    const auto bytes = BytesOf(size);
    ComPtr<ID3D12Resource> out;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &bytes, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&out)), "no memory on the way to the card");
    Check(out->Map(0, nullptr, reinterpret_cast<void**>(&at)), "no memory on the way to the card");
    return out;
}

void Device::Copy(ID3D12Resource* staging, const std::function<void(ID3D12GraphicsCommandList*)>& what) {
    const std::lock_guard hold(copy_lock);
    const auto finished = copied->GetCompletedValue();
    auto c = std::find_if(copiers.begin(), copiers.end(), [&](const auto& one) { return one.until <= finished; });
    if (c == copiers.end()) {
        Copier made;
        Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&made.memory)), "no memory on the way to the card");
        Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, made.memory.Get(), nullptr, IID_PPV_ARGS(&made.list)), "no memory on the way to the card");
        copiers.push_back(std::move(made));
        c = copiers.end() - 1;
    } else {
        Check(c->memory->Reset(), "the way to the card");
        Check(c->list->Reset(c->memory.Get(), nullptr), "the way to the card");
    }
    c->staging = staging;
    what(c->list.Get());
    Check(c->list->Close(), "the way to the card");
    ID3D12CommandList* one = c->list.Get();
    copy_queue->ExecuteCommandLists(1, &one);
    c->until = copies + 1;
    Check(copy_queue->Signal(copied.Get(), c->until), "the way to the card");
    copies = c->until;
}

RHIBufferHandle Device::CreateBuffer(const RHIBufferDesc& b, const void* data) {
    Buffer out;
    out.desc = b;
    if (b.memory == RHIMemoryType::Default) {
        const auto heap = HeapOf(D3D12_HEAP_TYPE_DEFAULT);
        const auto bytes = BytesOf(std::max<uint64_t>(b.sizeBytes, 4), HasFlag(b.usage, RHIBufferUsage::UnorderedAccess) ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
        Check(device->CreateCommittedResource(&heap, data ? D3D12_HEAP_FLAG_CREATE_NOT_ZEROED : D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&out.buffer)), NoMemory(b.debugName));
        if (data && b.sizeBytes) {
            uint8_t* at = nullptr;
            const auto staging = Staging(b.sizeBytes, at);
            std::memcpy(at, data, b.sizeBytes);
            Copy(staging.Get(), [&](auto* l) { l->CopyBufferRegion(out.buffer.Get(), 0, staging.Get(), 0, b.sizeBytes); });
        }
    }
    return buffers.Add(std::move(out));
}

void Device::DestroyBuffer(RHIBufferHandle h) {
    auto b = buffers.Take(h);
    Leave(b.piece);
    Later(b.buffer);
}

RHITextureHandle Device::CreateTexture(const RHITextureDesc& t, std::span<const RHISubresourceData> data) {
    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
    const bool target = HasFlag(t.usage, RHITextureUsage::RenderTarget), depth = HasFlag(t.usage, RHITextureUsage::DepthStencil);
    if (target) flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (depth) flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (depth && !HasFlag(t.usage, RHITextureUsage::ShaderResource)) flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    if (HasFlag(t.usage, RHITextureUsage::UnorderedAccess)) flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_RESOURCE_DESC m{t.is3D ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, t.width, t.height, t.depthOrArraySize, t.mipLevels, ResourceFormat(t), {t.sampleCount, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
    D3D12_CLEAR_VALUE clear{ToDxgi(t.format)};
    if (depth) clear.DepthStencil = {1, 0};
    else std::copy(std::begin(t.clearColor), std::end(t.clearColor), clear.Color);
    const auto heap = HeapOf(D3D12_HEAP_TYPE_DEFAULT);
    Tex out;
    out.desc = t;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &m, D3D12_RESOURCE_STATE_COMMON, depth || (target && data.empty()) ? &clear : nullptr, IID_PPV_ARGS(&out.texture)), NoMemory(t.debugName));
    if (!data.empty()) {
        struct Part { D3D12_PLACED_SUBRESOURCE_FOOTPRINT at; UINT rows, index; UINT64 row; };
        std::vector<Part> parts;
        UINT64 size = 0;
        for (const auto& s : data) {
            Part p{};
            UINT64 bytes = 0;
            p.index = s.mipLevel + s.arraySlice * t.mipLevels;
            device->GetCopyableFootprints(&m, p.index, 1, size, &p.at, &p.rows, &p.row, &bytes);
            size = Up(size + bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            parts.push_back(p);
        }
        uint8_t* at = nullptr;
        const auto staging = Staging(size, at);
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& p = parts[i];
            for (UINT z = 0; z < p.at.Footprint.Depth; ++z)
                for (UINT y = 0; y < p.rows; ++y)
                    std::memcpy(at + p.at.Offset + (UINT64(z) * p.rows + y) * p.at.Footprint.RowPitch, static_cast<const uint8_t*>(data[i].data) + size_t(z) * data[i].slicePitch + size_t(y) * data[i].rowPitch, p.row);
        }
        Copy(staging.Get(), [&](auto* l) {
            for (const auto& p : parts) {
                D3D12_TEXTURE_COPY_LOCATION from{staging.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}, to{out.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                from.PlacedFootprint = p.at;
                to.SubresourceIndex = p.index;
                l->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            }
        });
    }
    return textures.Add(std::move(out));
}

void Device::Place(View& view, const Buffer& b, UINT at) {
    view.at = at;
    auto* resource = b.buffer ? b.buffer.Get() : b.piece.page->memory.Get();
    const uint64_t size = b.buffer ? b.desc.sizeBytes : b.size;
    if (view.usage == RHITextureUsage::UnorderedAccess) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC m{DXGI_FORMAT_UNKNOWN, D3D12_UAV_DIMENSION_BUFFER};
        m.Buffer = {0, static_cast<UINT>(size / b.desc.stride), b.desc.stride, 0, D3D12_BUFFER_UAV_FLAG_NONE};
        device->CreateUnorderedAccessView(resource, nullptr, &m, views_heap[at]);
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC m{DXGI_FORMAT_UNKNOWN, D3D12_SRV_DIMENSION_BUFFER, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
    m.Buffer = {(b.buffer ? 0 : b.piece.offset) / b.desc.stride, static_cast<UINT>(size / b.desc.stride), b.desc.stride, D3D12_BUFFER_SRV_FLAG_NONE};
    device->CreateShaderResourceView(resource, &m, views_heap[at]);
}

RHIViewHandle Device::CreateView(const RHIViewDesc& v) {
    View out;
    out.usage = v.usage;
    if (v.buffer.IsValid()) {
        auto& b = buffers[v.buffer];
        if (!b.buffer) {   // it gets its place with what is written
            out.buffer = v.buffer;
            const auto h = views.Add(std::move(out));
            b.views.push_back(h);
            return h;
        }
        Place(out, b, views_heap.Take());
        return views.Add(std::move(out));
    }
    const Tex& t = textures[v.texture];
    const auto r = RangeOf(t.desc, v);
    const auto format = ViewFormat(t.desc, v);
    const bool ms = t.desc.sampleCount > 1, one = v.arraySize == 1 && t.desc.depthOrArraySize > 1;
    switch (v.usage) {
    case RHITextureUsage::ShaderResource: {
        D3D12_SHADER_RESOURCE_VIEW_DESC m{format, D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING};
        if (t.desc.is3D) { m.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D; m.Texture3D = {r.mip, r.mips, 0}; }
        else if (ms) m.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        else if (v.isArray) { m.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY; m.Texture2DArray = {r.mip, r.mips, r.slice, r.slices, 0, 0}; }
        else m.Texture2D = {r.mip, r.mips, 0, 0};
        device->CreateShaderResourceView(t.texture.Get(), &m, views_heap[out.at = views_heap.Take()]);
        break;
    }
    case RHITextureUsage::RenderTarget: {
        D3D12_RENDER_TARGET_VIEW_DESC m{format, D3D12_RTV_DIMENSION_TEXTURE2D};
        if (ms) m.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
        else if (one) { m.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY; m.Texture2DArray = {r.mip, r.slice, r.slices, 0}; }
        else m.Texture2D = {r.mip, 0};
        device->CreateRenderTargetView(t.texture.Get(), &m, targets_heap[out.at = targets_heap.Take()]);
        break;
    }
    case RHITextureUsage::DepthStencil: {
        D3D12_DEPTH_STENCIL_VIEW_DESC m{format, D3D12_DSV_DIMENSION_TEXTURE2D, v.readOnly ? D3D12_DSV_FLAG_READ_ONLY_DEPTH : D3D12_DSV_FLAG_NONE};
        if (ms) m.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
        else if (one) { m.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY; m.Texture2DArray = {r.mip, r.slice, r.slices}; }
        else m.Texture2D = {r.mip};
        device->CreateDepthStencilView(t.texture.Get(), &m, depths_heap[out.at = depths_heap.Take()]);
        break;
    }
    default: {
        D3D12_UNORDERED_ACCESS_VIEW_DESC m{format, D3D12_UAV_DIMENSION_TEXTURE2D};
        if (t.desc.is3D) { m.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D; m.Texture3D = {r.mip, 0, ~0u}; }
        else m.Texture2D = {r.mip, 0};
        device->CreateUnorderedAccessView(t.texture.Get(), nullptr, &m, views_heap[out.at = views_heap.Take()]);
    }
    }
    return views.Add(std::move(out));
}

void Device::DestroyView(RHIViewHandle h) {
    const auto v = views.Take(h);
    if (v.usage == RHITextureUsage::RenderTarget) targets_heap.Give(v.at);   // the list has a copy of what it was told
    else if (v.usage == RHITextureUsage::DepthStencil) depths_heap.Give(v.at);
    else if (v.at) Later(v.at);
}

void* Device::MapBuffer(RHIBufferHandle h, uint64_t size) {
    auto& b = buffers[h];
    Leave(b.piece);
    const uint64_t stride = std::max(b.desc.stride, 1u);
    b.piece = Room(Up(std::max<uint64_t>(size, 1), stride) + stride, 256, true);
    if (const uint64_t off = b.piece.offset % stride) {   // a view counts from the beginning of the memory in things of this size
        b.piece.at += stride - off;
        b.piece.offset += stride - off;
        b.piece.address += stride - off;
    }
    b.size = Up(size, stride);
    for (const auto v : b.views) {
        auto& view = views[v];
        if (view.at) Later(view.at);
        Place(view, b, views_heap.Take());
    }
    return b.piece.at;
}

RHIPipelineHandle Device::CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& p) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC m{};
    m.pRootSignature = root.Get();
    const auto code = [&](RHIShaderHandle h) { return h.IsValid() ? D3D12_SHADER_BYTECODE{shaders[h].code, shaders[h].size} : D3D12_SHADER_BYTECODE{}; };
    m.VS = code(p.vertexShader); m.HS = code(p.hullShader); m.DS = code(p.domainShader); m.PS = code(p.pixelShader);
    const auto& b = p.renderTargetBlend;
    const auto op = [](RHIBlendOp o) { return o == RHIBlendOp::Max ? D3D12_BLEND_OP_MAX : D3D12_BLEND_OP_ADD; };
    m.BlendState.RenderTarget[0] = {b.blendEnable, FALSE, ToBlend(b.srcColor), ToBlend(b.dstColor), op(b.colorOp), ToBlend(b.srcAlpha), ToBlend(b.dstAlpha), op(b.alphaOp), D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    m.SampleMask = ~0u;
    const auto& r = p.rasterizer;
    m.RasterizerState = {r.fillMode == RHIFillMode::Solid ? D3D12_FILL_MODE_SOLID : D3D12_FILL_MODE_WIREFRAME, r.cullMode == RHICullMode::None ? D3D12_CULL_MODE_NONE : r.cullMode == RHICullMode::Front ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK,
                         r.frontCounterClockwise, static_cast<INT>(r.depthBias), 0, r.slopeScaledDepthBias, r.depthClip, TRUE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
    const bool depth = p.depthStencilFormat != RHIFormat::Unknown;
    m.DepthStencilState.DepthEnable = p.depthStencil.depthEnable && depth;
    m.DepthStencilState.DepthWriteMask = p.depthStencil.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    m.DepthStencilState.DepthFunc = ToCompare(p.depthStencil.depthFunc);
    m.DSVFormat = ToDxgi(p.depthStencilFormat);
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    for (const auto& e : p.inputElements) elements.push_back({e.semantic, e.semanticIndex, ToDxgi(e.format), 0, e.byteOffset, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0});
    m.InputLayout = {elements.data(), static_cast<UINT>(elements.size())};
    constexpr D3D12_PRIMITIVE_TOPOLOGY_TYPE types[] = {D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE, D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH};
    constexpr D3D12_PRIMITIVE_TOPOLOGY all[] = {D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, D3D_PRIMITIVE_TOPOLOGY_LINELIST, D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST};
    m.PrimitiveTopologyType = types[static_cast<int>(p.topology)];
    if (p.renderTargetFormat != RHIFormat::Unknown) { m.NumRenderTargets = 1; m.RTVFormats[0] = ToDxgi(p.renderTargetFormat); }
    m.SampleDesc = {p.sampleCount, 0};
    Pipeline out;
    out.topology = all[static_cast<int>(p.topology)];
    const auto hr = device->CreateGraphicsPipelineState(&m, IID_PPV_ARGS(&out.state));
    if (FAILED(hr)) Say();
    Check(hr, "a way to draw");
    return pipelines.Add(std::move(out));
}

RHIPipelineHandle Device::CreateComputePipeline(const RHIComputePipelineDesc& p) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC m{};
    m.pRootSignature = root.Get();
    m.CS = {shaders[p.computeShader].code, shaders[p.computeShader].size};
    Pipeline out;
    out.compute = true;
    Check(device->CreateComputePipelineState(&m, IID_PPV_ARGS(&out.state)), "a way to compute");
    return pipelines.Add(std::move(out));
}

std::vector<uint8_t> Device::ReadTexture(RHITextureHandle h, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    const Tex& t = textures[h];
    const UINT row = width * BytesPerTexel(t.desc.format), pitch = static_cast<UINT>(Up(row, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
    const auto heap = HeapOf(D3D12_HEAP_TYPE_READBACK);
    const auto bytes = BytesOf(uint64_t(pitch) * height);
    ComPtr<ID3D12Resource> copy;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&copy)), "read back");
    D3D12_TEXTURE_COPY_LOCATION from{t.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX}, to{copy.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    to.PlacedFootprint.Footprint = {ToDxgi(t.desc.format), width, height, 1, pitch};
    const D3D12_BOX there{x, y, 0, x + width, y + height, 1};
    list->list->CopyTextureRegion(&to, 0, 0, 0, &from, &there);
    list->End();
    list->Execute();
    list->Begin();
    Wait(done.Get(), submits - 1);
    Check(device->GetDeviceRemovedReason(), "read back");
    uint8_t* at = nullptr;
    Check(copy->Map(0, nullptr, reinterpret_cast<void**>(&at)), "read back");
    std::vector<uint8_t> out(size_t(row) * height);
    for (uint32_t i = 0; i < height; ++i) std::memcpy(out.data() + size_t(i) * row, at + size_t(i) * pitch, row);
    copy->Unmap(0, nullptr);
    return out;
}

// ---- the list

void CommandList::Begin() {
    const auto finished = d.done->GetCompletedValue();
    now_ = 0;
    while (now_ < allocators_.size() && allocators_[now_].until > finished) ++now_;
    if (now_ == allocators_.size()) {
        Allocator a;
        d.Check(d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a.memory)), "no memory for the list");
        allocators_.push_back(std::move(a));
    } else d.Check(allocators_[now_].memory->Reset(), "the list");
    auto* memory = allocators_[now_].memory.Get();
    if (!list) d.Check(d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, memory, nullptr, IID_PPV_ARGS(&list)), "no memory for the list");
    else d.Check(list->Reset(memory, nullptr), "the list");
    ID3D12DescriptorHeap* heap = d.views_heap.heap.Get();
    list->SetDescriptorHeaps(1, &heap);
    list->SetGraphicsRootSignature(d.root.Get());
    list->SetComputeRootSignature(d.root.Get());
    for (auto& p : places_) p = {};
    pipeline_ = nullptr;
    topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
}
void CommandList::End() { d.Check(list->Close(), "the list was wrong"); }
void CommandList::Execute() {
    if (const uint64_t copies = d.copies; copies > d.waited) {
        d.Check(d.queue->Wait(d.copied.Get(), copies), "the card");
        d.waited = copies;
    }
    ID3D12CommandList* one = list.Get();
    d.queue->ExecuteCommandLists(1, &one);
    const uint64_t n = d.submits;
    d.Check(d.queue->Signal(d.done.Get(), n), "the card was taken away");
    allocators_[now_].until = n;
    d.submits = n + 1;
    if (n > kAhead) d.Wait(d.done.Get(), n - kAhead);
    d.Collect();
    if (d.said) d.Say();
    if (const auto why = d.device->GetDeviceRemovedReason(); FAILED(why)) d.Check(why, "the card was taken away");
}
uint64_t CommandList::GetSubmitCount() const { return d.submits; }
uint64_t CommandList::GetCompletedCount() const { return d.done->GetCompletedValue(); }

void CommandList::SetPipeline(RHIPipelineHandle h) {
    const auto& p = d.pipelines[h];
    if (p.state.Get() != pipeline_) list->SetPipelineState(p.state.Get());
    pipeline_ = p.state.Get();
    if (!p.compute && p.topology != topology_) list->IASetPrimitiveTopology(topology_ = p.topology);
}
void CommandList::SetVertexBuffer(uint32_t slot, RHIBufferHandle buffer, uint32_t stride, uint64_t offset) {
    const auto& b = d.buffers[buffer];
    const D3D12_VERTEX_BUFFER_VIEW v{(b.buffer ? b.buffer->GetGPUVirtualAddress() : b.piece.address) + offset, static_cast<UINT>((b.buffer ? b.desc.sizeBytes : b.size) - offset), stride};
    list->IASetVertexBuffers(slot, 1, &v);
}
void CommandList::SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset) {
    const auto& b = d.buffers[buffer];
    const D3D12_INDEX_BUFFER_VIEW v{(b.buffer ? b.buffer->GetGPUVirtualAddress() : b.piece.address) + offset, static_cast<UINT>((b.buffer ? b.desc.sizeBytes : b.size) - offset), DXGI_FORMAT_R32_UINT};
    list->IASetIndexBuffer(&v);
}
void CommandList::SetViewport(const RHIViewport& v) {
    const D3D12_VIEWPORT port{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
    list->RSSetViewports(1, &port);
}
void CommandList::SetScissor(const RHIScissorRect& r) {
    const D3D12_RECT rect{r.left, r.top, r.right, r.bottom};
    list->RSSetScissorRects(1, &rect);
}
void CommandList::SetBlendFactor(float factor) {
    const float all[4] = {factor, factor, factor, factor};
    list->OMSetBlendFactor(all);
}
void CommandList::SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) {
    const auto room = d.Room(Up(dataSize, 256), 256, false);
    std::memcpy(room.at, cpuData, dataSize);
    list->SetGraphicsRootConstantBufferView(1 + slot, room.address);
    list->SetComputeRootConstantBufferView(1 + slot, room.address);
}
void CommandList::Bind(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) {
    auto& p = places_[stage == RHIShaderStages::Compute];
    for (size_t i = 0; i < views.size(); ++i) p.at[slot + i] = static_cast<uint16_t>(views[i].IsValid() ? d.views[views[i]].at : 0);
    p.from = std::min(p.from, slot / 2);
    p.to = std::max<UINT>(p.to, static_cast<UINT>((slot + views.size() + 1) / 2));
}
void CommandList::Tell(bool compute) {
    auto& p = places_[compute];
    if (p.from >= p.to) return;
    uint32_t numbers[kNumbers];
    std::memcpy(numbers, p.at, sizeof numbers);   // the lower half is the even one
    if (compute) list->SetComputeRoot32BitConstants(0, p.to - p.from, numbers + p.from, p.from);
    else list->SetGraphicsRoot32BitConstants(0, p.to - p.from, numbers + p.from, p.from);
    p.from = kNumbers;
    p.to = 0;
}
void CommandList::ResourceBarrier(std::span<const RHIBarrierDesc> barriers) {
    barriers_.clear();
    for (const auto& b : barriers) {
        D3D12_RESOURCE_BARRIER m{};
        auto* resource = b.buffer.IsValid() ? d.buffers[b.buffer].buffer.Get() : d.textures[b.texture].texture.Get();
        if (!resource) continue;
        if (b.stateBefore == RHIResourceState::UnorderedAccess && b.stateAfter == RHIResourceState::UnorderedAccess) {
            m.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            m.UAV.pResource = resource;
        } else {
            const auto before = ToState(b.stateBefore), after = ToState(b.stateAfter);
            if (before == after) continue;
            m.Transition = {resource, b.subresource, before, after};
        }
        barriers_.push_back(m);
    }
    if (!barriers_.empty()) list->ResourceBarrier(static_cast<UINT>(barriers_.size()), barriers_.data());
}
void CommandList::BeginRenderPass(const RHIRenderPassDesc& p) {
    D3D12_CPU_DESCRIPTOR_HANDLE color{}, depth{};
    if (p.color.IsValid()) color = d.targets_heap[d.views[p.color].at];
    if (p.depth.IsValid()) depth = d.depths_heap[d.views[p.depth].at];
    list->OMSetRenderTargets(p.color.IsValid() ? 1 : 0, p.color.IsValid() ? &color : nullptr, FALSE, p.depth.IsValid() ? &depth : nullptr);
}
void CommandList::ClearRenderTarget(RHIViewHandle view, const float color[4]) { list->ClearRenderTargetView(d.targets_heap[d.views[view].at], color, 0, nullptr); }
void CommandList::ClearDepthStencil(RHIViewHandle view, float depth) { list->ClearDepthStencilView(d.depths_heap[d.views[view].at], D3D12_CLEAR_FLAG_DEPTH, depth, 0, 0, nullptr); }
void CommandList::ResolveTexture(RHITextureHandle src, RHITextureHandle dst) {
    const auto& to = d.textures[dst];
    list->ResolveSubresource(to.texture.Get(), 0, d.textures[src].texture.Get(), 0, ToDxgi(to.desc.format));
}
void CommandList::UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) {
    const auto room = d.Room(size, 16, false);
    std::memcpy(room.at, data, size);
    list->CopyBufferRegion(d.buffers[dst].buffer.Get(), dstOffset, room.page->memory.Get(), room.offset, size);
}
void CommandList::UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) {
    const auto& t = d.textures[dst];
    const UINT row = width * BytesPerTexel(t.desc.format), pitch = static_cast<UINT>(Up(row, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
    const auto room = d.Room(uint64_t(pitch) * height, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, false);
    for (uint32_t i = 0; i < height; ++i) std::memcpy(room.at + size_t(i) * pitch, static_cast<const uint8_t*>(data) + size_t(i) * rowPitch, row);
    D3D12_TEXTURE_COPY_LOCATION from{room.page->memory.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}, to{t.texture.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    from.PlacedFootprint = {room.offset, {ToDxgi(t.desc.format), width, height, 1, pitch}};
    list->CopyTextureRegion(&to, x, y, 0, &from, nullptr);
}

// ---- the window

SwapChain::SwapChain(Device& device, const RHISwapChainDesc& desc) : d(device), desc_(desc) {
    const DXGI_SWAP_CHAIN_DESC1 m{desc.width, desc.height, ToDxgi(desc.format), FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, desc.bufferCount, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_UNSPECIFIED,
                                  DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    const auto window = static_cast<HWND>(desc.windowHandle);
    ComPtr<IDXGISwapChain1> made;
    d.Check(d.factory->CreateSwapChainForHwnd(d.queue.Get(), window, &m, nullptr, nullptr, &made), "no picture for the window");
    d.factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    d.Check(made.As(&chain_), "no picture for the window");
    d.Check(chain_->SetMaximumFrameLatency(1), "no picture for the window");
    shown_ = chain_->GetFrameLatencyWaitableObject();
    d.Check(d.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&presented_)), "no picture for the window");
}
void SwapChain::Give() {
    for (const auto h : back_) d.textures.Take(h);   // the card is idle: at once, or the chain could not change them
    back_.clear();
}
SwapChain::~SwapChain() {
    if (SUCCEEDED(d.device->GetDeviceRemovedReason())) {
        d.WaitIdle();
        WaitForPresents();
    }
    Give();
    if (shown_) CloseHandle(shown_);
}
RHITextureHandle SwapChain::GetCurrentBackBuffer() {
    if (back_.empty())
        for (UINT i = 0; i < desc_.bufferCount; ++i) {
            Tex t;
            t.desc = {.width = desc_.width, .height = desc_.height, .format = desc_.format, .usage = RHITextureUsage::RenderTarget, .clearColor = {0, 0, 0, 1}};
            d.Check(chain_->GetBuffer(i, IID_PPV_ARGS(&t.texture)), "no picture for the window");
            back_.push_back(d.textures.Add(std::move(t)));
        }
    return back_[chain_->GetCurrentBackBufferIndex()];
}
long SwapChain::Present(uint32_t syncInterval) {
    WaitForSingleObject(shown_, 1000);   // until the picture before this one is on the screen, as Direct3D 11 does it with a latency of one
    const long result = chain_->Present(syncInterval, 0);
    if (SUCCEEDED(result)) d.queue->Signal(presented_.Get(), ++presents_);
    return result;
}
void SwapChain::WaitForPresents() {   // the queue works for a Present too, after the last list: its picture is in use until then
    if (presented_->GetCompletedValue() < presents_) presented_->SetEventOnCompletion(presents_, nullptr);
}
void SwapChain::Resize(uint32_t width, uint32_t height) {
    d.WaitIdle();
    WaitForPresents();
    Give();
    desc_.width = width;
    desc_.height = height;
    d.Check(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT), "the window could not be resized");
}

}  // namespace

std::unique_ptr<IRHIDevice> CreateDX12Device(const RHIDeviceDesc& desc) { return std::make_unique<Device>(desc); }
std::unique_ptr<IRHIDevice> CreateRHIDevice(const RHIDeviceDesc& desc) { return desc.backend == RHIBackend::DX12 ? CreateDX12Device(desc) : CreateDX11Device(desc); }

}  // namespace uz
