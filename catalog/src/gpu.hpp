// The card as the catalogue draws with it, over the seam of rhi/: things that go when nobody holds them any more, and a list that remembers what is bound and finds out by itself, at each draw, which
// pipeline that needs and what has to be made ready (barriers). The same for both backends.
#pragma once
#include "rhi/rhi.hpp"

#include <atomic>
#include <cstring>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <utility>

namespace catalog::gpu {

using Format = uz::RHIFormat;
using Raster = uz::RHIRasterizerDesc;
using Depth = uz::RHIDepthStencilDesc;
using Blend = uz::RHIBlendDesc;
using Topology = uz::RHIPrimitiveTopology;
using uz::RHIBlendFactor, uz::RHIBlendOp, uz::RHICompareFunc, uz::RHICullMode, uz::RHIFillMode;
using Usage = uz::RHITextureUsage;

struct Code { const void* dxbc; std::size_t dxbc_size; const void* dxil; std::size_t dxil_size; };   // one shader for both backends

class Counted {
public:
    Counted() = default;
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;
    virtual ~Counted() = default;
    void hold() { count_.fetch_add(1, std::memory_order_relaxed); }
    void leave() { if (count_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }

private:
    std::atomic<int> count_{0};
};

template <class T> class Ref {
public:
    Ref() = default;
    Ref(std::nullptr_t) {}
    Ref(T* p) : p_(p) { if (p_) p_->hold(); }
    Ref(const Ref& o) : Ref(o.p_) {}
    Ref(Ref&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    ~Ref() { if (p_) p_->leave(); }
    Ref& operator=(Ref o) noexcept { std::swap(p_, o.p_); return *this; }
    void reset() { *this = Ref(); }
    T* get() const { return p_; }
    operator T*() const { return p_; }
    T* operator->() const { return p_; }

private:
    T* p_ = nullptr;
};

class Device;

class Texture : public Counted {
public:
    ~Texture() override;
    const uz::RHITextureDesc& desc() const { return desc_; }

private:
    friend class Device;
    friend class Context;
    friend class Window;
    Device* device_ = nullptr;
    uz::RHITextureHandle handle_;
    uz::RHITextureDesc desc_;
    bool own_ = true;
    std::vector<uz::RHIResourceState> states_{uz::RHIResourceState::Common};   // one for all its parts, or one for each
};

class Buffer : public Counted {
public:
    ~Buffer() override;
    std::uint64_t size() const { return desc_.sizeBytes; }

private:
    friend class Device;
    friend class Context;
    Device* device_ = nullptr;
    uz::RHIBufferHandle handle_;                                   // not valid: constants, they go with the list
    uz::RHIBufferDesc desc_;
    std::vector<std::uint8_t> constants_;
    unsigned version_ = 1;
    uz::RHIResourceState state_ = uz::RHIResourceState::Common;
    std::uint64_t state_of_ = 0;                                   // the submission it was in that state: afterwards it is in none
};

class View : public Counted {
public:
    ~View() override;
    Texture* texture() const { return texture_; }

private:
    friend class Device;
    friend class Context;
    Device* device_ = nullptr;
    uz::RHIViewHandle handle_;
    Ref<Texture> texture_;
    Ref<Buffer> buffer_;
    Usage usage_ = Usage::None;
    Format format_ = Format::Unknown;
    bool read_only_ = false;
    std::uint32_t mip_ = 0, mips_ = 1, slice_ = 0, slices_ = 1;
    bool touches(const View& o) const;
};

class Shader : public Counted {
private:
    friend class Device;
    friend class Context;
    uz::RHIShaderHandle handle_;
};

class Layout : public Counted {
private:
    friend class Device;
    friend class Context;
    std::vector<uz::RHIInputElementDesc> elements_;
    std::uint32_t number_ = 0;
};

struct Part { std::uint32_t mip = 0, mips = 0, slice = 0, slices = 0; bool array = false; };   // of a texture; 0 of the counts: all

class Context;

class Device {   // everything by any thread, but what is drawn
public:
    explicit Device(const uz::RHIDeviceDesc& desc);
    ~Device();
    Context& context() { return *context_; }
    uz::IRHIDevice& rhi() const { return *rhi_; }

    Ref<Texture> texture(uz::RHITextureDesc desc, std::span<const uz::RHISubresourceData> data = {});
    Ref<View> view(Texture* of, Usage usage, Part part = {}, Format format = Format::Unknown, bool read_only = false);
    Ref<View> view(Buffer* of, Usage usage = Usage::ShaderResource);
    Ref<Buffer> constants(std::size_t bytes);
    Ref<Buffer> buffer(std::size_t bytes, uz::RHIBufferUsage usage, const void* data, std::uint32_t stride = 0, const char* name = "a buffer");       // on the card; changed with Context::update()
    Ref<Buffer> written(std::size_t bytes, uz::RHIBufferUsage usage, std::uint32_t stride = 0);   // by the program, as a whole and often: Context::write()
    Ref<Shader> shader(const Code& code, uz::RHIShaderStages stage, const char* name);
    Ref<Layout> layout(std::initializer_list<uz::RHIInputElementDesc> elements);

private:
    std::unique_ptr<uz::IRHIDevice> rhi_;
    std::unique_ptr<Context> context_;
    std::atomic<std::uint32_t> layouts_{0};
};

struct Bound {   // what the next draw is made with
    struct Key {   // of a pipeline
        std::uint32_t vs = 0, hs = 0, ds = 0, ps = 0, layout = 0;
        float bias = 0, slope = 0;
        Topology topology{};
        RHICullMode cull{}; RHIFillMode filled{}; bool counter = true, clip = true;
        bool depth = true, deep = true; RHICompareFunc compare = RHICompareFunc::LessEqual;
        bool blend = false; RHIBlendFactor from = RHIBlendFactor::One, to = RHIBlendFactor::Zero; RHIBlendOp op{}; RHIBlendFactor from_alpha = RHIBlendFactor::One, to_alpha = RHIBlendFactor::Zero; RHIBlendOp op_alpha{};
        Format color = Format::Unknown, stencil = Format::Unknown;
        std::uint8_t samples = 1;
        std::uint8_t none[2]{};
        bool operator==(const Key& o) const { return !std::memcmp(this, &o, sizeof o); }
    };
    static_assert(sizeof(Key) == 48);
    Key key_;
    Ref<Layout> layout_;
    Ref<Shader> vs_, hs_, ds_, ps_, cs_;
    float factor_ = 1;
    uz::RHIViewport port_;
    uz::RHIScissorRect scissor_{0, 0, 16384, 16384};
    Ref<Buffer> vertices_, indices_, constants_[uz::kConstantSlots];
    std::uint32_t stride_ = 0;
    struct Slots { Ref<View> at[uz::kResourceSlots]; std::uint32_t fresh = ~0u, used = 0; } slots_[2];   // drawing, computing; fresh: not told yet
    Ref<View> writes_[uz::kWriteSlots], pixel_write_;
    unsigned pixel_slot_ = 0;
    Ref<View> color_, depth_;
};

class Context : Bound {   // by the drawing thread only
public:
    explicit Context(Device& device);

    // what stays bound until it is changed
    void layout(Layout* layout) { change(key_.layout, layout ? layout->number_ : 0); layout_ = layout; }
    void vertices(Buffer* buffer, std::uint32_t stride);
    void indices(Buffer* buffer);
    void topology(Topology t) { change(key_.topology, t); }
    void vertex_shader(Shader* s) { change(key_.vs, s ? s->handle_.index + 1 : 0); vs_ = s; }
    void hull_shader(Shader* s) { change(key_.hs, s ? s->handle_.index + 1 : 0); hs_ = s; }
    void domain_shader(Shader* s) { change(key_.ds, s ? s->handle_.index + 1 : 0); ds_ = s; }
    void pixel_shader(Shader* s) { change(key_.ps, s ? s->handle_.index + 1 : 0); ps_ = s; }
    void compute_shader(Shader* s) { cs_ = s; }
    void raster(const Raster& r);
    void depth(const Depth& d);
    void blend(const Blend& b, float factor = 1);
    void viewport(float x, float y, float width, float height);
    void viewport(int width, int height) { viewport(0, 0, static_cast<float>(width), static_cast<float>(height)); }
    void scissor(int left, int top, int right, int bottom);
    void constants(unsigned slot, std::initializer_list<Buffer*> buffers);                       // for all shaders
    void resources(unsigned slot, std::span<View* const> views) { bind(false, slot, views); }   // for the shaders that draw
    void resources(unsigned slot, std::initializer_list<View*> views) { bind(false, slot, {views.begin(), views.size()}); }
    void no_resources(unsigned slot, unsigned count);
    void compute_resources(unsigned slot, std::span<View* const> views) { bind(true, slot, views); }
    void compute_resources(unsigned slot, std::initializer_list<View*> views) { bind(true, slot, {views.begin(), views.size()}); }
    void no_compute_resources(unsigned slot, unsigned count);
    void compute_writes(unsigned slot, std::initializer_list<View*> views);
    void compute_writes(unsigned slot, std::span<View* const> views);
    void no_compute_writes();
    void targets(View* color, View* depth = nullptr);          // what is bound to be read of them is not bound any more
    void no_targets() { targets(nullptr); }
    void pixel_writes(unsigned slot, View* view);               // in place of targets
    void reset();                                               // nothing is bound

    void clear(View* color, const float (&to)[4]);
    void clear_depth(View* depth);
    void draw(std::uint32_t count, std::uint32_t instances = 1);
    void draw_indexed(std::uint32_t count, std::uint32_t instances, std::uint32_t first, std::int32_t base);
    void dispatch(std::uint32_t x, std::uint32_t y, std::uint32_t z);
    void resolve(Texture* to, Texture* from);
    void generate_mips(View* view);                             // of all it shows

    void write(Buffer* buffer, const void* data, std::size_t bytes);   // of constants() and written()
    void* begin_write(Buffer* buffer, std::size_t bytes);
    void end_write(Buffer* buffer);
    void update(Buffer* buffer, std::size_t first, const void* data, std::size_t bytes);   // of buffer()
    void update(Texture* texture, int x, int y, int width, int height, const void* data, std::uint32_t row);
    std::vector<std::uint8_t> read(Texture* texture, int x, int y, int width, int height);   // waits for the card

    void flush();                                               // what was drawn goes to the card
    void finish();                                              // and is done: what nobody holds any more is gone from it

private:
    friend class Window;
    friend class Device;
    struct Hash { std::size_t operator()(const Key& k) const; };

    template <class T> void change(T& at, T to) { if (at != to) { at = to; pipeline_new_ = true; } }
    void bind(bool compute, unsigned slot, std::span<View* const> views);
    void want(Texture& t, std::uint32_t mip, std::uint32_t mips, std::uint32_t slice, std::uint32_t slices, uz::RHIResourceState state);
    void want(Buffer& b, uz::RHIResourceState state);
    void want(const View& v);
    void ready();                                               // the barriers that were wanted
    void send_outputs();
    void prepare();
    void prepare_compute();
    void send_constants();
    void send(bool compute);
    void forget();                                              // the list is new: all is told again
    void ended_drawing();

    Device& device_;
    uz::IRHICommandList& list_;
    unsigned sent_[uz::kConstantSlots]{};                       // the version of the constants the list has
    bool pipeline_new_ = true, port_new_ = true, scissor_new_ = true, factor_new_ = true, vertices_new_ = true, indices_new_ = true, targets_new_ = true, check_ = true, writes_new_ = true;
    std::vector<uz::RHIBarrierDesc> barriers_;
    std::unordered_map<Key, uz::RHIPipelineHandle, Hash> pipelines_;
    std::unordered_map<std::uint32_t, uz::RHIPipelineHandle> compute_;
    Ref<Shader> vs_smaller_, ps_smaller_;
    int draws_ = 0;                                             // since the last submission
};

class Window {   // the pictures of a window
public:
    Window(Device& device, void* window, int width, int height);
    ~Window();
    View* picture();                                            // the one to draw into now
    long present(int screens);                                  // what the system says to it
    void resize(int width, int height);

private:
    Device& device_;
    std::unique_ptr<uz::IRHISwapChain> chain_;
    std::vector<Ref<View>> views_;
};

}  // namespace catalog::gpu
