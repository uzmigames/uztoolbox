#include "uzasset/indexed_mesh.hpp"

#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace uzasset {
namespace {

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

struct Key {
    std::int64_t x, y, z;
    bool operator==(const Key&) const = default;
};
// Each component goes through the splitmix64 finaliser before it is combined: a float32 position widened to double
// has its low 29 mantissa bits zero, and a plain xor-multiply leaves the low hash bits (the MSVC bucket index)
// identical for every such key, which made welding a 1.9M-triangle glTF high quadratic.
struct KeyHash {
    static std::uint64_t mix(std::uint64_t z) {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::size_t operator()(const Key& k) const {
        std::uint64_t h = 1469598103934665603ull;
        for (std::int64_t v : {k.x, k.y, k.z}) h = mix(h ^ mix(static_cast<std::uint64_t>(v)));
        return static_cast<std::size_t>(h);
    }
};

std::int64_t bits(double v) {
    if (v == 0.0) v = 0.0; // -0.0 and +0.0 are the same position
    std::int64_t out;
    std::memcpy(&out, &v, sizeof out);
    return out;
}

} // namespace

IndexedMesh weld(const Mesh& mesh, double tolerance_m) {
    if (!std::isfinite(tolerance_m) || tolerance_m < 0.0) throw std::invalid_argument("weld tolerance must be finite and >= 0");
    IndexedMesh out;
    const bool any_uv = !mesh.triangles.empty() && mesh.triangles.front().uv.has_value();
    if (any_uv) out.corner_uv.emplace();
    std::unordered_map<Key, std::vector<std::uint32_t>, KeyHash> cells;
    auto index_of = [&](const Vec3& p) -> std::uint32_t {
        if (!finite(p)) throw std::invalid_argument("nonfinite position");
        if (tolerance_m == 0.0) {
            auto& bucket = cells[Key{bits(p.x), bits(p.y), bits(p.z)}];
            if (bucket.empty()) {
                bucket.push_back(static_cast<std::uint32_t>(out.positions.size()));
                out.positions.push_back(p);
            }
            return bucket.front();
        }
        const Key c{static_cast<std::int64_t>(std::floor(p.x / tolerance_m)), static_cast<std::int64_t>(std::floor(p.y / tolerance_m)),
                    static_cast<std::int64_t>(std::floor(p.z / tolerance_m))};
        std::uint32_t best = UINT32_MAX;
        for (std::int64_t dx = -1; dx <= 1; ++dx)
            for (std::int64_t dy = -1; dy <= 1; ++dy)
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    const auto it = cells.find(Key{c.x + dx, c.y + dy, c.z + dz});
                    if (it == cells.end()) continue;
                    for (std::uint32_t i : it->second) {
                        const Vec3& q = out.positions[i];
                        const double d = std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
                        if (d < tolerance_m && i < best) best = i;
                    }
                }
        if (best != UINT32_MAX) return best;
        const auto i = static_cast<std::uint32_t>(out.positions.size());
        out.positions.push_back(p);
        cells[c].push_back(i);
        return i;
    };
    out.triangles.reserve(mesh.triangles.size());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const Triangle& tri = mesh.triangles[t];
        if (tri.uv.has_value() != any_uv) throw std::invalid_argument("mixed UV presence across triangles");
        out.triangles.push_back({index_of(tri.positions[0]), index_of(tri.positions[1]), index_of(tri.positions[2])});
        out.material_domain.push_back(tri.material_domain);
        out.source_triangle.push_back(static_cast<std::uint32_t>(t));
        if (any_uv) out.corner_uv->push_back(*tri.uv);
    }
    return out;
}

Mesh to_soup(const IndexedMesh& mesh) {
    Mesh out;
    out.triangles.reserve(mesh.triangles.size());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        Triangle tri;
        for (int k = 0; k < 3; ++k) tri.positions[k] = mesh.positions.at(mesh.triangles[t][k]);
        if (mesh.corner_uv) tri.uv = mesh.corner_uv->at(t);
        tri.material_domain = mesh.material_domain.at(t);
        out.triangles.push_back(tri);
    }
    return out;
}

std::vector<std::array<std::int64_t, 3>> edge_neighbors(const IndexedMesh& mesh) {
    std::vector<std::array<std::int64_t, 3>> out(mesh.triangles.size(), {kBoundaryEdge, kBoundaryEdge, kBoundaryEdge});
    struct Use { std::uint32_t tri; int edge; };
    std::unordered_map<std::uint64_t, std::vector<Use>> edges;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            std::uint32_t a = mesh.triangles[t][k], b = mesh.triangles[t][(k + 1) % 3];
            if (a == b) continue;
            if (a > b) std::swap(a, b);
            edges[(static_cast<std::uint64_t>(a) << 32) | b].push_back({t, k});
        }
    for (const auto& [key, uses] : edges) {
        if (uses.size() == 2) {
            out[uses[0].tri][uses[0].edge] = uses[1].tri;
            out[uses[1].tri][uses[1].edge] = uses[0].tri;
        } else if (uses.size() > 2) {
            for (const Use& u : uses) out[u.tri][u.edge] = kNonManifoldEdge;
        }
    }
    return out;
}

} // namespace uzasset
