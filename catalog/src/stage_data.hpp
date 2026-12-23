// What stage.cpp and stage_light.cpp both tell the shaders of stage.hlsl.
#pragma once
#include "stage.hpp"

#include <DirectXPackedVector.h>

#include <stdexcept>

namespace catalog {

inline constexpr int kSamples = 4, kVertex = 40, kPart = 64;
inline constexpr float kFrame = 36, kGround = .05f, kClosest = .25f;   // millimetres; metres
inline constexpr const char* kKinds[] = {"model", "prop", "rock basalt", "rock stone", "crust", "melt", "standin", "ember", "ash"};   // as in stage.hlsl

struct FrameData {
    DirectX::XMFLOAT4X4 view_proj;
    DirectX::XMFLOAT3 eye; float fog;
    DirectX::XMFLOAT3 fog_colour; float round_mips;
    DirectX::XMFLOAT4 matt[9], steep, lens, finish, cube, melt_edge;
};
struct DrawData { unsigned kind = 0, first = 0, live = 0; float share = 1; DirectX::XMFLOAT4 size{}; int chosen = 0; float pad[3]{}; };

inline void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("Direct3D: ") + what);
}

inline Com<ID3D11Buffer> buffer(ID3D11Device* device, std::size_t bytes, UINT bind, const void* data, UINT misc = 0, UINT stride = 0) {
    const D3D11_BUFFER_DESC d{static_cast<UINT>(bytes), data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT, bind, 0, misc, stride};
    const D3D11_SUBRESOURCE_DATA from{data, 0, 0};
    Com<ID3D11Buffer> out;
    check(device->CreateBuffer(&d, data ? &from : nullptr, &out), "no memory for the set");
    return out;
}

}  // namespace catalog
