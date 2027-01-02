// What both backends of Direct3D share: the formats of the seam in the words of DXGI, and errors.
#pragma once
#include "things.hpp"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <stdexcept>

namespace uz {

template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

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
        case RHIFormat::RGBA32Uint: return DXGI_FORMAT_R32G32B32A32_UINT;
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
struct Checked {   // a base of both devices
    void (*onError)(long, const char*) = nullptr;
    void Check(HRESULT hr, const std::string& what) const {
        if (SUCCEEDED(hr)) return;
        if (onError) onError(hr, what.c_str());
        throw std::runtime_error("Direct3D: " + what);
    }
};
std::unique_ptr<IRHIDevice> CreateDX11Device(const RHIDeviceDesc& desc);
std::unique_ptr<IRHIDevice> CreateDX12Device(const RHIDeviceDesc& desc);

}  // namespace uz
