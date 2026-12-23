#include "uzasset/bake.hpp"

#include <mikktspace.h>
#include <spng.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>

namespace uzasset {
namespace {

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Vec3 a) { return std::sqrt(dot(a, a)); }
Vec3 normalized(Vec3 a) {
    const double l = length(a);
    return l > 0.0 ? a * (1.0 / l) : Vec3{};
}
double axis(const Vec3& v, int k) { return k == 0 ? v.x : (k == 1 ? v.y : v.z); }
bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Bounding box of the positions the triangles reference.
void bounds(const IndexedMesh& mesh, Vec3& lo, Vec3& hi) {
    lo = {std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
    hi = {-lo.x, -lo.y, -lo.z};
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t) {
            const Vec3& p = mesh.positions[i];
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
}

double diagonal(const IndexedMesh& mesh) {
    Vec3 lo, hi;
    bounds(mesh, lo, hi);
    return length(hi - lo);
}

void validate_mesh(const IndexedMesh& mesh, const char* name) {
    if (mesh.triangles.empty()) throw std::invalid_argument(std::string(name) + " mesh has no triangles");
    for (const Vec3& p : mesh.positions)
        if (!finite(p)) throw std::invalid_argument(std::string(name) + " mesh has a nonfinite position");
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= mesh.positions.size()) throw std::invalid_argument(std::string(name) + " mesh has an index out of range");
}

std::vector<Vec3> averaged_normals(const IndexedMesh& mesh) { return bake_vertex_normals(mesh); }

// ---- MikkTSpace on the low ------------------------------------------------------------------------------------
struct MikkData {
    const IndexedMesh* mesh;
    const std::vector<Vec3>* normals;
    std::vector<std::array<float, 4>>* tangents; // per corner: xyz, sign
};
MikkData& mikk(const SMikkTSpaceContext* c) { return *static_cast<MikkData*>(c->m_pUserData); }
int mikk_faces(const SMikkTSpaceContext* c) { return static_cast<int>(mikk(c).mesh->triangles.size()); }
int mikk_verts(const SMikkTSpaceContext*, const int) { return 3; }
void mikk_position(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const Vec3& p = mikk(c).mesh->positions[mikk(c).mesh->triangles[f][v]];
    out[0] = static_cast<float>(p.x), out[1] = static_cast<float>(p.y), out[2] = static_cast<float>(p.z);
}
void mikk_normal(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const Vec3& n = (*mikk(c).normals)[mikk(c).mesh->triangles[f][v]];
    out[0] = static_cast<float>(n.x), out[1] = static_cast<float>(n.y), out[2] = static_cast<float>(n.z);
}
void mikk_uv(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const Vec2& uv = (*mikk(c).mesh->corner_uv)[f][v];
    out[0] = static_cast<float>(uv.x), out[1] = static_cast<float>(uv.y);
}
void mikk_set(const SMikkTSpaceContext* c, const float t[], const float sign, const int f, const int v) {
    (*mikk(c).tangents)[static_cast<std::size_t>(f) * 3 + v] = {t[0], t[1], t[2], sign};
}

std::vector<std::array<float, 4>> mikk_tangents(const IndexedMesh& low, const std::vector<Vec3>& normals) {
    std::vector<std::array<float, 4>> tangents(low.triangles.size() * 3, {1.0f, 0.0f, 0.0f, 1.0f});
    MikkData data{&low, &normals, &tangents};
    SMikkTSpaceInterface iface{};
    iface.m_getNumFaces = mikk_faces;
    iface.m_getNumVerticesOfFace = mikk_verts;
    iface.m_getPosition = mikk_position;
    iface.m_getNormal = mikk_normal;
    iface.m_getTexCoord = mikk_uv;
    iface.m_setTSpaceBasic = mikk_set;
    SMikkTSpaceContext ctx{&iface, &data};
    if (!genTangSpaceDefault(&ctx)) throw std::runtime_error("MikkTSpace tangent generation failed");
    return tangents;
}

// ---- BVH over the high ---------------------------------------------------------------------------------------
struct Ray {
    Vec3 o, d;
    double tmax;
};
struct Hit {
    std::uint32_t tri{UINT32_MAX};
    double t{}, u{}, v{}; // barycentrics of corners 1 and 2
};

class Bvh {
public:
    explicit Bvh(const IndexedMesh& mesh) {
        const std::size_t n = mesh.triangles.size();
        v0_.resize(n), v1_.resize(n), v2_.resize(n), order_.resize(n);
        std::vector<Vec3> centroid(n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& t = mesh.triangles[i];
            v0_[i] = mesh.positions[t[0]];
            v1_[i] = mesh.positions[t[1]];
            v2_[i] = mesh.positions[t[2]];
            centroid[i] = (mesh.positions[t[0]] + mesh.positions[t[1]] + mesh.positions[t[2]]) * (1.0 / 3.0);
            order_[i] = static_cast<std::uint32_t>(i);
        }
        nodes_.reserve(2 * n);
        nodes_.resize(1);
        build(0, 0, static_cast<std::uint32_t>(n), centroid);
    }

    // Nearest hit with t in [0, tmax]; cull_back ignores triangles whose winding faces away from the ray.
    // skip excludes one triangle (the AO origin's own face). any returns on the first hit found.
    // Watertight ray/triangle test (Woop, Benthin and Wald 2013, JCGT 2(1)): the vertices are moved into a sheared
    // space where the ray runs along +z, and the three 2D edge functions are computed from the same operands for a
    // shared edge in either triangle, so a ray through a shared edge or vertex cannot pass between the two triangles
    // (edges inclusive). Moller-Trumbore, used before, leaked 740 of 20,652 rays aimed at the shared edges and
    // vertices of a bumpy grid (bake_tests test_bvh_matches_brute_force).
    bool trace(const Ray& ray, bool cull_back, std::uint32_t skip, bool any, Hit& hit) const {
        double best = ray.tmax;
        bool found = false;
        int kz = std::abs(ray.d.x) >= std::abs(ray.d.y) ? (std::abs(ray.d.x) >= std::abs(ray.d.z) ? 0 : 2)
                                                         : (std::abs(ray.d.y) >= std::abs(ray.d.z) ? 1 : 2);
        int kx = (kz + 1) % 3, ky = (kx + 1) % 3;
        if (axis(ray.d, kz) < 0.0) std::swap(kx, ky);  // keeps the winding: front faces always give det > 0
        const double dz = axis(ray.d, kz);
        if (dz == 0.0) return false;  // zero direction
        const double sx = axis(ray.d, kx) / dz, sy = axis(ray.d, ky) / dz, sz = 1.0 / dz;
        std::uint32_t stack[128];
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const Node& node = nodes_[stack[--top]];
            if (!box_hit(node, ray, best)) continue;
            if (node.count > 0) {
                for (std::uint32_t k = node.first; k < node.first + node.count; ++k) {
                    const std::uint32_t i = order_[k];
                    if (i == skip) continue;
                    const Vec3 a = v0_[i] - ray.o, b = v1_[i] - ray.o, c = v2_[i] - ray.o;
                    const double ax = axis(a, kx) - sx * axis(a, kz), ay = axis(a, ky) - sy * axis(a, kz);
                    const double bx = axis(b, kx) - sx * axis(b, kz), by = axis(b, ky) - sy * axis(b, kz);
                    const double cx = axis(c, kx) - sx * axis(c, kz), cy = axis(c, ky) - sy * axis(c, kz);
                    const double u = cx * by - cy * bx, v = ax * cy - ay * cx, w = bx * ay - by * ax;
                    if (cull_back ? (u < 0.0 || v < 0.0 || w < 0.0) : ((u < 0.0 || v < 0.0 || w < 0.0) && (u > 0.0 || v > 0.0 || w > 0.0)))
                        continue;
                    const double det = u + v + w;
                    if (det == 0.0 || (cull_back && !(det > 0.0))) continue;
                    const double tt = u * (sz * axis(a, kz)) + v * (sz * axis(b, kz)) + w * (sz * axis(c, kz));
                    const double t = tt / det;
                    if (!(t >= 0.0) || t > best) continue;
                    if (found && t == best && i > hit.tri) continue; // equal distance: lowest index wins
                    best = t;
                    hit = {i, t, v / det, w / det};  // weights of corners 1 and 2
                    found = true;
                    if (any) return true;
                }
            } else {
                if (top + 2 > 128) throw std::runtime_error("BVH traversal stack overflow");
                stack[top++] = node.first;
                stack[top++] = node.first + 1;
            }
        }
        return found;
    }

    Vec3 face_normal(std::uint32_t i) const { return normalized(cross(v1_[i] - v0_[i], v2_[i] - v0_[i])); }

private:
    struct Node {
        Vec3 lo, hi;
        std::uint32_t first{}; // leaf: first index in order_; interior: index of the left child (right = +1)
        std::uint32_t count{}; // > 0 for leaves
    };

    static bool box_hit(const Node& n, const Ray& r, double tmax) {
        double t0 = 0.0, t1 = tmax;
        for (int k = 0; k < 3; ++k) {
            const double o = axis(r.o, k), d = axis(r.d, k), lo = axis(n.lo, k), hi = axis(n.hi, k);
            if (d == 0.0) {
                if (o < lo || o > hi) return false;
                continue;
            }
            double a = (lo - o) / d, b = (hi - o) / d;
            if (a > b) std::swap(a, b);
            t0 = std::max(t0, a);
            t1 = std::min(t1, b);
            if (t0 > t1) return false;
        }
        return true;
    }

    // Fills node `index` for order_[begin, end); interior nodes keep their two children in adjacent slots.
    void build(std::uint32_t index, std::uint32_t begin, std::uint32_t end, const std::vector<Vec3>& centroid) {
        Vec3 lo{std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), std::numeric_limits<double>::max()};
        Vec3 hi{-lo.x, -lo.y, -lo.z}, clo = lo, chi = hi;
        for (std::uint32_t k = begin; k < end; ++k) {
            const std::uint32_t i = order_[k];
            for (const Vec3& p : {v0_[i], v1_[i], v2_[i]}) {
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            const Vec3& c = centroid[i];
            clo = {std::min(clo.x, c.x), std::min(clo.y, c.y), std::min(clo.z, c.z)};
            chi = {std::max(chi.x, c.x), std::max(chi.y, c.y), std::max(chi.z, c.z)};
        }
        nodes_[index].lo = lo, nodes_[index].hi = hi;
        const Vec3 extent = chi - clo;
        const int split = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
        if (end - begin <= kLeafSize || axis(extent, split) <= 0.0) {
            nodes_[index].first = begin, nodes_[index].count = end - begin;
            return;
        }
        // Median split on the longest centroid axis; ties broken by triangle index, so the tree is deterministic.
        const std::uint32_t mid = begin + (end - begin) / 2;
        std::nth_element(order_.begin() + begin, order_.begin() + mid, order_.begin() + end, [&](std::uint32_t a, std::uint32_t b) {
            const double ca = axis(centroid[a], split), cb = axis(centroid[b], split);
            return ca < cb || (ca == cb && a < b);
        });
        const auto left = static_cast<std::uint32_t>(nodes_.size());
        nodes_.resize(nodes_.size() + 2);
        nodes_[index].first = left, nodes_[index].count = 0;
        build(left, begin, mid, centroid);
        build(left + 1, mid, end, centroid);
    }

    static constexpr std::uint32_t kLeafSize = 4;
    std::vector<Vec3> v0_, v1_, v2_;
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
};

// ---- Sampling ------------------------------------------------------------------------------------------------
std::uint64_t splitmix(std::uint64_t& s) {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
double uniform(std::uint64_t& s) { return static_cast<double>(splitmix(s) >> 11) * (1.0 / 9007199254740992.0); }

// Orthonormal basis around a unit normal (Duff et al. 2017).
void basis(Vec3 n, Vec3& b1, Vec3& b2) {
    const double sign = std::copysign(1.0, n.z);
    const double a = -1.0 / (sign + n.z);
    const double b = n.x * n.y * a;
    b1 = {1.0 + sign * n.x * n.x * a, sign * b, -sign * n.x};
    b2 = {b, sign + n.y * n.y * a, -n.y};
}

std::uint16_t quantize(double v) { return static_cast<std::uint16_t>(std::lround(std::clamp(v, 0.0, 1.0) * 65535.0)); }
double dequantize(std::uint16_t v) { return v / 65535.0; }

void parallel_rows(std::uint32_t rows, std::uint32_t threads, const std::function<void(std::uint32_t)>& fn) {
    std::atomic<std::uint32_t> next{0};
    auto worker = [&] {
        for (std::uint32_t r = next++; r < rows; r = next++) fn(r);
    };
    const std::uint32_t count = std::max(1u, std::min(threads, rows));
    std::vector<std::thread> pool;
    std::exception_ptr error;
    std::atomic<bool> failed{false};
    auto guarded = [&] {
        try {
            worker();
        } catch (...) {
            if (!failed.exchange(true)) error = std::current_exception();
            next = rows;
        }
    };
    for (std::uint32_t i = 1; i < count; ++i) pool.emplace_back(guarded);
    guarded();
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

struct TileKey {
    int tu, tv;
};

// Writes a vector encoded as v * 0.5 + 0.5 into three 16-bit channels.
void put_signed3(std::vector<std::uint16_t>& map, std::size_t i, Vec3 v) {
    map[i * 3] = quantize(v.x * 0.5 + 0.5);
    map[i * 3 + 1] = quantize(v.y * 0.5 + 0.5);
    map[i * 3 + 2] = quantize(v.z * 0.5 + 0.5);
}

// Position normalised per axis to the low's box; an axis of zero extent reads 0.5.
Vec3 box_normalized(Vec3 p, Vec3 lo, Vec3 hi) {
    auto f = [](double v, double a, double b) { return b > a ? std::clamp((v - a) / (b - a), 0.0, 1.0) : 0.5; };
    return {f(p.x, lo.x, hi.x), f(p.y, lo.y, hi.y), f(p.z, lo.z, hi.z)};
}

// Signed mean curvature estimate around the hit point h (see bake.hpp), encoded 0.5 + 0.5 * clamp(k r, -1, 1).
double curvature_at(const Bvh& bvh, Vec3 h, Vec3 ns, double r) {
    Vec3 t1, t2;
    basis(ns, t1, t2);
    double sum = 0.0;
    int count = 0;
    for (int k = 0; k < 8; ++k) {
        const double phi = k * (std::numbers::pi / 4.0);
        const Vec3 d = t1 * std::cos(phi) + t2 * std::sin(phi);
        Hit probe;
        if (!bvh.trace({h + ns * (2.0 * r) + d * r, ns * -1.0, 4.0 * r}, true, UINT32_MAX, false, probe)) continue;
        const Vec3 q = h + ns * (2.0 * r - probe.t) + d * r;
        sum += dot(q - h, ns);
        ++count;
    }
    if (!count) return 0.5;
    const double k = -2.0 * (sum / count) / (r * r);
    return 0.5 + 0.5 * std::clamp(k * r, -1.0, 1.0);
}

// Seeded 3D value-noise octaves at a physical scale (bake.hpp, Noise), in 0..1.
double lattice_value(std::int64_t x, std::int64_t y, std::int64_t z, std::uint64_t seed, std::uint32_t octave) {
    std::uint64_t h = seed * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(x) * 0xC2B2AE3D27D4EB4Full ^
                      static_cast<std::uint64_t>(y) * 0x165667B19E3779F9ull ^ static_cast<std::uint64_t>(z) * 0xD6E8FEB86659FD93ull ^
                      static_cast<std::uint64_t>(octave) * 0xFF51AFD7ED558CCDull ^ 0x6E6F697365ull;  // "noise"
    return uniform(h);
}

double noise_at(Vec3 p, double scale, std::uint32_t octaves, std::uint64_t seed) {
    auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
    double freq = 1.0 / scale, amp = 1.0, sum = 0.0, norm = 0.0;
    for (std::uint32_t o = 0; o < octaves; ++o, freq *= 2.0, amp *= 0.5) {
        const double qx = p.x * freq, qy = p.y * freq, qz = p.z * freq;
        const double fx = std::floor(qx), fy = std::floor(qy), fz = std::floor(qz);
        const auto ix = static_cast<std::int64_t>(fx), iy = static_cast<std::int64_t>(fy), iz = static_cast<std::int64_t>(fz);
        const double wx = fade(qx - fx), wy = fade(qy - fy), wz = fade(qz - fz);
        double v = 0.0;
        for (int c = 0; c < 8; ++c) {
            const int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
            v += (dx ? wx : 1.0 - wx) * (dy ? wy : 1.0 - wy) * (dz ? wz : 1.0 - wz) * lattice_value(ix + dx, iy + dy, iz + dz, seed, o);
        }
        sum += amp * v;
        norm += amp;
    }
    return sum / norm;
}

TileBake bake_tile(int udim, TileKey key, const std::vector<std::uint32_t>& tris, const IndexedMesh& low,
                   const std::vector<Vec3>& low_normals, const std::vector<std::array<float, 4>>& tangents,
                   const IndexedMesh& high, const std::vector<Vec3>& high_normals, const Bvh& bvh,
                   const BakeSettings& s, std::uint32_t threads, Vec3 box_lo, Vec3 box_hi, const IndexedMesh* cage_mesh) {
    const std::uint32_t res = s.resolution;
    const std::size_t texels = static_cast<std::size_t>(res) * res;
    auto want = [&](std::uint32_t bit) { return (s.maps & bit) != 0; };
    const bool want_normal = want(kBakeMapNormal), want_ao = want(kBakeMapAO);
    const bool want_world = want(kBakeMapWorldNormal), want_position = want(kBakeMapPosition);
    const bool want_curvature = want(kBakeMapCurvature), want_thickness = want(kBakeMapThickness);
    const bool want_id = want(kBakeMapId), want_noise = want(kBakeMapNoise);
    TileBake tile;
    tile.udim = udim;
    tile.resolution = res;
    if (want_normal) tile.normal.assign(texels * 3, 0);
    if (want_ao) tile.ao.assign(texels, 0);
    if (want_world) tile.world_normal.assign(texels * 3, 0);
    if (want_position) tile.position.assign(texels * 3, 0);
    if (want_curvature) tile.curvature.assign(texels, 0);
    if (want_thickness) tile.thickness.assign(texels, 0);
    if (want_id) tile.id.assign(texels * 3, 0);
    if (want_noise) tile.noise.assign(texels, 0);
    tile.state.assign(texels, kTexelOutside);
    // Thickness cone: cos of the half-angle (1 exactly for 0 degrees, so every ray is exactly -ns).
    const double cone_cos = s.thickness_cone_deg == 0.0 ? 1.0 : std::cos(s.thickness_cone_deg * std::numbers::pi / 180.0);
    std::vector<std::uint32_t> owner(texels, UINT32_MAX);
    const auto& uvs = *low.corner_uv;

    // Rasterise texel centres; the lowest triangle index keeps a texel claimed by two triangles (shared edges).
    for (std::uint32_t t : tris) {
        const auto& uv = uvs[t];
        double a[3][2];
        for (int k = 0; k < 3; ++k) a[k][0] = (uv[k].x - key.tu) * res, a[k][1] = (key.tv + 1 - uv[k].y) * res; // pixel space, y down
        const double area = (a[1][0] - a[0][0]) * (a[2][1] - a[0][1]) - (a[1][1] - a[0][1]) * (a[2][0] - a[0][0]);
        if (!(std::abs(area) > 1e-12)) continue;
        const double minx = std::min({a[0][0], a[1][0], a[2][0]}), maxx = std::max({a[0][0], a[1][0], a[2][0]});
        const double miny = std::min({a[0][1], a[1][1], a[2][1]}), maxy = std::max({a[0][1], a[1][1], a[2][1]});
        const auto x0 = static_cast<long long>(std::max(0.0, std::ceil(minx - 0.5)));
        const auto x1 = static_cast<long long>(std::min(static_cast<double>(res) - 1.0, std::floor(maxx - 0.5)));
        const auto y0 = static_cast<long long>(std::max(0.0, std::ceil(miny - 0.5)));
        const auto y1 = static_cast<long long>(std::min(static_cast<double>(res) - 1.0, std::floor(maxy - 0.5)));
        const double tol = -1e-9 * std::abs(area);
        for (long long y = y0; y <= y1; ++y)
            for (long long x = x0; x <= x1; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                const double w0 = (a[1][0] - px) * (a[2][1] - py) - (a[1][1] - py) * (a[2][0] - px);
                const double w1 = (a[2][0] - px) * (a[0][1] - py) - (a[2][1] - py) * (a[0][0] - px);
                const double w2 = (a[0][0] - px) * (a[1][1] - py) - (a[0][1] - py) * (a[1][0] - px);
                const bool inside = area > 0 ? (w0 >= tol && w1 >= tol && w2 >= tol) : (w0 <= -tol && w1 <= -tol && w2 <= -tol);
                const std::size_t i = static_cast<std::size_t>(y) * res + static_cast<std::size_t>(x);
                if (inside && owner[i] == UINT32_MAX) owner[i] = t;
            }
    }

    struct RowStats {
        std::uint64_t inside{}, hits{}, misses{}, reversed{};
        double dev_sum{}, dev_max{}, ao_sum{};
    };
    std::vector<RowStats> rows(res);
    const double cage = s.cage_extrusion_m, tmax = s.cage_extrusion_m + s.ray_distance_m;
    const std::uint16_t flat_xy = quantize(0.5), one = quantize(1.0);

    parallel_rows(res, threads, [&](std::uint32_t y) {
        RowStats& st = rows[y];
        for (std::uint32_t x = 0; x < res; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * res + x;
            const std::uint32_t t = owner[i];
            if (t == UINT32_MAX) continue;
            ++st.inside;
            const auto& uv = uvs[t];
            const double pu = key.tu + (x + 0.5) / res, pv = key.tv + 1.0 - (y + 0.5) / res;
            const double area = (uv[1].x - uv[0].x) * (uv[2].y - uv[0].y) - (uv[1].y - uv[0].y) * (uv[2].x - uv[0].x);
            const double b1 = ((pu - uv[0].x) * (uv[2].y - uv[0].y) - (pv - uv[0].y) * (uv[2].x - uv[0].x)) / area;
            const double b2 = ((uv[1].x - uv[0].x) * (pv - uv[0].y) - (uv[1].y - uv[0].y) * (pu - uv[0].x)) / area;
            const double b[3] = {1.0 - b1 - b2, b1, b2};
            const auto& tri = low.triangles[t];
            Vec3 p{}, vn{}, vt{};
            double sign = 0.0;
            for (int k = 0; k < 3; ++k) {
                p = p + low.positions[tri[k]] * b[k];
                vn = vn + low_normals[tri[k]] * b[k];
                const auto& tg = tangents[static_cast<std::size_t>(t) * 3 + k];
                vt = vt + Vec3{tg[0], tg[1], tg[2]} * b[k];
                sign += tg[3] * b[k];
            }
            const Vec3 n = normalized(vn);
            Hit hit;
            bool found = false;
            Vec3 ray_origin{}, ray_dir{};
            if (cage_mesh) {
                // Explicit cage: from the interpolated cage point toward the low surface point and beyond.
                const auto& ct = cage_mesh->triangles[t];
                Vec3 c{};
                for (int k = 0; k < 3; ++k) c = c + cage_mesh->positions[ct[k]] * b[k];
                const Vec3 to_low = p - c;
                const double gap = length(to_low);
                if (!(length(n) > 0.0) || !(gap > 0.0) || !(dot(c - p, n) > 0.0)) {
                    ++st.reversed;  // cage inside or on the low: a reversed ray, reported as a miss
                } else {
                    ray_origin = c, ray_dir = to_low * (1.0 / gap);
                    found = bvh.trace({ray_origin, ray_dir, gap + s.ray_distance_m}, true, UINT32_MAX, false, hit);
                }
            } else {
                found = length(n) > 0.0 && bvh.trace({p + n * cage, n * -1.0, tmax}, true, UINT32_MAX, false, hit);
            }
            if (!found) {
                ++st.misses;
                tile.state[i] = kTexelMiss;
                if (want_normal) tile.normal[i * 3] = flat_xy, tile.normal[i * 3 + 1] = flat_xy, tile.normal[i * 3 + 2] = one;
                if (want_ao) tile.ao[i] = one;
                if (want_world) put_signed3(tile.world_normal, i, n);
                if (want_position) {
                    const Vec3 q = box_normalized(p, box_lo, box_hi);
                    tile.position[i * 3] = quantize(q.x), tile.position[i * 3 + 1] = quantize(q.y), tile.position[i * 3 + 2] = quantize(q.z);
                }
                if (want_curvature) tile.curvature[i] = flat_xy;
                if (want_noise) tile.noise[i] = quantize(noise_at(p, s.noise_scale_m, s.noise_octaves, s.seed));
                // Thickness 0 and ID black are the zero fill.
                continue;
            }
            ++st.hits;
            tile.state[i] = kTexelHit;
            const Vec3 ng = bvh.face_normal(hit.tri);
            Vec3 ns = ng;
            if (s.high_normals == HighNormalSource::averaged) {
                const auto& ht = high.triangles[hit.tri];
                const double w0 = 1.0 - hit.u - hit.v;
                ns = normalized(high_normals[ht[0]] * w0 + high_normals[ht[1]] * hit.u + high_normals[ht[2]] * hit.v);
                if (length(ns) == 0.0) ns = ng;
            }
            // Exact inverse of the MikkTSpace pixel transform with unnormalised interpolated vectors (mikktspace.h).
            const Vec3 vb = cross(vn, vt) * (sign < 0.0 ? -1.0 : 1.0);
            const Vec3 row0 = cross(vb, vn), row1 = cross(vn, vt), row2 = cross(vt, vb);
            const double fsign = dot(vt, row0) < 0.0 ? -1.0 : 1.0;
            const Vec3 tn = normalized(Vec3{dot(ns, row0), dot(ns, row1), dot(ns, row2)} * fsign);
            if (want_normal) put_signed3(tile.normal, i, tn);
            const double dev = std::acos(std::clamp(tn.z, -1.0, 1.0)) * 180.0 / std::numbers::pi;
            st.dev_sum += dev;
            st.dev_max = std::max(st.dev_max, dev);

            const Vec3 h = cage_mesh ? ray_origin + ray_dir * hit.t : p + n * (cage - hit.t);
            Vec3 t1, t2;
            basis(ns, t1, t2);
            const std::uint64_t texel_seed = s.seed ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(udim)) << 48) ^
                                             (static_cast<std::uint64_t>(y) << 24) ^ x;
            if (want_ao) {
                const Vec3 origin = h + ng * 1e-6;
                std::uint64_t rng = texel_seed;
                splitmix(rng);
                std::uint32_t open = 0;
                for (std::uint32_t k = 0; k < s.ao_samples; ++k) {
                    const double u1 = uniform(rng), u2 = uniform(rng);
                    const double r = std::sqrt(u1), phi = 2.0 * std::numbers::pi * u2;
                    const Vec3 d = t1 * (r * std::cos(phi)) + t2 * (r * std::sin(phi)) + ns * std::sqrt(std::max(0.0, 1.0 - u1));
                    Hit occ;
                    if (!bvh.trace({origin, d, s.ao_distance_m}, false, hit.tri, true, occ)) ++open;
                }
                const double ao = static_cast<double>(open) / s.ao_samples;
                tile.ao[i] = quantize(ao);
                st.ao_sum += ao;
            }
            if (want_world) put_signed3(tile.world_normal, i, ns);
            if (want_position) {
                const Vec3 q = box_normalized(h, box_lo, box_hi);
                tile.position[i * 3] = quantize(q.x), tile.position[i * 3 + 1] = quantize(q.y), tile.position[i * 3 + 2] = quantize(q.z);
            }
            if (want_curvature) tile.curvature[i] = quantize(curvature_at(bvh, h, ns, s.curvature_radius_m));
            if (want_thickness) {
                // Independent stream: the AO sequence stays the same whether or not thickness is baked.
                std::uint64_t rng = texel_seed ^ 0x7468696B6E657373ull;  // "thikness"
                splitmix(rng);
                const Vec3 origin = h - ng * 1e-6;
                double sum = 0.0;
                for (std::uint32_t k = 0; k < s.thickness_samples; ++k) {
                    const double u1 = uniform(rng), u2 = uniform(rng);
                    const double mu = 1.0 - u1 * (1.0 - cone_cos), sin_t = std::sqrt(std::max(0.0, 1.0 - mu * mu));
                    const double phi = 2.0 * std::numbers::pi * u2;
                    const Vec3 d = t1 * (sin_t * std::cos(phi)) + t2 * (sin_t * std::sin(phi)) - ns * mu;
                    Hit wall;
                    sum += bvh.trace({origin, d, s.thickness_max_m}, false, hit.tri, false, wall) ? wall.t : s.thickness_max_m;
                }
                tile.thickness[i] = quantize(sum / s.thickness_samples / s.thickness_max_m);
            }
            if (want_id) {
                const auto c = material_id_color(high.material_domain[hit.tri]);
                for (int k = 0; k < 3; ++k) tile.id[i * 3 + k] = static_cast<std::uint16_t>(c[k] * 257u);
            }
            if (want_noise) tile.noise[i] = quantize(noise_at(h, s.noise_scale_m, s.noise_octaves, s.seed));
        }
    });

    double dev_sum = 0.0, ao_sum = 0.0;
    for (const RowStats& r : rows) {
        tile.inside += r.inside, tile.hits += r.hits, tile.misses += r.misses, tile.cage_reversed += r.reversed;
        dev_sum += r.dev_sum, ao_sum += r.ao_sum;
        tile.normal_deviation_max_deg = std::max(tile.normal_deviation_max_deg, r.dev_max);
    }
    tile.coverage = tile.inside ? static_cast<double>(tile.hits) / tile.inside : 0.0;
    if (tile.hits) tile.normal_deviation_mean_deg = dev_sum / tile.hits, tile.ao_mean = ao_sum / tile.hits;
    tile.passed = tile.inside > 0 && tile.coverage >= s.min_coverage;

    // Padding: N passes of 8-neighbour dilation from the previous pass (normals averaged as unit vectors).
    for (std::uint32_t pass = 0; pass < s.padding_px; ++pass) {
        const std::vector<std::uint8_t> prev = tile.state;
        std::vector<std::uint64_t> added(res, 0);
        parallel_rows(res, threads, [&](std::uint32_t y) {
            for (std::uint32_t x = 0; x < res; ++x) {
                const std::size_t i = static_cast<std::size_t>(y) * res + x;
                if (prev[i] != kTexelOutside) continue;
                std::size_t near[8];
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const long long nx = static_cast<long long>(x) + dx, ny = static_cast<long long>(y) + dy;
                        if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= res || ny >= res) continue;
                        const std::size_t j = static_cast<std::size_t>(ny) * res + static_cast<std::size_t>(nx);
                        if (prev[j] == kTexelOutside) continue;
                        near[count++] = j;
                    }
                if (!count) continue;
                // Reads touch only texels set before this pass and writes only texels outside before it: no race.
                auto unit_mean = [&](std::vector<std::uint16_t>& map) {
                    Vec3 sum{};
                    for (int k = 0; k < count; ++k) {
                        const std::size_t j = near[k];
                        sum = sum + Vec3{dequantize(map[j * 3]) * 2 - 1, dequantize(map[j * 3 + 1]) * 2 - 1, dequantize(map[j * 3 + 2]) * 2 - 1};
                    }
                    Vec3 n = normalized(sum);
                    if (length(n) == 0.0) n = {0, 0, 1};
                    put_signed3(map, i, n);
                };
                auto mean = [&](std::vector<std::uint16_t>& map, int channels) {
                    for (int c = 0; c < channels; ++c) {
                        double v = 0.0;
                        for (int k = 0; k < count; ++k) v += dequantize(map[near[k] * channels + c]);
                        map[i * channels + c] = quantize(v / count);
                    }
                };
                if (want_normal) unit_mean(tile.normal);
                if (want_ao) mean(tile.ao, 1);
                if (want_world) unit_mean(tile.world_normal);
                if (want_position) mean(tile.position, 3);
                if (want_curvature) mean(tile.curvature, 1);
                if (want_thickness) mean(tile.thickness, 1);
                if (want_noise) mean(tile.noise, 1);
                if (want_id) {
                    // Most frequent neighbour colour, ties to the lowest packed colour: padding never invents an ID.
                    std::uint64_t packed[8];
                    for (int k = 0; k < count; ++k)
                        packed[k] = (static_cast<std::uint64_t>(tile.id[near[k] * 3]) << 32) |
                                    (static_cast<std::uint64_t>(tile.id[near[k] * 3 + 1]) << 16) | tile.id[near[k] * 3 + 2];
                    std::sort(packed, packed + count);
                    std::uint64_t best = packed[0];
                    int best_run = 0;
                    for (int k = 0; k < count;) {
                        int e = k;
                        while (e < count && packed[e] == packed[k]) ++e;
                        if (e - k > best_run) best_run = e - k, best = packed[k];
                        k = e;
                    }
                    tile.id[i * 3] = static_cast<std::uint16_t>(best >> 32);
                    tile.id[i * 3 + 1] = static_cast<std::uint16_t>((best >> 16) & 0xFFFF);
                    tile.id[i * 3 + 2] = static_cast<std::uint16_t>(best & 0xFFFF);
                }
                tile.state[i] = kTexelPadding;
                ++added[y];
            }
        });
        std::uint64_t total = 0;
        for (std::uint64_t a : added) total += a;
        tile.padded += total;
        if (!total) break;
    }
    if (s.maps & kBakeMapMiss) {
        tile.miss.assign(texels, 0);
        for (std::size_t i = 0; i < texels; ++i)
            if (tile.state[i] == kTexelMiss) tile.miss[i] = 255;
    }
    return tile;
}

} // namespace

std::vector<Vec3> bake_vertex_normals(const IndexedMesh& mesh) {
    std::vector<Vec3> n(mesh.positions.size());
    for (const auto& t : mesh.triangles) {
        const Vec3 f = normalized(cross(mesh.positions[t[1]] - mesh.positions[t[0]], mesh.positions[t[2]] - mesh.positions[t[0]]));
        for (int k = 0; k < 3; ++k) {
            const Vec3 e1 = normalized(mesh.positions[t[(k + 1) % 3]] - mesh.positions[t[k]]);
            const Vec3 e2 = normalized(mesh.positions[t[(k + 2) % 3]] - mesh.positions[t[k]]);
            const double angle = std::acos(std::clamp(dot(e1, e2), -1.0, 1.0));  // 0 on a degenerate corner
            n[t[k]] = n[t[k]] + f * angle;
        }
    }
    for (Vec3& v : n) v = normalized(v);
    return n;
}

std::array<std::uint8_t, 3> material_id_color(std::uint32_t domain) {
    const auto h = static_cast<std::uint32_t>((static_cast<std::uint64_t>(domain) * 947u) % 1530u);
    const auto f = static_cast<std::uint8_t>(h % 255u), g = static_cast<std::uint8_t>(255u - f);
    switch (h / 255u) {
    case 0: return {255, f, 0};
    case 1: return {g, 255, 0};
    case 2: return {0, 255, f};
    case 3: return {0, g, 255};
    case 4: return {f, 0, 255};
    default: return {255, 0, g};
    }
}

BakeReport bake_normal_ao(const IndexedMesh& low, const IndexedMesh& high, const BakeSettings& s, const IndexedMesh* cage) {
    const auto start = std::chrono::steady_clock::now();
    auto positive = [](double v) { return std::isfinite(v) && v > 0.0; };
    if (s.resolution == 0 || s.resolution > 16384) throw std::invalid_argument("bake resolution must be 1..16384");
    if (!std::isfinite(s.cage_extrusion_m) || s.cage_extrusion_m < 0.0) throw std::invalid_argument("cage extrusion must be finite and >= 0 m");
    if (!positive(s.ray_distance_m)) throw std::invalid_argument("ray distance must be finite and > 0 m");
    if (s.ao_samples == 0) throw std::invalid_argument("AO samples must be >= 1");
    if (!positive(s.ao_distance_m)) throw std::invalid_argument("AO distance must be finite and > 0 m");
    if (!std::isfinite(s.min_coverage) || s.min_coverage < 0.0 || s.min_coverage > 1.0) throw std::invalid_argument("min coverage must be 0..1");
    if (!positive(s.min_scale_ratio) || !positive(s.max_scale_ratio) || s.min_scale_ratio > s.max_scale_ratio)
        throw std::invalid_argument("scale ratio bounds must be finite, > 0 and ordered");
    if (s.maps == 0 || (s.maps & ~kBakeMapAll)) throw std::invalid_argument("bake maps must be a nonzero set of kBakeMap* bits");
    if (!positive(s.curvature_radius_m)) throw std::invalid_argument("curvature radius must be finite and > 0 m");
    if (s.thickness_samples == 0) throw std::invalid_argument("thickness samples must be >= 1");
    if (!positive(s.thickness_max_m)) throw std::invalid_argument("thickness max distance must be finite and > 0 m");
    if (!std::isfinite(s.thickness_cone_deg) || s.thickness_cone_deg < 0.0 || s.thickness_cone_deg >= 90.0)
        throw std::invalid_argument("thickness cone half-angle must be 0..90 degrees (exclusive)");
    if (!positive(s.noise_scale_m)) throw std::invalid_argument("noise scale must be finite and > 0 m");
    if (s.noise_octaves == 0 || s.noise_octaves > 16) throw std::invalid_argument("noise octaves must be 1..16");
    validate_mesh(low, "low");
    validate_mesh(high, "high");
    if (!low.corner_uv || low.corner_uv->size() != low.triangles.size()) throw std::invalid_argument("low mesh has no UVs");
    if ((s.maps & kBakeMapId) && high.material_domain.size() != high.triangles.size())
        throw std::invalid_argument("ID map needs one high material_domain per triangle");
    if (cage) {
        validate_mesh(*cage, "cage");
        if (cage->triangles.size() != low.triangles.size())
            throw std::invalid_argument("cage topology mismatch: cage has " + std::to_string(cage->triangles.size()) +
                                        " triangles, low has " + std::to_string(low.triangles.size()));
        // Every cage position index must stand for one low position index over all corners (merges and corner
        // rotations refused), and every low position index for one cage position: duplicated cage vertices of one low
        // vertex are allowed only at exactly the same coordinates (a split-and-displaced cage would cast
        // discontinuous rays across the shared edge).
        std::vector<std::uint32_t> low_of(cage->positions.size(), UINT32_MAX);
        std::vector<std::uint32_t> cage_of(low.positions.size(), UINT32_MAX);
        for (std::size_t t = 0; t < low.triangles.size(); ++t)
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t li = low.triangles[t][k], ci = cage->triangles[t][k];
                std::uint32_t& mapped = low_of[ci];
                if (mapped == UINT32_MAX) mapped = li;
                else if (mapped != li)
                    throw std::invalid_argument("cage topology mismatch: triangle " + std::to_string(t) + " corner " +
                                                std::to_string(k) + " does not follow the low's corner order");
                std::uint32_t& first = cage_of[li];
                if (first == UINT32_MAX) first = ci;
                else if (first != ci) {
                    const Vec3 a = cage->positions[first], b = cage->positions[ci];
                    if (a.x != b.x || a.y != b.y || a.z != b.z)
                        throw std::invalid_argument("cage topology mismatch: triangle " + std::to_string(t) + " corner " +
                                                    std::to_string(k) + " splits low vertex " + std::to_string(li) +
                                                    " into cage vertices at different positions");
                }
            }
    }

    BakeReport report;
    report.settings = s;
    report.explicit_cage = cage != nullptr;
    bounds(low, report.low_min, report.low_max);
    report.low_diagonal_m = diagonal(low);
    report.high_diagonal_m = diagonal(high);
    if (!(report.low_diagonal_m > 0.0) || !(report.high_diagonal_m > 0.0)) throw std::invalid_argument("degenerate mesh bounds");
    report.scale_ratio = report.high_diagonal_m / report.low_diagonal_m;
    if (report.scale_ratio < s.min_scale_ratio || report.scale_ratio > s.max_scale_ratio)
        throw std::invalid_argument("unit mismatch: high/low bounding-box diagonal ratio " + std::to_string(report.scale_ratio) +
                                    " (high " + std::to_string(report.high_diagonal_m) + " m, low " +
                                    std::to_string(report.low_diagonal_m) + " m) is outside [" + std::to_string(s.min_scale_ratio) +
                                    ", " + std::to_string(s.max_scale_ratio) + "]");

    // Tiles each low triangle's UV bounds overlap; UVs must stay inside the UDIM range (u 0..10, v >= 0).
    std::map<int, std::pair<TileKey, std::vector<std::uint32_t>>> tiles;
    for (std::uint32_t t = 0; t < low.triangles.size(); ++t) {
        const auto& uv = (*low.corner_uv)[t];
        double umin = uv[0].x, umax = uv[0].x, vmin = uv[0].y, vmax = uv[0].y;
        for (const Vec2& c : uv) {
            if (!std::isfinite(c.x) || !std::isfinite(c.y)) throw std::invalid_argument("low mesh has a nonfinite UV");
            umin = std::min(umin, c.x), umax = std::max(umax, c.x), vmin = std::min(vmin, c.y), vmax = std::max(vmax, c.y);
        }
        if (umin < 0.0 || umax > 10.0 || vmin < 0.0 || vmax > 1e6)
            throw std::invalid_argument("low triangle " + std::to_string(t) + " has UVs outside the UDIM range");
        const int tu0 = static_cast<int>(std::floor(umin)), tv0 = static_cast<int>(std::floor(vmin));
        // A corner exactly on the upper tile border belongs to the lower tile.
        const int tu1 = std::max(tu0, static_cast<int>(std::ceil(umax)) - 1), tv1 = std::max(tv0, static_cast<int>(std::ceil(vmax)) - 1);
        for (int tv = tv0; tv <= tv1; ++tv)
            for (int tu = std::min(tu0, 9); tu <= std::min(tu1, 9); ++tu) {
                auto& entry = tiles[1001 + tu + 10 * tv];
                entry.first = {tu, tv};
                entry.second.push_back(t);
            }
    }

    const std::vector<Vec3> low_normals = averaged_normals(low);
    const std::vector<Vec3> high_normals = s.high_normals == HighNormalSource::averaged ? averaged_normals(high) : std::vector<Vec3>{};
    const auto tangents = mikk_tangents(low, low_normals);
    const Bvh bvh(high);
    const std::uint32_t threads = s.threads ? s.threads : std::max(1u, std::thread::hardware_concurrency());

    report.passed = true;
    for (const auto& [udim, entry] : tiles) {
        report.tiles.push_back(bake_tile(udim, entry.first, entry.second, low, low_normals, tangents, high, high_normals, bvh, s, threads,
                                       report.low_min, report.low_max, cage));
        const TileBake& tb = report.tiles.back();
        report.inside += tb.inside, report.hits += tb.hits, report.misses += tb.misses, report.cage_reversed += tb.cage_reversed;
        report.passed = report.passed && tb.passed;
    }
    report.coverage = report.inside ? static_cast<double>(report.hits) / report.inside : 0.0;
    report.passed = report.passed && !report.tiles.empty();
    report.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return report;
}

std::vector<BakeRayHit> bake_trace(const IndexedMesh& high, const std::vector<BakeRay>& rays, bool cull_back) {
    validate_mesh(high, "high");
    const Bvh bvh(high);
    std::vector<BakeRayHit> out(rays.size());
    for (std::size_t i = 0; i < rays.size(); ++i) {
        Hit hit;
        if (bvh.trace({rays[i].origin, rays[i].direction, rays[i].tmax}, cull_back, UINT32_MAX, false, hit))
            out[i] = {hit.tri, hit.t};
    }
    return out;
}

namespace {

template <class Sample>
void write_png(const std::filesystem::path& path, const std::vector<Sample>& samples, std::uint32_t res, int channels) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = res;
    ihdr.height = res;
    ihdr.bit_depth = static_cast<std::uint8_t>(sizeof(Sample) * 8);
    ihdr.color_type = static_cast<std::uint8_t>(channels == 3 ? SPNG_COLOR_TYPE_TRUECOLOR : SPNG_COLOR_TYPE_GRAYSCALE);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    // SPNG_FMT_PNG takes 16-bit samples in host byte order and stores them big-endian, as PNG requires.
    if (!err) err = spng_encode_image(ctx.get(), samples.data(), samples.size() * sizeof(Sample), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing " + path.string());
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing " + path.string());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(buffer.get()), static_cast<std::streamsize>(size));
    out.close();
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

} // namespace

std::vector<std::filesystem::path> write_bake_png16(const BakeReport& report, const std::filesystem::path& prefix, bool allow_failed) {
    if (!report.passed && !allow_failed)
        throw std::runtime_error("bake failed its coverage floor (coverage " + std::to_string(report.coverage) + ", " +
                                 std::to_string(report.misses) + " missed texels); maps not written");
    std::vector<std::filesystem::path> written;
    for (const TileBake& tile : report.tiles) {
        const std::string base = prefix.filename().string() + "_" + std::to_string(tile.udim);
        auto put = [&](const auto& samples, int channels, const char* name) {
            if (samples.empty()) return;
            const auto path = prefix.parent_path() / (base + "_" + name + ".png");
            write_png(path, samples, tile.resolution, channels);
            written.push_back(path);
        };
        put(tile.normal, 3, "Normal");
        put(tile.ao, 1, "AO");
        put(tile.world_normal, 3, "WorldNormal");
        put(tile.position, 3, "Position");
        put(tile.curvature, 1, "Curvature");
        put(tile.thickness, 1, "Thickness");
        put(tile.id, 3, "ID");
        put(tile.miss, 1, "Miss");
        put(tile.noise, 1, "Noise");
    }
    return written;
}

} // namespace uzasset
