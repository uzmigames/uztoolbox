#include "uzasset/geometry.hpp"

#include "uzasset/inspection.hpp"
#include "uzasset/uv_islands.hpp"

#include "meshoptimizer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace uzasset {
namespace {

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }

double triangle_area(const Vec3& a, const Vec3& b, const Vec3& c) { return 0.5 * length(cross(sub(b, a), sub(c, a))); }

// The uv.islands local density (uv_islands.cpp `jacobian`, the same operations in the same corner order, so the guard
// and the final uv.islands check agree to the bit): the minimum singular value of the affine map from the triangle's
// own 3D frame (metres) to pixels at w x h, divided by 100 (px/cm). NaN when a value is not finite (uv.islands refuses
// such a triangle).
double uv_min_density_px_cm(const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec2& u0, const Vec2& u1, const Vec2& u2, double w,
                            double h) {
    const Vec3 e1 = sub(p1, p0), e2 = sub(p2, p0), n = cross(e1, e2);
    const double l1 = std::hypot(e1.x, e1.y, e1.z), twice_area = std::hypot(n.x, n.y, n.z);
    const double bx = dot(e2, e1) / l1, by = twice_area / l1;
    const double q1x = (u1.x - u0.x) * w, q1y = (u1.y - u0.y) * h;
    const double q2x = (u2.x - u0.x) * w, q2y = (u2.y - u0.y) * h;
    const double a = q1x / l1, c = q1y / l1;
    const double b = (q2x - a * bx) / by, dd = (q2y - c * bx) / by;
    const double e = (a + dd) / 2.0, f = (a - dd) / 2.0, g = (c + b) / 2.0, hh = (c - b) / 2.0;
    const double qn = std::hypot(e, hh), rn = std::hypot(f, g);
    const double s1 = qn + rn, s2 = std::abs(qn - rn);
    if (!std::isfinite(bx) || !std::isfinite(by) || !std::isfinite(s1) || !std::isfinite(s2)) return std::numeric_limits<double>::quiet_NaN();
    return s2 / 100.0;
}

double signed_uv_area(const Vec2& a, const Vec2& b, const Vec2& c) { return ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2.0; }

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<std::uint64_t>(a) << 32) | b;
}

void check_mesh(const IndexedMesh& mesh) {
    const std::size_t n = mesh.triangles.size();
    if (mesh.material_domain.size() != n) throw std::invalid_argument("material_domain must have one entry per triangle");
    if (mesh.corner_uv && mesh.corner_uv->size() != n) throw std::invalid_argument("corner_uv must have one entry per triangle");
    if (!mesh.source_triangle.empty() && mesh.source_triangle.size() != n)
        throw std::invalid_argument("source_triangle must be empty or have one entry per triangle");
    if (mesh.positions.size() > 0xfffffffeu) throw std::invalid_argument("too many positions");
    for (const Vec3& p : mesh.positions)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument("nonfinite position");
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= mesh.positions.size()) throw std::invalid_argument("triangle index out of range");
    if (mesh.corner_uv)
        for (const auto& uv : *mesh.corner_uv)
            for (const Vec2& c : uv)
                if (!std::isfinite(c.x) || !std::isfinite(c.y)) throw std::invalid_argument("nonfinite corner UV");
}

struct UnionFind {
    std::vector<std::uint32_t> parent;
    explicit UnionFind(std::size_t n) : parent(n) {
        for (std::size_t i = 0; i < n; ++i) parent[i] = static_cast<std::uint32_t>(i);
    }
    std::uint32_t find(std::uint32_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[std::max(a, b)] = std::min(a, b);
    }
};

// Component id per position (UINT32_MAX for an unreferenced position), numbered by first triangle.
std::vector<std::uint32_t> position_components(const IndexedMesh& mesh, std::uint32_t* count) {
    UnionFind uf(mesh.positions.size());
    for (const auto& t : mesh.triangles) {
        uf.unite(t[0], t[1]);
        uf.unite(t[1], t[2]);
    }
    std::vector<std::uint32_t> root_id(mesh.positions.size(), UINT32_MAX);
    std::vector<std::uint32_t> out(mesh.positions.size(), UINT32_MAX);
    std::uint32_t next = 0;
    for (const auto& t : mesh.triangles) {
        const std::uint32_t r = uf.find(t[0]);
        if (root_id[r] == UINT32_MAX) root_id[r] = next++;
    }
    for (std::size_t i = 0; i < mesh.positions.size(); ++i) {
        const std::uint32_t r = uf.find(static_cast<std::uint32_t>(i));
        out[i] = root_id[r];
    }
    if (count) *count = next;
    return out;
}

Aabb box_of(const Vec3& a, const Vec3& b, const Vec3& c) {
    return {{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}), std::min({a.z, b.z, c.z})},
            {std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}), std::max({a.z, b.z, c.z})}};
}

void grow(Aabb& box, const Aabb& other) {
    box.min = {std::min(box.min.x, other.min.x), std::min(box.min.y, other.min.y), std::min(box.min.z, other.min.z)};
    box.max = {std::max(box.max.x, other.max.x), std::max(box.max.y, other.max.y), std::max(box.max.z, other.max.z)};
}

bool overlaps(const Aabb& a, const Aabb& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y && a.min.z <= b.max.z &&
           b.min.z <= a.max.z;
}

double box_distance2(const Aabb& b, const Vec3& p) {
    const double dx = std::max({b.min.x - p.x, 0.0, p.x - b.max.x});
    const double dy = std::max({b.min.y - p.y, 0.0, p.y - b.max.y});
    const double dz = std::max({b.min.z - p.z, 0.0, p.z - b.max.z});
    return dx * dx + dy * dy + dz * dz;
}

// Bounding volume hierarchy over a triangle list (leaves of up to four triangles, median split on the longest axis).
struct Bvh {
    struct Node {
        Aabb box;
        std::uint32_t left{}, right{}; // children when count == 0
        std::uint32_t start{}, count{}; // leaf range in order
    };
    std::vector<Node> nodes;
    std::vector<std::uint32_t> order;
    std::vector<Aabb> boxes;

    Bvh(const std::vector<Vec3>& pos, const std::vector<std::array<std::uint32_t, 3>>& tris, const std::vector<std::uint32_t>& ids)
        : order(ids) {
        boxes.resize(tris.size());
        for (std::uint32_t t : ids) boxes[t] = box_of(pos[tris[t][0]], pos[tris[t][1]], pos[tris[t][2]]);
        if (!order.empty()) build(0, static_cast<std::uint32_t>(order.size()));
    }

    std::uint32_t build(std::uint32_t start, std::uint32_t count) {
        const auto index = static_cast<std::uint32_t>(nodes.size());
        nodes.push_back({});
        Aabb box = boxes[order[start]];
        Aabb centroids{centre(order[start]), centre(order[start])};
        for (std::uint32_t i = start + 1; i < start + count; ++i) {
            grow(box, boxes[order[i]]);
            const Vec3 c = centre(order[i]);
            grow(centroids, Aabb{c, c});
        }
        nodes[index].box = box;
        if (count <= 4) {
            nodes[index].start = start;
            nodes[index].count = count;
            return index;
        }
        const Vec3 extent = sub(centroids.max, centroids.min);
        const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
        const std::uint32_t half = count / 2;
        std::nth_element(order.begin() + start, order.begin() + start + half, order.begin() + start + count,
                         [&](std::uint32_t a, std::uint32_t b) { return coord(centre(a), axis) < coord(centre(b), axis); });
        const std::uint32_t left = build(start, half);
        const std::uint32_t right = build(start + half, count - half);
        nodes[index].left = left;
        nodes[index].right = right;
        return index;
    }

    Vec3 centre(std::uint32_t t) const { return mul(add(boxes[t].min, boxes[t].max), 0.5); }
    static double coord(const Vec3& v, int axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }
};

// Closest point on triangle abc to p (Ericson, Real-Time Collision Detection 5.1.5).
Vec3 closest_on_triangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.0 && d2 <= 0.0) return a;
    const Vec3 bp = sub(p, b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) return add(a, mul(ab, d1 / (d1 - d3)));
    const Vec3 cp = sub(p, c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) return add(a, mul(ac, d2 / (d2 - d6)));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    const double denom = 1.0 / (va + vb + vc);
    return add(a, add(mul(ab, vb * denom), mul(ac, vc * denom)));
}

// Nearest point of the mesh to p (ties keep the first found in traversal order, which is deterministic).
Vec3 nearest_point(const Bvh& bvh, const IndexedMesh& m, const Vec3& p, double* distance = nullptr) {
    double best = std::numeric_limits<double>::infinity();
    Vec3 best_point = p;
    std::uint32_t stack[128];
    int top = 0;
    stack[top++] = 0;
    while (top) {
        const Bvh::Node& node = bvh.nodes[stack[--top]];
        if (box_distance2(node.box, p) >= best) continue;
        if (node.count) {
            for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
                const auto& t = m.triangles[bvh.order[i]];
                const Vec3 q = closest_on_triangle(p, m.positions[t[0]], m.positions[t[1]], m.positions[t[2]]);
                const Vec3 d = sub(p, q);
                const double d2 = dot(d, d);
                if (d2 < best) {
                    best = d2;
                    best_point = q;
                }
            }
        } else {
            const double dl = box_distance2(bvh.nodes[node.left].box, p);
            const double dr = box_distance2(bvh.nodes[node.right].box, p);
            if (top + 2 > 128) throw std::runtime_error("bounding volume hierarchy deeper than supported");
            if (dl < dr) {
                stack[top++] = node.right;
                stack[top++] = node.left;
            } else {
                stack[top++] = node.left;
                stack[top++] = node.right;
            }
        }
    }
    if (distance) *distance = std::sqrt(best);
    return best_point;
}

double nearest_distance(const Bvh& bvh, const IndexedMesh& m, const Vec3& p) {
    double best = std::numeric_limits<double>::infinity();
    std::uint32_t stack[128];
    int top = 0;
    stack[top++] = 0;
    while (top) {
        const Bvh::Node& node = bvh.nodes[stack[--top]];
        if (box_distance2(node.box, p) >= best) continue;
        if (node.count) {
            for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
                const auto& t = m.triangles[bvh.order[i]];
                const Vec3 q = closest_on_triangle(p, m.positions[t[0]], m.positions[t[1]], m.positions[t[2]]);
                const Vec3 d = sub(p, q);
                best = std::min(best, dot(d, d));
            }
        } else {
            const double dl = box_distance2(bvh.nodes[node.left].box, p);
            const double dr = box_distance2(bvh.nodes[node.right].box, p);
            if (top + 2 > 128) throw std::runtime_error("bounding volume hierarchy deeper than supported");
            if (dl < dr) {
                stack[top++] = node.right;
                stack[top++] = node.left;
            } else {
                stack[top++] = node.left;
                stack[top++] = node.right;
            }
        }
    }
    return std::sqrt(best);
}

// Triangles of positive area (index list).
std::vector<std::uint32_t> area_triangles(const IndexedMesh& m, std::vector<double>* areas) {
    std::vector<std::uint32_t> out;
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t) {
        const auto& tri = m.triangles[t];
        const double a = triangle_area(m.positions[tri[0]], m.positions[tri[1]], m.positions[tri[2]]);
        if (a > 0.0) {
            out.push_back(t);
            if (areas) areas->push_back(a);
        }
    }
    return out;
}

struct SplitMix {
    std::uint64_t state;
    double next() {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        z ^= z >> 31;
        return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0);
    }
};

std::vector<Vec3> sample_surface(const IndexedMesh& m, std::size_t count, std::uint64_t seed) {
    std::vector<double> areas;
    const auto tris = area_triangles(m, &areas);
    std::vector<double> cumulative(areas.size());
    double total = 0.0;
    for (std::size_t i = 0; i < areas.size(); ++i) cumulative[i] = (total += areas[i]);
    std::vector<Vec3> out;
    std::vector<char> used(m.positions.size(), 0);
    for (std::uint32_t t : tris)
        for (std::uint32_t i : m.triangles[t])
            if (!used[i]) {
                used[i] = 1;
                out.push_back(m.positions[i]);
            }
    SplitMix rng{seed};
    for (std::size_t s = 0; s < count; ++s) {
        const double pick = rng.next() * total;
        const std::size_t k = std::min<std::size_t>(
            static_cast<std::size_t>(std::upper_bound(cumulative.begin(), cumulative.end(), pick) - cumulative.begin()), tris.size() - 1);
        const auto& tri = m.triangles[tris[k]];
        const double r = std::sqrt(rng.next()), r2 = rng.next();
        const double u = 1.0 - r, v = r * (1.0 - r2), w = r * r2;
        const Vec3 &a = m.positions[tri[0]], &b = m.positions[tri[1]], &c = m.positions[tri[2]];
        out.push_back(add(add(mul(a, u), mul(b, v)), mul(c, w)));
    }
    return out;
}

double nearest_rank(std::vector<double> values, double fraction) {
    if (values.empty()) return 0.0;
    std::size_t rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(values.size())));
    rank = std::clamp<std::size_t>(rank, 1, values.size()) - 1;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(rank), values.end());
    return values[rank];
}

std::vector<double> directed(const IndexedMesh& from, const IndexedMesh& to, std::size_t samples, std::uint64_t seed, DistanceStats& stats) {
    const auto target = area_triangles(to, nullptr);
    const Bvh bvh(to.positions, to.triangles, target);
    const auto points = sample_surface(from, samples, seed);
    std::vector<double> d(points.size());
    double sum = 0.0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        d[i] = nearest_distance(bvh, to, points[i]);
        sum += d[i];
        stats.max_m = std::max(stats.max_m, d[i]);
    }
    stats.samples = points.size();
    stats.mean_m = points.empty() ? 0.0 : sum / static_cast<double>(points.size());
    stats.p95_m = nearest_rank(d, 0.95);
    return d;
}

// Segment pq against triangle abc, touching included.
bool segment_hits_triangle(const Vec3& p, const Vec3& q, const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 n = cross(sub(b, a), sub(c, a));
    const double dp = dot(n, sub(p, a)), dq = dot(n, sub(q, a));
    if ((dp > 0.0 && dq > 0.0) || (dp < 0.0 && dq < 0.0) || dp == dq) return false;
    const double t = dp / (dp - dq);
    const Vec3 x = add(p, mul(sub(q, p), t));
    const double s0 = dot(n, cross(sub(b, a), sub(x, a)));
    const double s1 = dot(n, cross(sub(c, b), sub(x, b)));
    const double s2 = dot(n, cross(sub(a, c), sub(x, c)));
    return (s0 >= 0.0 && s1 >= 0.0 && s2 >= 0.0) || (s0 <= 0.0 && s1 <= 0.0 && s2 <= 0.0);
}

// 2D test for coplanar triangles projected on the dominant plane of n.
bool coplanar_overlap(const std::array<Vec3, 3>& A, const std::array<Vec3, 3>& B, const Vec3& n) {
    const double ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
    auto proj = [&](const Vec3& v) -> Vec2 { return az >= ax && az >= ay ? Vec2{v.x, v.y} : (ay >= ax ? Vec2{v.x, v.z} : Vec2{v.y, v.z}); };
    auto orient = [](Vec2 a, Vec2 b, Vec2 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); };
    auto seg = [&](Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) {
        const double d1 = orient(p3, p4, p1), d2 = orient(p3, p4, p2), d3 = orient(p1, p2, p3), d4 = orient(p1, p2, p4);
        if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0))) return true;
        auto on = [](Vec2 a, Vec2 b, Vec2 c) {
            return std::min(a.x, b.x) <= c.x && c.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= c.y && c.y <= std::max(a.y, b.y);
        };
        return (d1 == 0 && on(p3, p4, p1)) || (d2 == 0 && on(p3, p4, p2)) || (d3 == 0 && on(p1, p2, p3)) || (d4 == 0 && on(p1, p2, p4));
    };
    auto inside = [&](Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
        const double s0 = orient(a, b, p), s1 = orient(b, c, p), s2 = orient(c, a, p);
        return (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
    };
    std::array<Vec2, 3> a{proj(A[0]), proj(A[1]), proj(A[2])}, b{proj(B[0]), proj(B[1]), proj(B[2])};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            if (seg(a[i], a[(i + 1) % 3], b[j], b[(j + 1) % 3])) return true;
    return inside(a[0], b[0], b[1], b[2]) || inside(b[0], a[0], a[1], a[2]);
}

bool triangles_intersect(const std::array<Vec3, 3>& A, const std::array<Vec3, 3>& B) {
    const Vec3 nb = cross(sub(B[1], B[0]), sub(B[2], B[0]));
    const double d0 = dot(nb, sub(A[0], B[0])), d1 = dot(nb, sub(A[1], B[0])), d2 = dot(nb, sub(A[2], B[0]));
    if ((d0 > 0 && d1 > 0 && d2 > 0) || (d0 < 0 && d1 < 0 && d2 < 0)) return false;
    if (d0 == 0 && d1 == 0 && d2 == 0) return coplanar_overlap(A, B, nb);
    for (int i = 0; i < 3; ++i) {
        if (segment_hits_triangle(A[i], A[(i + 1) % 3], B[0], B[1], B[2])) return true;
        if (segment_hits_triangle(B[i], B[(i + 1) % 3], A[0], A[1], A[2])) return true;
    }
    return false;
}

} // namespace

std::vector<std::uint32_t> triangle_components(const IndexedMesh& mesh) {
    check_mesh(mesh);
    const auto pc = position_components(mesh, nullptr);
    std::vector<std::uint32_t> out;
    out.reserve(mesh.triangles.size());
    for (const auto& t : mesh.triangles) out.push_back(pc[t[0]]);
    return out;
}

ValidationReport validate(const IndexedMesh& mesh, const ValidationOptions& options) {
    if (!std::isfinite(options.zero_area_epsilon_m2) || options.zero_area_epsilon_m2 < 0.0)
        throw std::invalid_argument("zero_area_epsilon_m2 must be finite and >= 0");
    if (options.self_intersections && options.max_intersection_pairs == 0)
        throw std::invalid_argument("max_intersection_pairs must be positive");
    check_mesh(mesh);
    ValidationReport r;
    r.triangles = mesh.triangles.size();
    r.vertices = mesh.positions.size();

    std::uint32_t component_count = 0;
    const auto pc = position_components(mesh, &component_count);
    r.components.resize(component_count);
    for (auto& c : r.components) c.first_triangle = UINT32_MAX;
    std::vector<char> used(mesh.positions.size(), 0);
    bool first = true;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t) {
        const auto& tri = mesh.triangles[t];
        ComponentInfo& c = r.components[pc[tri[0]]];
        if (c.first_triangle == UINT32_MAX) c.first_triangle = t;
        ++c.triangles;
        const double area = triangle_area(mesh.positions[tri[0]], mesh.positions[tri[1]], mesh.positions[tri[2]]);
        c.area_m2 += area;
        r.surface_area_m2 += area;
        if (tri[0] == tri[1] || tri[1] == tri[2] || tri[0] == tri[2])
            ++r.repeated_index_triangles;
        else if (area <= options.zero_area_epsilon_m2)
            ++r.zero_area_triangles;
        for (std::uint32_t i : tri) {
            if (used[i]) continue;
            used[i] = 1;
            ++r.referenced_vertices;
            ++r.components[pc[i]].vertices;
            const Vec3& p = mesh.positions[i];
            if (first) {
                r.bounds = {p, p};
                first = false;
            } else {
                grow(r.bounds, Aabb{p, p});
            }
        }
    }

    struct EdgeUse {
        std::uint32_t count{};
        std::uint32_t forward{}; // uses traversing low -> high index
    };
    std::unordered_map<std::uint64_t, EdgeUse> edges;
    edges.reserve(mesh.triangles.size() * 2);
    for (const auto& tri : mesh.triangles)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = tri[k], b = tri[(k + 1) % 3];
            if (a == b) continue;
            EdgeUse& e = edges[edge_key(a, b)];
            ++e.count;
            if (a < b) ++e.forward;
        }
    r.edges = edges.size();
    for (const auto& [key, e] : edges) {
        if (e.count == 1) ++r.boundary_edges;
        else if (e.count > 2) ++r.non_manifold_edges;
        else if (e.forward != 1) ++r.inconsistent_winding_edges;
    }

    if (options.self_intersections) {
        r.self_intersections_checked = true;
        std::vector<std::uint32_t> ids;
        for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t) {
            const auto& tri = mesh.triangles[t];
            if (tri[0] != tri[1] && tri[1] != tri[2] && tri[0] != tri[2]) ids.push_back(t);
        }
        const Bvh bvh(mesh.positions, mesh.triangles, ids);
        std::vector<std::uint32_t> stack;
        for (std::uint32_t t : ids) {
            if (r.self_intersections_incomplete) break;
            const auto& ta = mesh.triangles[t];
            const std::array<Vec3, 3> A{mesh.positions[ta[0]], mesh.positions[ta[1]], mesh.positions[ta[2]]};
            const Aabb& box = bvh.boxes[t];
            stack.assign(1, 0);
            while (!stack.empty() && !r.self_intersections_incomplete) {
                const Bvh::Node& node = bvh.nodes[stack.back()];
                stack.pop_back();
                if (!overlaps(node.box, box)) continue;
                if (!node.count) {
                    stack.push_back(node.left);
                    stack.push_back(node.right);
                    continue;
                }
                for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
                    const std::uint32_t u = bvh.order[i];
                    if (u <= t || !overlaps(bvh.boxes[u], box)) continue;
                    const auto& tb = mesh.triangles[u];
                    bool shares = false;
                    for (std::uint32_t x : ta)
                        for (std::uint32_t y : tb) shares = shares || x == y;
                    if (shares) continue;
                    if (r.intersection_pairs_tested == options.max_intersection_pairs) {
                        r.self_intersections_incomplete = true;
                        break;
                    }
                    ++r.intersection_pairs_tested;
                    const std::array<Vec3, 3> B{mesh.positions[tb[0]], mesh.positions[tb[1]], mesh.positions[tb[2]]};
                    if (triangles_intersect(A, B)) ++r.self_intersecting_pairs;
                }
            }
        }
    }
    return r;
}

namespace {

// Position triple of a triangle rotated so the smallest index comes first: equal for the same winding.
std::array<std::uint32_t, 3> oriented(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    if (b < a && b < c) return {b, c, a};
    if (c < a && c < b) return {c, a, b};
    return {a, b, c};
}

struct TripleKeyHash {
    std::size_t operator()(const std::array<std::uint32_t, 3>& t) const {
        std::uint64_t h = 0x9e3779b97f4a7c15ull;
        for (std::uint32_t x : t) {
            h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            h *= 0xbf58476d1ce4e5b9ull;
        }
        return static_cast<std::size_t>(h ^ (h >> 31));
    }
};

// meshoptimizer can leave two output triangles on the same three positions with opposite winding: a zero-volume fin
// hanging on one surface edge, which then has four uses (measured on Meshy highs: every non-manifold edge the
// simplifier created was such a fin). A back-to-back pair encloses nothing, so it is removed unless both triangles
// exist with that winding in the source (a source fin is kept). Compacts `out` and returns its new index count.
std::size_t drop_created_fins(std::vector<unsigned int>& out, std::size_t count, const std::vector<std::uint32_t>& rv_position,
                              const std::unordered_set<std::array<std::uint32_t, 3>, TripleKeyHash>& source_oriented, std::size_t& pairs) {
    // Per position set and winding: created triangles first, then those present in the source.
    struct Sides {
        std::array<std::vector<std::size_t>, 2> created, kept;
    };
    std::unordered_map<std::array<std::uint32_t, 3>, Sides, TripleKeyHash> groups;
    for (std::size_t i = 0; i < count; i += 3) {
        const std::uint32_t a = rv_position[out[i]], b = rv_position[out[i + 1]], c = rv_position[out[i + 2]];
        if (a == b || b == c || a == c) continue;
        const auto key = oriented(a, b, c);
        std::array<std::uint32_t, 3> sorted = key;
        std::sort(sorted.begin(), sorted.end());
        const int side = key == oriented(sorted[0], sorted[1], sorted[2]) ? 0 : 1;
        auto& g = groups[sorted];
        (source_oriented.count(key) ? g.kept : g.created)[static_cast<std::size_t>(side)].push_back(i);
    }
    std::vector<char> drop(count / 3, 0);
    pairs = 0;
    for (auto& [key, g] : groups) {
        std::array<std::vector<std::size_t>, 2> side;
        for (int k = 0; k < 2; ++k) {
            side[k] = g.created[k];
            side[k].insert(side[k].end(), g.kept[k].begin(), g.kept[k].end());
        }
        const std::size_t n = std::min(side[0].size(), side[1].size());
        for (std::size_t k = 0; k < n; ++k) {
            if (k >= g.created[0].size() && k >= g.created[1].size()) break; // both from the source: a source fin
            drop[side[0][k] / 3] = drop[side[1][k] / 3] = 1;
            ++pairs;
        }
    }
    if (pairs == 0) return count;
    std::size_t w = 0;
    for (std::size_t i = 0; i < count; i += 3)
        if (!drop[i / 3]) {
            out[w] = out[i];
            out[w + 1] = out[i + 1];
            out[w + 2] = out[i + 2];
            w += 3;
        }
    return w;
}

} // namespace

SimplifyResult simplify(const IndexedMesh& mesh, const SimplifyOptions& options) {
    check_mesh(mesh);
    const std::size_t source = mesh.triangles.size();
    if (source == 0) throw std::invalid_argument("cannot simplify an empty mesh");
    if (options.target_triangles == 0 && !(options.target_ratio > 0.0 && options.target_ratio <= 1.0))
        throw std::invalid_argument("target_ratio must be in (0, 1]");
    if (options.target_triangles > source) throw std::invalid_argument("target_triangles exceeds the source triangle count");
    if (std::isnan(options.max_error_m) || options.max_error_m <= 0.0) throw std::invalid_argument("max_error_m must be > 0");
    if (!std::isfinite(options.uv_weight) || options.uv_weight < 0.0) throw std::invalid_argument("uv_weight must be finite and >= 0");
    if (options.uv_texture_px > 0 &&
        (!std::isfinite(options.uv_density_floor_px_cm) || !(options.uv_density_floor_px_cm > 0.0) || !std::isfinite(options.uv_area_epsilon) ||
         !(options.uv_area_epsilon > 0.0)))
        throw std::invalid_argument("the UV legality guard needs a finite density floor > 0 and a finite UV area epsilon > 0");
    if (source * 3 > 0xffffffffu) throw std::invalid_argument("too many triangles");

    std::size_t target = options.target_triangles;
    if (target == 0) target = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(options.target_ratio * static_cast<double>(source))));
    target = std::min(target, source);

    // Render vertices: one per distinct (position, material, corner UV). Material and UV splits become seams the
    // simplifier may only collapse along, never across.
    struct Key {
        std::uint32_t position, material;
        std::uint64_t u, v;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const {
            std::uint64_t h = 1469598103934665603ull;
            for (std::uint64_t x : {std::uint64_t{k.position}, std::uint64_t{k.material}, k.u, k.v}) {
                h ^= x;
                h *= 1099511628211ull;
            }
            return static_cast<std::size_t>(h);
        }
    };
    auto bits = [](double d) {
        if (d == 0.0) d = 0.0;
        std::uint64_t b;
        std::memcpy(&b, &d, sizeof b);
        return b;
    };
    std::unordered_map<Key, std::uint32_t, KeyHash> lookup;
    std::vector<std::uint32_t> rv_position, rv_material;
    std::vector<Vec2> rv_uv;
    std::vector<unsigned int> indices(source * 3);
    for (std::size_t t = 0; t < source; ++t)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t p = mesh.triangles[t][k];
            const Vec2 uv = mesh.corner_uv ? (*mesh.corner_uv)[t][k] : Vec2{};
            const Key key{p, mesh.material_domain[t], bits(uv.x), bits(uv.y)};
            auto [it, inserted] = lookup.try_emplace(key, static_cast<std::uint32_t>(rv_position.size()));
            if (inserted) {
                rv_position.push_back(p);
                rv_material.push_back(mesh.material_domain[t]);
                rv_uv.push_back(uv);
            }
            indices[t * 3 + static_cast<std::size_t>(k)] = it->second;
        }
    const std::size_t rv_count = rv_position.size();

    Aabb box{mesh.positions[mesh.triangles[0][0]], mesh.positions[mesh.triangles[0][0]]};
    for (std::uint32_t p : rv_position) grow(box, Aabb{mesh.positions[p], mesh.positions[p]});
    const Vec3 centre = mul(add(box.min, box.max), 0.5);
    std::vector<float> rv_xyz(rv_count * 3), rv_attr(rv_count * 2);
    for (std::size_t i = 0; i < rv_count; ++i) {
        const Vec3 p = sub(mesh.positions[rv_position[i]], centre);
        rv_xyz[i * 3] = static_cast<float>(p.x);
        rv_xyz[i * 3 + 1] = static_cast<float>(p.y);
        rv_xyz[i * 3 + 2] = static_cast<float>(p.z);
        rv_attr[i * 2] = static_cast<float>(rv_uv[i].x);
        rv_attr[i * 2 + 1] = static_cast<float>(rv_uv[i].y);
    }
    std::vector<std::uint32_t> wedges(mesh.positions.size(), 0);
    for (std::uint32_t p : rv_position) ++wedges[p];

    std::uint32_t component_count = 0;
    const auto pc = position_components(mesh, &component_count);
    std::vector<double> component_area(component_count, 0.0);
    for (const auto& tri : mesh.triangles)
        component_area[pc[tri[0]]] += triangle_area(mesh.positions[tri[0]], mesh.positions[tri[1]], mesh.positions[tri[2]]);
    std::vector<char> locked_component(component_count, 0);
    std::vector<char> locked_position(mesh.positions.size(), 0);
    // Edges used by more than two triangles in the source are not the simplifier's doing.
    std::unordered_set<std::uint64_t> source_non_manifold;
    {
        std::unordered_map<std::uint64_t, std::uint32_t> uses;
        uses.reserve(source * 2);
        for (const auto& t : mesh.triangles)
            for (int k = 0; k < 3; ++k)
                if (t[k] != t[(k + 1) % 3]) ++uses[edge_key(t[k], t[(k + 1) % 3])];
        for (const auto& [key, n] : uses)
            if (n > 2) source_non_manifold.insert(key);
    }

    std::unordered_set<std::array<std::uint32_t, 3>, TripleKeyHash> source_oriented;
    source_oriented.reserve(source);
    for (const auto& t : mesh.triangles) source_oriented.insert(oriented(t[0], t[1], t[2]));

    // UV legality guard: the source render-vertex triangles (an unchanged one keeps the source's UV), the source chart
    // orientation of each render vertex and the source 1-ring of every position (the neighbours whose collapses could
    // rebuild an illegal triangle on locked corners). A render vertex is oriented (+1 / -1) only when every incident
    // source triangle with UV area turns the same way. The render-vertex key holds no chart identity, so mirrored charts
    // touching at one shared vertex (same position, material and UV), or a vertex without UV area, leave it unoriented
    // (0): it never votes, and a rebuilt triangle is judged by its oriented corners only (see the loop).
    const bool uv_guard = options.uv_texture_px > 0 && mesh.corner_uv.has_value();
    const double uv_px = static_cast<double>(options.uv_texture_px);
    const UvIslandOptions island_defaults;
    std::unordered_set<std::array<std::uint32_t, 3>, TripleKeyHash> source_rv_oriented;
    std::vector<signed char> rv_sign;
    std::vector<std::uint32_t> ring_start, ring;
    std::size_t unoriented_vertices = 0;
    if (uv_guard) {
        source_rv_oriented.reserve(source);
        std::vector<unsigned char> turns(rv_count, 0);  // bit 0: a positive incident triangle, bit 1: a negative one
        for (std::size_t t = 0; t < source; ++t) {
            const unsigned a = indices[t * 3], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
            source_rv_oriented.insert(oriented(a, b, c));
            const double s = signed_uv_area(rv_uv[a], rv_uv[b], rv_uv[c]);
            const unsigned char bit = s > options.uv_area_epsilon ? 1 : s < -options.uv_area_epsilon ? 2 : 0;
            turns[a] |= bit, turns[b] |= bit, turns[c] |= bit;
        }
        rv_sign.resize(rv_count);
        for (std::size_t i = 0; i < rv_count; ++i) {
            rv_sign[i] = static_cast<signed char>(turns[i] == 1 ? 1 : turns[i] == 2 ? -1 : 0);
            unoriented_vertices += rv_sign[i] == 0;
        }
        ring_start.assign(mesh.positions.size() + 1, 0);
        for (const auto& t : mesh.triangles)
            for (std::uint32_t i : t) ring_start[i + 1] += 2;
        for (std::size_t i = 0; i < mesh.positions.size(); ++i) ring_start[i + 1] += ring_start[i];
        ring.resize(ring_start.back());
        std::vector<std::uint32_t> fill(ring_start.begin(), ring_start.end() - 1);
        for (const auto& t : mesh.triangles)
            for (int k = 0; k < 3; ++k) {
                ring[fill[t[k]]++] = t[(k + 1) % 3];
                ring[fill[t[k]]++] = t[(k + 2) % 3];
            }
    }

    const bool use_uv = mesh.corner_uv.has_value() && options.uv_weight > 0.0;
    const float weights[2] = {static_cast<float>(options.uv_weight), static_cast<float>(options.uv_weight)};
    const float error = std::isinf(options.max_error_m) ? std::numeric_limits<float>::max() : static_cast<float>(options.max_error_m);
    const unsigned int flags = meshopt_SimplifyErrorAbsolute | (options.lock_borders ? meshopt_SimplifyLockBorder : 0u);

    SimplifyResult result;
    result.source_triangles = source;
    result.target_triangles = target;
    result.uv_unoriented_vertices = unoriented_vertices;
    std::vector<unsigned int> out(indices.size());
    std::size_t out_count = 0;
    float meshopt_error = 0.0f;
    for (;;) {
        std::vector<unsigned char> lock(rv_count, 0);
        for (std::size_t i = 0; i < rv_count; ++i) {
            const std::uint32_t p = rv_position[i];
            lock[i] = static_cast<unsigned char>((options.seams == SeamPolicy::Lock && wedges[p] > 1) || locked_component[pc[p]] ||
                                                 locked_position[p]);
        }
        out_count = meshopt_simplifyWithAttributes(out.data(), indices.data(), indices.size(), rv_xyz.data(), rv_count, sizeof(float) * 3,
                                                   use_uv ? rv_attr.data() : nullptr, use_uv ? sizeof(float) * 2 : 0, use_uv ? weights : nullptr,
                                                   use_uv ? 2 : 0, lock.data(), target * 3, error, flags, &meshopt_error);
        out_count = drop_created_fins(out, out_count, rv_position, source_oriented, result.dropped_fin_pairs);
        ++result.passes;
        // A source component with area must keep area; lock every component that vanished and run again.
        std::vector<double> kept(component_count, 0.0);
        for (std::size_t i = 0; i < out_count; i += 3) {
            const std::uint32_t a = rv_position[out[i]], b = rv_position[out[i + 1]], c = rv_position[out[i + 2]];
            kept[pc[a]] += triangle_area(mesh.positions[a], mesh.positions[b], mesh.positions[c]);
        }
        bool relock = false;
        for (std::uint32_t c = 0; c < component_count; ++c)
            if (component_area[c] > 0.0 && kept[c] == 0.0 && !locked_component[c]) {
                locked_component[c] = 1;
                result.locked_components.push_back(c);
                relock = true;
            }
        // Locks every unlocked source position inside the region. A vertex from outside the bounds may still collapse
        // into a locked one: when the bounds hold no unlocked position, they double around their centre until they do
        // or cover the whole mesh. Each call that locks something forces another round, so the loop ends.
        const auto lock_region = [&](Aabb region) {
            for (bool locked_any = false; !locked_any;) {
                for (std::size_t q = 0; q < mesh.positions.size(); ++q) {
                    const Vec3& v = mesh.positions[q];
                    if (locked_position[q] || v.x < region.min.x || v.y < region.min.y || v.z < region.min.z ||
                        v.x > region.max.x || v.y > region.max.y || v.z > region.max.z)
                        continue;
                    locked_position[q] = 1;
                    ++result.locked_positions;
                    locked_any = relock = true;
                }
                if (region.min.x <= box.min.x && region.min.y <= box.min.y && region.min.z <= box.min.z &&
                    region.max.x >= box.max.x && region.max.y >= box.max.y && region.max.z >= box.max.z)
                    break;
                const Vec3 mid = mul(add(region.min, region.max), 0.5);
                const Vec3 half = sub(region.max, mid);
                const Vec3 grown{std::max(half.x, 1e-6), std::max(half.y, 1e-6), std::max(half.z, 1e-6)};
                region = {sub(mid, mul(grown, 2.0)), add(mid, mul(grown, 2.0))};
            }
        };
        // meshoptimizer 0.21 does not test the link condition of a collapse: between the two sheets of a thin layer
        // (the front and back of cloth) it can glue both sides onto one edge with four triangles, and across a thin
        // neck it can pinch a small piece off its component. Both are locked locally and the simplifier runs again.
        std::unordered_map<std::uint64_t, std::vector<std::size_t>> edge_uses;
        for (std::size_t i = 0; i < out_count; i += 3)
            for (std::size_t k = 0; k < 3; ++k) {
                const std::uint32_t a = rv_position[out[i + k]], b = rv_position[out[i + (k + 1) % 3]];
                if (a != b) edge_uses[edge_key(a, b)].push_back(i);
            }
        for (const auto& [key, uses] : edge_uses) {
            if (uses.size() <= 2 || source_non_manifold.count(key)) continue;
            // Two sheets glued on the edge have more than two distinct opposite vertices; a duplicated source triangle
            // carried by the simplifier has two and is the source's defect, not a created one.
            std::vector<std::uint32_t> apexes;
            for (const std::size_t i : uses)
                for (std::size_t k = 0; k < 3; ++k) {
                    const std::uint32_t a = rv_position[out[i + (k + 1) % 3]], b = rv_position[out[i + (k + 2) % 3]];
                    if (edge_key(a, b) == key) apexes.push_back(rv_position[out[i + k]]);
                }
            std::sort(apexes.begin(), apexes.end());
            if (std::unique(apexes.begin(), apexes.end()) - apexes.begin() <= 2) continue;
            // Start from the bounds of the glued edge itself: locking the bounds of its (possibly large) triangles
            // would spend the triangle budget there and push the error elsewhere.
            const Vec3& end_a = mesh.positions[static_cast<std::uint32_t>(key >> 32)];
            const Vec3& end_b = mesh.positions[static_cast<std::uint32_t>(key & 0xffffffffu)];
            Aabb region{end_a, end_a};
            grow(region, Aabb{end_b, end_b});
            lock_region(region);
        }
        // A source component the simplifier split into several result components lost a thin neck: every piece but
        // the largest is locked (its bounds) so the neck survives the next round.
        UnionFind pieces(static_cast<std::uint32_t>(mesh.positions.size()));
        for (std::size_t i = 0; i < out_count; i += 3) {
            pieces.unite(rv_position[out[i]], rv_position[out[i + 1]]);
            pieces.unite(rv_position[out[i]], rv_position[out[i + 2]]);
        }
        struct Piece {
            std::size_t triangles{};
            Aabb bounds{};
        };
        std::unordered_map<std::uint32_t, std::map<std::uint32_t, Piece>> pieces_of_component; // component -> root -> piece
        for (std::size_t i = 0; i < out_count; i += 3) {
            const std::uint32_t a = rv_position[out[i]];
            Piece& piece = pieces_of_component[pc[a]][pieces.find(a)];
            for (std::size_t k = 0; k < 3; ++k) {
                const Vec3& q = mesh.positions[rv_position[out[i + k]]];
                if (piece.triangles == 0 && k == 0) piece.bounds = {q, q};
                else grow(piece.bounds, Aabb{q, q});
            }
            ++piece.triangles;
        }
        for (const auto& [component, split] : pieces_of_component) {
            if (split.size() < 2) continue;
            const auto largest = std::max_element(split.begin(), split.end(), [](const auto& x, const auto& y) {
                return x.second.triangles < y.second.triangles;
            });
            for (auto it = split.begin(); it != split.end(); ++it)
                if (it != largest) {
                    lock_region(it->second.bounds);
                    ++result.relocked_split_pieces;
                }
        }
        // UV legality: a rebuilt triangle must turn the way its oriented corners agree on (no oriented corner, or corners
        // that disagree, give no source reference: refused, never waved through), keep a UV area above the epsilon and,
        // with 3D area (uv.islands has no Jacobian without it), the uv.islands local density floor. An illegal one locks
        // its corners and their source 1-ring; when all of those are locked already, the bounds-doubling lock guarantees
        // progress, so the loop still ends. Triangles are judged in their written corner order, as uv.islands reads them.
        std::size_t illegal_this_pass = 0;
        if (uv_guard) {
            for (std::size_t i = 0; i < out_count; i += 3) {
                const unsigned ra = out[i], rb = out[i + 1], rc = out[i + 2];
                if (source_rv_oriented.count(oriented(ra, rb, rc))) continue;
                const Vec3 &qa = mesh.positions[rv_position[ra]], &qb = mesh.positions[rv_position[rb]], &qc = mesh.positions[rv_position[rc]];
                const double s = signed_uv_area(rv_uv[ra], rv_uv[rb], rv_uv[rc]);
                int positive = 0, negative = 0;
                for (const unsigned r : {ra, rb, rc}) {
                    positive += rv_sign[r] > 0;
                    negative += rv_sign[r] < 0;
                }
                const bool no_reference = (positive > 0) == (negative > 0);  // no oriented corner, or corners that disagree
                bool illegal = !(std::abs(s) > options.uv_area_epsilon) || no_reference || (positive > 0 ? s < 0.0 : s > 0.0);
                const Vec3 n = cross(sub(qb, qa), sub(qc, qa));
                if (!illegal && std::hypot(n.x, n.y, n.z) / 2.0 > island_defaults.geometry_area_epsilon_m2)
                    illegal = !(uv_min_density_px_cm(qa, qb, qc, rv_uv[ra], rv_uv[rb], rv_uv[rc], uv_px, uv_px) >= options.uv_density_floor_px_cm);
                if (!illegal) continue;
                ++illegal_this_pass;
                bool locked_new = false;
                const auto lock_one = [&](std::uint32_t q) {
                    if (locked_position[q]) return;
                    locked_position[q] = 1;
                    ++result.locked_positions;
                    locked_new = true;
                };
                for (const unsigned r : {ra, rb, rc}) {
                    const std::uint32_t p = rv_position[r];
                    lock_one(p);
                    for (std::uint32_t q = ring_start[p]; q < ring_start[p + 1]; ++q) lock_one(ring[q]);
                }
                if (locked_new) {
                    relock = true;
                } else {
                    Aabb region{qa, qa};
                    grow(region, Aabb{qb, qb});
                    grow(region, Aabb{qc, qc});
                    lock_region(region);
                }
            }
            result.uv_illegal_candidates += illegal_this_pass;
        }
        result.uv_illegal_in_result = illegal_this_pass;
        if (!relock) break;
    }
    std::sort(result.locked_components.begin(), result.locked_components.end());

    // Rebuild a compact IndexedMesh with source positions, corner UVs and materials. A triangle whose three render
    // vertices match a source triangle (same winding, any rotation) keeps that triangle's source id.
    struct Triple {
        unsigned a, b, c;
        bool operator==(const Triple&) const = default;
    };
    struct TripleHash {
        std::size_t operator()(const Triple& t) const {
            return static_cast<std::size_t>(((static_cast<std::uint64_t>(t.a) * 0x9e3779b97f4a7c15ull) ^ t.b) * 0xbf58476d1ce4e5b9ull ^ t.c);
        }
    };
    auto triple = [](unsigned a, unsigned b, unsigned c) {
        if (b < a && b < c) return Triple{b, c, a};
        if (c < a && c < b) return Triple{c, a, b};
        return Triple{a, b, c};
    };
    std::unordered_map<Triple, std::uint32_t, TripleHash> unchanged;
    unchanged.reserve(source);
    for (std::size_t t = 0; t < source; ++t)
        unchanged.try_emplace(triple(indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2]),
                              mesh.source_triangle.empty() ? static_cast<std::uint32_t>(t) : mesh.source_triangle[t]);

    IndexedMesh& m = result.mesh;
    if (mesh.corner_uv) m.corner_uv.emplace();
    std::vector<std::uint32_t> remap(mesh.positions.size(), UINT32_MAX);
    for (std::size_t i = 0; i < out_count; i += 3) {
        std::array<std::uint32_t, 3> tri{};
        std::array<Vec2, 3> uv{};
        for (int k = 0; k < 3; ++k) {
            const unsigned v = out[i + static_cast<std::size_t>(k)];
            const std::uint32_t p = rv_position[v];
            if (remap[p] == UINT32_MAX) {
                remap[p] = static_cast<std::uint32_t>(m.positions.size());
                m.positions.push_back(mesh.positions[p]);
            }
            tri[static_cast<std::size_t>(k)] = remap[p];
            uv[static_cast<std::size_t>(k)] = rv_uv[v];
        }
        const std::uint32_t material = rv_material[out[i]];
        if (rv_material[out[i + 1]] != material || rv_material[out[i + 2]] != material)
            throw std::logic_error("simplifier produced a triangle spanning two material domains");
        m.triangles.push_back(tri);
        m.material_domain.push_back(material);
        if (m.corner_uv) m.corner_uv->push_back(uv);
        const auto it = unchanged.find(triple(out[i], out[i + 1], out[i + 2]));
        m.source_triangle.push_back(it != unchanged.end() ? it->second : kNoSourceTriangle);
    }
    result.result_triangles = m.triangles.size();
    result.target_met = result.result_triangles <= target;
    result.simplifier_error_m = meshopt_error;
    return result;
}

SurfaceDistance surface_distance(const IndexedMesh& a, const IndexedMesh& b, std::size_t samples_per_side, std::uint64_t seed) {
    if (samples_per_side == 0) throw std::invalid_argument("samples_per_side must be positive");
    check_mesh(a);
    check_mesh(b);
    if (area_triangles(a, nullptr).empty() || area_triangles(b, nullptr).empty())
        throw std::invalid_argument("surface distance needs a positive-area triangle on both meshes");
    SurfaceDistance r;
    auto da = directed(a, b, samples_per_side, seed, r.a_to_b);
    auto db = directed(b, a, samples_per_side, seed ^ 0xa5a5a5a5a5a5a5a5ull, r.b_to_a);
    r.samples = da.size() + db.size();
    r.max_m = std::max(r.a_to_b.max_m, r.b_to_a.max_m);
    da.insert(da.end(), db.begin(), db.end());
    r.p95_m = nearest_rank(std::move(da), 0.95);
    return r;
}

UvDefectCounts uv_defect_counts(const IndexedMesh& mesh, std::uint64_t max_overlap_candidates, std::uint32_t texture_px,
                                double density_floor_px_cm) {
    check_mesh(mesh);
    if (max_overlap_candidates == 0) throw std::invalid_argument("max_overlap_candidates must be positive");
    if (!std::isfinite(density_floor_px_cm) || !(density_floor_px_cm > 0.0)) throw std::invalid_argument("density_floor_px_cm must be finite and > 0");
    UvDefectCounts d;
    if (!mesh.corner_uv || mesh.triangles.empty()) return d;
    d.checked = true;
    UvIslandOptions islands;
    islands.density_floor_px_cm = density_floor_px_cm;
    if (texture_px > 0) islands.texture_width = islands.texture_height = texture_px;
    for (const UvTriangleDiagnostic& t : analyze_uv_islands(mesh, islands).triangles) {
        d.flipped += t.flipped;
        d.folded += t.folded;
        d.degenerate += t.degenerate_uv;
        if (texture_px > 0) d.under_floor += t.under_floor;
    }
    InspectionOptions inspection;
    inspection.density_floor_px_cm = 1.0;
    inspection.max_overlap_candidates = max_overlap_candidates;
    const InspectionReport r = inspect_uv(to_soup(mesh), inspection);
    d.overlap_pairs = r.overlaps.size();
    d.overlap_complete = r.overlap_complete;
    return d;
}

DefectComparison compare_uv_defects(const UvDefectCounts& result, const UvDefectCounts& source) {
    DefectComparison c;
    if (result.checked != source.checked) return c;  // not comparable: inconclusive
    if (!result.checked) {
        c.conclusive = true;
        return c;
    }
    c.conclusive = result.overlap_complete && source.overlap_complete;
    c.added = result.flipped > source.flipped || result.folded > source.folded || result.degenerate > source.degenerate ||
              result.under_floor > source.under_floor || result.overlap_pairs > source.overlap_pairs;
    return c;
}

DefectComparison compare_topology_defects(const ValidationReport& result, const ValidationReport& source) {
    DefectComparison c;
    if (result.self_intersections_checked != source.self_intersections_checked) return c;
    c.conclusive = !result.self_intersections_checked ||
                   (!result.self_intersections_incomplete && !source.self_intersections_incomplete);
    c.added = result.repeated_index_triangles > source.repeated_index_triangles ||
              result.zero_area_triangles > source.zero_area_triangles || result.non_manifold_edges > source.non_manifold_edges ||
              result.inconsistent_winding_edges > source.inconsistent_winding_edges ||
              (result.self_intersections_checked && result.self_intersecting_pairs > source.self_intersecting_pairs);
    return c;
}

LodChain build_lod_chain(const IndexedMesh& mesh, const LodOptions& options) {
    if (options.ratios.empty()) throw std::invalid_argument("LOD ratios must not be empty");
    for (std::size_t i = 0; i < options.ratios.size(); ++i) {
        const double r = options.ratios[i];
        if (!(r > 0.0 && r <= 1.0)) throw std::invalid_argument("LOD ratio must be in (0, 1]");
        if (i && !(r < options.ratios[i - 1])) throw std::invalid_argument("LOD ratios must be strictly decreasing");
    }
    if (options.samples_per_side == 0) throw std::invalid_argument("samples_per_side must be positive");
    check_mesh(mesh);
    LodChain chain;
    chain.source_triangles = mesh.triangles.size();
    const IndexedMesh* previous = &mesh;
    for (double ratio : options.ratios) {
        LodLevel level;
        level.ratio = ratio;
        if (ratio == 1.0) {
            level.result.mesh = mesh;
            if (level.result.mesh.source_triangle.empty())
                for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t) level.result.mesh.source_triangle.push_back(t);
            level.result.source_triangles = level.result.target_triangles = level.result.result_triangles = mesh.triangles.size();
            level.result.target_met = true;
        } else {
            SimplifyOptions o = options.simplify;
            o.target_ratio = 1.0;
            o.target_triangles = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(ratio * static_cast<double>(chain.source_triangles))));
            o.target_triangles = std::min(o.target_triangles, previous->triangles.size());
            level.result = simplify(*previous, o);
        }
        level.error = surface_distance(mesh, level.result.mesh, options.samples_per_side, options.seed);
        chain.levels.push_back(std::move(level));
        previous = &chain.levels.back().result.mesh;
    }
    chain.error_non_decreasing = true;
    for (std::size_t i = 1; i < chain.levels.size(); ++i)
        if (chain.levels[i].error.max_m < chain.levels[i - 1].error.max_m || chain.levels[i].error.p95_m < chain.levels[i - 1].error.p95_m)
            chain.error_non_decreasing = false;
    return chain;
}

// ---- Voxel remesh ----------------------------------------------------------------------------------------------------
namespace {

double coord(const Vec3& v, int k) { return k == 0 ? v.x : (k == 1 ? v.y : v.z); }

// Runs fn(i) for i in [0, count) on `threads` workers; every i writes its own slot, so the result is deterministic.
void parallel_for(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& fn) {
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    auto worker = [&] {
        try {
            for (std::size_t i = next++; i < count; i = next++) fn(i);
        } catch (...) {
            if (!failed.exchange(true)) error = std::current_exception();
            next = count;
        }
    };
    const unsigned n = std::max(1u, static_cast<unsigned>(std::min<std::size_t>(threads, std::max<std::size_t>(count, 1))));
    std::vector<std::thread> pool;
    for (unsigned k = 1; k < n; ++k) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

struct VoxelGrid {
    Vec3 origin{};
    double h{};
    std::size_t n[3]{};  // cells per axis; corners are n + 1 per axis
    Vec3 corner(std::size_t i, std::size_t j, std::size_t k) const {
        return {origin.x + h * static_cast<double>(i), origin.y + h * static_cast<double>(j), origin.z + h * static_cast<double>(k)};
    }
};

// Crossings of the source with the ray through every lattice corner column of one axis, per column sorted by depth
// (lattice units along the ray axis) with the crossing sign (+1 entering the solid: the triangle faces against the
// ray; -1 leaving). Triangles are rasterised on the two column axes. Fill rule for a lattice point exactly on an edge
// or vertex: the edge function of an edge is computed from its lower-index endpoint whichever way the triangle
// traverses it, so the two triangles sharing the edge get exactly opposite values, and a zero belongs to the one
// whose traversal points up (db > 0) or left along a horizontal edge (db == 0, da < 0); the twin excludes it. So a
// ray through a shared edge or vertex of one sheet counts that sheet once; a silhouette edge counts 0 or 2, the same
// parity.
struct AxisCrossings {
    int axis{}, ua{}, ub{};              // ray axis and the two column axes ((axis + 1) % 3, (axis + 2) % 3)
    std::size_t na{}, nb{};              // corners along ua and ub
    std::vector<std::uint32_t> start;    // na * nb + 1 offsets into depth/sign
    std::vector<float> depth;
    std::vector<std::int8_t> sign;
    std::size_t column(std::size_t a, std::size_t b) const { return b * na + a; }
};

bool edge_includes(double da, double db) { return db > 0.0 || (db == 0.0 && da < 0.0); }

AxisCrossings axis_crossings(const IndexedMesh& m, const VoxelGrid& g, int axis) {
    AxisCrossings out;
    out.axis = axis;
    out.ua = (axis + 1) % 3;
    out.ub = (axis + 2) % 3;
    out.na = g.n[out.ua] + 1;
    out.nb = g.n[out.ub] + 1;
    struct Crossing {
        std::uint32_t column;
        float depth;
        std::int8_t sign;
    };
    std::vector<Crossing> found;
    found.reserve(m.triangles.size() * 2);
    for (const auto& t : m.triangles) {
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
        std::uint32_t index[3] = {t[0], t[1], t[2]};
        double a[3], b[3], d[3];
        for (int c = 0; c < 3; ++c) {
            const Vec3& p = m.positions[index[c]];
            a[c] = (coord(p, out.ua) - coord(g.origin, out.ua)) / g.h;
            b[c] = (coord(p, out.ub) - coord(g.origin, out.ub)) / g.h;
            d[c] = (coord(p, axis) - coord(g.origin, axis)) / g.h;
        }
        double area2 = (a[1] - a[0]) * (b[2] - b[0]) - (b[1] - b[0]) * (a[2] - a[0]);
        if (area2 == 0.0) continue;  // edge-on to the ray: no crossing of its own
        // (ua, ub, axis) is right-handed, so a positive 2D area means the triangle faces +axis: the ray leaves there.
        const std::int8_t sign = area2 > 0.0 ? std::int8_t{-1} : std::int8_t{1};
        if (area2 < 0.0) {  // counter-clockwise order in (a, b)
            std::swap(index[1], index[2]);
            std::swap(a[1], a[2]);
            std::swap(b[1], b[2]);
            std::swap(d[1], d[2]);
            area2 = -area2;
        }
        const auto lo_a = static_cast<long long>(std::ceil(std::min({a[0], a[1], a[2]})));
        const auto hi_a = static_cast<long long>(std::floor(std::max({a[0], a[1], a[2]})));
        const auto lo_b = static_cast<long long>(std::ceil(std::min({b[0], b[1], b[2]})));
        const auto hi_b = static_cast<long long>(std::floor(std::max({b[0], b[1], b[2]})));
        const long long a0 = std::max(0LL, lo_a), a1 = std::min(static_cast<long long>(out.na) - 1, hi_a);
        const long long b0 = std::max(0LL, lo_b), b1 = std::min(static_cast<long long>(out.nb) - 1, hi_b);
        if (a0 > a1 || b0 > b1) continue;
        // Edge k runs from corner k to k + 1 and is evaluated from its lower-index endpoint.
        double ea[3], eb[3], oa[3], ob[3], flip[3];
        bool include[3];
        for (int k = 0; k < 3; ++k) {
            const int p = k, q = (k + 1) % 3;
            const bool reversed = index[q] < index[p];
            const int lo = reversed ? q : p, hi = reversed ? p : q;
            ea[k] = a[hi] - a[lo];
            eb[k] = b[hi] - b[lo];
            oa[k] = a[lo];
            ob[k] = b[lo];
            flip[k] = reversed ? -1.0 : 1.0;
            include[k] = edge_includes(ea[k], eb[k]) != reversed;
        }
        for (long long ib = b0; ib <= b1; ++ib)
            for (long long ia = a0; ia <= a1; ++ia) {
                const double xa = static_cast<double>(ia), xb = static_cast<double>(ib);
                double w[3] = {0.0, 0.0, 0.0};
                bool inside = true;
                for (int k = 0; k < 3 && inside; ++k) {
                    w[k] = flip[k] * (ea[k] * (xb - ob[k]) - eb[k] * (xa - oa[k]));
                    inside = w[k] > 0.0 || (w[k] == 0.0 && include[k]);
                }
                if (!inside) continue;
                // w[k] / area2 is the weight of the corner opposite edge k, corner (k + 2) % 3.
                const double depth = (w[0] * d[2] + w[1] * d[0] + w[2] * d[1]) / area2;
                found.push_back({static_cast<std::uint32_t>(out.column(static_cast<std::size_t>(ia), static_cast<std::size_t>(ib))),
                                 static_cast<float>(depth), sign});
            }
    }
    const std::size_t columns = out.na * out.nb;
    out.start.assign(columns + 1, 0);
    for (const Crossing& c : found) ++out.start[c.column + 1];
    for (std::size_t c = 0; c < columns; ++c) out.start[c + 1] += out.start[c];
    out.depth.resize(found.size());
    out.sign.resize(found.size());
    std::vector<std::uint32_t> fill(out.start.begin(), out.start.end() - 1);
    std::vector<std::uint32_t> order(found.size());
    for (const Crossing& c : found) order[fill[c.column]++] = static_cast<std::uint32_t>(&c - found.data());
    for (std::size_t c = 0; c < columns; ++c) {
        std::sort(order.begin() + out.start[c], order.begin() + out.start[c + 1], [&](std::uint32_t x, std::uint32_t y) {
            return found[x].depth < found[y].depth || (found[x].depth == found[y].depth && x < y);
        });
        for (std::uint32_t k = out.start[c]; k < out.start[c + 1]; ++k) {
            out.depth[k] = found[order[k]].depth;
            out.sign[k] = found[order[k]].sign;
        }
    }
    return out;
}

// The boundary crossings of each column: under the even-odd rule every crossing, under the non-zero rule only the
// crossings where the winding leaves or returns to zero (the surface of the union; faces buried inside another part
// are not boundaries). Along one ray a corner is inside when an odd number of boundary crossings lies below it, and
// its distance to the nearest boundary crossing along that ray bounds its distance to the surface from above.
void keep_boundaries(AxisCrossings& c, bool non_zero) {
    std::size_t w = 0;
    std::vector<std::uint32_t> start(c.start.size(), 0);
    const std::size_t columns = c.start.size() - 1;
    for (std::size_t col = 0; col < columns; ++col) {
        int winding = 0;
        for (std::uint32_t q = c.start[col]; q < c.start[col + 1]; ++q) {
            const int before = winding;
            winding += c.sign[q];
            if (!non_zero || before == 0 || winding == 0) c.depth[w++] = c.depth[q];
        }
        start[col + 1] = static_cast<std::uint32_t>(w);
    }
    c.depth.resize(w);
    c.sign.clear();
    c.sign.shrink_to_fit();
    c.start = std::move(start);
}

// Inside/outside of every corner of lattice slice k by the majority of the three axis rays, and the field magnitude:
// the smallest distance to a boundary crossing along the three rays (exact on the axis perpendicular to a flat face,
// an overestimate by at most 1.73 on a surface at 55 degrees to every axis; the interpolation along an edge uses the
// ratio of the two corner magnitudes, so a common overestimate cancels).
struct SliceClassifier {
    const VoxelGrid* g;
    const AxisCrossings* x;  // ray axis 0: columns (j, k)
    const AxisCrossings* y;  // ray axis 1: columns (k, i)
    const AxisCrossings* z;  // ray axis 2: columns (i, j)
    std::vector<std::uint32_t> zpos;  // walking pointer per (i, j) column of the z rays (slices are visited in order)

    SliceClassifier(const VoxelGrid& grid, const AxisCrossings& cx, const AxisCrossings& cy, const AxisCrossings& cz)
        : g(&grid), x(&cx), y(&cy), z(&cz), zpos(cz.start.begin(), cz.start.end() - 1) {}

    // At corner depth d of a column whose pointer p is the first crossing at or beyond d: the vote (odd crossings
    // below) and the distance to the nearest crossing.
    static void sample(const AxisCrossings& c, std::size_t col, std::uint32_t p, float d, std::uint8_t& vote, float& nearest) {
        vote = ((p - c.start[col]) & 1u) ? std::uint8_t{1} : std::uint8_t{0};
        const float below = p > c.start[col] ? d - c.depth[p - 1] : std::numeric_limits<float>::infinity();
        const float above = p < c.start[col + 1] ? c.depth[p] - d : std::numeric_limits<float>::infinity();
        nearest = std::min(below, above);
    }

    void classify(std::size_t k, std::vector<std::uint8_t>& inside, std::vector<float>& magnitude, std::size_t& disputed) {
        const std::size_t nx1 = g->n[0] + 1, ny1 = g->n[1] + 1;
        inside.assign(nx1 * ny1, 0);
        magnitude.assign(nx1 * ny1, std::numeric_limits<float>::infinity());
        std::vector<std::uint8_t> votes(nx1 * ny1, 0);
        std::uint8_t vote = 0;
        float nearest = 0.0f;
        // z rays: advance each column to the corner depth k.
        const auto zk = static_cast<float>(k);
        for (std::size_t j = 0; j < ny1; ++j)
            for (std::size_t i = 0; i < nx1; ++i) {
                const std::size_t c = z->column(i, j);
                std::uint32_t& p = zpos[c];
                while (p < z->start[c + 1] && z->depth[p] < zk) ++p;
                sample(*z, c, p, zk, vote, nearest);
                const std::size_t slot = j * nx1 + i;
                votes[slot] = static_cast<std::uint8_t>(votes[slot] + vote);
                magnitude[slot] = std::min(magnitude[slot], nearest);
            }
        // x rays: columns (j, k), walking along i.
        for (std::size_t j = 0; j < ny1; ++j) {
            const std::size_t c = x->column(j, k);
            std::uint32_t p = x->start[c];
            for (std::size_t i = 0; i < nx1; ++i) {
                const auto xi = static_cast<float>(i);
                while (p < x->start[c + 1] && x->depth[p] < xi) ++p;
                sample(*x, c, p, xi, vote, nearest);
                const std::size_t slot = j * nx1 + i;
                votes[slot] = static_cast<std::uint8_t>(votes[slot] + vote);
                magnitude[slot] = std::min(magnitude[slot], nearest);
            }
        }
        // y rays: columns (k, i), walking along j.
        for (std::size_t i = 0; i < nx1; ++i) {
            const std::size_t c = y->column(k, i);
            std::uint32_t p = y->start[c];
            for (std::size_t j = 0; j < ny1; ++j) {
                const auto yj = static_cast<float>(j);
                while (p < y->start[c + 1] && y->depth[p] < yj) ++p;
                sample(*y, c, p, yj, vote, nearest);
                const std::size_t slot = j * nx1 + i;
                votes[slot] = static_cast<std::uint8_t>(votes[slot] + vote);
                magnitude[slot] = std::min(magnitude[slot], nearest);
            }
        }
        for (std::size_t c = 0; c < votes.size(); ++c) {
            inside[c] = votes[c] >= 2 ? std::uint8_t{1} : std::uint8_t{0};
            if (votes[c] == 1 || votes[c] == 2) ++disputed;
        }
    }
};

// Edge vertex tables of the marching tetrahedra: an entry is valid for its generation only, so nothing is cleared
// between slabs (the planes alternate between two buffers; a slab table lives for one slab).
struct EdgeTable {
    std::vector<std::uint32_t> value, gen;
    void init(std::size_t size) {
        value.assign(size, UINT32_MAX);
        gen.assign(size, UINT32_MAX);
    }
    std::uint32_t get(std::size_t i, std::uint32_t generation) const { return gen[i] == generation ? value[i] : UINT32_MAX; }
    void set(std::size_t i, std::uint32_t generation, std::uint32_t v) {
        gen[i] = generation;
        value[i] = v;
    }
};

// The six tetrahedra of the Kuhn triangulation of a cell, corners as bit codes x | y << 1 | z << 2; each tet climbs
// from corner 0 to 7 adding one axis at a time, so every tet edge joins nested corners and the face diagonals agree
// between neighbouring cells.
constexpr std::uint8_t kKuhnTets[6][4] = {{0, 1, 3, 7}, {0, 1, 5, 7}, {0, 2, 3, 7}, {0, 2, 6, 7}, {0, 4, 5, 7}, {0, 4, 6, 7}};

std::vector<std::vector<std::uint32_t>> vertex_adjacency(const IndexedMesh& m) {
    std::vector<std::vector<std::uint32_t>> adj(m.positions.size());
    for (const auto& t : m.triangles)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = t[k], b = t[(k + 1) % 3];
            adj[a].push_back(b);
            adj[b].push_back(a);
        }
    for (auto& list : adj) {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    return adj;
}

} // namespace

std::vector<double> distances_to_surface(const std::vector<Vec3>& points, const IndexedMesh& surface) {
    check_mesh(surface);
    const auto target = area_triangles(surface, nullptr);
    if (target.empty()) throw std::invalid_argument("the surface needs a positive-area triangle");
    for (const Vec3& p : points)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument("nonfinite point");
    const Bvh bvh(surface.positions, surface.triangles, target);
    std::vector<double> d(points.size());
    parallel_for(points.size(), std::max(1u, std::thread::hardware_concurrency()), [&](std::size_t i) { d[i] = nearest_distance(bvh, surface, points[i]); });
    return d;
}

DegenerateCollapseReport collapse_degenerate_triangles(IndexedMesh& m, double epsilon_m2) {
    if (!std::isfinite(epsilon_m2) || epsilon_m2 < 0.0) throw std::invalid_argument("epsilon_m2 must be finite and >= 0");
    check_mesh(m);
    DegenerateCollapseReport report;
    const std::size_t non_manifold_before = validate(m).non_manifold_edges;
    auto is_zero_area = [&](const std::array<std::uint32_t, 3>& t) {
        return t[0] != t[1] && t[1] != t[2] && t[0] != t[2] &&
               triangle_area(m.positions[t[0]], m.positions[t[1]], m.positions[t[2]]) <= epsilon_m2;
    };
    for (;;) {
        // Incident triangles per vertex (CSR) and the use count of every edge of the current mesh.
        const std::size_t nv = m.positions.size();
        std::vector<std::uint32_t> start(nv + 1, 0), incident;
        for (const auto& t : m.triangles)
            for (std::uint32_t i : t) ++start[i + 1];
        for (std::size_t i = 0; i < nv; ++i) start[i + 1] += start[i];
        incident.resize(start[nv]);
        {
            std::vector<std::uint32_t> fill(start.begin(), start.end() - 1);
            for (std::uint32_t ti = 0; ti < m.triangles.size(); ++ti)
                for (std::uint32_t i : m.triangles[ti]) incident[fill[i]++] = ti;
        }
        std::unordered_map<std::uint64_t, std::uint32_t> uses;
        uses.reserve(m.triangles.size() * 2);
        for (const auto& t : m.triangles)
            for (int k = 0; k < 3; ++k)
                if (t[k] != t[(k + 1) % 3]) ++uses[edge_key(t[k], t[(k + 1) % 3])];
        auto neighbours = [&](std::uint32_t v) {
            std::vector<std::uint32_t> out;
            for (std::uint32_t q = start[v]; q < start[v + 1]; ++q)
                for (std::uint32_t i : m.triangles[incident[q]])
                    if (i != v) out.push_back(i);
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return out;
        };
        auto has_triangle = [&](std::uint32_t v, std::uint32_t a, std::uint32_t b) {
            for (std::uint32_t q = start[v]; q < start[v + 1]; ++q) {
                const auto& t = m.triangles[incident[q]];
                if ((t[0] == a || t[1] == a || t[2] == a) && (t[0] == b || t[1] == b || t[2] == b)) return true;
            }
            return false;
        };
        // Every edge at v is used by exactly two triangles (no border, no non-manifold edge around the collapse).
        auto manifold_star = [&](std::uint32_t v) {
            for (std::uint32_t q = start[v]; q < start[v + 1]; ++q) {
                const auto& t = m.triangles[incident[q]];
                for (int k = 0; k < 3; ++k) {
                    const std::uint32_t a = t[k], b = t[(k + 1) % 3];
                    if ((a == v || b == v) && a != b && uses[edge_key(a, b)] != 2) return false;
                }
            }
            return true;
        };
        // The link condition of the collapse of edge (u, v): the edge has exactly two triangles traversing it in
        // opposite directions with distinct apexes a and b, the common neighbours of u and v are exactly {a, b}, and
        // a and b do not form triangles with both u and v (the tetrahedron case). Then the collapse keeps a 2-manifold.
        auto link_condition = [&](std::uint32_t u, std::uint32_t v) {
            if (!manifold_star(u) || !manifold_star(v)) return false;
            std::uint32_t apex[2] = {UINT32_MAX, UINT32_MAX};
            int sides = 0, count = 0;
            for (std::uint32_t q = start[u]; q < start[u + 1]; ++q) {
                const auto& t = m.triangles[incident[q]];
                for (int k = 0; k < 3; ++k) {
                    if (t[k] == u && t[(k + 1) % 3] == v) sides += 1, apex[count < 2 ? count : 1] = t[(k + 2) % 3], ++count;
                    if (t[k] == v && t[(k + 1) % 3] == u) sides -= 1, apex[count < 2 ? count : 1] = t[(k + 2) % 3], ++count;
                }
            }
            if (count != 2 || sides != 0 || apex[0] == apex[1]) return false;
            const auto nu = neighbours(u), nv_ = neighbours(v);
            std::vector<std::uint32_t> common;
            std::set_intersection(nu.begin(), nu.end(), nv_.begin(), nv_.end(), std::back_inserter(common));
            const std::uint32_t lo = std::min(apex[0], apex[1]), hi = std::max(apex[0], apex[1]);
            if (common.size() != 2 || common[0] != lo || common[1] != hi) return false;
            return !(has_triangle(u, lo, hi) && has_triangle(v, lo, hi));
        };

        // One round: collapses touch disjoint closed neighbourhoods, so each is checked on the mesh it applies to.
        std::vector<std::uint32_t> remap(nv);
        for (std::uint32_t i = 0; i < nv; ++i) remap[i] = i;
        std::vector<char> dirty(nv, 0);
        bool any = false;
        for (const auto& t : m.triangles) {
            if (!is_zero_area(t)) continue;
            int shortest = 0;
            double best = std::numeric_limits<double>::infinity();
            for (int k = 0; k < 3; ++k) {
                const double len = length(sub(m.positions[t[k]], m.positions[t[(k + 1) % 3]]));
                if (len < best) best = len, shortest = k;
            }
            const std::uint32_t u = t[shortest], v = t[(shortest + 1) % 3];
            if (dirty[u] || dirty[v]) continue;  // a neighbouring collapse changed this round: try again next round
            if (!link_condition(u, v)) continue;  // unsafe: refused, the triangle stays
            remap[v] = u;
            any = true;
            ++report.collapses;
            for (const std::uint32_t w : {u, v}) {
                dirty[w] = 1;
                for (std::uint32_t q = start[w]; q < start[w + 1]; ++q)
                    for (std::uint32_t i : m.triangles[incident[q]]) dirty[i] = 1;
            }
        }
        if (!any) break;
        ++report.rounds;
        std::vector<std::array<std::uint32_t, 3>> kept;
        std::vector<std::uint32_t> kept_domain;
        kept.reserve(m.triangles.size());
        for (std::size_t i = 0; i < m.triangles.size(); ++i) {
            const auto& t = m.triangles[i];
            const std::array<std::uint32_t, 3> r{remap[t[0]], remap[t[1]], remap[t[2]]};
            if (r[0] == r[1] || r[1] == r[2] || r[0] == r[2]) {
                ++report.collapsed_triangles;
                continue;
            }
            kept.push_back(r);
            kept_domain.push_back(m.material_domain[i]);
        }
        m.triangles = std::move(kept);
        m.material_domain = std::move(kept_domain);
        m.source_triangle.clear();
        if (m.corner_uv) m.corner_uv.reset();  // corner UVs of collapsed triangles are not carried
    }
    if (report.collapsed_triangles > 0) {
        std::vector<std::uint32_t> compact(m.positions.size(), UINT32_MAX);
        std::vector<Vec3> positions;
        for (auto& t : m.triangles)
            for (std::uint32_t& i : t) {
                if (compact[i] == UINT32_MAX) {
                    compact[i] = static_cast<std::uint32_t>(positions.size());
                    positions.push_back(m.positions[i]);
                }
                i = compact[i];
            }
        m.positions = std::move(positions);
    }
    for (const auto& t : m.triangles) report.kept_zero_area += is_zero_area(t);
    if (validate(m).non_manifold_edges > non_manifold_before)
        throw std::logic_error("degenerate-triangle collapse created a non-manifold edge");
    return report;
}

VoxelRemeshResult voxel_remesh(const IndexedMesh& mesh, const VoxelRemeshOptions& options) {
    const auto started = std::chrono::steady_clock::now();
    check_mesh(mesh);
    if (mesh.triangles.empty()) throw std::invalid_argument("cannot remesh an empty mesh");
    if (!std::isfinite(options.voxel_size_m) || options.voxel_size_m <= 0.0) throw std::invalid_argument("voxel_size_m must be finite and > 0");
    if (options.max_cells == 0) throw std::invalid_argument("max_cells must be positive");
    if (!std::isfinite(options.smooth_factor) || options.smooth_factor < 0.0 || options.smooth_factor > 1.0)
        throw std::invalid_argument("smooth_factor must be in [0, 1]");
    const unsigned threads = options.threads ? options.threads : std::max(1u, std::thread::hardware_concurrency());

    VoxelRemeshResult result;
    const double h = options.voxel_size_m;
    // Lattice: two cells of padding on every side, the origin shifted by a fixed fraction of a cell so that lattice
    // points do not coincide with round source coordinates.
    Aabb box{mesh.positions[mesh.triangles[0][0]], mesh.positions[mesh.triangles[0][0]]};
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t) grow(box, Aabb{mesh.positions[i], mesh.positions[i]});
    constexpr double kPadding = 2.0, kShift = 0.2347;
    VoxelGrid g;
    g.h = h;
    g.origin = {box.min.x - (kPadding + kShift) * h, box.min.y - (kPadding + kShift) * h, box.min.z - (kPadding + kShift) * h};
    double cells_total = 1.0;
    for (int k = 0; k < 3; ++k) {
        const double extent = coord(box.max, k) - coord(box.min, k);
        const double n = std::ceil(extent / h + 2.0 * kPadding + kShift) + 1.0;
        if (!std::isfinite(n) || n > 1e9) throw std::invalid_argument("voxel lattice too large");
        g.n[k] = static_cast<std::size_t>(n);
        cells_total *= n;
    }
    if (cells_total > static_cast<double>(options.max_cells))
        throw std::invalid_argument("voxel lattice of " + std::to_string(static_cast<unsigned long long>(cells_total)) + " cells (" +
                                    std::to_string(g.n[0]) + " x " + std::to_string(g.n[1]) + " x " + std::to_string(g.n[2]) +
                                    ") exceeds max_cells " + std::to_string(options.max_cells) + "; raise voxel_size_m or max_cells");
    result.origin = g.origin;
    result.cells = {g.n[0], g.n[1], g.n[2]};
    const std::size_t nx1 = g.n[0] + 1, ny1 = g.n[1] + 1, nz1 = g.n[2] + 1;
    result.corners = nx1 * ny1 * nz1;

    // Fill rule: non-zero when the source is consistently wound, even-odd otherwise.
    FillRule rule = options.fill_rule;
    if (rule == FillRule::automatic) rule = validate(mesh).inconsistent_winding_edges == 0 ? FillRule::non_zero : FillRule::even_odd;
    result.fill_rule = rule;

    AxisCrossings crossings[3];
    parallel_for(3, std::min(threads, 3u), [&](std::size_t axis) {
        crossings[axis] = axis_crossings(mesh, g, static_cast<int>(axis));
        keep_boundaries(crossings[axis], rule == FillRule::non_zero);
    });
    SliceClassifier classifier(g, crossings[0], crossings[1], crossings[2]);

    IndexedMesh ext;
    EdgeTable planes[2], slab;
    planes[0].init(nx1 * ny1 * 3);
    planes[1].init(nx1 * ny1 * 3);
    slab.init(nx1 * ny1 * 4);
    std::vector<std::uint8_t> inside_lo, inside_hi;
    std::vector<float> dist_lo, dist_hi;  // field magnitudes in lattice units
    std::size_t disputed = 0;
    classifier.classify(0, inside_lo, dist_lo, disputed);
    for (std::uint8_t v : inside_lo) result.inside_corners += v;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> mixed;  // cells (i, j) of the slab with corners of both signs

    for (std::size_t k = 0; k < g.n[2]; ++k) {
        classifier.classify(k + 1, inside_hi, dist_hi, disputed);
        for (std::uint8_t v : inside_hi) result.inside_corners += v;
        mixed.clear();
        for (std::size_t j = 0; j < g.n[1]; ++j)
            for (std::size_t i = 0; i < g.n[0]; ++i) {
                const std::size_t c00 = j * nx1 + i, c10 = c00 + 1, c01 = c00 + nx1, c11 = c01 + 1;
                const unsigned sum = inside_lo[c00] + inside_lo[c10] + inside_lo[c01] + inside_lo[c11] + inside_hi[c00] + inside_hi[c10] +
                                     inside_hi[c01] + inside_hi[c11];
                if (sum == 0 || sum == 8) continue;
                mixed.emplace_back(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
            }
        result.surface_cells += mixed.size();
        if (mixed.empty()) {
            inside_lo.swap(inside_hi);
            dist_lo.swap(dist_hi);
            continue;
        }
        // Marching tetrahedra over the mixed cells.
        const auto generation = static_cast<std::uint32_t>(k);
        for (const auto& [ci, cj] : mixed) {
            const std::size_t i = ci, j = cj;
            std::uint8_t sign[8];
            for (int c = 0; c < 8; ++c) {
                const std::size_t slot = (j + ((c >> 1) & 1)) * nx1 + i + (c & 1);
                sign[c] = (c & 4) ? inside_hi[slot] : inside_lo[slot];
            }
            auto edge_vertex = [&](int c1, int c2) -> std::uint32_t {
                const int lo = ((c1 & c2) == c1) ? c1 : c2, hi = lo == c1 ? c2 : c1;
                const int d = hi ^ lo;
                const std::size_t ei = i + (lo & 1), ej = j + ((lo >> 1) & 1);
                const std::size_t base = ej * nx1 + ei;
                EdgeTable* table;
                std::size_t index;
                std::uint32_t gen;
                if (!(d & 4)) {
                    const std::size_t level = k + ((lo >> 2) & 1);
                    table = &planes[level & 1];
                    index = base * 3 + (d == 1 ? 0 : (d == 2 ? 1 : 2));
                    gen = static_cast<std::uint32_t>(level);
                } else {
                    table = &slab;
                    index = base * 4 + (d == 4 ? 0 : (d == 5 ? 1 : (d == 6 ? 2 : 3)));
                    gen = generation;
                }
                const std::uint32_t known = table->get(index, gen);
                if (known != UINT32_MAX) return known;
                // Interpolate the zero of the signed distance along the edge, clamped away from both corners.
                auto corner_of = [&](int c) {
                    return g.corner(i + (c & 1), j + ((c >> 1) & 1), k + ((c >> 2) & 1));
                };
                auto field = [&](int c) {
                    const std::size_t slot = (j + ((c >> 1) & 1)) * nx1 + i + (c & 1);
                    double dist = (c & 4) ? dist_hi[slot] : dist_lo[slot];
                    if (!std::isfinite(dist)) dist = 1.0;  // no crossing on any axis within reach: one cell
                    return sign[c] ? -dist : dist;
                };
                const double fa = field(lo), fb = field(hi);
                double t = (fa - fb) != 0.0 ? fa / (fa - fb) : 0.5;
                t = std::clamp(t, 0.001, 0.999);
                const Vec3 pa = corner_of(lo), pb = corner_of(hi);
                const auto v = static_cast<std::uint32_t>(ext.positions.size());
                ext.positions.push_back(add(pa, mul(sub(pb, pa), t)));
                table->set(index, gen, v);
                return v;
            };
            auto emit = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, const Vec3& outward) {
                const Vec3 n = cross(sub(ext.positions[b], ext.positions[a]), sub(ext.positions[c], ext.positions[a]));
                if (dot(n, outward) < 0.0) std::swap(b, c);
                ext.triangles.push_back({a, b, c});
            };
            for (const auto& tet : kKuhnTets) {
                int in[4], out[4];
                int n_in = 0, n_out = 0;
                for (int c : tet) (sign[c] ? in[n_in++] : out[n_out++]) = c;
                if (n_in == 0 || n_in == 4) continue;
                Vec3 centroid_in{}, centroid_out{};
                for (int q = 0; q < n_in; ++q) centroid_in = add(centroid_in, g.corner(i + (in[q] & 1), j + ((in[q] >> 1) & 1), k + ((in[q] >> 2) & 1)));
                for (int q = 0; q < n_out; ++q) centroid_out = add(centroid_out, g.corner(i + (out[q] & 1), j + ((out[q] >> 1) & 1), k + ((out[q] >> 2) & 1)));
                const Vec3 outward = sub(mul(centroid_out, 1.0 / n_out), mul(centroid_in, 1.0 / n_in));
                // Vertices are created in a fixed order (one statement each): the output is deterministic.
                if (n_in == 1 || n_in == 3) {
                    const int single = n_in == 1 ? in[0] : out[0];
                    const int* others = n_in == 1 ? out : in;
                    const std::uint32_t v0 = edge_vertex(single, others[0]);
                    const std::uint32_t v1 = edge_vertex(single, others[1]);
                    const std::uint32_t v2 = edge_vertex(single, others[2]);
                    emit(v0, v1, v2, outward);
                } else {
                    // Two inside (a, b), two outside (c, d): the quad ac, ad, bd, bc.
                    const std::uint32_t ac = edge_vertex(in[0], out[0]);
                    const std::uint32_t ad = edge_vertex(in[0], out[1]);
                    const std::uint32_t bd = edge_vertex(in[1], out[1]);
                    const std::uint32_t bc = edge_vertex(in[1], out[0]);
                    emit(ac, ad, bd, outward);
                    emit(ac, bd, bc, outward);
                }
            }
        }
        inside_lo.swap(inside_hi);
        dist_lo.swap(dist_hi);
    }
    result.disputed_corners = disputed;
    result.extracted_triangles = ext.triangles.size();
    result.extracted_vertices = ext.positions.size();
    ext.material_domain.assign(ext.triangles.size(), 0);
    if (ext.triangles.empty()) {
        result.mesh = std::move(ext);
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        return result;
    }

    // Laplacian smoothing (the corrective smooth of the Blender route, simple type, only smooth).
    if (options.smooth_iterations > 0 && options.smooth_factor > 0.0) {
        const auto adjacency = vertex_adjacency(ext);
        std::vector<Vec3> next(ext.positions.size());
        for (std::uint32_t pass = 0; pass < options.smooth_iterations; ++pass) {
            parallel_for(ext.positions.size(), threads, [&](std::size_t v) {
                const auto& neighbours = adjacency[v];
                if (neighbours.empty()) {
                    next[v] = ext.positions[v];
                    return;
                }
                Vec3 mean{};
                for (std::uint32_t u : neighbours) mean = add(mean, ext.positions[u]);
                mean = mul(mean, 1.0 / static_cast<double>(neighbours.size()));
                next[v] = add(ext.positions[v], mul(sub(mean, ext.positions[v]), options.smooth_factor));
            });
            ext.positions.swap(next);
        }
    }

    // Decimation to the target with the measured simplifier (borders free: the extracted surface is closed).
    IndexedMesh final_mesh;
    if (options.target_triangles > 0 && options.target_triangles < ext.triangles.size()) {
        SimplifyOptions o;
        o.target_triangles = options.target_triangles;
        o.lock_borders = false;
        SimplifyResult s = simplify(ext, o);
        result.decimated = true;
        result.target_met = s.target_met;
        result.simplify_passes = s.passes;
        final_mesh = std::move(s.mesh);
        final_mesh.source_triangle.clear();
        const DegenerateCollapseReport dc = collapse_degenerate_triangles(final_mesh, 1e-14);
        result.degenerate_triangles_collapsed = dc.collapsed_triangles;
        result.degenerate_triangles_kept = dc.kept_zero_area;
    } else {
        final_mesh = std::move(ext);
    }
    if (options.project_to_source) {
        std::vector<std::uint32_t> all_triangles;
        all_triangles.reserve(mesh.triangles.size());
        for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t) all_triangles.push_back(t);
        const Bvh source_bvh(mesh.positions, mesh.triangles, all_triangles);
        parallel_for(final_mesh.positions.size(), threads, [&](std::size_t v) {
            final_mesh.positions[v] = nearest_point(source_bvh, mesh, final_mesh.positions[v]);
        });
    }
    final_mesh.material_domain.assign(final_mesh.triangles.size(), 0);
    result.mesh = std::move(final_mesh);
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return result;
}

} // namespace uzasset
