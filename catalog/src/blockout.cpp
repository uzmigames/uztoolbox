#include "blockout.hpp"

namespace catalog {
namespace {

struct Local { float x, z; };
Local inside(const Block& b, float x, float z) {
    const float dx = x - b.at.x, dz = z - b.at.z, c = std::cos(b.look), s = std::sin(b.look);
    return {dx * c - dz * s, dx * s + dz * c};
}
float top(const Block& b, const Local& p) {
    return b.at.y + (b.kind == Block::Kind::Ramp ? b.size.y * std::clamp(p.z / b.size.z + .5f, 0.f, 1.f) : b.size.y);
}

}  // namespace

float Blockout::ground(float x, float z, float from, Vec3* normal) const {
    float best = 0;
    if (normal) *normal = {0, 1, 0};
    for (const auto& b : blocks) {
        const auto p = inside(b, x, z);
        if (b.kind == Block::Kind::Post ? std::hypot(p.x, p.z) > b.size.x / 2 : std::abs(p.x) > b.size.x / 2 || std::abs(p.z) > b.size.z / 2) continue;
        const float high = top(b, p);
        if (high > from || high <= best) continue;
        best = high;
        if (normal) *normal = b.kind == Block::Kind::Ramp ? unit(looking(b.look) * Vec3{0, b.size.z, -b.size.y}) : Vec3{0, 1, 0};
    }
    return best;
}

Blockout::Moved Blockout::move(Vec3 at, const Vec3& by, float radius, float height, float step) const {
    Moved out;
    const int parts = std::max(1, static_cast<int>(std::ceil(std::hypot(by.x, by.z) / (radius * .5f))));
    for (int part = 0; part < parts; ++part) {
        at.x += by.x / parts;
        at.z += by.z / parts;
        for (int again = 0; again < 3; ++again) {
            bool free = true;
            for (const auto& b : blocks) {
                if (b.at.y >= at.y + height) continue;
                const auto p = inside(b, at.x, at.z);
                Local near{p.x, p.z}, out_of{};
                float deep = 0;
                if (b.kind == Block::Kind::Post) {
                    const float far_off = std::hypot(p.x, p.z), r = b.size.x / 2;
                    if (far_off >= r + radius || b.at.y + b.size.y <= at.y + step) continue;
                    const float k = 1 / std::max(far_off, 1e-4f);
                    out_of = {p.x * k, p.z * k};
                    deep = r + radius - far_off;
                } else {
                    const float hx = b.size.x / 2, hz = b.size.z / 2;
                    near = {std::clamp(p.x, -hx, hx), std::clamp(p.z, -hz, hz)};
                    const float dx = p.x - near.x, dz = p.z - near.z, away = std::hypot(dx, dz);
                    if (away >= radius || top(b, near) <= at.y + step) continue;
                    if (away > 1e-4f) { out_of = {dx / away, dz / away}; deep = radius - away; }
                    else {   // its middle is inside: out over the nearest side
                        const float left = hx - std::abs(p.x), ahead = hz - std::abs(p.z);
                        if (left < ahead) { out_of = {p.x < 0 ? -1.f : 1.f, 0}; deep = left + radius; }
                        else { out_of = {0, p.z < 0 ? -1.f : 1.f}; deep = ahead + radius; }
                    }
                }
                const float c = std::cos(b.look), s = std::sin(b.look);
                at.x += (out_of.x * c + out_of.z * s) * deep;
                at.z += (-out_of.x * s + out_of.z * c) * deep;
                free = false;
                out.blocked = true;
            }
            if (free) break;
        }
    }
    const float r = edge - radius;
    at.x = std::clamp(at.x, -r, r);
    at.z = std::clamp(at.z, -r, r);
    out.at = at;
    return out;
}

void Blockout::mesh(std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const {
    const auto face = [&](const Block& b, std::initializer_list<Vec3> corners) {   // seen from outside, the corners go round to the left
        const auto* c = corners.begin();
        const Quat look = looking(b.look);
        const Vec3 normal = look * unit(cross(c[1] - c[0], c[2] - c[0]));
        const auto first = static_cast<std::uint32_t>(vertices.size());
        for (const auto& p : corners) vertices.push_back({look * p + b.at, normal, b.colour});
        for (std::uint32_t i = 2; i < corners.size(); ++i) indices.insert(indices.end(), {first, first + i - 1, first + i});
    };
    for (const auto& b : blocks) {
        const float x = b.size.x / 2, z = b.size.z / 2, h = b.size.y;
        if (b.kind == Block::Kind::Post) {
            constexpr int kSides = 40;
            for (int i = 0; i < kSides; ++i) {
                const float a = 6.2831853f * i / kSides, e = 6.2831853f * (i + 1) / kSides;
                const Vec3 p{std::sin(a) * x, 0, std::cos(a) * x}, q{std::sin(e) * x, 0, std::cos(e) * x}, up{0, h, 0};
                face(b, {p, q, q + up, p + up});
                face(b, {p + up, q + up, up});
                const auto n = vertices.size();   // round, not cut
                for (const auto& [at, from] : {std::pair{n - 7, a}, {n - 6, e}, {n - 5, e}, {n - 4, a}}) vertices[at].normal = looking(b.look) * ahead(from);
            }
        } else if (b.kind == Block::Kind::Ramp) {
            face(b, {{-x, 0, -z}, {-x, h, z}, {x, h, z}, {x, 0, -z}});
            face(b, {{-x, 0, z}, {x, 0, z}, {x, h, z}, {-x, h, z}});
            face(b, {{x, 0, z}, {x, 0, -z}, {x, h, z}});
            face(b, {{-x, 0, -z}, {-x, 0, z}, {-x, h, z}});
        } else {
            face(b, {{-x, h, -z}, {-x, h, z}, {x, h, z}, {x, h, -z}});
            face(b, {{-x, 0, z}, {x, 0, z}, {x, h, z}, {-x, h, z}});
            face(b, {{x, 0, -z}, {-x, 0, -z}, {-x, h, -z}, {x, h, -z}});
            face(b, {{x, 0, z}, {x, 0, -z}, {x, h, -z}, {x, h, z}});
            face(b, {{-x, 0, -z}, {-x, 0, z}, {-x, h, z}, {-x, h, -z}});
            face(b, {{-x, 0, -z}, {x, 0, -z}, {x, 0, z}, {-x, 0, z}});
        }
    }
}

}  // namespace catalog
