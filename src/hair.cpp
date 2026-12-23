#include "uzasset/hair.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace uzasset {
namespace {

// ---- vector helpers ----

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
double coord(const Vec3& v, int axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }

Vec3 normalized(const Vec3& a) {
    const double l = length(a);
    return l > 0.0 ? mul(a, 1.0 / l) : Vec3{};
}

// Linear interpolation that returns its end points exactly at t == 0 and t == 1.
double lerp(double a, double b, double t) { return t == 1.0 ? b : a + t * (b - a); }

// ---- exact predicates: Shewchuk floating-point expansions with a static filter ----

using Expansion = std::vector<double>;
constexpr double kEpsilon = 0x1.0p-53;

void two_sum(double a, double b, double& x, double& y) {
    x = a + b;
    const double bv = x - a;
    const double av = x - bv;
    y = (a - av) + (b - bv);
}

// Adds b to a nonoverlapping expansion kept in increasing magnitude order, dropping zero components.
void grow(Expansion& e, double b) {
    Expansion h;
    h.reserve(e.size() + 1);
    double q = b;
    for (double component : e) {
        double sum, err;
        two_sum(q, component, sum, err);
        if (err != 0.0) h.push_back(err);
        q = sum;
    }
    if (q != 0.0) h.push_back(q);
    e = std::move(h);
}

Expansion difference(double a, double b) {
    Expansion e;
    grow(e, a);
    grow(e, -b);
    return e;
}

Expansion product(const Expansion& e, const Expansion& f) {
    Expansion out;
    for (double fi : f) {
        for (double ei : e) {
            const double x = ei * fi;
            grow(out, std::fma(ei, fi, -x));
            grow(out, x);
        }
    }
    return out;
}

void accumulate(Expansion& acc, const Expansion& e, double sign) {
    for (double component : e) grow(acc, sign * component);
}

int sign_of(const Expansion& e) { return e.empty() ? 0 : (e.back() > 0.0 ? 1 : -1); }

int orient2d_exact(const Vec2& a, const Vec2& b, const Vec2& c) {
    Expansion det;
    accumulate(det, product(difference(a.x, c.x), difference(b.y, c.y)), 1.0);
    accumulate(det, product(difference(a.y, c.y), difference(b.x, c.x)), -1.0);
    return sign_of(det);
}

int orient2d(const Vec2& a, const Vec2& b, const Vec2& c) {
    const double left = (a.x - c.x) * (b.y - c.y);
    const double right = (a.y - c.y) * (b.x - c.x);
    const double det = left - right;
    const double bound = (3.0 + 16.0 * kEpsilon) * kEpsilon * (std::abs(left) + std::abs(right));
    if (det > bound) return 1;
    if (-det > bound) return -1;
    return orient2d_exact(a, b, c);
}

int orient3d_exact(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
    const Expansion adx = difference(a.x, d.x), ady = difference(a.y, d.y), adz = difference(a.z, d.z);
    const Expansion bdx = difference(b.x, d.x), bdy = difference(b.y, d.y), bdz = difference(b.z, d.z);
    const Expansion cdx = difference(c.x, d.x), cdy = difference(c.y, d.y), cdz = difference(c.z, d.z);
    Expansion m1, m2, m3;
    accumulate(m1, product(bdx, cdy), 1.0);
    accumulate(m1, product(cdx, bdy), -1.0);
    accumulate(m2, product(cdx, ady), 1.0);
    accumulate(m2, product(adx, cdy), -1.0);
    accumulate(m3, product(adx, bdy), 1.0);
    accumulate(m3, product(bdx, ady), -1.0);
    Expansion det;
    accumulate(det, product(adz, m1), 1.0);
    accumulate(det, product(bdz, m2), 1.0);
    accumulate(det, product(cdz, m3), 1.0);
    return sign_of(det);
}

int orient3d(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
    const double adx = a.x - d.x, bdx = b.x - d.x, cdx = c.x - d.x;
    const double ady = a.y - d.y, bdy = b.y - d.y, cdy = c.y - d.y;
    const double adz = a.z - d.z, bdz = b.z - d.z, cdz = c.z - d.z;
    const double bdxcdy = bdx * cdy, cdxbdy = cdx * bdy;
    const double cdxady = cdx * ady, adxcdy = adx * cdy;
    const double adxbdy = adx * bdy, bdxady = bdx * ady;
    const double det = adz * (bdxcdy - cdxbdy) + bdz * (cdxady - adxcdy) + cdz * (adxbdy - bdxady);
    const double permanent = (std::abs(bdxcdy) + std::abs(cdxbdy)) * std::abs(adz) +
                             (std::abs(cdxady) + std::abs(adxcdy)) * std::abs(bdz) +
                             (std::abs(adxbdy) + std::abs(bdxady)) * std::abs(cdz);
    const double bound = (7.0 + 56.0 * kEpsilon) * kEpsilon * permanent;
    if (det > bound) return 1;
    if (-det > bound) return -1;
    return orient3d_exact(a, b, c, d);
}

// ---- exact closed triangle intersection ----

Vec2 project(const Vec3& p, int drop) {
    if (drop == 0) return {p.y, p.z};
    if (drop == 1) return {p.z, p.x};
    return {p.x, p.y};
}

// The axis to drop for a 2D view of a nondegenerate triangle that keeps its area (exactly nonzero), or -1.
int projection_axis(const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 n = cross(sub(b, a), sub(c, a));
    std::array<int, 3> axes{0, 1, 2};
    const std::array<double, 3> m{std::abs(n.x), std::abs(n.y), std::abs(n.z)};
    std::sort(axes.begin(), axes.end(), [&](int i, int j) { return m[i] > m[j]; });
    for (int axis : axes)
        if (orient2d(project(a, axis), project(b, axis), project(c, axis)) != 0) return axis;
    return -1;
}

bool between(double v, double a, double b) { return std::min(a, b) <= v && v <= std::max(a, b); }

bool on_segment_2d(const Vec2& p, const Vec2& a, const Vec2& b) { return between(p.x, a.x, b.x) && between(p.y, a.y, b.y); }

bool segments_intersect_2d(const Vec2& p1, const Vec2& p2, const Vec2& q1, const Vec2& q2) {
    const int d1 = orient2d(q1, q2, p1), d2 = orient2d(q1, q2, p2);
    const int d3 = orient2d(p1, p2, q1), d4 = orient2d(p1, p2, q2);
    if (d1 * d2 < 0 && d3 * d4 < 0) return true;
    if (d1 == 0 && on_segment_2d(p1, q1, q2)) return true;
    if (d2 == 0 && on_segment_2d(p2, q1, q2)) return true;
    if (d3 == 0 && on_segment_2d(q1, p1, p2)) return true;
    if (d4 == 0 && on_segment_2d(q2, p1, p2)) return true;
    return false;
}

bool point_in_triangle_2d(const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c) {
    const int d1 = orient2d(a, b, p), d2 = orient2d(b, c, p), d3 = orient2d(c, a, p);
    const bool negative = d1 < 0 || d2 < 0 || d3 < 0;
    const bool positive = d1 > 0 || d2 > 0 || d3 > 0;
    return !(negative && positive);
}

bool segment_triangle_2d(const Vec2& p, const Vec2& q, const std::array<Vec2, 3>& t) {
    if (point_in_triangle_2d(p, t[0], t[1], t[2]) || point_in_triangle_2d(q, t[0], t[1], t[2])) return true;
    for (int k = 0; k < 3; ++k)
        if (segments_intersect_2d(p, q, t[k], t[(k + 1) % 3])) return true;
    return false;
}

// Segment e0-e1 against the closed triangle t; s0, s1 are the orientations of e0, e1 against t's plane.
bool segment_triangle(const Vec3& e0, const Vec3& e1, int s0, int s1, const std::array<Vec3, 3>& t, int drop) {
    if (s0 == 0 && s1 == 0) {
        const std::array<Vec2, 3> t2{project(t[0], drop), project(t[1], drop), project(t[2], drop)};
        return segment_triangle_2d(project(e0, drop), project(e1, drop), t2);
    }
    if (s0 * s1 > 0) return false;
    const int u = orient3d(e0, e1, t[0], t[1]);
    const int v = orient3d(e0, e1, t[1], t[2]);
    const int w = orient3d(e0, e1, t[2], t[0]);
    const bool negative = u < 0 || v < 0 || w < 0;
    const bool positive = u > 0 || v > 0 || w > 0;
    return !(negative && positive);
}

bool intersect_triangles(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b) {
    const int drop_a = projection_axis(a[0], a[1], a[2]);
    const int drop_b = projection_axis(b[0], b[1], b[2]);
    if (drop_a < 0 || drop_b < 0) return false; // degenerate
    std::array<int, 3> ob{}, oa{};
    for (int k = 0; k < 3; ++k) ob[k] = orient3d(a[0], a[1], a[2], b[k]);
    if ((ob[0] > 0 && ob[1] > 0 && ob[2] > 0) || (ob[0] < 0 && ob[1] < 0 && ob[2] < 0)) return false;
    for (int k = 0; k < 3; ++k) oa[k] = orient3d(b[0], b[1], b[2], a[k]);
    if ((oa[0] > 0 && oa[1] > 0 && oa[2] > 0) || (oa[0] < 0 && oa[1] < 0 && oa[2] < 0)) return false;
    if (ob[0] == 0 && ob[1] == 0 && ob[2] == 0) {
        const std::array<Vec2, 3> a2{project(a[0], drop_a), project(a[1], drop_a), project(a[2], drop_a)};
        const std::array<Vec2, 3> b2{project(b[0], drop_a), project(b[1], drop_a), project(b[2], drop_a)};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                if (segments_intersect_2d(a2[i], a2[(i + 1) % 3], b2[j], b2[(j + 1) % 3])) return true;
        return point_in_triangle_2d(a2[0], b2[0], b2[1], b2[2]) || point_in_triangle_2d(b2[0], a2[0], a2[1], a2[2]);
    }
    // Two noncoplanar closed triangles meet iff an edge of one meets the other.
    for (int k = 0; k < 3; ++k)
        if (segment_triangle(a[k], a[(k + 1) % 3], oa[k], oa[(k + 1) % 3], b, drop_b)) return true;
    for (int k = 0; k < 3; ++k)
        if (segment_triangle(b[k], b[(k + 1) % 3], ob[k], ob[(k + 1) % 3], a, drop_a)) return true;
    return false;
}

Vec3 closest_on_segment(const Vec3& p, const Vec3& a, const Vec3& b) {
    const Vec3 ab = sub(b, a);
    const double len2 = dot(ab, ab);
    if (len2 <= 0.0) return a;
    const double t = std::clamp(dot(sub(p, a), ab) / len2, 0.0, 1.0);
    return add(a, mul(ab, t));
}

double distance2(const Vec3& a, const Vec3& b) {
    const Vec3 d = sub(a, b);
    return dot(d, d);
}

// ---- bounding volume hierarchy over body triangles ----

struct Box {
    Vec3 lo{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    Vec3 hi{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
    void expand(const Vec3& p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    void expand(const Box& b) { expand(b.lo); expand(b.hi); }
    bool overlaps(const Box& b) const {
        return lo.x <= b.hi.x && b.lo.x <= hi.x && lo.y <= b.hi.y && b.lo.y <= hi.y && lo.z <= b.hi.z && b.lo.z <= hi.z;
    }
    double distance2(const Vec3& p) const {
        const double dx = std::max({lo.x - p.x, 0.0, p.x - hi.x});
        const double dy = std::max({lo.y - p.y, 0.0, p.y - hi.y});
        const double dz = std::max({lo.z - p.z, 0.0, p.z - hi.z});
        return dx * dx + dy * dy + dz * dz;
    }
};

class TriangleBvh {
public:
    explicit TriangleBvh(const IndexedMesh& mesh) : mesh_(mesh) {
        const std::size_t n = mesh.triangles.size();
        boxes_.resize(n);
        centroids_.resize(n);
        order_.resize(n);
        for (std::size_t t = 0; t < n; ++t) {
            const auto tri = triangle(t);
            for (const Vec3& p : tri) boxes_[t].expand(p);
            centroids_[t] = mul(add(add(tri[0], tri[1]), tri[2]), 1.0 / 3.0);
            order_[t] = static_cast<std::uint32_t>(t);
        }
        nodes_.resize(1);
        build(0, 0, static_cast<std::uint32_t>(n));
    }

    std::array<Vec3, 3> triangle(std::size_t t) const {
        const auto& idx = mesh_.triangles[t];
        return {mesh_.positions[idx[0]], mesh_.positions[idx[1]], mesh_.positions[idx[2]]};
    }

    struct Nearest {
        std::size_t triangle{};
        Vec3 point{};
        double distance2{std::numeric_limits<double>::infinity()};
    };

    Nearest nearest(const Vec3& p) const {
        Nearest best;
        std::vector<std::uint32_t> stack{0};
        while (!stack.empty()) {
            const Node& node = nodes_[stack.back()];
            stack.pop_back();
            if (node.box.distance2(p) > best.distance2) continue;
            if (node.count > 0) {
                for (std::uint32_t i = node.first; i < node.first + node.count; ++i) {
                    const auto tri = triangle(order_[i]);
                    const Vec3 q = closest_point_on_triangle(p, tri[0], tri[1], tri[2]);
                    const double d2 = uzasset::distance2(p, q);
                    if (d2 < best.distance2 || (d2 == best.distance2 && order_[i] < best.triangle)) best = {order_[i], q, d2};
                }
            } else {
                const Node& l = nodes_[node.first];
                const Node& r = nodes_[node.first + 1];
                const bool left_first = l.box.distance2(p) <= r.box.distance2(p);
                stack.push_back(left_first ? node.first + 1 : node.first);
                stack.push_back(left_first ? node.first : node.first + 1);
            }
        }
        return best;
    }

    template <class F>
    void overlapping(const Box& box, F&& visit) const {
        std::vector<std::uint32_t> stack{0};
        while (!stack.empty()) {
            const Node& node = nodes_[stack.back()];
            stack.pop_back();
            if (!node.box.overlaps(box)) continue;
            if (node.count > 0) {
                for (std::uint32_t i = node.first; i < node.first + node.count; ++i)
                    if (boxes_[order_[i]].overlaps(box)) visit(order_[i]);
            } else {
                stack.push_back(node.first);
                stack.push_back(node.first + 1);
            }
        }
    }

private:
    struct Node {
        Box box;
        std::uint32_t first{}; // leaf: first index into order_; inner: index of the left child (right = first + 1)
        std::uint32_t count{}; // leaf triangle count; 0 for an inner node
    };

    void build(std::uint32_t id, std::uint32_t begin, std::uint32_t end) {
        Box box, centres;
        for (std::uint32_t i = begin; i < end; ++i) {
            box.expand(boxes_[order_[i]]);
            centres.expand(centroids_[order_[i]]);
        }
        nodes_[id].box = box;
        const Vec3 extent = sub(centres.hi, centres.lo);
        if (end - begin <= 4 || (extent.x <= 0.0 && extent.y <= 0.0 && extent.z <= 0.0)) {
            nodes_[id].first = begin;
            nodes_[id].count = end - begin;
            return;
        }
        const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
        const std::uint32_t mid = begin + (end - begin) / 2;
        std::nth_element(order_.begin() + begin, order_.begin() + mid, order_.begin() + end, [&](std::uint32_t a, std::uint32_t b) {
            const double ca = coord(centroids_[a], axis), cb = coord(centroids_[b], axis);
            return ca < cb || (ca == cb && a < b);
        });
        // Children are stored next to each other so an inner node needs one index.
        const auto children = static_cast<std::uint32_t>(nodes_.size());
        nodes_.resize(nodes_.size() + 2);
        nodes_[id].first = children;
        build(children, begin, mid);
        build(children + 1, mid, end);
    }

    const IndexedMesh& mesh_;
    std::vector<Box> boxes_;
    std::vector<Vec3> centroids_;
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
};

void validate_body(const IndexedMesh& body) {
    if (body.triangles.empty()) throw std::invalid_argument("hair body mesh has no triangles");
    for (const Vec3& p : body.positions)
        if (!finite(p)) throw std::invalid_argument("hair body mesh has a nonfinite position");
    for (const auto& t : body.triangles)
        for (std::uint32_t i : t)
            if (i >= body.positions.size()) throw std::invalid_argument("hair body triangle index out of range");
}

Vec3 face_normal(const std::array<Vec3, 3>& t) { return normalized(cross(sub(t[1], t[0]), sub(t[2], t[0]))); }

// ---- deterministic draws ----

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

double unit_draw(std::uint64_t& state) { return static_cast<double>(splitmix64(state) >> 11) * 0x1.0p-53; }

void validate_curves(const HairCurveSet& curves) {
    if (curves.atlas_slots.empty()) throw std::invalid_argument("hair curves need at least one atlas slot");
    for (const AtlasSlot& s : curves.atlas_slots)
        if (!std::isfinite(s.u_min) || !std::isfinite(s.u_max) || !std::isfinite(s.root_v) || !std::isfinite(s.tip_v))
            throw std::invalid_argument("hair atlas slot is not finite");
    for (const HairStrand& s : curves.strands) {
        if (s.points.size() < 2) throw std::invalid_argument("hair strand needs at least two points");
        for (const Vec3& p : s.points)
            if (!finite(p)) throw std::invalid_argument("hair strand point is not finite");
        if (!std::isfinite(s.root_width_m) || !std::isfinite(s.tip_width_m) || s.root_width_m < 0.0 || s.tip_width_m < 0.0)
            throw std::invalid_argument("hair strand widths must be finite and >= 0");
        if (!(s.root_taper_fraction >= 0.0 && s.root_taper_fraction <= 1.0))
            throw std::invalid_argument("hair strand root_taper_fraction must be in [0, 1]");
        if (!(s.root_taper_start >= 0.0 && s.root_taper_start <= 1.0))
            throw std::invalid_argument("hair strand root_taper_start must be in [0, 1]");
        if (!(s.cut_fraction > 0.0 && s.cut_fraction <= 1.0)) throw std::invalid_argument("hair strand cut_fraction must be in (0, 1]");
        if (s.slot < -1 || (s.slot >= 0 && static_cast<std::size_t>(s.slot) >= curves.atlas_slots.size()))
            throw std::invalid_argument("hair strand atlas slot out of range");
        if (s.facing && (!finite(*s.facing) || length(*s.facing) <= 0.0))
            throw std::invalid_argument("hair strand facing must be finite and nonzero");
    }
}

// Point at arc length s along the polyline with cumulative lengths cum.
Vec3 point_at(const std::vector<Vec3>& pts, const std::vector<double>& cum, double s) {
    if (s >= cum.back()) return pts.back();
    const auto it = std::upper_bound(cum.begin(), cum.end(), s);
    const std::size_t k = static_cast<std::size_t>(it - cum.begin()) - 1;
    const double span = cum[k + 1] - cum[k];
    if (span <= 0.0) return pts[k];
    return add(pts[k], mul(sub(pts[k + 1], pts[k]), (s - cum[k]) / span));
}

} // namespace

int orient3d_sign(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) { return orient3d(a, b, c, d); }

bool triangles_intersect(const Vec3& a0, const Vec3& a1, const Vec3& a2, const Vec3& b0, const Vec3& b1, const Vec3& b2) {
    return intersect_triangles({a0, a1, a2}, {b0, b1, b2});
}

Vec3 closest_point_on_triangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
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
    const double denom = va + vb + vc;
    if (!(denom > 0.0) || !std::isfinite(denom)) { // degenerate triangle: nearest of its edges
        Vec3 best = closest_on_segment(p, a, b);
        for (const Vec3& q : {closest_on_segment(p, b, c), closest_on_segment(p, c, a)})
            if (distance2(p, q) < distance2(p, best)) best = q;
        return best;
    }
    // Inside the face: the orthogonal projection onto its plane (keeps in-plane coordinates exact on axis planes).
    const Vec3 n = cross(ab, ac);
    return sub(p, mul(n, dot(ap, n) / dot(n, n)));
}

HairCards build_hair_cards(const HairCurveSet& curves, const HairCardOptions& options, const IndexedMesh* body) {
    validate_curves(curves);
    if (options.segments < 1) throw std::invalid_argument("hair cards need at least one segment");
    if (!(options.width_jitter >= 0.0 && options.width_jitter < 1.0)) throw std::invalid_argument("hair width_jitter must be in [0, 1)");
    std::optional<TriangleBvh> bvh;
    if (body) {
        validate_body(*body);
        bvh.emplace(*body);
    }

    const std::uint32_t n = options.segments;
    HairCards out;
    out.mesh.corner_uv.emplace();
    for (std::size_t si = 0; si < curves.strands.size(); ++si) {
        const HairStrand& strand = curves.strands[si];
        std::uint64_t state = options.seed ^ (0xD1B54A32D192ED03ull * (static_cast<std::uint64_t>(si) + 1));
        const double width_draw = unit_draw(state);
        const double slot_draw = unit_draw(state);

        std::vector<double> cum{0.0};
        for (std::size_t k = 1; k < strand.points.size(); ++k) cum.push_back(cum.back() + length(sub(strand.points[k], strand.points[k - 1])));
        const double total = cum.back();
        if (!(total > 0.0)) throw std::invalid_argument("hair strand has zero length");
        const double kept = strand.cut_fraction * total;

        std::vector<Vec3> p(n + 1);
        std::vector<double> s(n + 1);
        for (std::uint32_t j = 0; j <= n; ++j) {
            s[j] = j == n ? kept : kept * j / n;
            p[j] = j == 0 ? strand.points.front() : point_at(strand.points, cum, s[j]);
        }
        std::vector<Vec3> tangent(n + 1);
        for (std::uint32_t j = 0; j <= n; ++j) {
            Vec3 d = sub(p[std::min(j + 1, n)], p[j == 0 ? 0 : j - 1]);
            if (length(d) <= 0.0 && j < n) d = sub(p[j + 1], p[j]);
            if (length(d) <= 0.0) throw std::invalid_argument("hair strand folds onto itself");
            tangent[j] = normalized(d);
        }

        Vec3 facing;
        if (strand.facing) {
            facing = normalized(*strand.facing);
        } else {
            if (!bvh) throw std::invalid_argument("hair strand has no facing and no body to read the root normal from");
            facing = face_normal(bvh->triangle(bvh->nearest(p[0]).triangle));
        }
        Vec3 across = cross(tangent[0], facing);
        if (length(across) <= 1e-9) { // facing along the strand: use the axis least aligned with it
            const Vec3 t = tangent[0];
            const Vec3 axis = std::abs(t.x) <= std::abs(t.y) && std::abs(t.x) <= std::abs(t.z) ? Vec3{1, 0, 0}
                              : (std::abs(t.y) <= std::abs(t.z) ? Vec3{0, 1, 0} : Vec3{0, 0, 1});
            across = cross(t, axis);
        }
        across = normalized(across);

        // Rotation-minimising frames by double reflection (Wang, Juettler, Zheng, Liu 2008).
        std::vector<Vec3> frame(n + 1);
        frame[0] = across;
        for (std::uint32_t j = 0; j < n; ++j) {
            const Vec3 v1 = sub(p[j + 1], p[j]);
            const double c1 = dot(v1, v1);
            Vec3 r = frame[j];
            Vec3 t = tangent[j];
            if (c1 > 0.0) {
                r = sub(r, mul(v1, 2.0 * dot(v1, r) / c1));
                t = sub(t, mul(v1, 2.0 * dot(v1, t) / c1));
            }
            const Vec3 v2 = sub(tangent[j + 1], t);
            const double c2 = dot(v2, v2);
            if (c2 > 0.0) r = sub(r, mul(v2, 2.0 * dot(v2, r) / c2));
            r = sub(r, mul(tangent[j + 1], dot(r, tangent[j + 1])));
            frame[j + 1] = length(r) > 0.0 ? normalized(r) : frame[j];
        }

        const AtlasSlot& slot_rect = curves.atlas_slots[strand.slot >= 0
            ? static_cast<std::size_t>(strand.slot)
            : std::min(static_cast<std::size_t>(slot_draw * static_cast<double>(curves.atlas_slots.size())), curves.atlas_slots.size() - 1)];
        const double width_scale = 1.0 - options.width_jitter * width_draw;

        HairCardRecord rec;
        rec.group = strand.group;
        rec.root = p[0];
        rec.length_m = kept;
        rec.strand_length_m = total;
        rec.slot = static_cast<std::uint32_t>(&slot_rect - curves.atlas_slots.data());
        rec.width_scale = width_scale;
        rec.first_vertex = static_cast<std::uint32_t>(out.mesh.positions.size());
        rec.first_triangle = static_cast<std::uint32_t>(out.mesh.triangles.size());
        rec.triangle_count = 2 * n;

        std::vector<double> v(n + 1);
        for (std::uint32_t j = 0; j <= n; ++j) {
            const double t = s[j] / total;
            double taper = 1.0;
            if (strand.root_taper_fraction > 0.0)
                taper = strand.root_taper_start + (1.0 - strand.root_taper_start) * std::min(1.0, t / strand.root_taper_fraction);
            const double half = 0.5 * width_scale * taper * lerp(strand.root_width_m, strand.tip_width_m, t);
            out.mesh.positions.push_back(sub(p[j], mul(frame[j], half)));
            out.mesh.positions.push_back(add(p[j], mul(frame[j], half)));
            v[j] = lerp(slot_rect.root_v, slot_rect.tip_v, j == n ? 1.0 : static_cast<double>(j) / n);
        }
        for (std::uint32_t j = 0; j < n; ++j) {
            const std::uint32_t l0 = rec.first_vertex + 2 * j, r0 = l0 + 1, l1 = l0 + 2, r1 = l0 + 3;
            const Vec2 uvl0{slot_rect.u_min, v[j]}, uvr0{slot_rect.u_max, v[j]};
            const Vec2 uvl1{slot_rect.u_min, v[j + 1]}, uvr1{slot_rect.u_max, v[j + 1]};
            out.mesh.triangles.push_back({l0, r0, r1});
            out.mesh.corner_uv->push_back({uvl0, uvr0, uvr1});
            out.mesh.triangles.push_back({l0, r1, l1});
            out.mesh.corner_uv->push_back({uvl0, uvr1, uvl1});
            for (int k = 0; k < 2; ++k) {
                out.mesh.material_domain.push_back(options.material_domain);
                out.mesh.source_triangle.push_back(static_cast<std::uint32_t>(out.mesh.source_triangle.size()));
            }
        }
        out.cards.push_back(std::move(rec));
    }
    return out;
}

namespace {

void validate_card_bundle(const HairCards& cards) {
    for (const HairCardRecord& rec : cards.cards) {
        if (rec.triangle_count < 2 || rec.triangle_count % 2 != 0 ||
            static_cast<std::size_t>(rec.first_triangle) + rec.triangle_count > cards.mesh.triangles.size() ||
            static_cast<std::size_t>(rec.first_vertex) + rec.triangle_count + 2 > cards.mesh.positions.size())
            throw std::invalid_argument("hair card record does not match its mesh");
        if (!finite(rec.root)) throw std::invalid_argument("hair card root is not finite");
    }
    for (const auto& t : cards.mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= cards.mesh.positions.size()) throw std::invalid_argument("hair card triangle index out of range");
    for (const Vec3& q : cards.mesh.positions)
        if (!finite(q)) throw std::invalid_argument("hair card position is not finite");
    if (cards.mesh.corner_uv && cards.mesh.corner_uv->size() != cards.mesh.triangles.size())
        throw std::invalid_argument("hair card UVs do not match the triangles");
}

// The declared support triangles over the body positions.
struct SupportSurface {
    IndexedMesh mesh;
    std::vector<std::uint32_t> body_triangle; // body triangle index of each support triangle
};

SupportSurface support_surface(const IndexedMesh& body, const std::vector<std::uint8_t>& region) {
    if (!region.empty() && region.size() != body.triangles.size())
        throw std::invalid_argument("hair support region needs one flag per body triangle");
    SupportSurface s;
    s.mesh.positions = body.positions;
    for (std::size_t t = 0; t < body.triangles.size(); ++t) {
        if (!region.empty() && region[t] == 0) continue;
        s.mesh.triangles.push_back(body.triangles[t]);
        s.body_triangle.push_back(static_cast<std::uint32_t>(t));
    }
    if (s.mesh.triangles.empty()) throw std::invalid_argument("hair support region has no triangles");
    return s;
}

// Angle between two vectors in degrees (atan2 of the cross and dot products, accurate near 0 and 180); 0 for a zero vector.
double angle_deg(const Vec3& a, const Vec3& b) {
    if (length(a) <= 0.0 || length(b) <= 0.0) return 0.0;
    return std::atan2(length(cross(a, b)), dot(a, b)) * (180.0 / 3.14159265358979323846);
}

// Midpoint of vertex pair j of a card (left/right vertices of row j).
Vec3 card_centre(const std::vector<Vec3>& positions, const HairCardRecord& rec, std::uint32_t j) {
    const Vec3& l = positions[rec.first_vertex + 2 * j];
    const Vec3& r = positions[rec.first_vertex + 2 * j + 1];
    return mul(add(l, r), 0.5);
}

double centre_length(const std::vector<Vec3>& positions, const HairCardRecord& rec) {
    double total = 0.0;
    for (std::uint32_t j = 0; j < rec.triangle_count / 2; ++j)
        total += length(sub(card_centre(positions, rec, j + 1), card_centre(positions, rec, j)));
    return total;
}

void expand_bounds(Vec3& lo, Vec3& hi, const Vec3& p, bool first) {
    if (first) {
        lo = hi = p;
        return;
    }
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
}

void tangent_continuity(const HairCards& cards, const HairCardRecord& rec, double max_turn_deg, HairCardDiagnostic& d) {
    const std::uint32_t segments = rec.triangle_count / 2;
    for (std::uint32_t j = 0; j + 1 < segments; ++j) {
        const Vec3 a = sub(card_centre(cards.mesh.positions, rec, j + 1), card_centre(cards.mesh.positions, rec, j));
        const Vec3 b = sub(card_centre(cards.mesh.positions, rec, j + 2), card_centre(cards.mesh.positions, rec, j + 1));
        d.max_centre_turn_deg = std::max(d.max_centre_turn_deg, angle_deg(a, b));
    }
    std::optional<Vec3> previous;
    int previous_sign = 0;
    for (std::uint32_t k = 0; k < rec.triangle_count; ++k) {
        if (!cards.mesh.corner_uv) {
            ++d.uv_degenerate;
            previous.reset();
            continue;
        }
        const std::size_t t = rec.first_triangle + k;
        const auto& idx = cards.mesh.triangles[t];
        const auto& uv = (*cards.mesh.corner_uv)[t];
        const Vec3 e1 = sub(cards.mesh.positions[idx[1]], cards.mesh.positions[idx[0]]);
        const Vec3 e2 = sub(cards.mesh.positions[idx[2]], cards.mesh.positions[idx[0]]);
        const double du1 = uv[1].x - uv[0].x, dv1 = uv[1].y - uv[0].y;
        const double du2 = uv[2].x - uv[0].x, dv2 = uv[2].y - uv[0].y;
        const double det = du1 * dv2 - du2 * dv1;
        const Vec3 tangent = mul(sub(mul(e1, dv2), mul(e2, dv1)), det != 0.0 ? 1.0 / det : 0.0);
        if (det == 0.0 || !finite(tangent) || length(tangent) <= 0.0) {
            ++d.uv_degenerate;
            previous.reset();
            continue;
        }
        const int sign = det > 0.0 ? 1 : -1;
        if (previous) {
            if (dot(*previous, tangent) < 0.0 || sign != previous_sign) ++d.tangent_flips;
            d.max_tangent_turn_deg = std::max(d.max_tangent_turn_deg, angle_deg(*previous, tangent));
        }
        previous = tangent;
        previous_sign = sign;
    }
    d.tangent_continuous = d.tangent_flips == 0 && d.uv_degenerate == 0 && d.max_centre_turn_deg <= max_turn_deg &&
                           d.max_tangent_turn_deg <= max_turn_deg;
}

double triangle_area(const std::array<Vec3, 3>& t) { return 0.5 * length(cross(sub(t[1], t[0]), sub(t[2], t[0]))); }

// Support area whose triangle centroids lie within radius of a root (a uniform grid of roots with radius-sized cells).
double covered_area(const TriangleBvh& support, std::size_t triangles, const std::vector<Vec3>& roots, double radius) {
    using Cell = std::array<long long, 3>;
    auto cell_of = [radius](const Vec3& p) {
        return Cell{static_cast<long long>(std::floor(p.x / radius)), static_cast<long long>(std::floor(p.y / radius)),
                    static_cast<long long>(std::floor(p.z / radius))};
    };
    std::map<Cell, std::vector<std::size_t>> grid;
    for (std::size_t i = 0; i < roots.size(); ++i) grid[cell_of(roots[i])].push_back(i);
    double covered = 0.0;
    for (std::size_t t = 0; t < triangles; ++t) {
        const auto tri = support.triangle(t);
        const Vec3 centroid = mul(add(add(tri[0], tri[1]), tri[2]), 1.0 / 3.0);
        const Cell c = cell_of(centroid);
        bool hit = false;
        for (long long dx = -1; dx <= 1 && !hit; ++dx)
            for (long long dy = -1; dy <= 1 && !hit; ++dy)
                for (long long dz = -1; dz <= 1 && !hit; ++dz) {
                    const auto it = grid.find({c[0] + dx, c[1] + dy, c[2] + dz});
                    if (it == grid.end()) continue;
                    for (std::size_t i : it->second)
                        if (distance2(roots[i], centroid) <= radius * radius) {
                            hit = true;
                            break;
                        }
                }
        if (hit) covered += triangle_area(tri);
    }
    return covered;
}

std::string number_text(double v) {
    std::ostringstream out;
    out.precision(9);
    out << v;
    return out.str();
}

} // namespace

HairDiagnostics diagnose_hair_cards(const HairCards& cards, const IndexedMesh& body, const HairDiagnosticOptions& options) {
    validate_body(body);
    if (!(options.root_tolerance_m >= 0.0) || !std::isfinite(options.root_tolerance_m))
        throw std::invalid_argument("hair root tolerance must be finite and >= 0");
    if (!(options.coverage_radius_m > 0.0) || !std::isfinite(options.coverage_radius_m))
        throw std::invalid_argument("hair coverage radius must be finite and > 0");
    if (!(options.max_turn_deg >= 0.0 && options.max_turn_deg <= 180.0)) throw std::invalid_argument("hair max_turn_deg must be in [0, 180]");
    validate_card_bundle(cards);
    const SupportSurface support = support_surface(body, options.support_region);

    const TriangleBvh bvh(body);
    const TriangleBvh support_bvh(support.mesh);
    HairDiagnostics out;
    out.root_tolerance_m = options.root_tolerance_m;
    out.coverage_radius_m = options.coverage_radius_m;
    out.max_turn_deg = options.max_turn_deg;
    std::vector<Vec3> roots;
    for (std::size_t c = 0; c < cards.cards.size(); ++c) {
        const HairCardRecord& rec = cards.cards[c];
        HairCardDiagnostic d;
        d.card = c;
        d.group = rec.group;
        const auto nearest = support_bvh.nearest(rec.root);
        d.root_distance_m = std::sqrt(nearest.distance2);
        d.nearest_body_point = nearest.point;
        d.support_triangle = support.body_triangle[nearest.triangle];
        d.detached = d.root_distance_m > options.root_tolerance_m;
        roots.push_back(rec.root);

        auto card_triangle = [&](std::size_t t) {
            const auto& idx = cards.mesh.triangles[t];
            return std::array<Vec3, 3>{cards.mesh.positions[idx[0]], cards.mesh.positions[idx[1]], cards.mesh.positions[idx[2]]};
        };
        Vec3 front = face_normal(card_triangle(rec.first_triangle));
        if (length(front) <= 0.0) front = face_normal(card_triangle(rec.first_triangle + 1));
        d.root_facing_cos = dot(front, face_normal(support_bvh.triangle(nearest.triangle)));
        d.reversed = d.root_facing_cos < 0.0;

        for (std::uint32_t k = 2 * options.root_segments_exempt; k < rec.triangle_count; ++k) {
            const auto tri = card_triangle(rec.first_triangle + k);
            Box box;
            for (const Vec3& q : tri) box.expand(q);
            bvh.overlapping(box, [&](std::uint32_t b) {
                const auto body_tri = bvh.triangle(b);
                if (intersect_triangles(tri, body_tri)) {
                    ++d.crossings;
                    if (!d.first_crossing_segment || k / 2 < *d.first_crossing_segment) d.first_crossing_segment = k / 2;
                }
            });
        }

        for (std::uint32_t v = 0; v < rec.triangle_count + 2; ++v)
            expand_bounds(d.bounds_min, d.bounds_max, cards.mesh.positions[rec.first_vertex + v], v == 0);
        tangent_continuity(cards, rec, options.max_turn_deg, d);

        const bool first_in_group = out.groups.find(rec.group) == out.groups.end();
        HairGroupCounts& g = out.groups[rec.group];
        ++g.cards;
        g.detached += d.detached ? 1 : 0;
        g.reversed += d.reversed ? 1 : 0;
        g.crossing_cards += d.crossings > 0 ? 1 : 0;
        g.tangent_discontinuous += d.tangent_continuous ? 0 : 1;
        g.crossings += d.crossings;
        expand_bounds(g.bounds_min, g.bounds_max, d.bounds_min, first_in_group);
        expand_bounds(g.bounds_min, g.bounds_max, d.bounds_max, false);
        expand_bounds(out.bounds_min, out.bounds_max, d.bounds_min, c == 0);
        expand_bounds(out.bounds_min, out.bounds_max, d.bounds_max, false);
        out.total_crossings += d.crossings;
        out.max_root_distance_m = std::max(out.max_root_distance_m, d.root_distance_m);
        if (d.detached) out.detached_cards.push_back(c);
        if (d.reversed) out.reversed_cards.push_back(c);
        if (!d.tangent_continuous) out.tangent_discontinuous_cards.push_back(c);
        out.cards.push_back(std::move(d));
    }

    out.support_triangles = support.mesh.triangles.size();
    for (std::size_t t = 0; t < support.mesh.triangles.size(); ++t) out.support_area_m2 += triangle_area(support_bvh.triangle(t));
    out.covered_area_m2 = covered_area(support_bvh, support.mesh.triangles.size(), roots, options.coverage_radius_m);
    out.coverage = out.support_area_m2 > 0.0 ? out.covered_area_m2 / out.support_area_m2 : 0.0;

    if (out.cards.empty()) out.rig_ready_blockers.push_back("no_cards");
    if (!out.detached_cards.empty())
        out.rig_ready_blockers.push_back("detached_roots: " + std::to_string(out.detached_cards.size()) + " card(s), max root distance " +
                                         number_text(out.max_root_distance_m) + " m over tolerance " + number_text(out.root_tolerance_m) + " m");
    if (!out.reversed_cards.empty()) out.rig_ready_blockers.push_back("reversed_cards: " + std::to_string(out.reversed_cards.size()) + " card(s)");
    if (out.total_crossings > 0) {
        std::size_t crossing_cards = 0;
        for (const HairCardDiagnostic& d : out.cards) crossing_cards += d.crossings > 0 ? 1 : 0;
        out.rig_ready_blockers.push_back("body_crossings: " + std::to_string(out.total_crossings) + " pair(s) on " +
                                         std::to_string(crossing_cards) + " card(s)");
    }
    if (!out.tangent_discontinuous_cards.empty())
        out.rig_ready_blockers.push_back("tangent_discontinuous: " + std::to_string(out.tangent_discontinuous_cards.size()) + " card(s)");
    out.rig_ready = out.rig_ready_blockers.empty();
    return out;
}

// ---- cards in motion ----

namespace {

// Barycentric coordinates of p (a point of triangle t) by the area method; a degenerate triangle puts all the weight
// on its corner nearest to p.
std::array<double, 3> barycentric(const Vec3& p, const std::array<Vec3, 3>& t) {
    const Vec3 v0 = sub(t[1], t[0]), v1 = sub(t[2], t[0]), v2 = sub(p, t[0]);
    const double d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1), d20 = dot(v2, v0), d21 = dot(v2, v1);
    const double denom = d00 * d11 - d01 * d01;
    if (!(denom > 0.0) || !std::isfinite(denom)) {
        std::size_t best = 0;
        for (std::size_t k = 1; k < 3; ++k)
            if (distance2(p, t[k]) < distance2(p, t[best])) best = k;
        std::array<double, 3> w{0.0, 0.0, 0.0};
        w[best] = 1.0;
        return w;
    }
    const double v = (d11 * d20 - d01 * d21) / denom;
    const double w = (d00 * d21 - d01 * d20) / denom;
    return {1.0 - v - w, v, w};
}

Vec3 at_barycentric(const std::array<Vec3, 3>& t, const std::array<double, 3>& b) {
    return add(add(mul(t[0], b[0]), mul(t[1], b[1])), mul(t[2], b[2]));
}

// Corner weights blended by barycentric coordinates: largest four kept (ties by bone index), renormalised.
std::vector<rig::Influence> blend_weights(const rig::VertexWeights& weights, const std::array<std::uint32_t, 3>& corners,
                                          const std::array<double, 3>& b) {
    std::map<int, double> sum;
    for (int k = 0; k < 3; ++k)
        for (const rig::Influence& inf : weights[corners[k]]) sum[inf.bone] += std::max(0.0, b[k]) * inf.weight;
    std::vector<rig::Influence> out;
    for (const auto& [bone, w] : sum)
        if (w > 0.0) out.push_back({bone, w});
    std::sort(out.begin(), out.end(), [](const rig::Influence& x, const rig::Influence& y) {
        return x.weight > y.weight || (x.weight == y.weight && x.bone < y.bone);
    });
    if (out.size() > 4) out.resize(4);
    double total = 0.0;
    for (const rig::Influence& inf : out) total += inf.weight;
    if (!(total > 0.0)) throw std::invalid_argument("hair root attachment point has no skin weight");
    for (rig::Influence& inf : out) inf.weight /= total;
    return out;
}

std::array<Vec3, 3> mesh_triangle(const std::vector<Vec3>& positions, const std::array<std::uint32_t, 3>& idx) {
    return {positions[idx[0]], positions[idx[1]], positions[idx[2]]};
}

} // namespace

HairMotion hair_cards_in_motion(const HairCards& cards, const IndexedMesh& body, const rig::Skeleton& skeleton,
                                const rig::VertexWeights& body_weights, const std::vector<rig::Pose>& poses,
                                const HairMotionOptions& options, const rig::VertexWeights* card_weights) {
    validate_body(body);
    validate_card_bundle(cards);
    if (!(options.root_tolerance_m >= 0.0) || !std::isfinite(options.root_tolerance_m))
        throw std::invalid_argument("hair root tolerance must be finite and >= 0");
    if (!(options.stick_tolerance_m >= 0.0) || !std::isfinite(options.stick_tolerance_m))
        throw std::invalid_argument("hair stick tolerance must be finite and >= 0");
    if (body_weights.size() != body.positions.size()) throw std::invalid_argument("hair body weights need one entry per body vertex");
    if (card_weights && card_weights->size() != cards.mesh.positions.size())
        throw std::invalid_argument("hair card weights need one entry per card vertex");
    SupportSurface support = support_surface(body, options.support_region);

    HairMotion out;
    std::vector<Vec3> rest_roots;
    {
        const TriangleBvh bvh(support.mesh);
        for (const HairCardRecord& rec : cards.cards) {
            const Vec3 root = card_centre(cards.mesh.positions, rec, 0);
            const auto nearest = bvh.nearest(root);
            out.attachment_triangle.push_back(static_cast<std::uint32_t>(nearest.triangle));
            out.attachment_barycentric.push_back(barycentric(nearest.point, bvh.triangle(nearest.triangle)));
            out.rest_root_distance_m.push_back(std::sqrt(nearest.distance2));
            if (out.rest_root_distance_m.back() > options.root_tolerance_m) out.detached_at_rest.push_back(rest_roots.size());
            rest_roots.push_back(root);
        }
    }
    if (card_weights) {
        out.card_weights = *card_weights;
    } else {
        out.derived_weights = true;
        out.card_weights.resize(cards.mesh.positions.size());
        for (std::size_t c = 0; c < cards.cards.size(); ++c) {
            const HairCardRecord& rec = cards.cards[c];
            const auto blended = blend_weights(body_weights, support.mesh.triangles[out.attachment_triangle[c]], out.attachment_barycentric[c]);
            for (std::uint32_t v = 0; v < rec.triangle_count + 2; ++v) out.card_weights[rec.first_vertex + v] = blended;
        }
    }

    for (const rig::Pose& pose : poses) {
        const std::vector<rig::Mat4> skinning = rig::pose_skinning_matrices(skeleton, pose);
        const std::vector<Vec3> body_posed = rig::skin_positions(body.positions, body_weights, skinning);
        const std::vector<Vec3> cards_posed = rig::skin_positions(cards.mesh.positions, out.card_weights, skinning);
        IndexedMesh posed_support = support.mesh;
        posed_support.positions = body_posed;
        const TriangleBvh bvh(posed_support);

        HairPoseMotion pm;
        pm.pose = pose.name;
        for (std::size_t c = 0; c < cards.cards.size(); ++c) {
            const HairCardRecord& rec = cards.cards[c];
            const auto& corners = support.mesh.triangles[out.attachment_triangle[c]];
            HairCardMotion m;
            m.card = c;
            m.group = rec.group;
            const Vec3 attach_rest = at_barycentric(mesh_triangle(body.positions, corners), out.attachment_barycentric[c]);
            const Vec3 attach_posed = at_barycentric(mesh_triangle(body_posed, corners), out.attachment_barycentric[c]);
            const Vec3 root_posed = card_centre(cards_posed, rec, 0);
            m.rest_offset_m = length(sub(rest_roots[c], attach_rest));
            m.posed_offset_m = length(sub(root_posed, attach_posed));
            m.posed_root_distance_m = std::sqrt(bvh.nearest(root_posed).distance2);
            const double rest_length = centre_length(cards.mesh.positions, rec);
            m.length_ratio = rest_length > 0.0 ? centre_length(cards_posed, rec) / rest_length : 1.0;
            m.slipped = m.posed_offset_m > m.rest_offset_m + options.stick_tolerance_m;
            m.detached = m.posed_root_distance_m > options.root_tolerance_m;
            if (m.slipped) pm.slipped_cards.push_back(c);
            if (m.detached) pm.detached_cards.push_back(c);
            pm.max_posed_offset_m = std::max(pm.max_posed_offset_m, m.posed_offset_m);
            pm.max_posed_root_distance_m = std::max(pm.max_posed_root_distance_m, m.posed_root_distance_m);
            pm.cards.push_back(std::move(m));
        }
        out.poses.push_back(std::move(pm));
    }

    if (cards.cards.empty()) out.rig_ready_blockers.push_back("no_cards");
    if (poses.empty()) out.rig_ready_blockers.push_back("no_poses");
    if (!out.detached_at_rest.empty())
        out.rig_ready_blockers.push_back("detached_at_rest: " + std::to_string(out.detached_at_rest.size()) + " card(s)");
    for (const HairPoseMotion& pm : out.poses) {
        if (!pm.detached_cards.empty())
            out.rig_ready_blockers.push_back("pose " + pm.pose + ": " + std::to_string(pm.detached_cards.size()) +
                                             " detached card(s), max root distance " + number_text(pm.max_posed_root_distance_m) + " m");
        if (!pm.slipped_cards.empty())
            out.rig_ready_blockers.push_back("pose " + pm.pose + ": " + std::to_string(pm.slipped_cards.size()) +
                                             " slipped card(s), max root offset " + number_text(pm.max_posed_offset_m) + " m");
    }
    out.rig_ready = out.rig_ready_blockers.empty();
    return out;
}

// ---- JSON ----

namespace {

using nlohmann::json;
constexpr const char* kCurveSchema = "uzasset.hair_curves/1";

json vec_json(const Vec3& v) { return json::array({v.x, v.y, v.z}); }

Vec3 vec_from(const json& j) {
    if (!j.is_array() || j.size() != 3) throw std::invalid_argument("hair JSON vector must have three numbers");
    for (const json& c : j)
        if (!c.is_number()) throw std::invalid_argument("hair JSON vector must have three numbers");
    return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()};
}

double number(const json& obj, const char* key) {
    const json& v = obj.at(key);
    if (!v.is_number()) throw std::invalid_argument(std::string("hair JSON field is not a number: ") + key);
    return v.get<double>();
}

} // namespace

std::string hair_curves_to_json(const HairCurveSet& curves) {
    json j;
    j["schema"] = kCurveSchema;
    j["units"] = "m";
    json slots = json::array();
    for (const AtlasSlot& s : curves.atlas_slots)
        slots.push_back({{"u_min", s.u_min}, {"u_max", s.u_max}, {"root_v", s.root_v}, {"tip_v", s.tip_v}});
    j["atlas_slots"] = std::move(slots);
    json strands = json::array();
    for (const HairStrand& s : curves.strands) {
        json points = json::array();
        for (const Vec3& p : s.points) points.push_back(vec_json(p));
        json o{{"group", s.group}, {"points", std::move(points)}, {"root_width_m", s.root_width_m}, {"tip_width_m", s.tip_width_m},
               {"root_taper_fraction", s.root_taper_fraction}, {"root_taper_start", s.root_taper_start},
               {"cut_fraction", s.cut_fraction}, {"slot", s.slot}};
        if (s.facing) o["facing"] = vec_json(*s.facing);
        strands.push_back(std::move(o));
    }
    j["strands"] = std::move(strands);
    return j.dump(2);
}

HairCurveSet hair_curves_from_json(std::string_view text) {
    HairCurveSet out;
    try {
        const json j = json::parse(text);
        if (!j.is_object() || j.value("schema", std::string{}) != kCurveSchema) throw std::invalid_argument("not a uzasset.hair_curves/1 document");
        if (j.at("units") != "m") throw std::invalid_argument("hair curves must be in metres");
        for (const json& s : j.at("atlas_slots"))
            out.atlas_slots.push_back({number(s, "u_min"), number(s, "u_max"), number(s, "root_v"), number(s, "tip_v")});
        for (const json& s : j.at("strands")) {
            HairStrand strand;
            if (!s.at("group").is_string()) throw std::invalid_argument("hair strand group must be a string");
            strand.group = s.at("group").get<std::string>();
            for (const json& p : s.at("points")) strand.points.push_back(vec_from(p));
            strand.root_width_m = number(s, "root_width_m");
            strand.tip_width_m = number(s, "tip_width_m");
            strand.root_taper_fraction = number(s, "root_taper_fraction");
            strand.root_taper_start = number(s, "root_taper_start");
            strand.cut_fraction = number(s, "cut_fraction");
            if (!s.at("slot").is_number_integer()) throw std::invalid_argument("hair strand slot must be an integer");
            const auto slot = s.at("slot").get<std::int64_t>();
            if (slot < -1 || slot > std::numeric_limits<std::int32_t>::max()) throw std::invalid_argument("hair strand slot out of range");
            strand.slot = static_cast<std::int32_t>(slot);
            if (s.contains("facing")) strand.facing = vec_from(s.at("facing"));
            out.strands.push_back(std::move(strand));
        }
    } catch (const json::exception& e) {
        throw std::invalid_argument(std::string("malformed hair curves JSON: ") + e.what());
    }
    validate_curves(out);
    return out;
}

std::string hair_diagnostics_to_json(const HairDiagnostics& diagnostics) {
    json j;
    j["schema"] = "uzasset.hair_diagnostics/1";
    j["units"] = "m";
    j["root_tolerance_m"] = diagnostics.root_tolerance_m;
    j["max_root_distance_m"] = diagnostics.max_root_distance_m;
    j["total_crossings"] = diagnostics.total_crossings;
    j["detached_cards"] = diagnostics.detached_cards;
    j["reversed_cards"] = diagnostics.reversed_cards;
    j["tangent_discontinuous_cards"] = diagnostics.tangent_discontinuous_cards;
    j["max_turn_deg"] = diagnostics.max_turn_deg;
    j["bounds"] = {{"min", vec_json(diagnostics.bounds_min)}, {"max", vec_json(diagnostics.bounds_max)}};
    j["support"] = {{"triangles", diagnostics.support_triangles}, {"area_m2", diagnostics.support_area_m2},
                    {"covered_area_m2", diagnostics.covered_area_m2}, {"coverage", diagnostics.coverage},
                    {"coverage_radius_m", diagnostics.coverage_radius_m}};
    j["rig_ready"] = diagnostics.rig_ready;
    j["rig_ready_blockers"] = diagnostics.rig_ready_blockers;
    json groups = json::object();
    for (const auto& [name, g] : diagnostics.groups)
        groups[name] = {{"cards", g.cards}, {"detached", g.detached}, {"reversed", g.reversed},
                        {"crossing_cards", g.crossing_cards}, {"crossings", g.crossings},
                        {"tangent_discontinuous", g.tangent_discontinuous},
                        {"bounds", {{"min", vec_json(g.bounds_min)}, {"max", vec_json(g.bounds_max)}}}};
    j["groups"] = std::move(groups);
    json cards = json::array();
    for (const HairCardDiagnostic& d : diagnostics.cards) {
        json o{{"card", d.card}, {"group", d.group}, {"root_distance_m", d.root_distance_m},
               {"nearest_body_point", vec_json(d.nearest_body_point)}, {"support_triangle", d.support_triangle},
               {"root_facing_cos", d.root_facing_cos}, {"reversed", d.reversed}, {"detached", d.detached},
               {"crossings", d.crossings}};
        o["first_crossing_segment"] = d.first_crossing_segment ? json(*d.first_crossing_segment) : json(nullptr);
        o["bounds"] = {{"min", vec_json(d.bounds_min)}, {"max", vec_json(d.bounds_max)}};
        o["tangent"] = {{"max_centre_turn_deg", d.max_centre_turn_deg}, {"max_tangent_turn_deg", d.max_tangent_turn_deg},
                        {"flips", d.tangent_flips}, {"uv_degenerate", d.uv_degenerate}, {"continuous", d.tangent_continuous}};
        cards.push_back(std::move(o));
    }
    j["cards"] = std::move(cards);
    return j.dump(2);
}

std::string hair_motion_to_json(const HairMotion& motion) {
    json j;
    j["schema"] = "uzasset.hair_motion/1";
    j["units"] = "m";
    j["method"] = "linear blend skinning of the body and the cards; no physics";
    j["derived_weights"] = motion.derived_weights;
    j["rig_ready"] = motion.rig_ready;
    j["rig_ready_blockers"] = motion.rig_ready_blockers;
    j["detached_at_rest"] = motion.detached_at_rest;
    json attachments = json::array();
    for (std::size_t c = 0; c < motion.attachment_triangle.size(); ++c) {
        const auto& b = motion.attachment_barycentric[c];
        attachments.push_back({{"card", c}, {"support_triangle", motion.attachment_triangle[c]},
                               {"barycentric", json::array({b[0], b[1], b[2]})},
                               {"rest_root_distance_m", motion.rest_root_distance_m[c]}});
    }
    j["attachments"] = std::move(attachments);
    json poses = json::array();
    for (const HairPoseMotion& pm : motion.poses) {
        json cards = json::array();
        for (const HairCardMotion& m : pm.cards)
            cards.push_back({{"card", m.card}, {"group", m.group}, {"rest_offset_m", m.rest_offset_m},
                             {"posed_offset_m", m.posed_offset_m}, {"posed_root_distance_m", m.posed_root_distance_m},
                             {"length_ratio", m.length_ratio}, {"slipped", m.slipped}, {"detached", m.detached}});
        poses.push_back({{"pose", pm.pose}, {"slipped_cards", pm.slipped_cards}, {"detached_cards", pm.detached_cards},
                         {"max_posed_offset_m", pm.max_posed_offset_m},
                         {"max_posed_root_distance_m", pm.max_posed_root_distance_m}, {"cards", std::move(cards)}});
    }
    j["poses"] = std::move(poses);
    return j.dump(2);
}

} // namespace uzasset
