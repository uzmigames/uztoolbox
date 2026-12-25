// What renderer.cpp (the studio) and renderer_day.cpp (out of doors) share: the buffers both fill and small Direct3D helpers.
#pragma once
#include "fall.hpp"
#include "renderer.hpp"

#include <cmath>
#include <cstring>
#include <stdexcept>

namespace catalog {

inline constexpr int kSamples = 4;
inline constexpr float kUnpainted = .32f;   // mid grey: near white burns out under the studio's key and hides the form
enum Pass : unsigned { PassLit, PassBehindWire, PassWire, PassShadow, PassContact, PassCast, PassFirst, PassDay };   // PassCast: from both sides; PassFirst: the depth of PassDay alone

struct FrameData {
    DirectX::XMFLOAT4X4 view_proj, light;
    DirectX::XMFLOAT3 key_dir; float key;
    DirectX::XMFLOAT3 view_dir; float sky;
    float floor_fill, normal_bias, shadow_bias, shadow_texel;
    DirectX::XMFLOAT4 floor_rect;
};
struct ObjectData {
    DirectX::XMFLOAT4 color{1, 1, 1, 1};
    DirectX::XMFLOAT3 emissive{0, 0, 0}; float cutoff = 0;
    float metallic = 0, roughness = 1; UINT maps = 0, bone_base = 0;
    DirectX::XMFLOAT4 line{0, 0, 0, 0};
};

constexpr UINT kSkin = 32, kTiled = 64, kEye = 128, kHair = 256;   // MAP_SKIN and those after it in shaders.hlsl, beside the maps in ObjectData::maps; skin is for the mode "render" alone

constexpr UINT kLeaf = 512;   // MAP_LEAF of leaf.hlsli, for the mode "render" alone

inline void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        fall::card(hr, what);
        throw std::runtime_error(std::string("Direct3D: ") + what);
    }
}

template <class T> void put(ID3D11DeviceContext* context, ID3D11Buffer* buffer, const T* data, std::size_t count) {
    D3D11_MAPPED_SUBRESOURCE at{};
    check(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &at), "cannot write a buffer");
    std::memcpy(at.pData, data, count * sizeof(T));
    context->Unmap(buffer, 0);
}

inline Com<ID3D11Buffer> buffer(ID3D11Device* device, std::size_t bytes, UINT bind, const void* data, UINT misc = 0, UINT stride = 0) {
    D3D11_BUFFER_DESC d{static_cast<UINT>(bytes), data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DYNAMIC, bind,
                        data ? 0u : D3D11_CPU_ACCESS_WRITE, misc, stride};
    const D3D11_SUBRESOURCE_DATA from{data, 0, 0};
    Com<ID3D11Buffer> out;
    check(device->CreateBuffer(&d, data ? &from : nullptr, &out), "no memory for a buffer");
    return out;
}

inline DirectX::XMFLOAT3 camera_direction(const Camera& c) {   // from the target to the camera
    return {std::sin(c.yaw) * std::cos(c.pitch), std::sin(c.pitch), std::cos(c.yaw) * std::cos(c.pitch)};
}
inline DirectX::XMVECTOR to_world(const Camera& c, float x, float y, float z) {   // a direction given in camera space
    using namespace DirectX;
    const auto back = camera_direction(c);
    const XMVECTOR b = XMLoadFloat3(&back), right = XMVectorSet(std::cos(c.yaw), 0, -std::sin(c.yaw), 0), up = XMVector3Cross(b, right);
    return XMVector3Normalize(right * x + up * y + b * z);
}

}  // namespace catalog
