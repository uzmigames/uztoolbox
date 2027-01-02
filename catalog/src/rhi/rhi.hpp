// The seam between the catalogue and the graphics API. Names, shapes and rules are those of UzEngine's Rendering Hardware Interface (runtime/engine/rhi: rhi_types.h, rhi_device.h, rhi_command_list.h,
// rhi_swapchain.h; Copyright UzmiGames, Apache License 2.0), cut down to what the catalogue uses, so that the engine's own can take this place later. Changed from it: what is marked "+" below, which the
// engine does not have; ordinary depth (0 near, 1 far) in place of its reversed one; errors are exceptions. Three backends: dx11/device.cpp and dx12/device.cpp on Windows, vulkan/device.cpp on Linux. No type of theirs appears here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace uz {

template <typename Tag> struct RHIHandle {   // a place in the backend's list and how often that place was given away: 0 is never valid
    uint32_t index = 0, generation = 0;
    bool IsValid() const { return generation != 0; }
    bool operator==(const RHIHandle&) const = default;
};
using RHIBufferHandle = RHIHandle<struct BufferTag>;
using RHITextureHandle = RHIHandle<struct TextureTag>;
using RHIPipelineHandle = RHIHandle<struct PipelineTag>;
using RHIShaderHandle = RHIHandle<struct ShaderTag>;
using RHIViewHandle = RHIHandle<struct ViewTag>;   // + a part of a texture (a level, a layer), or another way to read it; the engine has one view of each texture

enum class RHIBackend : uint8_t { DX12, DX11, Vulkan };

enum class RHIFormat : uint8_t {
    Unknown, R8Unorm, RG8Unorm, RGBA8Unorm, RGBA8Srgb, RG16Float, RGBA16Float, R32Float, RG32Float, RGB32Float, RGBA32Float, D16Unorm, D32Float,
    RG16Unorm, RGBA16Unorm, RGBA16Snorm, RGBA16Uint, RGBA8Uint, RG11B10Float, R32Sint, RGBA32Uint,   // +
};
constexpr uint32_t BytesPerTexel(RHIFormat f) {
    switch (f) {
        case RHIFormat::R8Unorm: return 1;
        case RHIFormat::RG8Unorm: case RHIFormat::D16Unorm: return 2;
        case RHIFormat::RGBA16Float: case RHIFormat::RG32Float: case RHIFormat::RGBA16Unorm: case RHIFormat::RGBA16Snorm: case RHIFormat::RGBA16Uint: return 8;
        case RHIFormat::RGB32Float: return 12;
        case RHIFormat::RGBA32Float: case RHIFormat::RGBA32Uint: return 16;
        case RHIFormat::Unknown: return 0;
        default: return 4;
    }
}

template <typename E> concept RHIFlags = requires { requires E::kIsFlags == E::kIsFlags; };
enum class RHIBufferUsage : uint32_t { None = 0, VertexBuffer = 1, IndexBuffer = 2, ConstantBuffer = 4, StructuredBuffer = 8, UnorderedAccess = 16, IndirectArgs = 32, kIsFlags = 0 };
enum class RHITextureUsage : uint32_t { None = 0, ShaderResource = 1, RenderTarget = 2, DepthStencil = 4, UnorderedAccess = 8, kIsFlags = 0 };
enum class RHIResourceState : uint32_t {
    Common = 1, VertexBuffer = 2, IndexBuffer = 4, ShaderResource = 16, UnorderedAccess = 32, RenderTarget = 64, DepthStencilWrite = 128, DepthStencilRead = 256, CopySrc = 512, CopyDst = 1024, Present = 2048,
    IndirectArgument = 4096, ResolveSrc = 8192, ResolveDst = 16384,   // the last two: +
    kIsFlags = 0
};
enum class RHIShaderStages : uint32_t { Vertex = 1, Hull = 2, Domain = 4, Pixel = 8, Compute = 16, Graphics = 15, kIsFlags = 0 };   // + hull and domain, and more than one at a time
template <RHIFlags E> constexpr E operator|(E a, E b) { return static_cast<E>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b)); }
template <RHIFlags E> constexpr bool HasFlag(E flags, E test) { return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(test)) != 0; }

enum class RHIPrimitiveTopology : uint8_t { TriangleList, TriangleStrip, LineList, PatchList3 };   // + the last: three points of a surface that is divided further
enum class RHICompareFunc : uint8_t { Never, Less, Equal, LessEqual, Always };
enum class RHIBlendFactor : uint8_t { Zero, One, SrcAlpha, InvSrcAlpha, Constant, InvConstant };   // + Constant: SetBlendFactor()
enum class RHIBlendOp : uint8_t { Add, Max };
enum class RHICullMode : uint8_t { None, Front, Back };
enum class RHIFillMode : uint8_t { Solid, Wireframe };
enum class RHIFilterMode : uint8_t { Point, Linear, Anisotropic };
enum class RHIAddressMode : uint8_t { Wrap, Clamp, Border };   // the border is white
enum class RHIMemoryType : uint8_t { Default, Upload };

struct RHIBufferDesc {
    uint64_t sizeBytes = 0;
    uint32_t stride = 0;                                  // of a structured one
    RHIBufferUsage usage = RHIBufferUsage::None;
    RHIMemoryType memory = RHIMemoryType::Default;        // Upload: written by the program with MapBuffer()
    const char* debugName = "a buffer";                   // also said when there is no memory for it
};
struct RHITextureDesc {
    uint32_t width = 1, height = 1;
    uint16_t depthOrArraySize = 1, mipLevels = 1;
    RHIFormat format = RHIFormat::RGBA8Unorm;             // of a depth: its views read it as numbers
    RHITextureUsage usage = RHITextureUsage::ShaderResource;
    bool is3D = false;
    uint8_t sampleCount = 1;                              // +
    float clearColor[4] = {0, 0, 0, 0};                   // + what it is mostly cleared to; of a depth always 1
    bool alsoSrgb = false;                                // + RGBA8Unorm whose views may read and write it as sRGB
    bool shared = false;                                  // + another device of this computer may open it: ShareTexture()
    const char* debugName = "a picture";
};
struct RHISubresourceData { const void* data = nullptr; uint32_t rowPitch = 0, slicePitch = 0; uint16_t mipLevel = 0, arraySlice = 0; };   // +
struct RHIViewDesc {   // +
    RHITextureHandle texture;
    RHIBufferHandle buffer;                               // one of the two
    RHITextureUsage usage = RHITextureUsage::ShaderResource;   // what the view is for, just one
    RHIFormat format = RHIFormat::Unknown;                // Unknown: that of the texture
    uint16_t mipLevel = 0, mipLevels = 0, arraySlice = 0, arraySize = 0;   // 0 of the counts: all
    bool isArray = false;                                 // the shader has it as Texture2DArray
    bool readOnly = false;                                // a depth that is compared with and read at the same time
};
struct RHIShaderDesc { const void* bytecode = nullptr; uint64_t bytecodeSize = 0; RHIShaderStages stage = RHIShaderStages::Vertex; const char* debugName = nullptr; };
struct RHIBlendDesc {
    bool blendEnable = false;
    RHIBlendFactor srcColor = RHIBlendFactor::One, dstColor = RHIBlendFactor::Zero;
    RHIBlendOp colorOp = RHIBlendOp::Add;
    RHIBlendFactor srcAlpha = RHIBlendFactor::One, dstAlpha = RHIBlendFactor::Zero;
    RHIBlendOp alphaOp = RHIBlendOp::Add;
};
struct RHIDepthStencilDesc { bool depthEnable = true, depthWrite = true; RHICompareFunc depthFunc = RHICompareFunc::LessEqual; };
struct RHIRasterizerDesc {
    RHICullMode cullMode = RHICullMode::Back;
    RHIFillMode fillMode = RHIFillMode::Solid;
    bool frontCounterClockwise = true;
    float depthBias = 0, slopeScaledDepthBias = 0;
    bool depthClip = true;                                // +
};
struct RHIInputElementDesc { const char* semantic = "POSITION"; uint32_t semanticIndex = 0; RHIFormat format = RHIFormat::RGB32Float; uint32_t byteOffset = 0; };   // + any name; the engine has five
struct RHIGraphicsPipelineDesc {
    RHIShaderHandle vertexShader, pixelShader, hullShader, domainShader;   // + the last two
    RHIPrimitiveTopology topology = RHIPrimitiveTopology::TriangleList;
    RHIRasterizerDesc rasterizer;
    RHIDepthStencilDesc depthStencil;
    RHIBlendDesc renderTargetBlend;
    RHIFormat renderTargetFormat = RHIFormat::Unknown;    // Unknown: none
    RHIFormat depthStencilFormat = RHIFormat::Unknown;
    std::span<const RHIInputElementDesc> inputElements;
    uint8_t sampleCount = 1;                              // +
};
struct RHIComputePipelineDesc { RHIShaderHandle computeShader; };
struct RHISamplerDesc { RHIFilterMode filter = RHIFilterMode::Linear; RHIAddressMode addressU = RHIAddressMode::Wrap, addressV = RHIAddressMode::Wrap, addressW = RHIAddressMode::Wrap; bool compare = false; };
struct RHIViewport { float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1; };
struct RHIScissorRect { int32_t left = 0, top = 0, right = 0, bottom = 0; };
inline constexpr uint32_t kAllSubresources = ~0u;
struct RHIBarrierDesc {
    RHITextureHandle texture;
    RHIBufferHandle buffer;
    RHIResourceState stateBefore = RHIResourceState::Common, stateAfter = RHIResourceState::Common;   // both UnorderedAccess: what was written there is seen by what comes after
    uint32_t subresource = kAllSubresources;              // +
};
struct RHIRenderPassDesc { RHIViewHandle color, depth; };   // what lies there stays: ClearRenderTarget() and ClearDepthStencil() come before
struct RHISwapChainDesc { void* windowHandle = nullptr; uint32_t width = 0, height = 0, bufferCount = 2; RHIFormat format = RHIFormat::RGBA8Unorm; };
struct RHIMemoryBudget { uint64_t budgetBytes = 0, usageBytes = 0; };
struct GpuTimingResult { std::string name; double milliseconds = 0; };   // the part of the picture that ended with that name

// The samplers of all shaders, s0 to s6 (bindless.hlsli): part of the root signature, as the engine has its own.
inline constexpr RHISamplerDesc kSamplers[] = {
    {RHIFilterMode::Anisotropic},
    {RHIFilterMode::Linear, RHIAddressMode::Clamp, RHIAddressMode::Clamp, RHIAddressMode::Clamp},
    {RHIFilterMode::Point, RHIAddressMode::Border, RHIAddressMode::Border, RHIAddressMode::Clamp},
    {RHIFilterMode::Linear, RHIAddressMode::Border, RHIAddressMode::Border, RHIAddressMode::Clamp, true},
    {RHIFilterMode::Linear, RHIAddressMode::Wrap, RHIAddressMode::Wrap, RHIAddressMode::Clamp},
    {RHIFilterMode::Linear, RHIAddressMode::Wrap, RHIAddressMode::Clamp, RHIAddressMode::Clamp},
    {RHIFilterMode::Linear, RHIAddressMode::Clamp, RHIAddressMode::Clamp, RHIAddressMode::Clamp, true},
};
inline constexpr uint32_t kMaxAnisotropy = 8, kResourceSlots = 32, kWriteSlots = 6, kConstantSlots = 4;

class IRHICommandList {   // of the one thread that draws
public:
    virtual ~IRHICommandList() = default;
    virtual void Begin() = 0;
    virtual void End() = 0;
    virtual void Execute() = 0;                           // never waits for more than what is two submissions back
    virtual uint64_t GetSubmitCount() const = 0;          // with the one that is being recorded: 1 is the first
    virtual uint64_t GetCompletedCount() const = 0;       // + of those, how many the card is done with

    virtual void SetPipeline(RHIPipelineHandle pipeline) = 0;
    virtual void SetVertexBuffer(uint32_t slot, RHIBufferHandle buffer, uint32_t stride, uint64_t offset = 0) = 0;
    virtual void SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset = 0) = 0;   // of 32 bits
    virtual void SetViewport(const RHIViewport& viewport) = 0;
    virtual void SetScissor(const RHIScissorRect& scissor) = 0;
    virtual void SetBlendFactor(float factor) = 0;        // +
    virtual void SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) = 0;   // a block of constants for all stages; it stays until another comes
    virtual void SetShaderResources(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) = 0;   // + one stage; in place of SetDescriptorIndex, SetVertexSRV and SetFragmentTexture
    virtual void SetUnorderedAccess(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) = 0;   // + Pixel: in place of BeginRenderPass()

    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0, int32_t vertexOffset = 0) = 0;
    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount = 1) = 0;
    virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;

    virtual void ResourceBarrier(std::span<const RHIBarrierDesc> barriers) = 0;
    virtual void BeginRenderPass(const RHIRenderPassDesc& desc) = 0;
    virtual void EndRenderPass() = 0;
    virtual void ClearRenderTarget(RHIViewHandle view, const float color[4]) = 0;
    virtual void ClearDepthStencil(RHIViewHandle view, float depth) = 0;
    virtual void ResolveTexture(RHITextureHandle src, RHITextureHandle dst) = 0;   // +
    virtual void UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) = 0;   // + of a buffer in the memory of the card
    virtual void UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) = 0;   // + of its first level
    virtual bool GenerateMips(RHIViewHandle) { return false; }   // + false: the caller draws them
};

class IRHIReading {   // + memory of the program for one picture of the card that is fetched without waiting; by the thread that draws, but what Map() gives is read by any
public:
    virtual ~IRHIReading() = default;
    virtual void Copy(RHITextureHandle texture) = 0;       // with the list that is recorded; the texture is in the state CopySrc, and of this size and format. Not while it is mapped
    virtual const uint8_t* Map(uint32_t& rowPitch, bool wait) = 0;   // nullptr: the card is not done yet; wait: until it is, what was copied being submitted
    virtual void Unmap() = 0;
};

class IRHISwapChain {
public:
    virtual ~IRHISwapChain() = default;
    virtual RHITextureHandle GetCurrentBackBuffer() = 0;  // gone after Resize()
    virtual long Present(uint32_t syncInterval) = 0;      // what the system says to it
    virtual void Resize(uint32_t width, uint32_t height) = 0;   // nothing holds a view of a back buffer, and the card is idle
};

class IRHIDevice {
public:
    virtual ~IRHIDevice() = default;
    // By any thread. With data: all of a buffer; of a texture what is given, and the smaller levels are anything until they are made. It is there for everything that is submitted afterwards. Without data
    // what shaders write to begins with zeros.
    virtual RHIBufferHandle CreateBuffer(const RHIBufferDesc& desc, const void* data = nullptr) = 0;
    virtual RHITextureHandle CreateTexture(const RHITextureDesc& desc, std::span<const RHISubresourceData> data = {}) = 0;
    virtual RHIViewHandle CreateView(const RHIViewDesc& desc) = 0;
    virtual void DestroyBuffer(RHIBufferHandle handle) = 0;    // all three: as soon as the card is done with it
    virtual void DestroyTexture(RHITextureHandle handle) = 0;
    virtual void DestroyView(RHIViewHandle handle) = 0;
    virtual void WaitForCopies() = 0;                          // until what this thread has given with data lies on the card

    virtual void* MapBuffer(RHIBufferHandle handle, uint64_t size) = 0;   // + new memory for the first `size` bytes, so that the card still reads what was there: its bindings are set again after it
    virtual void UnmapBuffer(RHIBufferHandle handle) = 0;
    virtual RHIShaderHandle CreateShader(const RHIShaderDesc& desc) = 0;
    virtual RHIPipelineHandle CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& desc) = 0;
    virtual RHIPipelineHandle CreateComputePipeline(const RHIComputePipelineDesc& desc) = 0;
    virtual IRHICommandList& GetCommandList() = 0;             // there is one
    virtual std::unique_ptr<IRHISwapChain> CreateSwapChain(const RHISwapChainDesc& desc) = 0;
    // + Waits for the card. The texture is in the state CopySrc, and what draws it was submitted. Rows without a gap.
    virtual std::vector<uint8_t> ReadTexture(RHITextureHandle texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height) = 0;
    virtual std::unique_ptr<IRHIReading> CreateReading(RHIFormat format, uint32_t width, uint32_t height) = 0;   // +
    // + A handle of Windows for a texture that was made `shared`; whoever asks closes it. The other device may use the texture while it is in the state Common and the card is done with it here.
    virtual void* ShareTexture(RHITextureHandle texture) = 0;
    virtual void WaitIdle() = 0;                               // and what was destroyed is gone
    virtual void Trim() = 0;                                   // + the driver gives back what it keeps for later

    virtual std::string GetAdapterName() const = 0;
    virtual uint64_t GetAdapterLuid() const = 0;               // + the number Windows has given the card
    virtual const char* GetFeatureLevel() const = 0;           // for people: "Direct3D 12, Shader Model 6.6"
    virtual RHIBackend GetBackend() const = 0;
    virtual RHIMemoryBudget GetMemoryBudget() const = 0;
    virtual long GetRemovedReason() const = 0;                 // 0: it is there
    virtual uint32_t GetErrorCount() const { return 0; }       // + of the debug layer

    // One picture at a time. EndTimestamp() ends the part with that name; what the card says of it comes later.
    virtual void GpuProfilerBeginFrame() = 0;
    virtual void GpuProfilerEndTimestamp(const char* name) = 0;
    virtual void GpuProfilerEndFrame() = 0;
    virtual bool GpuProfilerReadCompletedFrame(std::vector<GpuTimingResult>& parts, double& milliseconds) = 0;   // milliseconds 0: it was disturbed
};

struct RHIDeviceDesc {
#ifdef _WIN32
    RHIBackend backend = RHIBackend::DX12;
#else
    RHIBackend backend = RHIBackend::Vulkan;
#endif
    bool debug = false;                                        // with the debug layer; what it finds goes to stderr
    bool validate = false;                                     // + and what the shaders do is looked at on the card itself: slow
    bool software = false;                                     // + the software renderer, also where there is a card: what a machine without one draws
    void (*onError)(long result, const char* doing) = nullptr;   // + told before the exception
};
std::unique_ptr<IRHIDevice> CreateRHIDevice(const RHIDeviceDesc& desc);   // throws std::runtime_error

}  // namespace uz
