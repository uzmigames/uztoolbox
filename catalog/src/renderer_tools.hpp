// What renderer.cpp (the studio) and renderer_day.cpp (out of doors) share: the buffers both fill and the states they draw with.
#pragma once
#include "fall.hpp"
#include "renderer.hpp"

#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace catalog {

inline constexpr int kSamples = 4;
inline constexpr float kUnpainted = .32f;   // mid grey: near white burns out under the studio's key and hides the form
enum Pass : unsigned { PassLit, PassBehindWire, PassWire, PassShadow, PassContact, PassCast, PassFirst, PassDay, PassUnder, PassThin, PassOver, PassOpen, PassBacks, PassDayBacks };   // PassCast: from both sides; PassFirst: the depth of PassDay alone; PassUnder, PassThin: skin alone, the light that goes into it, and where the lamp sees it; PassOver: what is blended, after everything of PassLit; PassOpen: the depth of PassLit alone

struct FrameData {
    DirectX::XMFLOAT4X4 view_proj, light;
    DirectX::XMFLOAT3 key_dir; float key;
    DirectX::XMFLOAT3 view_dir; float sky;
    float floor_fill, normal_bias, shadow_bias, shadow_texel;
    DirectX::XMFLOAT4 floor_rect;
    DirectX::XMFLOAT4 skin_spread{0, 0, 1, 0};
    DirectX::XMFLOAT4 gather{0, 0, 0, 0};   // of one small lamp of a studio (renderer_studio.cpp)
    DirectX::XMFLOAT4 bands{1, 1, 1, 0}, lamp{0, 0, 0, 0};
};
struct ObjectData {
    DirectX::XMFLOAT4 color{1, 1, 1, 1};
    DirectX::XMFLOAT3 emissive{0, 0, 0}; float cutoff = 0;
    float metallic = 0, roughness = 1; unsigned maps = 0, bone_base = 0;
    DirectX::XMFLOAT4 line{0, 0, 0, 0};
    unsigned hues[4]{}; float middles[4]{};   // hue.hlsli
    float relief[4]{}; unsigned relief_of[4]{};   // relief.hlsli
};

constexpr unsigned kSkin = 32, kTiled = 64, kEye = 128, kHair = 256, kStrand = 4096, kOver = 8192, kMembrane = 16384, kFabric = 32768, kDye = 65536;   // MAP_SKIN and those after it in shaders.hlsl, beside the maps in ObjectData::maps

constexpr unsigned kLeaf = 512;   // MAP_LEAF of leaf.hlsli, for the mode "render" alone

inline constexpr gpu::Raster cull_back_{}, cull_front_{.cullMode = gpu::RHICullMode::Front}, cull_none_{.cullMode = gpu::RHICullMode::None};   // glTF faces turn counter-clockwise
inline constexpr gpu::Raster behind_{.cullMode = gpu::RHICullMode::None, .depthBias = 64, .slopeScaledDepthBias = 1.5f}, wire_{.cullMode = gpu::RHICullMode::None, .fillMode = gpu::RHIFillMode::Wireframe};
inline constexpr gpu::Blend opaque_{};
inline constexpr gpu::Blend over_{true, gpu::RHIBlendFactor::SrcAlpha, gpu::RHIBlendFactor::InvSrcAlpha, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::Zero, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add};
inline constexpr gpu::Blend glazed_{true, gpu::RHIBlendFactor::SrcAlpha, gpu::RHIBlendFactor::InvSrcAlpha, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::InvSrcAlpha, gpu::RHIBlendOp::Add};   // the same, and the picture is covered where it lies
inline constexpr gpu::Blend darkest_{true, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Max, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Max};
inline constexpr gpu::Blend mix_{true, gpu::RHIBlendFactor::Constant, gpu::RHIBlendFactor::InvConstant, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::Zero, gpu::RHIBlendOp::Add};
inline constexpr gpu::Depth depth_on_{}, depth_read_{.depthWrite = false}, depth_off_{.depthEnable = false, .depthWrite = false};

inline std::uint16_t levels_of(int width, int height) { return static_cast<std::uint16_t>(std::bit_width(static_cast<unsigned>(width > height ? width : height))); }   // down to one texel
inline uz::RHITextureDesc picture_of(int width, int height, gpu::Format format, gpu::Usage usage, const char* name) {
    return {.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .format = format, .usage = usage, .debugName = name};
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
