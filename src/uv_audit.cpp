#include "uzasset/uv_audit.hpp"

#include "uzasset/assembly.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace uzasset {
namespace {

using Corners = std::array<Vec2, 3>;

Vec2 minus(const Vec2& a, const Vec2& b) { return {a.x - b.x, a.y - b.y}; }
double cross(const Vec2& a, const Vec2& b) { return a.x * b.y - a.y * b.x; }

struct Box {
    double x0, y0, x1, y1;
    std::size_t of;
};

Box box(const Vec2* p, std::size_t n, std::size_t of) {
    Box b{p[0].x, p[0].y, p[0].x, p[0].y, of};
    for (std::size_t i = 1; i < n; ++i) b = {std::min(b.x0, p[i].x), std::min(b.y0, p[i].y), std::max(b.x1, p[i].x), std::max(b.y1, p[i].y), of};
    return b;
}

void sort_by_left(std::vector<Box>& boxes) {
    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return std::tie(a.x0, a.of) < std::tie(b.x0, b.of); });
}

// Sutherland-Hodgman: triangle a cut by the three sides of triangle b; the area of what is left.
double clipped_area(const Corners& a, const Corners& b) {
    std::array<Vec2, 24> poly{a[0], a[1], a[2]}, out;  // a side can at most double the corners
    std::size_t n = 3;
    const double turn = cross(minus(b[1], b[0]), minus(b[2], b[0])) >= 0 ? 1.0 : -1.0;
    for (int k = 0; k < 3 && n; ++k) {
        const Vec2 start = b[k], edge = minus(b[(k + 1) % 3], start);
        Vec2 previous = poly[n - 1];
        double before = turn * cross(edge, minus(previous, start));
        std::size_t kept = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Vec2 current = poly[i];
            const double now = turn * cross(edge, minus(current, start));
            if ((now >= 0) != (before >= 0)) {
                const double t = before / (before - now);
                out[kept++] = {previous.x + (current.x - previous.x) * t, previous.y + (current.y - previous.y) * t};
            }
            if (now >= 0) out[kept++] = current;
            previous = current;
            before = now;
        }
        std::copy_n(out.begin(), kept, poly.begin());
        n = kept;
    }
    if (n < 3) return 0.0;
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i) sum += cross(poly[i], poly[(i + 1) % n]);
    return std::abs(sum) * 0.5;
}

std::vector<UvOverlap> find_overlaps(const std::vector<Corners>& uv) {
    std::vector<Box> boxes;
    boxes.reserve(uv.size());
    for (std::size_t t = 0; t < uv.size(); ++t) boxes.push_back(box(uv[t].data(), 3, t));
    sort_by_left(boxes);
    std::vector<UvOverlap> found;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const Box& a = boxes[i];
        for (std::size_t j = i + 1; j < boxes.size() && a.x1 - boxes[j].x0 > 1e-12; ++j) {
            const Box& b = boxes[j];
            if (std::min(a.x1, b.x1) - b.x0 <= 1e-12 || std::min(a.y1, b.y1) - std::max(a.y0, b.y0) <= 1e-12) continue;
            const auto [first, second] = std::minmax(a.of, b.of);
            const double area = clipped_area(uv[first], uv[second]);
            if (area > 1e-12) found.push_back({first, second, area});
        }
    }
    std::sort(found.begin(), found.end(), [](const UvOverlap& a, const UvOverlap& b) { return std::tie(a.first, a.second) < std::tie(b.first, b.second); });
    return found;
}

double to_segment(const Vec2& p, const Vec2& a, const Vec2& b) {
    const Vec2 d = minus(b, a), q = minus(p, a);
    const double t = std::clamp((q.x * d.x + q.y * d.y) / std::max(d.x * d.x + d.y * d.y, 1e-30), 0.0, 1.0);
    const double x = q.x - t * d.x, y = q.y - t * d.y;
    return std::sqrt(x * x + y * y);
}

struct Edge {
    std::array<double, 6> name;  // its two ends (vertex, UV in millionths), the smaller first
    std::size_t triangle;
    std::array<Vec2, 2> ends;
};

// Joins the triangles into islands (`root` per triangle) and gives back the edges that only one triangle has.
std::vector<Edge> find_islands(const IndexedMesh& mesh, std::vector<std::size_t>& root) {
    const auto& uv = *mesh.corner_uv;
    std::vector<Edge> edges;
    edges.reserve(uv.size() * 3);
    for (std::size_t t = 0; t < uv.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const auto end = [&](int c) {
                return std::array{static_cast<double>(mesh.triangles[t][c]), std::nearbyint(uv[t][c].x * 1e6), std::nearbyint(uv[t][c].y * 1e6)};
            };
            const int next = (k + 1) % 3;
            auto a = end(k), b = end(next);
            if (b < a) std::swap(a, b);
            edges.push_back({{a[0], a[1], a[2], b[0], b[1], b[2]}, t, {uv[t][k], uv[t][next]}});
        }
    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) { return std::tie(a.name, a.triangle) < std::tie(b.name, b.triangle); });
    root.resize(uv.size());
    std::iota(root.begin(), root.end(), std::size_t{0});
    const auto find = [&](std::size_t x) {
        while (root[x] != x) x = root[x] = root[root[x]];
        return x;
    };
    std::vector<Edge> border;
    for (std::size_t i = 0, end; i < edges.size(); i = end) {
        for (end = i + 1; end < edges.size() && edges[end].name == edges[i].name; ++end) root[find(edges[end].triangle)] = find(edges[i].triangle);
        if (end == i + 1) border.push_back(edges[i]);
    }
    for (std::size_t t = 0; t < root.size(); ++t) root[t] = find(t);
    return border;
}

// The shortest way between the borders of two islands, at most 1.
double smallest_gap(const std::vector<Edge>& border, const std::vector<std::size_t>& root) {
    std::vector<Box> boxes;
    boxes.reserve(border.size());
    for (std::size_t i = 0; i < border.size(); ++i) boxes.push_back(box(border[i].ends.data(), 2, i));
    sort_by_left(boxes);
    double gap = 1.0;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const Box& a = boxes[i];
        const auto& [p, q] = border[a.of].ends;
        const std::size_t island = root[border[a.of].triangle];
        for (std::size_t j = i + 1; j < boxes.size() && boxes[j].x0 - a.x1 < gap; ++j) {
            const Box& b = boxes[j];
            if (b.y0 - a.y1 >= gap || a.y0 - b.y1 >= gap || root[border[b.of].triangle] == island) continue;
            const auto& [r, s] = border[b.of].ends;
            gap = std::min({gap, to_segment(p, r, s), to_segment(q, r, s), to_segment(r, p, q), to_segment(s, p, q)});
        }
    }
    return gap;
}

struct Measured {
    double value, weight;
};

// Percentiles of a value by weight, straight between two of them, rounded to 0.0001.
template <std::size_t N> std::array<double, N> percentiles(std::vector<Measured> m, const std::array<double, N>& at) {
    std::sort(m.begin(), m.end(), [](const Measured& a, const Measured& b) { return a.value < b.value; });
    double total = 0.0;
    for (Measured& x : m) x.weight = total += x.weight;
    std::array<double, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        const double want = at[i] * total;
        const auto above = std::upper_bound(m.begin(), m.end(), want, [](double w, const Measured& x) { return w < x.weight; });
        double v = above == m.end() ? m.back().value : above->value;
        if (above != m.begin() && above != m.end()) {
            const Measured& below = *(above - 1);
            v = (above->value - below.value) / (above->weight - below.weight) * (want - below.weight) + below.value;
        }
        out[i] = std::nearbyint(v * 1e4) / 1e4;
    }
    return out;
}

void check(const IndexedMesh& mesh, std::uint32_t resolution) {
    if (!resolution) throw std::invalid_argument("the resolution must be positive");
    if (mesh.triangles.empty()) throw std::invalid_argument("mesh has no triangles");
    if (!mesh.corner_uv || mesh.corner_uv->size() != mesh.triangles.size()) throw std::invalid_argument("mesh has no UV for every corner");
    for (const Vec3& p : mesh.positions)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument("nonfinite position");
    for (const auto& t : mesh.triangles)
        for (const std::uint32_t v : t)
            if (v >= mesh.positions.size()) throw std::invalid_argument("position index out of range");
    for (const Corners& t : *mesh.corner_uv)
        for (const Vec2& q : t)
            if (!std::isfinite(q.x) || !std::isfinite(q.y)) throw std::invalid_argument("nonfinite UV");
}

template <class T> std::string_view bytes(const std::vector<T>& v) { return {reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T)}; }

} // namespace

UvAudit audit_uv(const IndexedMesh& mesh, std::uint32_t resolution, std::optional<double> density_floor_px_cm) {
    check(mesh, resolution);
    const auto& uv = *mesh.corner_uv;
    const double side = resolution;
    UvAudit r;

    std::vector<Measured> stretch, density;
    double surface = 0.0, measured = 0.0, stretched = 0.0, under = 0.0;
    double lowest = uv[0][0].x, highest = lowest;
    for (std::size_t t = 0; t < uv.size(); ++t) {
        const Vec3 &p = mesh.positions[mesh.triangles[t][0]], &q = mesh.positions[mesh.triangles[t][1]], &s = mesh.positions[mesh.triangles[t][2]];
        const Vec3 e1{q.x - p.x, q.y - p.y, q.z - p.z}, e2{s.x - p.x, s.y - p.y, s.z - p.z};
        // The triangle laid flat: its first side along x, the third corner at (cx, cy).
        const double length = std::sqrt(e1.x * e1.x + e1.y * e1.y + e1.z * e1.z);
        const double cx = (e1.x * e2.x + e1.y * e2.y + e1.z * e2.z) / std::max(length, 1e-15);
        const double cy = std::sqrt(std::max(e2.x * e2.x + e2.y * e2.y + e2.z * e2.z - cx * cx, 0.0));
        const Vec2 d1 = minus(uv[t][1], uv[t][0]), d2 = minus(uv[t][2], uv[t][0]);
        const double area = length * cy * 0.5, flat = cross(d1, d2) * 0.5;
        surface += area;
        r.occupancy += std::abs(flat);
        r.zero_area += std::abs(flat) < 1e-12;
        r.flipped += flat < -1e-12;
        bool out = false;
        for (const Vec2& c : uv[t]) {
            lowest = std::min({lowest, c.x, c.y});
            highest = std::max({highest, c.x, c.y});
            out |= c.x < -1e-7 || c.y < -1e-7 || c.x > 1 + 1e-7 || c.y > 1 + 1e-7;
        }
        r.outside += out;
        if (!(area > 1e-14) || !(std::abs(flat) > 1e-14)) continue;
        // Singular values of the map from the flat triangle to the UV; the smaller one from the determinant, which loses no digits.
        const double a = d1.x / length, c = d1.y / length, b = (d2.x - a * cx) / cy, d = (d2.y - c * cx) / cy;
        const double larger = (std::hypot(a + d, c - b) + std::hypot(a - d, c + b)) / 2;
        const double ratio = larger * larger / std::abs(a * d - b * c), texels = std::sqrt(std::abs(flat) / area) * side / 100;
        stretch.push_back({ratio, area});
        density.push_back({texels, area});
        measured += area;
        if (ratio > 2) stretched += area;
        if (density_floor_px_cm && texels < *density_floor_px_cm) under += area;
    }
    if (measured > 0) {
        r.anisotropy = percentiles<4>(std::move(stretch), {0.5, 0.9, 0.95, 0.99});
        r.density = percentiles<3>(std::move(density), {0.1, 0.5, 0.9});
        r.over_twice_stretched = stretched / measured;
        if (density_floor_px_cm) r.under_floor = under / measured;
    }
    if (surface > 0) r.global_density = std::sqrt(r.occupancy / surface) * side / 100;
    r.tile_border_px = std::min(lowest, 1 - highest) * side;

    r.overlaps = find_overlaps(uv);
    for (const UvOverlap& o : r.overlaps) r.overlap_area += o.area;

    std::vector<std::size_t> root;
    const std::vector<Edge> border = find_islands(mesh, root);
    std::vector<std::size_t> per(root.size());
    for (const std::size_t t : root) ++per[t];
    std::erase(per, std::size_t{0});
    std::sort(per.begin(), per.end());
    r.island_triangles = std::move(per);
    r.island_gap_px = (r.island_triangles.size() > 1 ? smallest_gap(border, root) : 1.0) * side;

    std::vector<std::int64_t> corners;
    for (const auto& t : mesh.triangles) corners.insert(corners.end(), t.begin(), t.end());
    static_assert(sizeof(Vec3) == 24 && sizeof(Corners) == 48);
    r.geometry_sha256 = assembly::sha256_hex(std::string(bytes(mesh.positions)).append(bytes(corners)));
    r.uv_sha256 = assembly::sha256_hex(bytes(uv));

    r.pass = r.overlaps.empty() && !r.zero_area && !r.outside && !r.flipped && r.island_gap_px >= 15.9 && r.tile_border_px >= 7.9 && r.anisotropy && (*r.anisotropy)[1] <= 1.3;
    return r;
}

} // namespace uzasset
