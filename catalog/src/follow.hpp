// The part of a live assembly that is being worked on, and from where it is best seen (owner 2026-12-25: "o catalago da zoom na peca que voce ta mexendo no ajuste" -
// the catalogue zooms in on the part you are working on in the fitting).
#pragma once
#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace catalog::work {

inline bool live(const Model& m) { return std::any_of(m.objects.begin(), m.objects.end(), [](const Object& o) { return !o.state.empty(); }); }   // its parts say where they stand

inline Box both(const Box& a, const Box& b) {
    return {{std::min(a.lo.x, b.lo.x), std::min(a.lo.y, b.lo.y), std::min(a.lo.z, b.lo.z)}, {std::max(a.hi.x, b.hi.x), std::max(a.hi.y, b.hi.y), std::max(a.hi.z, b.hi.z)}};
}

// The parts that are being adjusted and fit into one picture: the one changed last, and those close to it.
inline std::vector<int> chosen(const Model& m) {
    std::vector<int> blue, out;
    for (int i = 0; i < static_cast<int>(m.objects.size()); ++i) if (m.objects[i].state == "adjusting") blue.push_back(i);
    std::stable_sort(blue.begin(), blue.end(), [&](int a, int b) { return m.objects[a].time > m.objects[b].time; });
    const float height = m.box.hi.y - m.box.lo.y;
    Box all{};
    for (const int i : blue) {
        const Box& b = m.objects[i].box;
        if (out.empty()) { all = b; out.push_back(i); continue; }
        const auto apart = [](float lo, float hi, float from, float to) { return std::max({0.f, lo - to, from - hi}); };
        const float x = apart(all.lo.x, all.hi.x, b.lo.x, b.hi.x), y = apart(all.lo.y, all.hi.y, b.lo.y, b.hi.y), z = apart(all.lo.z, all.hi.z, b.lo.z, b.hi.z);
        const Box more = both(all, b);
        const float extent = std::max({more.hi.x - more.lo.x, more.hi.y - more.lo.y, more.hi.z - more.lo.z});
        if (std::sqrt(x * x + y * y + z * z) > height * .15f || extent > height * .6f) continue;
        all = more;
        out.push_back(i);
    }
    return out;
}

// Those parts with some of what lies round them, from the side where most of them is seen. The rest of the camera stays as it is; stay: its side too, unless another is clearly better.
inline Camera framed(const Model& m, const std::vector<int>& parts, Camera camera, bool stay) {
    using namespace DirectX;
    constexpr float kRound = 1.6f, kPitch = 6 * XM_PI / 180;
    constexpr int kCells = 32, kMost = 40'000;   // triangles looked at of one part: more say nothing new
    Box box = m.objects[parts[0]].box;
    for (const int i : parts) box = both(box, m.objects[i].box);
    const float width = box.hi.x - box.lo.x, height = box.hi.y - box.lo.y, depth = box.hi.z - box.lo.z, least = (m.box.hi.y - m.box.lo.y) * .06f;
    const XMFLOAT3 centre{(box.lo.x + box.hi.x) / 2, (box.lo.y + box.hi.y) / 2, (box.lo.z + box.hi.z) / 2};
    const float across = std::max({std::hypot(width, depth) / 2, height / 2, least}), cell = across * 2 / kCells;

    struct Point { XMFLOAT3 at, normal; bool part; };   // at: from the centre
    std::vector<Point> points;
    std::vector<XMFLOAT4X4> world;
    pose_nodes(m, -1, 0, world);
    for (const auto& d : m.draws) {
        const XMMATRIX place = XMLoadFloat4x4(&world[d.node]);
        const bool part = std::find(parts.begin(), parts.end(), static_cast<int>(d.object)) != parts.end();
        const auto corner = [&](std::uint32_t i, XMFLOAT3& at, XMVECTOR& normal) {
            const auto& v = m.vertices[d.base_vertex + m.indices[d.first_index + i]];
            XMStoreFloat3(&at, XMVector3Transform(XMLoadFloat3(&v.position), place) - XMLoadFloat3(&centre));
            normal += XMVector3TransformNormal(XMLoadFloat3(&v.normal), place);
        };
        const std::uint32_t step = 3 * (d.index_count / 3 / kMost + 1);
        for (std::uint32_t t = 0; t + 2 < d.index_count; t += step) {
            XMFLOAT3 a, b, c, n;
            XMVECTOR normal = XMVectorZero();
            corner(t, a, normal), corner(t + 1, b, normal), corner(t + 2, c, normal);
            if (std::min({a.y, b.y, c.y}) > height / 2 || std::max({a.y, b.y, c.y}) < -height / 2) continue;
            XMStoreFloat3(&n, normal);
            const XMVECTOR A = XMLoadFloat3(&a), B = XMLoadFloat3(&b), C = XMLoadFloat3(&c);
            const float edge = std::max({XMVectorGetX(XMVector3Length(B - A)), XMVectorGetX(XMVector3Length(C - B)), XMVectorGetX(XMVector3Length(A - C))});
            const int parts_of = std::clamp(static_cast<int>(std::ceil(edge / cell)), 1, kCells * 4);   // a large one covers many cells
            for (int i = 0; i < parts_of; ++i)
                for (int j = 0; i + j < parts_of; ++j) {
                    XMFLOAT3 p;
                    XMStoreFloat3(&p, A + (B - A) * ((i + 1 / 3.f) / parts_of) + (C - A) * ((j + 1 / 3.f) / parts_of));
                    points.push_back({p, n, part});
                }
        }
    }
    const auto seen = [&](float yaw) {   // how much of the parts nothing hides; their inside counts little
        const float s = std::sin(yaw), c = std::cos(yaw);
        std::vector<float> near_to(kCells * kCells, -1e30f), worth(kCells * kCells, 0.f);
        for (const auto& p : points) {
            const int x = static_cast<int>(std::floor((p.at.x * c - p.at.z * s + across) / cell)), y = static_cast<int>(std::floor((p.at.y + across) / cell));
            if (x < 0 || y < 0 || x >= kCells || y >= kCells) continue;
            const float toward = p.at.x * s + p.at.z * c;
            auto& nearest = near_to[y * kCells + x];
            if (toward <= nearest) continue;
            nearest = toward;
            worth[y * kCells + x] = !p.part ? 0.f : p.normal.x * s + p.normal.z * c >= 0 ? 1.f : .3f;
        }
        float all = 0;
        for (const float w : worth) all += w;
        return all * (1 + .1f * c);   // as well from both sides: from the front
    };
    float yaw = 0, best = -1;
    for (int i = 0; i < 8; ++i) {
        const float at = std::remainder(i * XM_PIDIV4, 2 * XM_PI), score = seen(at);
        if (score > best) best = score, yaw = at;
    }
    if (stay && seen(camera.yaw) >= best * .85f) yaw = camera.yaw;

    const float x = std::abs(std::sin(yaw)), z = std::abs(std::cos(yaw));
    camera.target = centre;
    camera.yaw = yaw;
    camera.pitch = kPitch;
    camera.zoom = 1;
    camera.half_width = std::max(least, (z * width + x * depth) / 2 * kRound);
    camera.half_height = std::max(least, (height * std::cos(kPitch) + (x * width + z * depth) * std::sin(kPitch)) / 2 * kRound);
    return camera;
}

inline bool close_to(const Camera& a, const Camera& b) {   // not worth a movement
    const float room = .02f * std::max(a.half_width, a.half_height);
    return a.yaw == b.yaw && std::abs(a.target.x - b.target.x) <= room && std::abs(a.target.y - b.target.y) <= room && std::abs(a.target.z - b.target.z) <= room &&
           std::abs(a.half_width - b.half_width) <= room && std::abs(a.half_height - b.half_height) <= room;
}

// On the way from one to the other, 0 to 1: slow at both ends, round the figure by the shorter way.
inline Camera between(const Camera& a, const Camera& b, float way) {
    if (way >= 1) return b;
    const float t = way * way * (3 - 2 * way);
    const auto mix = [t](float from, float to) { return from + (to - from) * t; };
    const auto grow = [t](float from, float to) { return from * std::pow(to / from, t); };
    Camera c = b;
    c.target = {mix(a.target.x, b.target.x), mix(a.target.y, b.target.y), mix(a.target.z, b.target.z)};
    c.yaw = std::remainder(a.yaw + std::remainder(b.yaw - a.yaw, 2 * DirectX::XM_PI) * t, 2 * DirectX::XM_PI);
    c.pitch = mix(a.pitch, b.pitch);
    c.zoom = 1;
    c.half_width = grow(a.half_width / a.zoom, b.half_width / b.zoom);
    c.half_height = grow(a.half_height / a.zoom, b.half_height / b.zoom);
    return c;
}

}  // namespace catalog::work
