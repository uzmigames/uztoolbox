#include "uzasset/layers.hpp"

#include <spng.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace uzasset {
namespace {

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
double triangle_area(const Vec3& a, const Vec3& b, const Vec3& c) { return 0.5 * length(cross(sub(b, a), sub(c, a))); }

void check_mesh(const IndexedMesh& mesh, const char* name) {
    const std::string n(name);
    if (mesh.material_domain.size() != mesh.triangles.size()) throw std::invalid_argument(n + ": material_domain must have one entry per triangle");
    for (const Vec3& p : mesh.positions)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument(n + ": nonfinite position");
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= mesh.positions.size()) throw std::invalid_argument(n + ": triangle index out of range");
}

void check_labels(const IndexedMesh& mesh, const std::vector<std::uint32_t>& labels, const char* name) {
    if (labels.size() != mesh.triangles.size()) throw std::invalid_argument(std::string(name) + ": one label per triangle is required");
}

bool degenerate(const std::array<std::uint32_t, 3>& t) { return t[0] == t[1] || t[1] == t[2] || t[0] == t[2]; }

struct Box {
    Vec3 min{}, max{};
};

Box box_of(const Vec3& a, const Vec3& b, const Vec3& c) {
    return {{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}), std::min({a.z, b.z, c.z})},
            {std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}), std::max({a.z, b.z, c.z})}};
}

void grow(Box& box, const Box& o) {
    box.min = {std::min(box.min.x, o.min.x), std::min(box.min.y, o.min.y), std::min(box.min.z, o.min.z)};
    box.max = {std::max(box.max.x, o.max.x), std::max(box.max.y, o.max.y), std::max(box.max.z, o.max.z)};
}

bool overlaps(const Box& a, const Box& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y && a.min.z <= b.max.z && b.min.z <= a.max.z;
}

double box_distance2(const Box& b, const Vec3& p) {
    const double dx = std::max({b.min.x - p.x, 0.0, p.x - b.max.x});
    const double dy = std::max({b.min.y - p.y, 0.0, p.y - b.max.y});
    const double dz = std::max({b.min.z - p.z, 0.0, p.z - b.max.z});
    return dx * dx + dy * dy + dz * dz;
}

// Bounding volume hierarchy over a subset of a mesh's triangles (leaves of up to four, median split on the longest
// centroid axis). Deterministic: ties in nth_element are broken by triangle index.
struct Bvh {
    struct Node {
        Box box;
        std::uint32_t left{}, right{}, start{}, count{};
    };
    const IndexedMesh* mesh{};
    std::vector<Node> nodes;
    std::vector<std::uint32_t> order;
    std::vector<Box> boxes; // indexed by triangle

    Bvh(const IndexedMesh& m, std::vector<std::uint32_t> ids) : mesh(&m), order(std::move(ids)) {
        boxes.resize(m.triangles.size());
        for (std::uint32_t t : order) {
            const auto& tri = m.triangles[t];
            boxes[t] = box_of(m.positions[tri[0]], m.positions[tri[1]], m.positions[tri[2]]);
        }
        if (!order.empty()) build(0, static_cast<std::uint32_t>(order.size()));
    }

    Vec3 centre(std::uint32_t t) const { return mul(add(boxes[t].min, boxes[t].max), 0.5); }
    static double coord(const Vec3& v, int axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }

    std::uint32_t build(std::uint32_t start, std::uint32_t count) {
        const auto index = static_cast<std::uint32_t>(nodes.size());
        nodes.push_back({});
        Box box = boxes[order[start]];
        Box centroids{centre(order[start]), centre(order[start])};
        for (std::uint32_t i = start + 1; i < start + count; ++i) {
            grow(box, boxes[order[i]]);
            const Vec3 c = centre(order[i]);
            grow(centroids, Box{c, c});
        }
        nodes[index].box = box;
        if (count <= 4) {
            nodes[index].start = start;
            nodes[index].count = count;
            return index;
        }
        const Vec3 e = sub(centroids.max, centroids.min);
        const int axis = e.x >= e.y && e.x >= e.z ? 0 : (e.y >= e.z ? 1 : 2);
        const std::uint32_t half = count / 2;
        std::nth_element(order.begin() + start, order.begin() + start + half, order.begin() + start + count, [&](std::uint32_t a, std::uint32_t b) {
            const double ca = coord(centre(a), axis), cb = coord(centre(b), axis);
            return ca < cb || (ca == cb && a < b);
        });
        const std::uint32_t left = build(start, half);
        const std::uint32_t right = build(start + half, count - half);
        nodes[index].left = left;
        nodes[index].right = right;
        return index;
    }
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

struct Nearest {
    double distance2{std::numeric_limits<double>::infinity()};
    Vec3 point{};
    std::uint32_t triangle{UINT32_MAX};
};

// Nearest triangle of the hierarchy to p; equal distances go to the lower triangle index.
void nearest(const Bvh& bvh, const Vec3& p, Nearest& best) {
    if (bvh.nodes.empty()) return;
    const IndexedMesh& m = *bvh.mesh;
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        const Bvh::Node& node = bvh.nodes[stack.back()];
        stack.pop_back();
        if (box_distance2(node.box, p) > best.distance2) continue;
        if (node.count) {
            for (std::uint32_t i = node.start; i < node.start + node.count; ++i) {
                const std::uint32_t t = bvh.order[i];
                const auto& tri = m.triangles[t];
                const Vec3 q = closest_on_triangle(p, m.positions[tri[0]], m.positions[tri[1]], m.positions[tri[2]]);
                const Vec3 d = sub(p, q);
                const double d2 = dot(d, d);
                if (d2 < best.distance2 || (d2 == best.distance2 && t < best.triangle)) best = {d2, q, t};
            }
        } else {
            const double dl = box_distance2(bvh.nodes[node.left].box, p), dr = box_distance2(bvh.nodes[node.right].box, p);
            if (dl < dr) {
                stack.push_back(node.right);
                stack.push_back(node.left);
            } else {
                stack.push_back(node.left);
                stack.push_back(node.right);
            }
        }
    }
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

double orient2(Vec2 a, Vec2 b, Vec2 c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

// 2D overlap test for coplanar triangles projected on the dominant plane of n.
bool coplanar_overlap(const std::array<Vec3, 3>& A, const std::array<Vec3, 3>& B, const Vec3& n) {
    const double ax = std::abs(n.x), ay = std::abs(n.y), az = std::abs(n.z);
    auto proj = [&](const Vec3& v) -> Vec2 { return az >= ax && az >= ay ? Vec2{v.x, v.y} : (ay >= ax ? Vec2{v.x, v.z} : Vec2{v.y, v.z}); };
    auto on = [](Vec2 a, Vec2 b, Vec2 c) {
        return std::min(a.x, b.x) <= c.x && c.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= c.y && c.y <= std::max(a.y, b.y);
    };
    auto seg = [&](Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4) {
        const double d1 = orient2(p3, p4, p1), d2 = orient2(p3, p4, p2), d3 = orient2(p1, p2, p3), d4 = orient2(p1, p2, p4);
        if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0))) return true;
        return (d1 == 0 && on(p3, p4, p1)) || (d2 == 0 && on(p3, p4, p2)) || (d3 == 0 && on(p1, p2, p3)) || (d4 == 0 && on(p1, p2, p4));
    };
    auto inside = [](Vec2 p, Vec2 a, Vec2 b, Vec2 c) {
        const double s0 = orient2(a, b, p), s1 = orient2(b, c, p), s2 = orient2(c, a, p);
        return (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
    };
    const std::array<Vec2, 3> a{proj(A[0]), proj(A[1]), proj(A[2])}, b{proj(B[0]), proj(B[1]), proj(B[2])};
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

// Every referenced vertex of the given triangles plus `count` area-weighted deterministic samples on them.
std::vector<Vec3> sample_triangles(const IndexedMesh& m, const std::vector<std::uint32_t>& tris, std::size_t count, std::uint64_t seed) {
    std::vector<Vec3> out;
    std::vector<char> used(m.positions.size(), 0);
    std::vector<std::uint32_t> area_tris;
    std::vector<double> cumulative;
    double total = 0.0;
    for (std::uint32_t t : tris) {
        const auto& tri = m.triangles[t];
        for (std::uint32_t i : tri)
            if (!used[i]) {
                used[i] = 1;
                out.push_back(m.positions[i]);
            }
        const double a = triangle_area(m.positions[tri[0]], m.positions[tri[1]], m.positions[tri[2]]);
        if (a > 0.0) {
            area_tris.push_back(t);
            cumulative.push_back(total += a);
        }
    }
    if (area_tris.empty()) return out;
    SplitMix rng{seed};
    for (std::size_t s = 0; s < count; ++s) {
        const double pick = rng.next() * total;
        const std::size_t k = std::min<std::size_t>(
            static_cast<std::size_t>(std::upper_bound(cumulative.begin(), cumulative.end(), pick) - cumulative.begin()), area_tris.size() - 1);
        const auto& tri = m.triangles[area_tris[k]];
        const double r = std::sqrt(rng.next()), r2 = rng.next();
        const double u = 1.0 - r, v = r * (1.0 - r2), w = r * r2;
        out.push_back(add(add(mul(m.positions[tri[0]], u), mul(m.positions[tri[1]], v)), mul(m.positions[tri[2]], w)));
    }
    return out;
}

// Non-degenerate triangles grouped by label (ascending label).
std::map<std::uint32_t, std::vector<std::uint32_t>> by_label(const IndexedMesh& m, const std::vector<std::uint32_t>& labels) {
    std::map<std::uint32_t, std::vector<std::uint32_t>> out;
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t)
        if (!degenerate(m.triangles[t])) out[labels[t]].push_back(t);
    return out;
}

IndexedMesh subset(const IndexedMesh& m, const std::vector<std::uint32_t>& tris) {
    IndexedMesh out;
    std::vector<std::uint32_t> remap(m.positions.size(), UINT32_MAX);
    for (std::uint32_t t : tris) {
        std::array<std::uint32_t, 3> tri{};
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t p = m.triangles[t][static_cast<std::size_t>(k)];
            if (remap[p] == UINT32_MAX) {
                remap[p] = static_cast<std::uint32_t>(out.positions.size());
                out.positions.push_back(m.positions[p]);
            }
            tri[static_cast<std::size_t>(k)] = remap[p];
        }
        out.triangles.push_back(tri);
        out.material_domain.push_back(m.material_domain[t]);
    }
    return out;
}

bool has_area(const IndexedMesh& m) {
    for (const auto& t : m.triangles)
        if (triangle_area(m.positions[t[0]], m.positions[t[1]], m.positions[t[2]]) > 0.0) return true;
    return false;
}

} // namespace

LayerLabels transfer_layer_labels(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels, const IndexedMesh& low) {
    check_mesh(source, "source");
    check_mesh(low, "low");
    check_labels(source, source_labels, "source");
    if (source.triangles.empty()) throw std::invalid_argument("source has no triangles");

    struct PositionHash {
        std::size_t operator()(const Vec3& v) const {
            auto bits = [](double d) {
                if (d == 0.0) d = 0.0;
                std::uint64_t b;
                std::memcpy(&b, &d, sizeof b);
                return b;
            };
            // splitmix64 finalizer per coordinate: positions read from float data have zero low mantissa bits, and a
            // plain FNV multiply keeps those low hash bits equal for every key (one bucket, quadratic transfer: a
            // 652k-triangle Meshy high did not finish in 4 minutes). Same fix as weld's KeyHash in indexed_mesh.cpp.
            auto mix = [](std::uint64_t z) {
                z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
                z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
                return z ^ (z >> 31);
            };
            std::uint64_t h = 1469598103934665603ull;
            for (std::uint64_t x : {bits(v.x), bits(v.y), bits(v.z)}) h = mix(h ^ mix(x));
            return static_cast<std::size_t>(h);
        }
    };
    struct PositionEq {
        bool operator()(const Vec3& a, const Vec3& b) const { return a.x == b.x && a.y == b.y && a.z == b.z; }
    };
    // Sorted labels of the source triangles at each distinct source position.
    std::unordered_map<Vec3, std::vector<std::uint32_t>, PositionHash, PositionEq> labels_at;
    for (std::uint32_t t = 0; t < source.triangles.size(); ++t)
        for (std::uint32_t i : source.triangles[t]) {
            auto& v = labels_at[source.positions[i]];
            const auto it = std::lower_bound(v.begin(), v.end(), source_labels[t]);
            if (it == v.end() || *it != source_labels[t]) v.insert(it, source_labels[t]);
        }

    std::vector<std::uint32_t> all(source.triangles.size());
    for (std::uint32_t t = 0; t < all.size(); ++t) all[t] = t;
    const Bvh bvh(source, all);

    LayerLabels r;
    r.labels.resize(low.triangles.size());
    for (std::size_t t = 0; t < low.triangles.size(); ++t) {
        const auto& tri = low.triangles[t];
        std::vector<std::uint32_t> common;
        bool exact = true;
        for (int k = 0; k < 3 && exact; ++k) {
            const auto it = labels_at.find(low.positions[tri[static_cast<std::size_t>(k)]]);
            if (it == labels_at.end()) {
                exact = false;
            } else if (k == 0) {
                common = it->second;
            } else {
                std::vector<std::uint32_t> next;
                std::set_intersection(common.begin(), common.end(), it->second.begin(), it->second.end(), std::back_inserter(next));
                common.swap(next);
            }
        }
        if (exact && !common.empty()) {
            r.labels[t] = common.front();
            ++r.by_vertices;
            continue;
        }
        const Vec3 c = mul(add(add(low.positions[tri[0]], low.positions[tri[1]]), low.positions[tri[2]]), 1.0 / 3.0);
        Nearest best;
        nearest(bvh, c, best);
        r.labels[t] = source_labels[best.triangle];
        r.nearest_max_distance_m = std::max(r.nearest_max_distance_m, std::sqrt(best.distance2));
        ++r.by_nearest;
    }
    return r;
}

LayerCrossingReport layer_crossings(const IndexedMesh& mesh, const std::vector<std::uint32_t>& labels, const LayerCrossingOptions& options) {
    check_mesh(mesh, "mesh");
    check_labels(mesh, labels, "mesh");
    if (options.max_pairs_tested == 0) throw std::invalid_argument("max_pairs_tested must be positive");
    LayerCrossingReport r;
    r.triangles = mesh.triangles.size();
    std::vector<std::uint32_t> ids;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        if (!degenerate(mesh.triangles[t])) ids.push_back(t);
    const Bvh bvh(mesh, ids);
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> pairs;
    std::map<std::uint32_t, std::size_t> layers;
    std::vector<std::uint32_t> stack;
    for (std::uint32_t t : ids) {
        if (r.incomplete) break;
        const auto& ta = mesh.triangles[t];
        const std::array<Vec3, 3> A{mesh.positions[ta[0]], mesh.positions[ta[1]], mesh.positions[ta[2]]};
        const Box& box = bvh.boxes[t];
        stack.assign(1, 0);
        while (!stack.empty() && !r.incomplete) {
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
                if (r.pairs_tested == options.max_pairs_tested) {
                    r.incomplete = true;
                    break;
                }
                ++r.pairs_tested;
                const std::array<Vec3, 3> B{mesh.positions[tb[0]], mesh.positions[tb[1]], mesh.positions[tb[2]]};
                if (!triangles_intersect(A, B)) continue;
                const std::uint32_t la = labels[t], lb = labels[u];
                if (la == lb) {
                    ++r.same_layer_pairs;
                    continue;
                }
                ++r.cross_layer_pairs;
                ++pairs[std::minmax(la, lb)];
                ++layers[la];
                ++layers[lb];
            }
        }
    }
    for (const auto& [k, n] : pairs) r.per_layer_pair.push_back({k.first, k.second, n});
    for (const auto& [l, n] : layers) r.per_layer.push_back({l, n});
    return r;
}

LayerGapReport layer_gaps(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels, const IndexedMesh& low,
                          const std::vector<std::uint32_t>& low_labels, const LayerGapOptions& options) {
    check_mesh(source, "source");
    check_mesh(low, "low");
    check_labels(source, source_labels, "source");
    check_labels(low, low_labels, "low");
    if (!std::isfinite(options.max_source_gap_m) || options.max_source_gap_m <= 0.0) throw std::invalid_argument("max_source_gap_m must be finite and > 0");
    if (!(options.min_ratio > 0.0 && options.min_ratio <= 1.0)) throw std::invalid_argument("min_ratio must be in (0, 1]");

    const auto source_layers = by_label(source, source_labels);
    const auto low_layers = by_label(low, low_labels);
    std::map<std::uint32_t, Bvh> source_bvh, low_bvh;
    for (const auto& [l, tris] : source_layers) source_bvh.emplace(l, Bvh(source, tris));
    for (const auto& [l, tris] : low_layers) low_bvh.emplace(l, Bvh(low, tris));

    LayerGapReport r;
    for (const auto& [layer, tris] : low_layers) {
        const auto own_source = source_bvh.find(layer);
        if (low_layers.size() < 2 || own_source == source_bvh.end() || source_bvh.size() < 2) continue;
        const auto points = sample_triangles(low, tris, options.samples_per_layer, options.seed ^ (0x9e3779b97f4a7c15ull * (layer + 1ull)));
        for (const Vec3& p : points) {
            ++r.samples;
            Nearest low_other;
            std::uint32_t other_layer = 0;
            for (const auto& [l, bvh] : low_bvh) {
                if (l == layer) continue;
                const double before = low_other.distance2;
                nearest(bvh, p, low_other);
                if (low_other.distance2 < before) other_layer = l;
            }
            Nearest on_source;
            nearest(own_source->second, p, on_source);
            Nearest source_other;
            for (const auto& [l, bvh] : source_bvh)
                if (l != layer) nearest(bvh, on_source.point, source_other);
            const double source_gap = std::sqrt(source_other.distance2), low_gap = std::sqrt(low_other.distance2);
            if (!(source_gap > 0.0 && source_gap <= options.max_source_gap_m)) continue;
            ++r.thin_samples;
            const double ratio = low_gap / source_gap;
            r.source_min_gap_m = std::min(r.source_min_gap_m, source_gap);
            r.low_min_gap_m = std::min(r.low_min_gap_m, low_gap);
            if (ratio < options.min_ratio) ++r.collapsed_samples;
            if (ratio < r.worst_ratio) {
                r.worst_ratio = ratio;
                r.worst_point = p;
                r.worst_layer = layer;
                r.worst_other_layer = other_layer;
            }
        }
    }
    return r;
}

LayerSearchResult search_layer_safe_count(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels,
                                          const LayerCandidateFn& candidate, const LayerSearchOptions& options) {
    check_mesh(source, "source");
    check_labels(source, source_labels, "source");
    const std::size_t total = source.triangles.size();
    if (!candidate) throw std::invalid_argument("candidate function is required");
    if (options.min_triangles == 0 || options.min_triangles >= total) throw std::invalid_argument("min_triangles must be in [1, source triangles)");
    if (options.tolerance_triangles == 0) throw std::invalid_argument("tolerance_triangles must be positive");
    if (std::isnan(options.max_error_m) || options.max_error_m <= 0.0) throw std::invalid_argument("max_error_m must be > 0");
    if (options.samples_per_layer == 0) throw std::invalid_argument("samples_per_layer must be positive");
    if (options.crossing.max_pairs_tested == 0) throw std::invalid_argument("max_pairs_tested must be positive");

    std::map<std::uint32_t, IndexedMesh> source_parts;
    for (const auto& [l, tris] : by_label(source, source_labels)) source_parts.emplace(l, subset(source, tris));

    LayerSearchResult r;
    auto evaluate = [&](std::size_t target) {
        LayerCandidate c = candidate(target);
        check_mesh(c.mesh, "candidate");
        if (c.labels.empty()) c.labels = transfer_layer_labels(source, source_labels, c.mesh).labels;
        check_labels(c.mesh, c.labels, "candidate");
        LayerSearchPoint p;
        p.target_triangles = target;
        p.result_triangles = c.mesh.triangles.size();
        const auto crossing = layer_crossings(c.mesh, c.labels, options.crossing);
        p.cross_layer_pairs = crossing.cross_layer_pairs;
        p.crossings_incomplete = crossing.incomplete;
        const auto low_layers = by_label(c.mesh, c.labels);
        for (const auto& [l, part] : source_parts) {
            if (!has_area(part)) continue;
            const auto it = low_layers.find(l);
            const IndexedMesh low_part = it == low_layers.end() ? IndexedMesh{} : subset(c.mesh, it->second);
            if (!has_area(low_part)) {
                p.error_max_m = p.error_p95_m = std::numeric_limits<double>::infinity();
                break;
            }
            const auto d = surface_distance(part, low_part, options.samples_per_layer, options.seed);
            p.error_max_m = std::max(p.error_max_m, d.max_m);
            p.error_p95_m = std::max(p.error_p95_m, d.p95_m);
        }
        // A candidate above its target did not reach that count (simplify locks components that would vanish).
        p.passes = p.result_triangles <= target && p.cross_layer_pairs == 0 && !p.crossings_incomplete &&
                   p.error_max_m <= options.max_error_m;
        r.curve.push_back(p);
        return p.passes;
    };

    std::size_t hi = total, lo = options.min_triangles;
    if (evaluate(hi)) {
        r.found = true;
        if (evaluate(lo)) {
            hi = lo;
        } else {
            while (hi - lo > options.tolerance_triangles) {
                const std::size_t mid = lo + (hi - lo) / 2;
                if (evaluate(mid))
                    hi = mid;
                else
                    lo = mid;
            }
        }
        r.best_target = hi;
    }
    std::sort(r.curve.begin(), r.curve.end(), [](const LayerSearchPoint& a, const LayerSearchPoint& b) { return a.target_triangles < b.target_triangles; });
    if (r.found)
        for (const auto& p : r.curve)
            if (p.target_triangles == r.best_target) r.best_triangles = p.result_triangles;
    r.consistent = true;
    std::size_t lowest_pass = std::numeric_limits<std::size_t>::max();
    for (const auto& p : r.curve)
        if (p.passes) lowest_pass = std::min(lowest_pass, p.target_triangles);
    for (const auto& p : r.curve)
        if (!p.passes && p.target_triangles > lowest_pass) r.consistent = false;
    return r;
}

LayerSearchResult search_decimation(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels,
                                    const SimplifyOptions& simplify_options, const LayerSearchOptions& options) {
    return search_layer_safe_count(source, source_labels, [&](std::size_t target) {
        SimplifyOptions o = simplify_options;
        o.target_ratio = 1.0;
        o.target_triangles = target;
        return LayerCandidate{simplify(source, o).mesh, {}};
    }, options);
}

SilhouetteReport silhouette_difference(const IndexedMesh& source, const IndexedMesh& low, const SilhouetteOptions& options) {
    check_mesh(source, "source");
    check_mesh(low, "low");
    if (source.triangles.empty() || low.triangles.empty()) throw std::invalid_argument("silhouette needs triangles on both meshes");
    if (options.resolution < 16 || options.resolution > 8192) throw std::invalid_argument("resolution must be in [16, 8192]");
    std::vector<Vec3> views = options.views;
    if (views.empty()) views = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}, {-1, 1, 1}, {1, -1, 1}, {1, 1, -1}};
    for (const Vec3& v : views)
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z) || length(v) == 0.0)
            throw std::invalid_argument("view directions must be finite and nonzero");

    SilhouetteReport report;
    for (const Vec3& raw : views) {
        SilhouetteView view;
        const Vec3 d = mul(raw, 1.0 / length(raw));
        view.direction = d;
        // Orthonormal image basis: u from the world axis least aligned with d, v = d x u.
        const Vec3 helper = std::abs(d.x) <= std::abs(d.y) && std::abs(d.x) <= std::abs(d.z) ? Vec3{1, 0, 0}
                            : (std::abs(d.y) <= std::abs(d.z) ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
        Vec3 u = sub(helper, mul(d, dot(helper, d)));
        u = mul(u, 1.0 / length(u));
        const Vec3 v = cross(d, u);
        auto project = [&](const IndexedMesh& m) {
            std::vector<Vec2> out(m.positions.size());
            for (std::size_t i = 0; i < m.positions.size(); ++i) out[i] = {dot(m.positions[i], u), dot(m.positions[i], v)};
            return out;
        };
        const auto ps = project(source), pl = project(low);
        Vec2 lo{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
        Vec2 hi{-lo.x, -lo.y};
        for (const auto* m : {&source, &low}) {
            const auto& pr = m == &source ? ps : pl;
            for (const auto& t : m->triangles)
                for (std::uint32_t i : t) {
                    lo = {std::min(lo.x, pr[i].x), std::min(lo.y, pr[i].y)};
                    hi = {std::max(hi.x, pr[i].x), std::max(hi.y, pr[i].y)};
                }
        }
        const double extent = std::max(hi.x - lo.x, hi.y - lo.y);
        view.pixel_size_m = extent > 0.0 ? extent / options.resolution : 1.0;
        view.width = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::ceil((hi.x - lo.x) / view.pixel_size_m)));
        view.height = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::ceil((hi.y - lo.y) / view.pixel_size_m)));
        auto raster = [&](const IndexedMesh& m, const std::vector<Vec2>& pr) {
            std::vector<unsigned char> mask(static_cast<std::size_t>(view.width) * view.height, 0);
            for (const auto& t : m.triangles) {
                const Vec2 a = pr[t[0]], b = pr[t[1]], c = pr[t[2]];
                if (orient2(a, b, c) == 0.0) continue;
                const double px = view.pixel_size_m;
                auto first = [&](double x, double origin, std::uint32_t n) {
                    return static_cast<std::uint32_t>(std::clamp(std::floor((x - origin) / px - 0.5), 0.0, static_cast<double>(n - 1)));
                };
                const std::uint32_t x0 = first(std::min({a.x, b.x, c.x}), lo.x, view.width), x1 = first(std::max({a.x, b.x, c.x}), lo.x, view.width) + 1;
                const std::uint32_t y0 = first(std::min({a.y, b.y, c.y}), lo.y, view.height), y1 = first(std::max({a.y, b.y, c.y}), lo.y, view.height) + 1;
                for (std::uint32_t y = y0; y <= y1 && y < view.height; ++y)
                    for (std::uint32_t x = x0; x <= x1 && x < view.width; ++x) {
                        const Vec2 p{lo.x + (x + 0.5) * px, lo.y + (y + 0.5) * px};
                        const double s0 = orient2(a, b, p), s1 = orient2(b, c, p), s2 = orient2(c, a, p);
                        if ((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0)) mask[static_cast<std::size_t>(y) * view.width + x] = 1;
                    }
            }
            return mask;
        };
        const auto ms = raster(source, ps), ml = raster(low, pl);
        for (std::size_t i = 0; i < ms.size(); ++i) {
            view.source_pixels += ms[i];
            view.low_pixels += ml[i];
            view.difference_pixels += ms[i] != ml[i];
        }
        const double pixel_area = view.pixel_size_m * view.pixel_size_m;
        view.source_area_m2 = static_cast<double>(view.source_pixels) * pixel_area;
        view.low_area_m2 = static_cast<double>(view.low_pixels) * pixel_area;
        view.difference_area_m2 = static_cast<double>(view.difference_pixels) * pixel_area;
        view.relative_difference = view.difference_pixels == 0 ? 0.0
                                   : view.source_pixels == 0 ? std::numeric_limits<double>::infinity()
                                                             : static_cast<double>(view.difference_pixels) / static_cast<double>(view.source_pixels);
        if (options.keep_masks) {
            view.source_mask = ms;
            view.low_mask = ml;
        }
        report.max_relative_difference = std::max(report.max_relative_difference, view.relative_difference);
        report.max_difference_area_m2 = std::max(report.max_difference_area_m2, view.difference_area_m2);
        report.views.push_back(view);
    }
    return report;
}

std::vector<std::uint8_t> silhouette_preview_rgb(const SilhouetteView& view) {
    const std::size_t pixels = static_cast<std::size_t>(view.width) * view.height;
    if (pixels == 0 || view.source_mask.size() != pixels || view.low_mask.size() != pixels)
        throw std::invalid_argument("silhouette preview needs the view's kept masks (SilhouetteOptions::keep_masks)");
    std::vector<std::uint8_t> rgb(pixels * 3, 0);
    for (std::uint32_t y = 0; y < view.height; ++y)
        for (std::uint32_t x = 0; x < view.width; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * view.width + x;
            const bool s = view.source_mask[i] != 0, l = view.low_mask[i] != 0;
            if (!s && !l) continue;
            const auto& colour = s && l ? kPreviewBoth : (s ? kPreviewSourceOnly : kPreviewLowOnly);
            const std::size_t row = static_cast<std::size_t>(view.height - 1 - y); // image v up = PNG row up
            std::copy(colour.begin(), colour.end(), rgb.begin() + static_cast<std::ptrdiff_t>((row * view.width + x) * 3));
        }
    return rgb;
}

std::string silhouette_preview_png(const SilhouetteView& view) {
    const std::vector<std::uint8_t> rgb = silhouette_preview_rgb(view);
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = view.width;
    ihdr.height = view.height;
    ihdr.bit_depth = 8;
    ihdr.color_type = static_cast<std::uint8_t>(SPNG_COLOR_TYPE_TRUECOLOR);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), rgb.data(), rgb.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " encoding the silhouette preview");
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " encoding the silhouette preview");
    return std::string(static_cast<const char*>(buffer.get()), size);
}

} // namespace uzasset
