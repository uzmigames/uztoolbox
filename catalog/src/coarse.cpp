#include "coarse.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace DirectX;

namespace catalog {
namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

class Cells {   // the number of a cube, by its place
public:
    Cells() : slots_(1 << 16, kNone) {}
    std::uint32_t of(std::uint64_t key) {
        std::size_t at = place(key);
        for (; slots_[at] != kNone; at = (at + 1) & (slots_.size() - 1)) if (keys_[slots_[at]] == key) return slots_[at];
        const auto id = static_cast<std::uint32_t>(keys_.size());
        slots_[at] = id;
        keys_.push_back(key);
        if (keys_.size() * 2 > slots_.size()) grow();
        return id;
    }

private:
    std::size_t place(std::uint64_t key) const {
        key = (key ^ (key >> 31)) * 0x9E3779B97F4A7C15ull;
        return static_cast<std::size_t>(key ^ (key >> 29)) & (slots_.size() - 1);
    }
    void grow() {
        slots_.assign(slots_.size() * 4, kNone);
        for (std::uint32_t id = 0; id < keys_.size(); ++id) {
            auto at = place(keys_[id]);
            while (slots_[at] != kNone) at = (at + 1) & (slots_.size() - 1);
            slots_[at] = id;
        }
    }
    std::vector<std::uint32_t> slots_;
    std::vector<std::uint64_t> keys_;
};

}  // namespace

Coarse coarser(const Mesh& mesh, const std::vector<float>& scales, float cell, const std::atomic<bool>& stop) {
    Coarse out;
    out.parts.resize(mesh.draws.size());
    std::vector<float> offsets;
    std::vector<std::uint32_t> whose;
    std::vector<XMFLOAT3> sums;
    std::vector<std::uint32_t> many;
    for (std::size_t n = 0; n < mesh.draws.size(); ++n) {
        const auto& d = mesh.draws[n];
        if (scales[n] <= 0 || !d.index_count) continue;
        const auto* from = mesh.indices.data() + d.first_index;
        const auto* vertices = mesh.vertices.data() + d.base_vertex;
        const float side = cell / scales[n];
        std::uint32_t last = 0;
        XMFLOAT3 lo{INFINITY, INFINITY, INFINITY};
        for (std::uint32_t i = 0; i < d.index_count; ++i) {
            last = std::max(last, from[i]);
            const auto& p = vertices[from[i]].position;
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        }
        Cells cells;
        whose.assign(last + 1u, kNone);
        sums.clear();
        many.clear();
        auto& part = out.parts[n];
        part = {static_cast<std::uint32_t>(out.corners.size()), 0, static_cast<int>(out.places.size())};
        const auto id_of = [&](std::uint32_t v) {
            auto& id = whose[v];
            if (id != kNone) return id;
            const auto& p = vertices[v].position;
            const float x = p.x - lo.x, y = p.y - lo.y, z = p.z - lo.z;
            id = cells.of(static_cast<std::uint64_t>(x / side) | static_cast<std::uint64_t>(y / side) << 21 | static_cast<std::uint64_t>(z / side) << 42);
            if (id == sums.size()) sums.push_back({}), many.push_back(0);
            auto& s = sums[id];
            s = {s.x + x, s.y + y, s.z + z};
            ++many[id];
            return id;
        };
        for (std::uint32_t i = 0; i + 2 < d.index_count; i += 3) {
            if (!(i & 0xffff) && stop) return {};
            const auto a = id_of(from[i]), b = id_of(from[i + 1]), c = id_of(from[i + 2]);
            if (a == b || b == c || a == c) continue;
            out.corners.insert(out.corners.end(), {a, b, c});
        }
        part.count = static_cast<std::uint32_t>(out.corners.size()) - part.first;
        for (std::size_t i = 0; i < sums.size(); ++i) out.places.push_back({lo.x + sums[i].x / many[i], lo.y + sums[i].y / many[i], lo.z + sums[i].z / many[i]});
        for (std::uint32_t v = 0; v <= last; v += 16) {   // one of sixteen tells as much as all
            if (whose[v] == kNone) continue;
            const auto& m = out.places[part.base + whose[v]];
            const auto& p = vertices[v].position;
            const auto& up = vertices[v].normal;
            offsets.push_back(std::abs((p.x - m.x) * up.x + (p.y - m.y) * up.y + (p.z - m.z) * up.z) * scales[n]);
        }
    }
    if (!offsets.empty()) {
        const auto at = offsets.begin() + static_cast<std::ptrdiff_t>(offsets.size() * 99 / 100);
        std::nth_element(offsets.begin(), at, offsets.end());
        out.away = *at;
    }
    return out;
}

}  // namespace catalog
