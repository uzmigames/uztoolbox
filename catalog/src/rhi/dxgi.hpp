// What both backends share: the formats of the seam in the words of DXGI, a list of things by handle, and errors.
#pragma once
#include "rhi.hpp"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <deque>
#include <mutex>
#include <stdexcept>

namespace uz {

template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

constexpr bool IsDepth(RHIFormat f) { return f == RHIFormat::D16Unorm || f == RHIFormat::D32Float; }
constexpr DXGI_FORMAT ToDxgi(RHIFormat f) {
    switch (f) {
        case RHIFormat::R8Unorm: return DXGI_FORMAT_R8_UNORM;
        case RHIFormat::RG8Unorm: return DXGI_FORMAT_R8G8_UNORM;
        case RHIFormat::RGBA8Unorm: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case RHIFormat::RGBA8Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case RHIFormat::RG16Float: return DXGI_FORMAT_R16G16_FLOAT;
        case RHIFormat::RGBA16Float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case RHIFormat::R32Float: return DXGI_FORMAT_R32_FLOAT;
        case RHIFormat::RG32Float: return DXGI_FORMAT_R32G32_FLOAT;
        case RHIFormat::RGB32Float: return DXGI_FORMAT_R32G32B32_FLOAT;
        case RHIFormat::RGBA32Float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case RHIFormat::D16Unorm: return DXGI_FORMAT_D16_UNORM;
        case RHIFormat::D32Float: return DXGI_FORMAT_D32_FLOAT;
        case RHIFormat::RG16Unorm: return DXGI_FORMAT_R16G16_UNORM;
        case RHIFormat::RGBA16Unorm: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case RHIFormat::RGBA16Snorm: return DXGI_FORMAT_R16G16B16A16_SNORM;
        case RHIFormat::RGBA16Uint: return DXGI_FORMAT_R16G16B16A16_UINT;
        case RHIFormat::RGBA8Uint: return DXGI_FORMAT_R8G8B8A8_UINT;
        case RHIFormat::RG11B10Float: return DXGI_FORMAT_R11G11B10_FLOAT;
        case RHIFormat::R32Sint: return DXGI_FORMAT_R32_SINT;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}
inline DXGI_FORMAT ResourceFormat(const RHITextureDesc& d) {
    if (HasFlag(d.usage, RHITextureUsage::DepthStencil) && HasFlag(d.usage, RHITextureUsage::ShaderResource)) return d.format == RHIFormat::D16Unorm ? DXGI_FORMAT_R16_TYPELESS : DXGI_FORMAT_R32_TYPELESS;
    return d.alsoSrgb ? DXGI_FORMAT_R8G8B8A8_TYPELESS : ToDxgi(d.format);
}
inline DXGI_FORMAT ViewFormat(const RHITextureDesc& of, const RHIViewDesc& v) {
    if (v.usage == RHITextureUsage::ShaderResource && IsDepth(of.format)) return of.format == RHIFormat::D16Unorm ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT;
    return ToDxgi(v.format == RHIFormat::Unknown ? of.format : v.format);
}
struct Range { uint32_t mip, mips, slice, slices; };
inline Range RangeOf(const RHITextureDesc& t, const RHIViewDesc& v) {
    const uint32_t layers = t.is3D ? 1 : t.depthOrArraySize;
    return {v.mipLevel, v.mipLevels ? uint32_t{v.mipLevels} : uint32_t{t.mipLevels} - v.mipLevel, v.arraySlice, v.arraySize ? uint32_t{v.arraySize} : layers - v.arraySlice};
}

template <class T, class Handle> class Pool {   // by any thread; a place never moves
public:
    Handle Add(T&& thing) {
        const std::lock_guard hold(lock_);
        uint32_t at;
        if (free_.empty()) {
            at = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
        } else { at = free_.back(); free_.pop_back(); }
        slots_[at].thing = std::move(thing);
        slots_[at].used = true;
        return {at, slots_[at].generation};
    }
    T& operator[](Handle h) {
        const std::lock_guard hold(lock_);
        if (h.index >= slots_.size() || slots_[h.index].generation != h.generation || !slots_[h.index].used) throw std::logic_error("the graphics interface was given something that is gone");
        return slots_[h.index].thing;
    }
    T Take(Handle h) {
        T& at = (*this)[h];
        const std::lock_guard hold(lock_);
        T out = std::move(at);
        at = T{};
        ++slots_[h.index].generation;
        slots_[h.index].used = false;
        free_.push_back(h.index);
        return out;
    }

private:
    struct Slot { T thing{}; uint32_t generation = 1; bool used = false; };
    std::mutex lock_;
    std::deque<Slot> slots_;
    std::vector<uint32_t> free_;
};

struct Checked {   // a base of both devices
    void (*onError)(long, const char*) = nullptr;
    void Check(HRESULT hr, const std::string& what) const {
        if (SUCCEEDED(hr)) return;
        if (onError) onError(hr, what.c_str());
        throw std::runtime_error("Direct3D: " + what);
    }
};
inline std::string NoMemory(const char* name) { return std::string("no memory for ") + name; }

std::unique_ptr<IRHIDevice> CreateDX11Device(const RHIDeviceDesc& desc);
std::unique_ptr<IRHIDevice> CreateDX12Device(const RHIDeviceDesc& desc);

}  // namespace uz
