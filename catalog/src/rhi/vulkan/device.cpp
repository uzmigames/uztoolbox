// The seam on Vulkan 1.3, bound as on Direct3D 12 and as UzEngine does it: one set with a place for every texture and buffer, and push constants that tell the shaders where (bindless.hlsli).
#include "../things.hpp"
#include "semantics.hpp"

#include <volk.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <vk_mem_alloc.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <utility>

namespace uz {
namespace {

constexpr uint32_t kViews = 65536, kStamps = 1024;
constexpr uint64_t kPage = 4ull << 20, kAhead = 3;          // of the memory for what the program writes; how many submissions the program may be ahead of the card
constexpr uint32_t kNumbers = (kResourceSlots + kWriteSlots + 7) / 8 * 4, kSamplerBinding = 8;   // two places in each number, four numbers in each row; where shader_header.cpp puts the samplers
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_ALL;
constexpr VkPipelineStageFlags2 kReaders = VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

VkFormat ToVulkan(RHIFormat f) {
    switch (f) {
        case RHIFormat::R8Unorm: return VK_FORMAT_R8_UNORM;
        case RHIFormat::RG8Unorm: return VK_FORMAT_R8G8_UNORM;
        case RHIFormat::RGBA8Unorm: return VK_FORMAT_R8G8B8A8_UNORM;
        case RHIFormat::RGBA8Srgb: return VK_FORMAT_R8G8B8A8_SRGB;
        case RHIFormat::RG16Float: return VK_FORMAT_R16G16_SFLOAT;
        case RHIFormat::RGBA16Float: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case RHIFormat::R32Float: return VK_FORMAT_R32_SFLOAT;
        case RHIFormat::RG32Float: return VK_FORMAT_R32G32_SFLOAT;
        case RHIFormat::RGB32Float: return VK_FORMAT_R32G32B32_SFLOAT;
        case RHIFormat::RGBA32Float: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case RHIFormat::D16Unorm: return VK_FORMAT_D16_UNORM;
        case RHIFormat::D32Float: return VK_FORMAT_D32_SFLOAT;
        case RHIFormat::RG16Unorm: return VK_FORMAT_R16G16_UNORM;
        case RHIFormat::RGBA16Unorm: return VK_FORMAT_R16G16B16A16_UNORM;
        case RHIFormat::RGBA16Snorm: return VK_FORMAT_R16G16B16A16_SNORM;
        case RHIFormat::RGBA16Uint: return VK_FORMAT_R16G16B16A16_UINT;
        case RHIFormat::RGBA8Uint: return VK_FORMAT_R8G8B8A8_UINT;
        case RHIFormat::RG11B10Float: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case RHIFormat::R32Sint: return VK_FORMAT_R32_SINT;
        case RHIFormat::RGBA32Uint: return VK_FORMAT_R32G32B32A32_UINT;
        default: return VK_FORMAT_UNDEFINED;
    }
}
VkBlendFactor ToBlend(RHIBlendFactor f) {
    constexpr VkBlendFactor all[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR};
    return all[static_cast<int>(f)];
}
VkCompareOp ToCompare(RHICompareFunc f) {
    constexpr VkCompareOp all[] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    return all[static_cast<int>(f)];
}

struct Use { VkPipelineStageFlags2 stage = 0; VkAccessFlags2 access = 0; VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL; };
Use ToUse(RHIResourceState s, bool depth) {   // Common: between two submissions, that wait for each other (Begin)
    Use out;
    const auto add = [&](RHIResourceState state, VkPipelineStageFlags2 stage, VkAccessFlags2 access, VkImageLayout layout) {
        if (!HasFlag(s, state)) return;
        out.stage |= stage;
        out.access |= access;
        out.layout = layout;
    };
    constexpr VkPipelineStageFlags2 tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    const auto read = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    add(RHIResourceState::VertexBuffer, VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    add(RHIResourceState::IndexBuffer, VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT, VK_ACCESS_2_INDEX_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    add(RHIResourceState::ShaderResource, kReaders, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT, read);
    add(RHIResourceState::UnorderedAccess, kReaders, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
    add(RHIResourceState::RenderTarget, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    add(RHIResourceState::DepthStencilWrite, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    add(RHIResourceState::DepthStencilRead, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT, read);
    add(RHIResourceState::CopySrc | RHIResourceState::ResolveSrc | RHIResourceState::Present, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);   // Present() copies
    add(RHIResourceState::CopyDst | RHIResourceState::ResolveDst, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    add(RHIResourceState::IndirectArgument, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    return out;
}
constexpr uint64_t Up(uint64_t x, uint64_t to) { return (x + to - 1) / to * to; }
VkImageMemoryBarrier2 Turn(VkImage image, const Use& from, const Use& to, const VkImageSubresourceRange& part) {
    return {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr, from.stage, from.access, to.stage, to.access, from.layout, to.layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, part};
}
void Wait(VkCommandBuffer list, std::span<const VkMemoryBarrier2> memory, std::span<const VkImageMemoryBarrier2> images) {
    const VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO, nullptr, 0, static_cast<uint32_t>(memory.size()), memory.data(), 0, nullptr, static_cast<uint32_t>(images.size()), images.data()};
    vkCmdPipelineBarrier2(list, &d);
}
constexpr VkMemoryBarrier2 kEverything{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};

struct Memory { VkBuffer buffer = VK_NULL_HANDLE; VmaAllocation memory = nullptr; uint8_t* at = nullptr; uint64_t size = 0; };   // at: where the program sees it
struct Page : Memory {   // of memory the program writes and the card reads
    uint64_t used = 0, until = 0;                           // until: the submission after which nothing reads it
    int kept = 0;                                           // buffers whose contents lie here
};
struct Piece { Page* page = nullptr; uint8_t* at = nullptr; uint64_t offset = 0; };

struct Buffer {
    Memory own;                                             // none: written by the program, in `piece`
    RHIBufferDesc desc;
    Piece piece;
    uint64_t size = 0;                                      // of what is in the piece
    std::vector<RHIViewHandle> views;                       // that go with the piece
    VkBuffer Where() const { return own.buffer ? own.buffer : piece.page->buffer; }
};
struct Tex {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    RHITextureDesc desc;
    VkImageAspectFlags Aspect() const { return IsDepth(desc.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
    VkImageSubresourceRange All() const { return {Aspect(), 0, desc.mipLevels, 0, desc.is3D ? 1u : desc.depthOrArraySize}; }
};
struct View {
    RHITextureUsage usage = RHITextureUsage::None;
    uint32_t at = 0;                                        // its place, of one that shaders use
    RHIBufferHandle buffer;
    RHITextureHandle texture;
    VkImageView image = VK_NULL_HANDLE;
    VkExtent2D size{};
    bool readOnly = false;
};
struct Pipeline { VkPipeline pipeline = VK_NULL_HANDLE; bool compute = false, vertices = false; };
struct Gone { uint64_t of = 0; Memory buffer; VkImage image = VK_NULL_HANDLE; VmaAllocation memory = nullptr; VkImageView view = VK_NULL_HANDLE; uint32_t place = 0; };

class Device;

class CommandList final : public IRHICommandList {
public:
    explicit CommandList(Device& device) : d(device) {}
    void Begin() override;
    void End() override;
    void Execute() override { Submit(VK_NULL_HANDLE, VK_NULL_HANDLE); }
    void Submit(VkSemaphore first, VkSemaphore then);       // copies wait for the one; the other is told at the end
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
        if (stage != RHIShaderStages::Compute) BeginRenderPass({});
        Bind(stage, kResourceSlots + slot, views);
    }
    void DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset) override { Tell(false); vkCmdDrawIndexed(list, indexCount, instanceCount, firstIndex, vertexOffset, 0); }
    void Draw(uint32_t vertexCount, uint32_t instanceCount) override { Tell(false); vkCmdDraw(list, vertexCount, instanceCount, 0, 0); }
    void Dispatch(uint32_t x, uint32_t y, uint32_t z) override { Outside(); Tell(true); vkCmdDispatch(list, x, y, z); }
    void ResourceBarrier(std::span<const RHIBarrierDesc> barriers) override;
    void BeginRenderPass(const RHIRenderPassDesc& desc) override;
    void EndRenderPass() override { Outside(); }
    void ClearRenderTarget(RHIViewHandle view, const float color[4]) override;
    void ClearDepthStencil(RHIViewHandle view, float depth) override;
    void ResolveTexture(RHITextureHandle src, RHITextureHandle dst) override;
    void UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) override;
    void UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) override;
    void Outside();                                         // of what is drawn: for everything that cannot be done within
    void CopyOut(const Tex& from, uint32_t x, uint32_t y, uint32_t width, uint32_t height, VkBuffer to);
    void Destroy();

    VkCommandBuffer list = VK_NULL_HANDLE;

private:
    struct Places { uint16_t at[kNumbers * 2]{}; bool fresh = true; };
    struct Clear { RHIViewHandle view; VkClearValue to{}; };   // of a target: the pass that draws there next begins with it
    void Bind(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views);
    void Tell(bool compute);
    void TellVertices();
    void Render(RHIViewHandle color, RHIViewHandle depth, bool clearColor, bool clearDepth);
    void Finish() { if (std::exchange(inside_, false)) vkCmdEndRendering(list); }
    void ClearColor() { if (color_.view.IsValid()) { Render(color_.view, {}, true, false); vkCmdEndRendering(list); } }   // now, by itself
    void ClearDepth() { if (depth_.view.IsValid()) { Render({}, depth_.view, false, true); vkCmdEndRendering(list); } }

    Device& d;
    struct Allocator { VkCommandPool memory = VK_NULL_HANDLE; VkCommandBuffer first = VK_NULL_HANDLE, list = VK_NULL_HANDLE; uint64_t until = 0; };   // first: makes ready what is new
    std::vector<Allocator> allocators_;
    size_t now_ = 0;
    Places places_[2];
    int told_ = -1;                                         // which of them the card has: there is one room for both
    VkDescriptorBufferInfo blocks_[kConstantSlots]{};
    uint32_t blocks_fresh_[2]{};
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    struct { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceSize from = 0, size = 0, step = 0; bool wanted = false, told = false; } vertices_;   // a pipeline without any must not be told of them, and forgets what was told before
    RHIRenderPassDesc pass_;
    VkExtent2D port_{};
    bool inside_ = false;
    Clear color_, depth_;                                   // that wait
    std::vector<VkImageMemoryBarrier2> images_;
};

class SwapChain final : public IRHISwapChain {   // the program draws into a picture that is not among those of the window, and Present() copies it there
public:
    SwapChain(Device& device, const RHISwapChainDesc& desc);
    ~SwapChain() override;
    RHITextureHandle GetCurrentBackBuffer() override;
    long Present(uint32_t syncInterval) override;
    void Resize(uint32_t width, uint32_t height) override;

private:
    struct Turn { VkSemaphore free = VK_NULL_HANDLE; uint64_t until = 0; };   // told when the window has let go of a picture; in use until that submission is done
    void Make();
    void End(VkSwapchainKHR which);
    bool Show();
    bool Carry();

    Device& d;
    RHISwapChainDesc desc_;
    SDL_Window* window_;
    RHITextureHandle back_;
    std::unique_ptr<IRHIReading> carried_;                  // on a screen the card has no way to, as over a remote desktop: the program carries the pictures there
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR chain_ = VK_NULL_HANDLE;
    VkExtent2D size_{};
    std::vector<VkImage> pictures_;
    std::vector<VkSemaphore> drawn_;                        // by picture: it can be shown
    std::vector<Turn> turns_;
    size_t turn_ = 0;
    uint64_t number_ = 0, before_ = 0;                      // of the last picture in this chain; the submission that made the one before
    bool old_ = false;                                      // the window has changed
};

class Device final : public IRHIDevice {
public:
    explicit Device(const RHIDeviceDesc& desc);
    ~Device() override;

    RHIBufferHandle CreateBuffer(const RHIBufferDesc& b, const void* data) override;
    RHITextureHandle CreateTexture(const RHITextureDesc& t, std::span<const RHISubresourceData> data) override;
    RHIViewHandle CreateView(const RHIViewDesc& v) override;
    void DestroyBuffer(RHIBufferHandle h) override;
    void DestroyTexture(RHITextureHandle h) override;
    void DestroyView(RHIViewHandle h) override;
    void WaitForCopies() override { Until(copied, copies); }
    void* MapBuffer(RHIBufferHandle h, uint64_t size) override;
    void UnmapBuffer(RHIBufferHandle h) override { const auto& p = buffers[h].piece; vmaFlushAllocation(memory, p.page->memory, p.offset, buffers[h].size); }
    RHIShaderHandle CreateShader(const RHIShaderDesc& s) override;
    RHIPipelineHandle CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& p) override;
    RHIPipelineHandle CreateComputePipeline(const RHIComputePipelineDesc& p) override;
    IRHICommandList& GetCommandList() override { return *list; }
    std::unique_ptr<IRHISwapChain> CreateSwapChain(const RHISwapChainDesc& s) override { return std::make_unique<SwapChain>(*this, s); }
    std::vector<uint8_t> ReadTexture(RHITextureHandle h, uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
    std::unique_ptr<IRHIReading> CreateReading(RHIFormat format, uint32_t width, uint32_t height) override;
    void* ShareTexture(RHITextureHandle) override { throw std::runtime_error("Vulkan: no other device takes pictures from here"); }
    void WaitIdle() override { Until(done, submits - 1); WaitForCopies(); Collect(); }
    void Trim() override;
    std::string GetAdapterName() const override { return about.deviceName; }
    uint64_t GetAdapterLuid() const override { return card_number; }
    const char* GetFeatureLevel() const override { return "Vulkan 1.3"; }
    RHIBackend GetBackend() const override { return RHIBackend::Vulkan; }
    RHIMemoryBudget GetMemoryBudget() const override;
    long GetRemovedReason() const override { return lost ? VK_ERROR_DEVICE_LOST : 0; }
    uint32_t GetErrorCount() const override { return errors; }

    void GpuProfilerBeginFrame() override {
        marks.clear();
        list->Outside();
        vkCmdResetQueryPool(list->list, stamps, 0, kStamps);
        GpuProfilerEndTimestamp("");
    }
    void GpuProfilerEndTimestamp(const char* name) override {
        if (marks.size() == kStamps) return;
        vkCmdWriteTimestamp2(list->list, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, stamps, static_cast<uint32_t>(marks.size()));
        marks.emplace_back(name);
    }
    void GpuProfilerEndFrame() override {
        if (marks.size() == kStamps) marks.pop_back();
        GpuProfilerEndTimestamp("");
        stamps_of = submits;
    }
    bool GpuProfilerReadCompletedFrame(std::vector<GpuTimingResult>& parts, double& milliseconds) override;

    // ---- inside
    void Check(VkResult r, const std::string& what) const {
        if (r >= 0) return;
        if (r == VK_ERROR_DEVICE_LOST) lost = true;
        if (onError) onError(r, what.c_str());
        throw std::runtime_error("Vulkan: " + what);
    }
    Memory Bytes(uint64_t size, VkBufferUsageFlags usage, VmaAllocationCreateFlags how, const std::string& name) const;
    Piece Room(uint64_t size, bool keep);
    void Leave(Piece& piece) { if (piece.page) { const std::lock_guard hold(pages_lock); --piece.page->kept; piece.page->until = submits; piece = {}; } }
    void Later(Gone&& thing) { thing.of = submits; const std::lock_guard hold(gone_lock); gone.push_back(std::move(thing)); }
    void Drop(const Gone& g);
    void Collect();
    uint64_t Reached(VkSemaphore clock) const {
        uint64_t value = ~0ull;                             // of a card that is lost nothing is waited for
        if (!lost && vkGetSemaphoreCounterValue(device, clock, &value) == VK_ERROR_DEVICE_LOST) lost = true;
        return value;
    }
    void Until(VkSemaphore clock, uint64_t value) const {
        if (Reached(clock) >= value) return;
        const VkSemaphoreWaitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &clock, &value};
        Check(vkWaitSemaphores(device, &w, ~0ull), "the card does not come to its end");
    }
    uint32_t Take();
    void Place(uint32_t at, VkDescriptorType type, const VkDescriptorImageInfo* image, const VkDescriptorBufferInfo* buffer) const {
        const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, places, 0, at, 1, type, image, buffer, nullptr};
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
    }
    void Place(View& view, const Buffer& b, uint32_t at) const;
    void Copy(uint64_t size, const std::function<void(uint8_t*)>& fill, const std::function<void(VkCommandBuffer, VkBuffer)>& what);
    void MakeReady(VkCommandBuffer first);
    void Start(const RHIDeviceDesc& desc);
    void Choose();
    void KeepPipelines() const;

    void (*onError)(long, const char*) = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT said = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties about{};
    float line = 1;                      // pixels; Direct3D draws a line on a picture of several samples as a rectangle, 1.4 pixels wide
    bool square = false;
    uint64_t card_number = 0;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t family = 0;
    bool shows = false, tells = false;                      // it can draw for a window; it can tell when a picture is on the screen
    VkQueue queue = VK_NULL_HANDLE;
    std::mutex queue_lock;
    mutable std::atomic<bool> lost{false};
    VmaAllocator memory = nullptr;
    VkSemaphore done = VK_NULL_HANDLE, copied = VK_NULL_HANDLE;
    std::atomic<uint64_t> submits{1}, copies{0};            // the number of the one that is recorded; of the last copy
    VkSampler samplers[std::size(kSamplers)]{};
    VkDescriptorSetLayout blocks_layout = VK_NULL_HANDLE, places_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool places_pool = VK_NULL_HANDLE;
    VkDescriptorSet places = VK_NULL_HANDLE;
    uint32_t next_place = 1;                                // place 0: what is not there reads as nothing
    std::vector<uint32_t> free_places;
    std::mutex places_lock;
    VkPipelineCache cache = VK_NULL_HANDLE;
    std::filesystem::path cache_file;
    Pool<Buffer, RHIBufferHandle> buffers;
    Pool<Tex, RHITextureHandle> textures;
    Pool<View, RHIViewHandle> views;
    Pool<VkPipelineShaderStageCreateInfo, RHIShaderHandle> shaders;
    Pool<Pipeline, RHIPipelineHandle> pipelines;
    std::vector<VkShaderModule> modules;                    // these two go with the device
    std::vector<VkPipeline> made;
    std::optional<CommandList> list;
    std::mutex pages_lock, gone_lock, copy_lock, fresh_lock, shaders_lock;
    std::vector<std::unique_ptr<Page>> pages;
    Page *page = nullptr, *kept_page = nullptr;
    std::deque<Gone> gone;
    struct Copier { VkCommandPool memory = VK_NULL_HANDLE; VkCommandBuffer list = VK_NULL_HANDLE; Memory staging; uint64_t until = 0; };
    std::vector<Copier> copiers;
    struct Fresh { VkImage image = VK_NULL_HANDLE; VkImageSubresourceRange part{}; VkBuffer buffer = VK_NULL_HANDLE; bool zero = false; };   // made without data, and not touched yet
    std::vector<Fresh> fresh;
    VkQueryPool stamps = VK_NULL_HANDLE;
    uint64_t stamps_of = 0;
    std::vector<std::string> marks;
    std::atomic<uint32_t> errors{0};
};

// ---- the card

VkBool32 VKAPI_PTR Say(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* m, void* errors) {   // what the validation layer has found
    if (++*static_cast<std::atomic<uint32_t>*>(errors) <= 200)
        std::fprintf(stderr, "Vulkan %s %s: %s\n", severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? "warning" : "error", m->pMessageIdName ? m->pMessageIdName : "", m->pMessage);
    return VK_FALSE;
}
bool Has(const std::vector<VkExtensionProperties>& all, const char* name) { return std::any_of(all.begin(), all.end(), [&](const auto& e) { return !std::strcmp(e.extensionName, name); }); }

void Device::Start(const RHIDeviceDesc& desc) {
    setenv("MESA_VK_IGNORE_CONFORMANCE_WARNING", "true", 0);   // Mesa says it for every new card, each time
    static const VkResult found = volkInitialize();
    Check(found, "it is not on this computer");
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> have(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, have.data());
    std::vector<const char*> wanted;
    for (const char* name : {VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_xlib_surface", "VK_KHR_xcb_surface", "VK_KHR_wayland_surface"}) if (Has(have, name)) wanted.push_back(name);
    constexpr const char* kLayer = "VK_LAYER_KHRONOS_validation";
    constexpr VkValidationFeatureEnableEXT onCard = VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT;
    const VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, nullptr, 1, &onCard, 0, nullptr};
    const VkDebugUtilsMessengerCreateInfoEXT say{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, desc.validate ? &features : nullptr, 0, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                                                 VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, Say, &errors};
    if (desc.debug) wanted.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "UzCatalog", 1, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo m{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, desc.debug ? &say : nullptr, 0, &app, desc.debug, &kLayer, static_cast<uint32_t>(wanted.size()), wanted.data()};
    Check(vkCreateInstance(&m, nullptr, &instance), desc.debug ? "the validation layer of Khronos is not installed" : "it does not start");
    volkLoadInstance(instance);
    if (desc.debug) {
        auto alone = say;
        alone.pNext = nullptr;
        Check(vkCreateDebugUtilsMessengerEXT(instance, &alone, nullptr, &said), "it does not say what is wrong");
    }
}

void Device::Choose() {   // the fastest card; the processor (lavapipe of Mesa) where there is none, or where UZCATALOG_SOFTWARE asks for it: it draws the same picture
    const char* asked = std::getenv("UZCATALOG_SOFTWARE");
    const bool software = asked && *asked && *asked != '0';
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> cards(count);
    vkEnumeratePhysicalDevices(instance, &count, cards.data());
    int best = -1;
    for (const auto c : cards) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(c, &p);
        if (p.apiVersion < VK_API_VERSION_1_3 || (software && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)) continue;
        const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
        if (score <= best) continue;
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(c, &families, nullptr);
        std::vector<VkQueueFamilyProperties> f(families);
        vkGetPhysicalDeviceQueueFamilyProperties(c, &families, f.data());
        constexpr VkQueueFlags all = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        const auto at = std::find_if(f.begin(), f.end(), [](const auto& one) { return (one.queueFlags & all) == all; });
        if (at == f.end()) continue;
        best = score;
        physical = c;
        about = p;
        family = static_cast<uint32_t>(at - f.begin());
    }
    if (!physical) Check(VK_ERROR_INCOMPATIBLE_DRIVER, software ? "no renderer on the processor (lavapipe of Mesa)" : "no card with Vulkan 1.3");
}

Device::Device(const RHIDeviceDesc& desc) : onError(desc.onError) {
    Start(desc);
    Choose();
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> have(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, have.data());
    std::vector<const char*> wanted{VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME};
    for (const auto* name : wanted) if (!Has(have, name)) Check(VK_ERROR_EXTENSION_NOT_PRESENT, std::string("this card has no ") + name);
    const bool budget = about.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && Has(have, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);   // the processor would tell the memory of the whole machine
    if (budget) wanted.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    VkPhysicalDevicePresentWaitFeaturesKHR waits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    VkPhysicalDevicePresentIdFeaturesKHR numbers{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, &waits};
    VkPhysicalDeviceVulkan11Properties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES};
    VkPhysicalDeviceProperties2 more{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &ids};
    vkGetPhysicalDeviceProperties2(physical, &more);
    std::memcpy(&card_number, ids.deviceUUID, sizeof card_number);
    if (Has(have, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
        wanted.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        shows = true;
        if (Has(have, VK_KHR_PRESENT_ID_EXTENSION_NAME) && Has(have, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            VkPhysicalDeviceFeatures2 can{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &numbers};
            vkGetPhysicalDeviceFeatures2(physical, &can);
            tells = numbers.presentId && waits.presentWait;
        }
        if (tells) wanted.insert(wanted.end(), {VK_KHR_PRESENT_ID_EXTENSION_NAME, VK_KHR_PRESENT_WAIT_EXTENSION_NAME});
    }
    void* rest = tells ? &numbers : nullptr;
    VkPhysicalDeviceLineRasterizationFeaturesEXT lines{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT, rest};
    if (Has(have, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME)) {
        wanted.push_back(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME);
        rest = &lines;
    }
    VkPhysicalDeviceFeatures2 can{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, rest};
    vkGetPhysicalDeviceFeatures2(physical, &can);
    if (can.features.wideLines) line = std::min(1.4f, about.limits.lineWidthRange[1]);
    square = lines.rectangularLines;
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT any{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT, rest, VK_TRUE};
    VkPhysicalDeviceRobustness2FeaturesEXT nothing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, &any};
    nothing.nullDescriptor = VK_TRUE;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &nothing};
    f13.dynamicRendering = f13.synchronization2 = f13.shaderDemoteToHelperInvocation = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    f12.timelineSemaphore = f12.scalarBlockLayout = f12.descriptorIndexing = f12.runtimeDescriptorArray = f12.descriptorBindingPartiallyBound = f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingStorageImageUpdateAfterBind = f12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    f.features.samplerAnisotropy = f.features.fillModeNonSolid = f.features.depthClamp = f.features.tessellationShader = f.features.fragmentStoresAndAtomics = f.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    f.features.wideLines = can.features.wideLines;
    f.features.sampleRateShading = can.features.sampleRateShading;   // PSDotsMoving works at each sample
    if (desc.validate) f.features.shaderInt64 = f.features.vertexPipelineStoresAndAtomics = f12.bufferDeviceAddress = f12.vulkanMemoryModel = f12.vulkanMemoryModelDeviceScope = VK_TRUE;   // the layer itself needs them
    constexpr float priority = 1;
    const VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    const VkDeviceCreateInfo m{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &q, 0, nullptr, static_cast<uint32_t>(wanted.size()), wanted.data(), nullptr};
    Check(vkCreateDevice(physical, &m, nullptr, &device), "this card lacks something the pictures need");
    volkLoadDevice(device);
    vkGetDeviceQueue(device, family, 0, &queue);

    const VmaVulkanFunctions with{.vkGetInstanceProcAddr = vkGetInstanceProcAddr, .vkGetDeviceProcAddr = vkGetDeviceProcAddr};
    VmaAllocatorCreateInfo a{};
    a.flags = budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0;
    a.physicalDevice = physical;
    a.device = device;
    a.instance = instance;
    a.vulkanApiVersion = VK_API_VERSION_1_3;
    a.pVulkanFunctions = &with;
    a.preferredLargeHeapBlockSize = 32 << 20;               // what is given back leaves the card in pieces of this size
    Check(vmaCreateAllocator(&a, &memory), "no memory");
    for (auto* clock : {&done, &copied}) {
        const VkSemaphoreTypeCreateInfo counting{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        const VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &counting, 0};
        Check(vkCreateSemaphore(device, &s, nullptr, clock), "no clock");
    }
    const VkQueryPoolCreateInfo times{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, kStamps, 0};
    Check(vkCreateQueryPool(device, &times, nullptr, &stamps), "no clock");

    // Set 0: the blocks of constants, that go with the list, and the samplers.
    std::vector<VkDescriptorSetLayoutBinding> bindings;
    for (uint32_t i = 0; i < kConstantSlots; ++i) bindings.push_back({1 + i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kStages, nullptr});
    for (uint32_t i = 0; i < std::size(kSamplers); ++i) {
        const auto& s = kSamplers[i];
        constexpr VkSamplerAddressMode modes[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
        const auto near = s.filter == RHIFilterMode::Point ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        const VkSamplerCreateInfo one{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, nullptr, 0, near, near, s.compare || s.filter == RHIFilterMode::Point ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR,
                                      modes[int(s.addressU)], modes[int(s.addressV)], modes[int(s.addressW)], 0, s.filter == RHIFilterMode::Anisotropic, std::min<float>(kMaxAnisotropy, about.limits.maxSamplerAnisotropy),
                                      s.compare, VK_COMPARE_OP_LESS_OR_EQUAL, 0, VK_LOD_CLAMP_NONE, VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE, VK_FALSE};
        Check(vkCreateSampler(device, &one, nullptr, &samplers[i]), "a sampler");
        bindings.push_back({kSamplerBinding + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, kStages, &samplers[i]});
    }
    VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, static_cast<uint32_t>(bindings.size()), bindings.data()};
    Check(vkCreateDescriptorSetLayout(device, &l, nullptr, &blocks_layout), "no room for views");
    // Set 1: what the heap is in Direct3D 12.
    constexpr VkDescriptorType types[] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
    const VkMutableDescriptorTypeListEXT kinds{static_cast<uint32_t>(std::size(types)), types};
    const VkMutableDescriptorTypeCreateInfoEXT kind{VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT, nullptr, 1, &kinds};
    constexpr VkDescriptorBindingFlags open = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    const VkDescriptorSetLayoutBindingFlagsCreateInfo flags{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, &kind, 1, &open};
    const VkDescriptorSetLayoutBinding everything{0, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, kViews, kStages, nullptr};
    l = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &flags, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 1, &everything};
    Check(vkCreateDescriptorSetLayout(device, &l, nullptr, &places_layout), "no room for views");
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_MUTABLE_EXT, kViews};
    const VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, &kind, VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, 1, 1, &size};
    Check(vkCreateDescriptorPool(device, &pool, nullptr, &places_pool), "no room for views");
    const VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, places_pool, 1, &places_layout};
    Check(vkAllocateDescriptorSets(device, &set, &places), "no room for views");
    const VkDescriptorImageInfo none{VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    Place(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &none, nullptr);
    const VkDescriptorSetLayout sets[] = {blocks_layout, places_layout};
    constexpr VkPushConstantRange root{kStages, 0, kNumbers * 4};
    const VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 2, sets, 1, &root};
    Check(vkCreatePipelineLayout(device, &p, nullptr, &layout), "no room for views");

    // What the driver made of the shaders is kept between two starts: the first picture of the next one comes at once.
    std::vector<char> kept;
    const char *home = std::getenv("XDG_CACHE_HOME"), *user = std::getenv("HOME");
    if (home && *home) cache_file = home;
    else if (user && *user) cache_file = std::filesystem::path(user) / ".cache";
    if (!cache_file.empty()) {
        std::string name = "pipelines-";
        for (const auto b : about.pipelineCacheUUID) { char two[3]; std::snprintf(two, sizeof two, "%02x", b); name += two; }
        cache_file = cache_file / "uzcatalog" / name;
        std::ifstream in(cache_file, std::ios::binary);
        kept.assign(std::istreambuf_iterator<char>(in), {});
    }
    VkPipelineCacheCreateInfo c{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, kept.size(), kept.data()};
    if (vkCreatePipelineCache(device, &c, nullptr, &cache) != VK_SUCCESS) {
        c.initialDataSize = 0;
        Check(vkCreatePipelineCache(device, &c, nullptr, &cache), "no memory");
    }
    list.emplace(*this);
    list->Begin();
}

void Device::KeepPipelines() const {   // written aside and swapped in, for two programs that end together
    size_t size = 0;
    if (cache_file.empty() || vkGetPipelineCacheData(device, cache, &size, nullptr) != VK_SUCCESS) return;
    std::vector<char> data(size);
    std::error_code none;
    std::filesystem::create_directories(cache_file.parent_path(), none);
    const auto aside = cache_file.string() + "." + std::to_string(SDL_GetCurrentThreadID());
    if (vkGetPipelineCacheData(device, cache, &size, data.data()) == VK_SUCCESS && std::ofstream(aside, std::ios::binary).write(data.data(), static_cast<std::streamsize>(size))) std::filesystem::rename(aside, cache_file, none);
    std::filesystem::remove(aside, none);
}

Device::~Device() {
    vkDeviceWaitIdle(device);
    KeepPipelines();
    for (const auto& g : gone) Drop(g);
    list->Destroy();
    for (const auto& c : copiers) {
        vkDestroyCommandPool(device, c.memory, nullptr);
        vmaDestroyBuffer(memory, c.staging.buffer, c.staging.memory);
    }
    for (const auto& p : pages) vmaDestroyBuffer(memory, p->buffer, p->memory);
    for (const auto p : made) vkDestroyPipeline(device, p, nullptr);
    for (const auto s : modules) vkDestroyShaderModule(device, s, nullptr);
    vkDestroyPipelineCache(device, cache, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorPool(device, places_pool, nullptr);
    vkDestroyDescriptorSetLayout(device, places_layout, nullptr);
    vkDestroyDescriptorSetLayout(device, blocks_layout, nullptr);
    for (const auto s : samplers) vkDestroySampler(device, s, nullptr);
    vkDestroyQueryPool(device, stamps, nullptr);
    vkDestroySemaphore(device, done, nullptr);
    vkDestroySemaphore(device, copied, nullptr);
    vmaDestroyAllocator(memory);
    vkDestroyDevice(device, nullptr);
    if (said) vkDestroyDebugUtilsMessengerEXT(instance, said, nullptr);
    vkDestroyInstance(instance, nullptr);
}

RHIMemoryBudget Device::GetMemoryBudget() const {
    const VkPhysicalDeviceMemoryProperties* heaps = nullptr;
    vmaGetMemoryProperties(memory, &heaps);
    VmaBudget all[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(memory, all);
    RHIMemoryBudget out;
    for (uint32_t i = 0; i < heaps->memoryHeapCount; ++i)
        if (heaps->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { out.budgetBytes += all[i].budget; out.usageBytes += all[i].usage; }
    return out;
}

bool Device::GpuProfilerReadCompletedFrame(std::vector<GpuTimingResult>& parts, double& milliseconds) {
    if (marks.size() < 2 || Reached(done) < stamps_of) return false;
    std::vector<uint64_t> at(marks.size());
    if (vkGetQueryPoolResults(device, stamps, 0, static_cast<uint32_t>(at.size()), at.size() * 8, at.data(), 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return false;
    const auto ms = [&](size_t from, size_t to) { return static_cast<double>(at[to] - at[from]) * about.limits.timestampPeriod / 1e6; };
    parts.clear();
    for (size_t i = 1; i + 1 < marks.size(); ++i) parts.push_back({marks[i], ms(i - 1, i)});
    milliseconds = ms(0, marks.size() - 1);
    return true;
}

// ---- memory

Memory Device::Bytes(uint64_t size, VkBufferUsageFlags usage, VmaAllocationCreateFlags how, const std::string& name) const {
    const VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VmaAllocationCreateInfo a{};
    a.flags = how;
    a.usage = VMA_MEMORY_USAGE_AUTO;
    Memory out;
    VmaAllocationInfo info{};
    Check(vmaCreateBuffer(memory, &b, &a, &out.buffer, &out.memory, &info), name);
    out.at = static_cast<uint8_t*>(info.pMappedData);
    out.size = size;
    return out;
}
constexpr VkBufferUsageFlags kAnyUse = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr VmaAllocationCreateFlags kWritten = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT, kRead = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

Piece Device::Room(uint64_t size, bool keep) {
    constexpr uint64_t align = 256;                         // no card asks for more, for anything
    const std::lock_guard hold(pages_lock);
    Page*& now = keep ? kept_page : page;
    if (!now || Up(now->used, align) + size > now->size) {
        const auto finished = Reached(done);
        now = nullptr;
        for (const auto& p : pages)
            if (p.get() != page && p.get() != kept_page && !p->kept && p->until <= finished && p->size >= size && p->size <= std::max(kPage, size * 4)) { now = p.get(); now->used = 0; break; }
        if (!now) {
            auto p = std::make_unique<Page>();
            static_cast<Memory&>(*p) = Bytes(std::max(kPage, Up(size, 65536)), kAnyUse, kWritten, "no memory for a buffer");
            now = pages.emplace_back(std::move(p)).get();
        }
    }
    const uint64_t at = Up(now->used, align);
    now->used = at + size;
    now->until = submits;
    now->kept += keep;
    return {now, now->at + at, at};
}

void Device::Trim() {
    {
        const std::lock_guard hold(pages_lock);
        const auto finished = Reached(done);
        std::erase_if(pages, [&](const auto& p) {
            if (p.get() == page || p.get() == kept_page || p->kept || p->until > finished) return false;
            vmaDestroyBuffer(memory, p->buffer, p->memory);
            return true;
        });
    }
    const std::lock_guard hold(copy_lock);
    const auto brought = Reached(copied);
    for (auto& c : copiers) if (c.until <= brought) { vmaDestroyBuffer(memory, c.staging.buffer, c.staging.memory); c.staging = {}; }
}

void Device::Drop(const Gone& g) {
    if (g.view) vkDestroyImageView(device, g.view, nullptr);
    if (g.image) vmaDestroyImage(memory, g.image, g.memory);
    if (g.buffer.buffer) vmaDestroyBuffer(memory, g.buffer.buffer, g.buffer.memory);
    if (g.place) { const std::lock_guard hold(places_lock); free_places.push_back(g.place); }
}
void Device::Collect() {
    const auto finished = Reached(done);
    std::vector<Gone> out;
    {
        const std::lock_guard hold(gone_lock);
        while (!gone.empty() && gone.front().of <= finished) { out.push_back(std::move(gone.front())); gone.pop_front(); }
    }
    if (out.empty()) return;
    {   // not when it is destroyed: the list that is being written may still use it
        const std::lock_guard hold(fresh_lock);
        std::erase_if(fresh, [&](const Fresh& f) { return std::any_of(out.begin(), out.end(), [&](const Gone& g) { return f.image ? f.image == g.image : f.buffer == g.buffer.buffer; }); });
    }
    for (const auto& g : out) Drop(g);
}

void Device::Copy(uint64_t size, const std::function<void(uint8_t*)>& fill, const std::function<void(VkCommandBuffer, VkBuffer)>& what) {
    Copier c;
    {   // one the card is through with, with the memory that fits best
        const std::lock_guard hold(copy_lock);
        const auto finished = Reached(copied);
        auto best = copiers.end();
        for (auto i = copiers.begin(); i != copiers.end(); ++i)
            if (i->until <= finished && (best == copiers.end() || (i->staging.size >= size) > (best->staging.size >= size) || (i->staging.size >= size && i->staging.size < best->staging.size))) best = i;
        if (best != copiers.end()) { c = *best; copiers.erase(best); }
    }
    if (!c.memory) {
        const VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, family};
        Check(vkCreateCommandPool(device, &p, nullptr, &c.memory), "no memory on the way to the card");
        const VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, c.memory, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        Check(vkAllocateCommandBuffers(device, &a, &c.list), "no memory on the way to the card");
    } else Check(vkResetCommandPool(device, c.memory, 0), "the way to the card");
    if (c.staging.size < size) {
        vmaDestroyBuffer(memory, c.staging.buffer, c.staging.memory);
        c.staging = {};
        c.staging = Bytes(Up(size, 1 << 20), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, kWritten, "no memory on the way to the card");
    }
    fill(c.staging.at);
    vmaFlushAllocation(memory, c.staging.memory, 0, size);
    constexpr VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    Check(vkBeginCommandBuffer(c.list, &b), "the way to the card");
    what(c.list, c.staging.buffer);
    Check(vkEndCommandBuffer(c.list), "the way to the card");
    const std::lock_guard hold(copy_lock);
    c.until = copies + 1;
    const VkCommandBufferSubmitInfo one{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, c.list, 0};
    const VkSemaphoreSubmitInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, copied, c.until, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    const VkSubmitInfo2 all{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 1, &one, 1, &s};
    {
        const std::lock_guard mine(queue_lock);
        Check(vkQueueSubmit2(queue, 1, &all, VK_NULL_HANDLE), "the way to the card");
    }
    copies = c.until;
    copiers.push_back(c);
}

void Device::MakeReady(VkCommandBuffer first) {   // what was made without data gets its layout, and zeros where shaders write to it
    std::vector<Fresh> all;
    {
        const std::lock_guard hold(fresh_lock);
        all.swap(fresh);
    }
    if (all.empty()) return;
    const Use zeroed = ToUse(RHIResourceState::CopyDst, false), nothing{VK_PIPELINE_STAGE_2_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED}, ready{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL};
    std::vector<VkImageMemoryBarrier2> before, after;
    for (const auto& f : all) if (f.image) {
        before.push_back(Turn(f.image, nothing, f.zero ? zeroed : ready, f.part));
        if (f.zero) after.push_back(Turn(f.image, zeroed, ready, f.part));
    }
    Wait(first, {}, before);
    constexpr VkClearColorValue black{};
    for (const auto& f : all) {
        if (f.buffer) vkCmdFillBuffer(first, f.buffer, 0, VK_WHOLE_SIZE, 0);
        else if (f.zero) vkCmdClearColorImage(first, f.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &f.part);
    }
    Wait(first, {&kEverything, 1}, after);
}

// ---- the things

RHIBufferHandle Device::CreateBuffer(const RHIBufferDesc& b, const void* data) {
    Buffer out;
    out.desc = b;
    if (b.memory == RHIMemoryType::Default) {
        out.own = Bytes(Up(std::max<uint64_t>(b.sizeBytes, 4), 4), kAnyUse, 0, NoMemory(b.debugName));
        if (data && b.sizeBytes)
            Copy(b.sizeBytes, [&](uint8_t* at) { std::memcpy(at, data, b.sizeBytes); }, [&](VkCommandBuffer l, VkBuffer from) {
                const VkBufferCopy all{0, 0, b.sizeBytes};
                vkCmdCopyBuffer(l, from, out.own.buffer, 1, &all);
                Wait(l, {&kEverything, 1}, {});
            });
        else if (HasFlag(b.usage, RHIBufferUsage::UnorderedAccess)) { const std::lock_guard hold(fresh_lock); fresh.push_back({.buffer = out.own.buffer, .zero = true}); }
    }
    return buffers.Add(std::move(out));
}

void Device::DestroyBuffer(RHIBufferHandle h) {
    auto b = buffers.Take(h);
    Leave(b.piece);
    if (!b.own.buffer) return;
    Later({.buffer = b.own});
}

RHITextureHandle Device::CreateTexture(const RHITextureDesc& t, std::span<const RHISubresourceData> data) {
    const auto format = ToVulkan(t.format);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (HasFlag(t.usage, RHITextureUsage::ShaderResource)) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (HasFlag(t.usage, RHITextureUsage::RenderTarget)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (HasFlag(t.usage, RHITextureUsage::DepthStencil)) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    const bool written = HasFlag(t.usage, RHITextureUsage::UnorderedAccess);
    if (written) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    constexpr VkFormat both[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
    const VkImageFormatListCreateInfo formats{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 2, both};
    const VkImageCreateInfo m{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, t.alsoSrgb ? &formats : nullptr, t.alsoSrgb ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : VkImageCreateFlags{},
                              t.is3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, format, {t.width, t.height, t.is3D ? t.depthOrArraySize : 1u}, t.mipLevels, t.is3D ? 1u : t.depthOrArraySize,
                              static_cast<VkSampleCountFlagBits>(t.sampleCount), VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo a{};
    a.usage = VMA_MEMORY_USAGE_AUTO;
    Tex out;
    out.desc = t;
    Check(vmaCreateImage(memory, &m, &a, &out.image, &out.memory, nullptr), NoMemory(t.debugName));
    if (data.empty()) {
        const std::lock_guard hold(fresh_lock);
        fresh.push_back({.image = out.image, .part = out.All(), .zero = written});
        return textures.Add(std::move(out));
    }
    std::vector<VkBufferImageCopy> parts;
    uint64_t size = 0;
    const uint32_t texel = BytesPerTexel(t.format);
    for (const auto& s : data) {
        const VkExtent3D there{std::max(1u, t.width >> s.mipLevel), std::max(1u, t.height >> s.mipLevel), t.is3D ? std::max(1u, uint32_t{t.depthOrArraySize} >> s.mipLevel) : 1u};
        parts.push_back({size, 0, 0, {out.Aspect(), s.mipLevel, s.arraySlice, 1}, {}, there});
        size = Up(size + uint64_t(there.width) * there.height * there.depth * texel, 16);
    }
    Copy(size, [&](uint8_t* at) {
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto [width, height, depth] = parts[i].imageExtent;
            const size_t row = size_t(width) * texel;
            uint8_t* to = at + parts[i].bufferOffset;
            for (uint32_t z = 0; z < depth; ++z) {
                const auto* from = static_cast<const uint8_t*>(data[i].data) + size_t(z) * data[i].slicePitch;
                if (data[i].rowPitch == row) { std::memcpy(to, from, row * height); to += row * height; }
                else for (uint32_t y = 0; y < height; ++y, to += row) std::memcpy(to, from + size_t(y) * data[i].rowPitch, row);
            }
        }
    }, [&](VkCommandBuffer l, VkBuffer from) {
        const Use nothing{VK_PIPELINE_STAGE_2_NONE, 0, VK_IMAGE_LAYOUT_UNDEFINED}, copy = ToUse(RHIResourceState::CopyDst, false), ready{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT, VK_IMAGE_LAYOUT_GENERAL};
        const auto before = Turn(out.image, nothing, copy, out.All()), after = Turn(out.image, copy, ready, out.All());
        Wait(l, {}, {&before, 1});
        vkCmdCopyBufferToImage(l, from, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(parts.size()), parts.data());
        Wait(l, {}, {&after, 1});
    });
    return textures.Add(std::move(out));
}

void Device::DestroyTexture(RHITextureHandle h) {
    const auto t = textures.Take(h);
    Later({.image = t.image, .memory = t.memory});
}

uint32_t Device::Take() {
    const std::lock_guard hold(places_lock);
    if (!free_places.empty()) { const uint32_t at = free_places.back(); free_places.pop_back(); return at; }
    if (next_place == kViews) throw std::runtime_error("Vulkan: too many views");
    return next_place++;
}

void Device::Place(View& view, const Buffer& b, uint32_t at) const {
    view.at = at;
    const VkDescriptorBufferInfo all{b.Where(), b.own.buffer ? 0 : b.piece.offset, b.own.buffer ? b.desc.sizeBytes : b.size};
    Place(at, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &all);
}

RHIViewHandle Device::CreateView(const RHIViewDesc& v) {
    View out;
    out.usage = v.usage;
    if (v.buffer.IsValid()) {
        auto& b = buffers[v.buffer];
        if (!b.own.buffer) {   // it gets its place with what is written
            out.buffer = v.buffer;
            const auto h = views.Add(std::move(out));
            b.views.push_back(h);
            return h;
        }
        Place(out, b, Take());
        return views.Add(std::move(out));
    }
    const Tex& t = textures[v.texture];
    const auto r = RangeOf(t.desc, v);
    const bool read = v.usage == RHITextureUsage::ShaderResource, target = v.usage == RHITextureUsage::RenderTarget, depth = v.usage == RHITextureUsage::DepthStencil;
    const VkImageViewUsageCreateInfo only{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, static_cast<VkImageUsageFlags>(read ? VK_IMAGE_USAGE_SAMPLED_BIT : target ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT :
                                                                                                                              depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_STORAGE_BIT)};
    const bool layers = read && v.isArray;
    const VkImageViewCreateInfo m{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &only, 0, t.image, t.desc.is3D ? VK_IMAGE_VIEW_TYPE_3D : layers ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                  ToVulkan(v.format == RHIFormat::Unknown || IsDepth(t.desc.format) ? t.desc.format : v.format), {}, {t.Aspect(), r.mip, read ? r.mips : 1, r.slice, layers ? r.slices : 1}};
    Check(vkCreateImageView(device, &m, nullptr, &out.image), "a view of a picture");
    out.texture = v.texture;
    out.size = {std::max(1u, t.desc.width >> r.mip), std::max(1u, t.desc.height >> r.mip)};
    out.readOnly = v.readOnly;
    if (!target && !depth) {
        const VkDescriptorImageInfo i{VK_NULL_HANDLE, out.image, ToUse(read ? RHIResourceState::ShaderResource : RHIResourceState::UnorderedAccess, IsDepth(t.desc.format)).layout};
        Place(out.at = Take(), read ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &i, nullptr);
    }
    return views.Add(std::move(out));
}

void Device::DestroyView(RHIViewHandle h) {
    const auto v = views.Take(h);
    if (v.image || v.at) Later({.view = v.image, .place = v.at});
}

void* Device::MapBuffer(RHIBufferHandle h, uint64_t size) {
    auto& b = buffers[h];
    Leave(b.piece);
    b.size = Up(std::max<uint64_t>(size, 1), std::max(b.desc.stride, 4u));
    b.piece = Room(b.size, true);
    for (const auto v : b.views) {
        auto& view = views[v];
        if (view.at) Later({.place = view.at});
        Place(view, b, Take());
    }
    return b.piece.at;
}

RHIShaderHandle Device::CreateShader(const RHIShaderDesc& s) {
    const VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, s.bytecodeSize, static_cast<const uint32_t*>(s.bytecode)};
    VkShaderModule module = VK_NULL_HANDLE;
    Check(vkCreateShaderModule(device, &m, nullptr, &module), "a shader");
    { const std::lock_guard hold(shaders_lock); modules.push_back(module); }
    const auto stage = s.stage == RHIShaderStages::Vertex ? VK_SHADER_STAGE_VERTEX_BIT : s.stage == RHIShaderStages::Hull ? VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT : s.stage == RHIShaderStages::Domain ? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT :
                       s.stage == RHIShaderStages::Pixel ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_COMPUTE_BIT;
    return shaders.Add({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, stage, module, "main", nullptr});
}

RHIPipelineHandle Device::CreateGraphicsPipeline(const RHIGraphicsPipelineDesc& p) {
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    for (const auto h : {p.vertexShader, p.hullShader, p.domainShader, p.pixelShader}) if (h.IsValid()) stages.push_back(shaders[h]);
    std::vector<VkVertexInputAttributeDescription> elements;
    for (const auto& e : p.inputElements) elements.push_back({LocationOf(e.semantic + std::to_string(e.semanticIndex)), 0, ToVulkan(e.format), e.byteOffset});
    constexpr VkVertexInputBindingDescription stream{0, 0, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, elements.empty() ? 0u : 1u, &stream, static_cast<uint32_t>(elements.size()), elements.data()};
    constexpr VkPrimitiveTopology all[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST};
    const VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, all[static_cast<int>(p.topology)], VK_FALSE};
    constexpr VkPipelineTessellationStateCreateInfo patches{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, nullptr, 0, 3};
    constexpr VkPipelineViewportStateCreateInfo ports{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, nullptr, 1, nullptr};
    const auto& r = p.rasterizer;
    const VkPipelineRasterizationLineStateCreateInfoEXT ends{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT, nullptr, VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT};
    const VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, square ? &ends : nullptr, 0, !r.depthClip, VK_FALSE, r.fillMode == RHIFillMode::Solid ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE,
                                                        static_cast<VkCullModeFlags>(r.cullMode == RHICullMode::None ? VK_CULL_MODE_NONE : r.cullMode == RHICullMode::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT),
                                                        r.frontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE, r.depthBias != 0 || r.slopeScaledDepthBias != 0, r.depthBias, 0, r.slopeScaledDepthBias, line};
    const VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0, static_cast<VkSampleCountFlagBits>(p.sampleCount), VK_FALSE, 0, nullptr, VK_FALSE, VK_FALSE};
    const bool tested = p.depthStencil.depthEnable && p.depthStencilFormat != RHIFormat::Unknown;
    const VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, nullptr, 0, tested, tested && p.depthStencil.depthWrite, ToCompare(p.depthStencil.depthFunc), VK_FALSE, VK_FALSE, {}, {}, 0, 1};
    const auto& b = p.renderTargetBlend;
    const auto op = [](RHIBlendOp o) { return o == RHIBlendOp::Max ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD; };
    const VkPipelineColorBlendAttachmentState mix{b.blendEnable, ToBlend(b.srcColor), ToBlend(b.dstColor), op(b.colorOp), ToBlend(b.srcAlpha), ToBlend(b.dstAlpha), op(b.alphaOp), 15};
    const VkFormat target = ToVulkan(p.renderTargetFormat);
    const VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_LOGIC_OP_COPY, target ? 1u : 0u, &mix, {}};
    constexpr VkDynamicState open[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    const VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, static_cast<uint32_t>(std::size(open)) - !input.vertexBindingDescriptionCount, open};   // the last one only where there are vertices
    const VkPipelineRenderingCreateInfo into{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, 0, target ? 1u : 0u, &target, ToVulkan(p.depthStencilFormat), VK_FORMAT_UNDEFINED};
    const VkGraphicsPipelineCreateInfo m{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &into, 0, static_cast<uint32_t>(stages.size()), stages.data(), &input, &assembly, p.hullShader.IsValid() ? &patches : nullptr, &ports, &raster,
                                         &samples, &depth, &blend, &dynamic, layout, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    Pipeline out;
    Check(vkCreateGraphicsPipelines(device, cache, 1, &m, nullptr, &out.pipeline), "a way to draw");
    out.vertices = !elements.empty();
    made.push_back(out.pipeline);
    return pipelines.Add(std::move(out));
}

RHIPipelineHandle Device::CreateComputePipeline(const RHIComputePipelineDesc& p) {
    const VkComputePipelineCreateInfo m{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, shaders[p.computeShader], layout, VK_NULL_HANDLE, -1};
    Pipeline out;
    out.compute = true;
    Check(vkCreateComputePipelines(device, cache, 1, &m, nullptr, &out.pipeline), "a way to compute");
    made.push_back(out.pipeline);
    return pipelines.Add(std::move(out));
}

// ---- what the program reads

struct Reading final : IRHIReading {
    Device& d;
    uint32_t width, height, row;
    Memory copy;                    // it stays mapped: this memory is the program's
    uint64_t of = 0;                // the submission that fills it
    Reading(Device& device, RHIFormat format, uint32_t w, uint32_t h) : d(device), width(w), height(h), row(w * BytesPerTexel(format)), copy(d.Bytes(uint64_t(row) * h, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kRead, "read back")) {}
    ~Reading() override { d.Later({.buffer = copy}); }
    void Copy(RHITextureHandle texture) override {
        d.list->CopyOut(d.textures[texture], 0, 0, width, height, copy.buffer);
        of = d.submits;
    }
    const uint8_t* Map(uint32_t& rowPitch, bool wait) override {
        if (d.Reached(d.done) < of) {
            if (!wait) return nullptr;
            d.Until(d.done, of);
        }
        if (d.lost) d.Check(VK_ERROR_DEVICE_LOST, "read back");
        vmaInvalidateAllocation(d.memory, copy.memory, 0, VK_WHOLE_SIZE);
        rowPitch = row;
        return copy.at;
    }
    void Unmap() override {}
};
std::unique_ptr<IRHIReading> Device::CreateReading(RHIFormat format, uint32_t width, uint32_t height) { return std::make_unique<Reading>(*this, format, width, height); }

std::vector<uint8_t> Device::ReadTexture(RHITextureHandle h, uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    const Tex& t = textures[h];
    const uint64_t size = uint64_t(width) * height * BytesPerTexel(t.desc.format);
    const auto copy = Bytes(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, kRead, "read back");
    list->CopyOut(t, x, y, width, height, copy.buffer);
    Later({.buffer = copy});
    const uint64_t of = submits;
    list->End();
    list->Submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    Until(done, of);
    if (lost) Check(VK_ERROR_DEVICE_LOST, "read back");
    vmaInvalidateAllocation(memory, copy.memory, 0, VK_WHOLE_SIZE);
    std::vector<uint8_t> out(copy.at, copy.at + size);
    list->Begin();
    return out;
}

// ---- the list

void CommandList::Begin() {
    const auto finished = d.Reached(d.done);
    now_ = 0;
    while (now_ < allocators_.size() && allocators_[now_].until > finished) ++now_;
    if (now_ == allocators_.size()) {
        Allocator a;
        const VkCommandPoolCreateInfo p{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, d.family};
        d.Check(vkCreateCommandPool(d.device, &p, nullptr, &a.memory), "no memory for the list");
        allocators_.push_back(a);
        const VkCommandBufferAllocateInfo two{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, a.memory, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        VkCommandBuffer lists[2];
        d.Check(vkAllocateCommandBuffers(d.device, &two, lists), "no memory for the list");
        allocators_[now_].first = lists[0];
        allocators_[now_].list = lists[1];
    } else d.Check(vkResetCommandPool(d.device, allocators_[now_].memory, 0), "the list");
    list = allocators_[now_].list;
    constexpr VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    d.Check(vkBeginCommandBuffer(list, &b), "the list");
    Wait(list, {&kEverything, 1}, {});   // for all that was submitted before: so nothing has to know what its state was there
    std::vector<VkWriteDescriptorSet> samplers;
    constexpr VkDescriptorImageInfo built{};   // they are part of the layout
    for (uint32_t i = 0; i < std::size(kSamplers); ++i) samplers.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, kSamplerBinding + i, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &built, nullptr, nullptr});
    for (const auto point : {VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE}) {
        vkCmdBindDescriptorSets(list, point, d.layout, 1, 1, &d.places, 0, nullptr);
        vkCmdPushDescriptorSetKHR(list, point, d.layout, 0, static_cast<uint32_t>(samplers.size()), samplers.data());
    }
    for (auto& p : places_) p = {};
    told_ = -1;
    for (auto& f : blocks_fresh_) f = 0;
    pipeline_ = VK_NULL_HANDLE;
    vertices_ = {};
    pass_ = {};
}
void CommandList::End() {
    Outside();
    d.Check(vkEndCommandBuffer(list), "the list was wrong");
}
void CommandList::Submit(VkSemaphore first, VkSemaphore then) {
    const auto& a = allocators_[now_];
    constexpr VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    d.Check(vkBeginCommandBuffer(a.first, &b), "the list");
    d.MakeReady(a.first);
    d.Check(vkEndCommandBuffer(a.first), "the list was wrong");
    const uint64_t n = d.submits;
    {
        const std::lock_guard hold(d.pages_lock);
        for (const auto& p : d.pages) if (p->until == n) vmaFlushAllocation(d.memory, p->memory, 0, VK_WHOLE_SIZE);
    }
    const VkCommandBufferSubmitInfo lists[] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, a.first, 0}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, a.list, 0}};
    const VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, first, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
    const VkSemaphoreSubmitInfo s[] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, d.done, n, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, then, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0}};
    const VkSubmitInfo2 all{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, first ? 1u : 0u, &w, 2, lists, then ? 2u : 1u, s};
    {
        const std::lock_guard mine(d.queue_lock);
        d.Check(vkQueueSubmit2(d.queue, 1, &all, VK_NULL_HANDLE), "the card was taken away");
    }
    allocators_[now_].until = n;
    d.submits = n + 1;
    if (n > kAhead) d.Until(d.done, n - kAhead);
    d.Collect();
    if (d.lost) d.Check(VK_ERROR_DEVICE_LOST, "the card was taken away");
}
void CommandList::Destroy() { for (const auto& a : allocators_) vkDestroyCommandPool(d.device, a.memory, nullptr); }
uint64_t CommandList::GetSubmitCount() const { return d.submits; }
uint64_t CommandList::GetCompletedCount() const { return d.Reached(d.done); }

void CommandList::SetPipeline(RHIPipelineHandle h) {
    const auto& p = d.pipelines[h];
    if (p.pipeline == pipeline_) return;
    vkCmdBindPipeline(list, p.compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, p.pipeline);
    pipeline_ = p.pipeline;
    if (p.compute) return;
    vertices_.wanted = p.vertices;
    vertices_.told = vertices_.told && p.vertices;
    TellVertices();
}
void CommandList::TellVertices() {
    if (!vertices_.wanted || vertices_.told || !vertices_.buffer) return;
    vkCmdBindVertexBuffers2(list, 0, 1, &vertices_.buffer, &vertices_.from, &vertices_.size, &vertices_.step);
    vertices_.told = true;
}
void CommandList::SetVertexBuffer(uint32_t, RHIBufferHandle buffer, uint32_t stride, uint64_t offset) {   // there is one slot
    const auto& b = d.buffers[buffer];
    vertices_ = {b.Where(), (b.own.buffer ? 0 : b.piece.offset) + offset, (b.own.buffer ? b.desc.sizeBytes : b.size) - offset, stride, vertices_.wanted};
    TellVertices();
}
void CommandList::SetIndexBuffer(RHIBufferHandle buffer, uint64_t offset) {
    const auto& b = d.buffers[buffer];
    vkCmdBindIndexBuffer(list, b.Where(), (b.own.buffer ? 0 : b.piece.offset) + offset, VK_INDEX_TYPE_UINT32);
}
void CommandList::SetViewport(const RHIViewport& v) {
    const VkViewport port{v.x, v.y + v.height, v.width, -v.height, v.minDepth, v.maxDepth};   // upwards, as Direct3D has it
    vkCmdSetViewport(list, 0, 1, &port);
    port_ = {static_cast<uint32_t>(v.x + v.width), static_cast<uint32_t>(v.y + v.height)};
}
void CommandList::SetScissor(const RHIScissorRect& r) {
    const int32_t left = std::max(r.left, 0), top = std::max(r.top, 0);
    const VkRect2D rect{{left, top}, {static_cast<uint32_t>(std::max(r.right - left, 0)), static_cast<uint32_t>(std::max(r.bottom - top, 0))}};
    vkCmdSetScissor(list, 0, 1, &rect);
}
void CommandList::SetBlendFactor(float factor) {
    const float all[4] = {factor, factor, factor, factor};
    vkCmdSetBlendConstants(list, all);
}
void CommandList::SetRootCBV(uint32_t slot, const void* cpuData, uint32_t dataSize) {
    const auto room = d.Room(Up(dataSize, 256), false);
    std::memcpy(room.at, cpuData, dataSize);
    blocks_[slot] = {room.page->buffer, room.offset, Up(dataSize, 256)};
    for (auto& f : blocks_fresh_) f |= 1u << slot;
}
void CommandList::Bind(RHIShaderStages stage, uint32_t slot, std::span<const RHIViewHandle> views) {
    auto& p = places_[stage == RHIShaderStages::Compute];
    for (size_t i = 0; i < views.size(); ++i) p.at[slot + i] = static_cast<uint16_t>(views[i].IsValid() ? d.views[views[i]].at : 0);
    p.fresh = true;
}
void CommandList::Tell(bool compute) {
    if (!compute && !inside_) {
        Render(pass_.color, pass_.depth, color_.view.IsValid(), depth_.view.IsValid());   // BeginRenderPass() left only those of this pass
        inside_ = true;
    }
    if (auto& f = blocks_fresh_[compute]) {
        VkWriteDescriptorSet writes[kConstantSlots];
        uint32_t n = 0;
        for (uint32_t i = 0; i < kConstantSlots; ++i)
            if (f >> i & 1) writes[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1 + i, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &blocks_[i], nullptr};
        vkCmdPushDescriptorSetKHR(list, compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, n, writes);
        f = 0;
    }
    auto& p = places_[compute];
    if (!p.fresh && told_ == compute) return;
    vkCmdPushConstants(list, d.layout, kStages, 0, sizeof p.at, p.at);   // two in each number: the lower half is the even one
    p.fresh = false;
    told_ = compute;
}

void CommandList::Render(RHIViewHandle color, RHIViewHandle depth, bool clearColor, bool clearDepth) {
    VkRenderingAttachmentInfo c{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, z{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea.extent = port_;                            // where nothing but shaders write
    r.layerCount = 1;
    const auto add = [&](RHIViewHandle view, Clear* to, VkRenderingAttachmentInfo& a, VkImageLayout layout) {
        const auto& v = d.views[view];
        a.imageView = v.image;
        a.imageLayout = layout;
        a.loadOp = to ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        a.storeOp = v.readOnly ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        if (to) { a.clearValue = to->to; to->view = {}; }
        r.renderArea.extent = v.size;
    };
    if (color.IsValid()) {
        add(color, clearColor ? &color_ : nullptr, c, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        r.colorAttachmentCount = 1;
        r.pColorAttachments = &c;
    }
    if (depth.IsValid()) {
        add(depth, clearDepth ? &depth_ : nullptr, z, d.views[depth].readOnly ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        r.pDepthAttachment = &z;
    }
    vkCmdBeginRendering(list, &r);
}
void CommandList::Outside() {
    Finish();
    ClearColor();
    ClearDepth();
}
void CommandList::BeginRenderPass(const RHIRenderPassDesc& p) {
    Finish();
    if (color_.view != p.color) ClearColor();
    if (depth_.view != p.depth) ClearDepth();
    pass_ = p;
}
void CommandList::ClearRenderTarget(RHIViewHandle view, const float color[4]) {
    Finish();
    if (color_.view != view) ClearColor();
    color_.view = view;
    const auto format = d.textures[d.views[view].texture].desc.format;
    const bool whole = format == RHIFormat::R32Sint || format == RHIFormat::RGBA32Uint;   // the targets without a fraction
    for (int i = 0; i < 4; ++i) if (whole) color_.to.color.int32[i] = static_cast<int32_t>(color[i]); else color_.to.color.float32[i] = color[i];
}
void CommandList::ClearDepthStencil(RHIViewHandle view, float depth) {
    Finish();
    if (depth_.view != view) ClearDepth();
    depth_.view = view;
    depth_.to.depthStencil = {depth, 0};
}

void CommandList::ResourceBarrier(std::span<const RHIBarrierDesc> barriers) {
    images_.clear();
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    for (const auto& b : barriers) {
        const bool of_buffer = b.buffer.IsValid(), depth = !of_buffer && IsDepth(d.textures[b.texture].desc.format);
        const bool again = b.stateBefore == RHIResourceState::UnorderedAccess && b.stateAfter == RHIResourceState::UnorderedAccess;
        if (b.stateBefore == b.stateAfter && !again) continue;
        const Use from = ToUse(b.stateBefore, depth), to = ToUse(b.stateAfter, depth);
        if (of_buffer || again) {
            if (b.stateBefore == RHIResourceState::Common) continue;   // Begin() has waited for what was there before
            memory.srcStageMask |= from.stage;
            memory.srcAccessMask |= from.access;
            memory.dstStageMask |= to.stage;
            memory.dstAccessMask |= to.access;
            continue;
        }
        const auto& t = d.textures[b.texture];
        auto part = t.All();
        if (b.subresource != kAllSubresources) part = {part.aspectMask, b.subresource % t.desc.mipLevels, 1, b.subresource / t.desc.mipLevels, 1};
        images_.push_back(Turn(t.image, from, to, part));
        if (color_.view.IsValid() && d.views[color_.view].texture == b.texture) { Finish(); ClearColor(); }   // the other clears may come later than this
        if (depth_.view.IsValid() && d.views[depth_.view].texture == b.texture) { Finish(); ClearDepth(); }
    }
    if (!memory.srcStageMask && images_.empty()) return;
    Finish();
    Wait(list, {&memory, memory.srcStageMask ? 1u : 0u}, images_);
}

void CommandList::ResolveTexture(RHITextureHandle src, RHITextureHandle dst) {
    Outside();
    const auto &from = d.textures[src], &to = d.textures[dst];
    const VkImageResolve all{{from.Aspect(), 0, 0, 1}, {}, {to.Aspect(), 0, 0, 1}, {}, {to.desc.width, to.desc.height, 1}};
    vkCmdResolveImage(list, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &all);
}
void CommandList::UpdateBuffer(RHIBufferHandle dst, uint64_t dstOffset, const void* data, uint64_t size) {
    Outside();
    const auto room = d.Room(size, false);
    std::memcpy(room.at, data, size);
    const VkBufferCopy all{room.offset, dstOffset, size};
    vkCmdCopyBuffer(list, room.page->buffer, d.buffers[dst].own.buffer, 1, &all);
}
void CommandList::UpdateTexture(RHITextureHandle dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) {
    Outside();
    const auto& t = d.textures[dst];
    const size_t row = size_t(width) * BytesPerTexel(t.desc.format);
    const auto room = d.Room(row * height, false);
    for (uint32_t i = 0; i < height; ++i) std::memcpy(room.at + i * row, static_cast<const uint8_t*>(data) + size_t(i) * rowPitch, row);
    const VkBufferImageCopy part{room.offset, 0, 0, {t.Aspect(), 0, 0, 1}, {static_cast<int32_t>(x), static_cast<int32_t>(y), 0}, {width, height, 1}};
    vkCmdCopyBufferToImage(list, room.page->buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &part);
}
void CommandList::CopyOut(const Tex& from, uint32_t x, uint32_t y, uint32_t width, uint32_t height, VkBuffer to) {
    Outside();
    const VkBufferImageCopy part{0, 0, 0, {from.Aspect(), 0, 0, 1}, {static_cast<int32_t>(x), static_cast<int32_t>(y), 0}, {width, height, 1}};
    vkCmdCopyImageToBuffer(list, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, 1, &part);
    constexpr VkMemoryBarrier2 read{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
    Wait(list, {&read, 1}, {});
}

// ---- the window

SwapChain::SwapChain(Device& device, const RHISwapChainDesc& desc) : d(device), desc_(desc), window_(static_cast<SDL_Window*>(desc.windowHandle)) {
    if (!SDL_Vulkan_CreateSurface(window_, d.instance, nullptr, &surface_)) throw std::runtime_error(std::string("Vulkan: no picture for the window: ") + SDL_GetError());
    VkBool32 can = VK_FALSE;
    if (d.shows) vkGetPhysicalDeviceSurfaceSupportKHR(d.physical, d.family, surface_, &can);
    if (can) return;
    vkDestroySurfaceKHR(d.instance, std::exchange(surface_, VK_NULL_HANDLE), nullptr);
    SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
}
SwapChain::~SwapChain() {
    End(std::exchange(chain_, VK_NULL_HANDLE));
    if (surface_) vkDestroySurfaceKHR(d.instance, surface_, nullptr);
    if (back_.IsValid()) d.DestroyTexture(back_);
}
void SwapChain::End(VkSwapchainKHR which) {
    { const std::lock_guard mine(d.queue_lock); vkDeviceWaitIdle(d.device); }
    for (const auto s : drawn_) vkDestroySemaphore(d.device, s, nullptr);
    for (const auto& t : turns_) vkDestroySemaphore(d.device, t.free, nullptr);
    drawn_.clear();
    turns_.clear();
    turn_ = 0;
    if (which) vkDestroySwapchainKHR(d.device, which, nullptr);
}
void SwapChain::Make() {   // none while the window has no size
    VkSurfaceCapabilitiesKHR can;
    d.Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d.physical, surface_, &can), "the window is gone");
    size_ = can.currentExtent.width != ~0u ? can.currentExtent
                                           : VkExtent2D{std::clamp(desc_.width, can.minImageExtent.width, can.maxImageExtent.width), std::clamp(desc_.height, can.minImageExtent.height, can.maxImageExtent.height)};
    const auto last = std::exchange(chain_, VK_NULL_HANDLE);
    old_ = false;
    number_ = 0;
    if (!size_.width || !size_.height) return End(last);
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(d.physical, surface_, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    d.Check(vkGetPhysicalDeviceSurfaceFormatsKHR(d.physical, surface_, &count, formats.data()), "the window is gone");
    const auto plain = std::find_if(formats.begin(), formats.end(), [](const auto& f) {
        return f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR && (f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM);
    });
    if (plain == formats.end() || !(can.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) throw std::runtime_error("Vulkan: the window takes none of the known pixel formats");
    vkGetPhysicalDeviceSurfacePresentModesKHR(d.physical, surface_, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(d.physical, surface_, &count, modes.data());
    VkSwapchainCreateInfoKHR m{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    m.surface = surface_;
    m.minImageCount = std::max(can.minImageCount, 3u);      // on the screen, next, and the one that is copied to
    if (can.maxImageCount) m.minImageCount = std::min(m.minImageCount, can.maxImageCount);
    m.imageFormat = plain->format;
    m.imageColorSpace = plain->colorSpace;
    m.imageExtent = size_;
    m.imageArrayLayers = 1;
    m.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    m.preTransform = can.currentTransform;
    m.compositeAlpha = can.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    // Nothing is torn in either. Where the card tells when a picture is seen, Show() waits for that itself: the queue of the system can stand still (GNOME 50 on Wayland does at times), and the program with it.
    m.presentMode = d.tells && std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end() ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    m.clipped = VK_TRUE;
    m.oldSwapchain = last;
    const VkResult made = vkCreateSwapchainKHR(d.device, &m, nullptr, &chain_);
    End(last);
    d.Check(made, "no picture for the window");
    vkGetSwapchainImagesKHR(d.device, chain_, &count, nullptr);
    pictures_.resize(count);
    vkGetSwapchainImagesKHR(d.device, chain_, &count, pictures_.data());
    constexpr VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    drawn_.resize(count);
    turns_.resize(count + 1);
    for (auto& one : drawn_) d.Check(vkCreateSemaphore(d.device, &s, nullptr, &one), "no memory");
    for (auto& t : turns_) d.Check(vkCreateSemaphore(d.device, &s, nullptr, &t.free), "no memory");
}
RHITextureHandle SwapChain::GetCurrentBackBuffer() {
    if (!back_.IsValid()) back_ = d.CreateTexture({.width = desc_.width, .height = desc_.height, .format = desc_.format, .usage = RHITextureUsage::RenderTarget, .clearColor = {0, 0, 0, 1}, .debugName = "the window"}, {});
    return back_;
}
void SwapChain::Resize(uint32_t width, uint32_t height) {
    if (back_.IsValid()) d.DestroyTexture(std::exchange(back_, {}));
    carried_.reset();
    desc_.width = width;
    desc_.height = height;
    old_ = true;
}
long SwapChain::Present(uint32_t) {   // the program has drawn with lists that were submitted, and its picture is in the state Present
    const bool seen = surface_ ? Show() : Carry();
    return seen ? 0 : 1;   // 1: nobody sees the window
}
bool SwapChain::Carry() {
    SDL_Surface* to = SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN ? nullptr : SDL_GetWindowSurface(window_);
    if (!to) return false;
    if (!carried_) carried_ = d.CreateReading(desc_.format, desc_.width, desc_.height);
    carried_->Copy(GetCurrentBackBuffer());
    d.list->End();
    d.list->Execute();
    d.list->Begin();
    uint32_t pitch = 0;
    const auto* from = carried_->Map(pitch, true);
    const int w = std::min(static_cast<int>(desc_.width), to->w), h = std::min(static_cast<int>(desc_.height), to->h);
    SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_RGBA32, from, static_cast<int>(pitch), to->format, to->pixels, to->pitch);
    return SDL_UpdateWindowSurface(window_);
}
bool SwapChain::Show() {
    uint32_t at = 0;
    Turn* now = nullptr;
    if (!(SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN))
        for (int tries = 0; tries < 3 && !now; ++tries) {
            if (old_ || !chain_) Make();
            if (!chain_) break;
            auto& t = turns_[turn_];
            d.Until(d.done, t.until);
            const VkResult r = vkAcquireNextImageKHR(d.device, chain_, 500'000'000, t.free, VK_NULL_HANDLE, &at);   // a window that nobody sees may keep its pictures
            if (r == VK_TIMEOUT || r == VK_NOT_READY) break;
            if (r == VK_ERROR_OUT_OF_DATE_KHR) { old_ = true; continue; }
            d.Check(r, "no picture for the window");
            old_ = r == VK_SUBOPTIMAL_KHR;
            now = &t;
        }
    if (!now) return false;
    turn_ = (turn_ + 1) % turns_.size();

    const auto& from = d.textures[GetCurrentBackBuffer()];
    const Use nothing{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED}, copy = ToUse(RHIResourceState::CopyDst, false), shown{VK_PIPELINE_STAGE_2_NONE, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    constexpr VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const auto before = uz::Turn(pictures_[at], nothing, copy, whole), after = uz::Turn(pictures_[at], copy, shown, whole);
    Wait(d.list->list, {}, {&before, 1});
    constexpr VkImageSubresourceLayers all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const auto corner = [](uint32_t width, uint32_t height) { return VkOffset3D{static_cast<int32_t>(width), static_cast<int32_t>(height), 1}; };
    const VkImageBlit b{all, {{}, corner(desc_.width, desc_.height)}, all, {{}, corner(size_.width, size_.height)}};   // puts red and blue where the window wants them
    vkCmdBlitImage(d.list->list, from.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, pictures_[at], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, desc_.width == size_.width && desc_.height == size_.height ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    Wait(d.list->list, {}, {&after, 1});
    now->until = d.submits;
    const uint64_t of = now->until;
    d.list->End();
    d.list->Submit(now->free, drawn_[at]);
    d.list->Begin();

    if (d.tells && number_) vkWaitForPresentKHR(d.device, chain_, number_, 100'000'000);   // the one before is seen first, and none is left out; no longer: the window may just have been covered
    ++number_;
    const VkPresentIdKHR id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &number_};
    const VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, d.tells ? &id : nullptr, 1, &drawn_[at], 1, &chain_, &at, nullptr};
    VkResult r;
    {
        const std::lock_guard mine(d.queue_lock);
        r = vkQueuePresentKHR(d.queue, &p);
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) old_ = true;
    else d.Check(r, "the window");
    d.Until(d.done, std::exchange(before_, of));
    return true;
}

}  // namespace

std::unique_ptr<IRHIDevice> CreateRHIDevice(const RHIDeviceDesc& desc) { return std::make_unique<Device>(desc); }

}  // namespace uz
