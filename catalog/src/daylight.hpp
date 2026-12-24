// What both kinds of daylight share, that of renderer_day.cpp and that of the scenes that are lit like a photograph (renderer_photo.cpp): the air, and maps of depth.
#pragma once
#include "model.hpp"

#include <algorithm>
#include <cmath>

namespace catalog::daylight {
using namespace DirectX;

struct Air {
    float height, width;        // of the sun: degrees above the horizon; the tangent of half the angle it is wide
    float power, haze;          // before the air took its part; dust and damp in the air, 1: a very clear day
    float cover;                // of clouds, 0 to 1
    XMFLOAT3 closed;            // the sky overhead behind closed clouds; then there is no sun
    float exposure;
};

// The air round the earth: one bounce of the sunlight, worked out along the way, and a share for all the later ones. Metres; Bruneton's numbers for what the air takes.
constexpr float kEarthRadius = 6360e3f, kAirRadius = 6420e3f;
inline XMVECTOR XM_CALLCONV taken(FXMVECTOR at, float haze, XMVECTOR& thrown_air, float& thrown_dust) {   // by a metre of air; and what of it is thrown another way
    const float high = std::max(0.f, XMVectorGetX(XMVector3Length(at)) - kEarthRadius);
    const float air = std::exp(-high / 8000), dust = std::exp(-high / 1200) * haze, ozone = std::max(0.f, 1 - std::abs(high - 25000) / 15000);
    thrown_air = XMVectorSet(5.802e-6f, 13.558e-6f, 33.1e-6f, 0) * air;
    thrown_dust = 3.996e-6f * dust;
    return thrown_air + XMVectorReplicate(4.44e-6f * dust) + XMVectorSet(.65e-6f, 1.881e-6f, .085e-6f, 0) * ozone;
}
inline float XM_CALLCONV way_out(FXMVECTOR at, FXMVECTOR way) {
    const float b = XMVectorGetX(XMVector3Dot(at, way)), c = XMVectorGetX(XMVector3Dot(at, at)) - kAirRadius * kAirRadius;
    return -b + std::sqrt(std::max(0.f, b * b - c));
}
inline XMVECTOR XM_CALLCONV let_through(FXMVECTOR at, FXMVECTOR way, float haze) {
    constexpr int steps = 10;
    const float far_ = way_out(at, way);
    XMVECTOR sum = XMVectorZero(), air;
    float dust;
    for (int i = 0; i < steps; ++i) {
        const float a = static_cast<float>(i) / steps, b = (i + 1.f) / steps, t = (a * a + b * b) / 2 * far_;
        sum += taken(at + way * t, haze, air, dust) * ((b * b - a * a) * far_);
    }
    return XMVectorExpE(-sum);
}
inline const XMVECTORF32 kStands{{{0, kEarthRadius + 300, 0, 0}}};
inline XMVECTOR XM_CALLCONV scattered(const Air& air, FXMVECTOR sun, FXMVECTOR way) {   // the light of the sky where one looks
    if (air.power <= 0) {
        const float up = std::clamp(XMVectorGetY(way), 0.f, 1.f);
        return XMLoadFloat3(&air.closed) * ((1 + 2 * up) / 3);
    }
    constexpr int steps = 20;
    const XMVECTOR d = XMVector3Normalize(XMVectorSetY(way, std::max(XMVectorGetY(way), .004f)));
    const float turn = XMVectorGetX(XMVector3Dot(d, sun)), g = .76f, far_ = way_out(kStands, d);
    const float round_air = 3 / (16 * XM_PI) * (1 + turn * turn);
    const float round_dust = 3 / (8 * XM_PI) * (1 - g * g) * (1 + turn * turn) / ((2 + g * g) * std::pow(1 + g * g - 2 * g * turn, 1.5f));
    XMVECTOR depth = XMVectorZero(), sum = XMVectorZero();
    for (int i = 0; i < steps; ++i) {
        const float a = static_cast<float>(i) / steps, b = (i + 1.f) / steps, t = (a * a + b * b) / 2 * far_, length = (b * b - a * a) * far_;
        const XMVECTOR at = kStands + d * t;
        XMVECTOR thrown;
        float dust;
        const XMVECTOR lost = taken(at, air.haze, thrown, dust) * length, light = let_through(at, sun, air.haze), seen = XMVectorExpE(-(depth + lost * .5f));
        sum += seen * light * (thrown * round_air + XMVectorReplicate(dust * round_dust)) * length;
        sum += seen * (light * .7f + XMVectorReplicate(.3f * XMVectorGetY(light))) * (thrown + XMVectorReplicate(dust)) * (length * .055f);   // the later bounces: from all sides alike
        depth += lost;
    }
    return sum * air.power;
}

struct Fit { XMFLOAT4 u, v, d, span; XMFLOAT4X4 clip; };   // of a map to what it has to see: as sunU, sunV, sunD and sunSpan of the shader; the same for drawing it
inline Fit XM_CALLCONV fit(FXMVECTOR way, const Box& box, int size) {
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(std::abs(XMVectorGetY(way)) > .99f ? XMVectorSet(1, 0, 0, 0) : XMVectorSet(0, 1, 0, 0), way)), up = XMVector3Cross(way, right);
    XMVECTOR lo = XMVectorReplicate(1e30f), hi = -lo;
    for (int i = 0; i < 8; ++i) {
        const XMVECTOR p = XMVectorSet(i & 1 ? box.hi.x : box.lo.x, i & 2 ? box.hi.y : box.lo.y, i & 4 ? box.hi.z : box.lo.z, 0);
        const XMVECTOR q = XMVectorSet(XMVectorGetX(XMVector3Dot(p, right)), XMVectorGetX(XMVector3Dot(p, up)), XMVectorGetX(XMVector3Dot(p, way)), 0);
        lo = XMVectorMin(lo, q);
        hi = XMVectorMax(hi, q);
    }
    XMFLOAT3 a, b;
    XMStoreFloat3(&a, lo);
    XMStoreFloat3(&b, hi);
    const float edge = 1 + 6.f / size, least = std::max({b.x - a.x, b.y - a.y, b.z - a.z, 1e-3f}) * .01f;   // two texels round it stay empty
    const float width = std::max(b.x - a.x, least) * edge, height = std::max(b.y - a.y, least) * edge, depth = std::max(b.z - a.z, least) * 1.02f;
    const float left = (a.x + b.x - width) / 2, top = (a.y + b.y + height) / 2, front = (a.z + b.z + depth) / 2;
    const auto row = [](FXMVECTOR way_, float by, float more) { XMFLOAT4 o; XMStoreFloat4(&o, XMVectorSetW(way_ * by, more)); return o; };
    Fit o;
    o.u = row(right, 1 / width, -left / width);
    o.v = row(up, -1 / height, top / height);
    o.d = row(way, -1, front);
    o.span = {1 / width, 1 / height, depth, std::max(width, height) / size};
    const XMFLOAT4 x = row(right, 2 / width, -2 * left / width - 1), y = row(up, 2 / height, 1 - 2 * top / height), z = row(way, -1 / depth, front / depth);
    o.clip = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0, x.w, y.w, z.w, 1};
    return o;
}


inline float halton(int i, int base) {
    float out = 0, part = 1;
    for (; i > 0; i /= base) out += (part /= base) * (i % base);
    return out;
}

}  // namespace catalog::daylight
