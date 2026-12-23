#include "uzasset/uv_islands.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace uzasset {
namespace {

constexpr double kMaxTileV = static_cast<double>((INT_MAX - 1010) / 10);
constexpr std::int64_t kMaxTilesPerTriangle = 100;

bool finite(double v) { return std::isfinite(v); }

double checked(double value, const char* quantity) {
    if (!finite(value)) throw std::invalid_argument(std::string("non-finite derived ") + quantity);
    return value;
}

void require_positive(double v, const char* name) {
    if (!finite(v) || !(v > 0.0)) throw std::invalid_argument(std::string("option must be positive and finite: ") + name);
}

void validate(const IndexedMesh& mesh, const UvIslandOptions& o) {
    if (o.texture_width == 0) throw std::invalid_argument("option must be positive: texture_width");
    if (o.texture_height == 0) throw std::invalid_argument("option must be positive: texture_height");
    if (!finite(o.uv_match_epsilon) || o.uv_match_epsilon < 0.0) {
        throw std::invalid_argument("option must be finite and non-negative: uv_match_epsilon");
    }
    require_positive(o.uv_area_epsilon, "uv_area_epsilon");
    require_positive(o.geometry_area_epsilon_m2, "geometry_area_epsilon_m2");
    require_positive(o.tile_epsilon, "tile_epsilon");
    if (o.tile_epsilon >= 0.5) throw std::invalid_argument("option must be below 0.5: tile_epsilon");
    require_positive(o.density_floor_px_cm, "density_floor_px_cm");
    if (!finite(o.padding_px) || o.padding_px < 0.0) {
        throw std::invalid_argument("option must be finite and non-negative: padding_px");
    }
    require_positive(o.gap_search_px, "gap_search_px");
    if (o.gap_search_px < o.padding_px) throw std::invalid_argument("option gap_search_px must be >= padding_px");
    if (o.max_padding_candidates == 0) throw std::invalid_argument("option must be positive: max_padding_candidates");

    if (mesh.triangles.empty()) throw std::invalid_argument("mesh has no triangles");
    if (mesh.material_domain.size() != mesh.triangles.size()) {
        throw std::invalid_argument("material_domain size differs from triangle count");
    }
    if (!mesh.corner_uv) throw std::invalid_argument("mesh has no corner UVs");
    if (mesh.corner_uv->size() != mesh.triangles.size()) {
        throw std::invalid_argument("corner_uv size differs from triangle count");
    }
    for (const Vec3& p : mesh.positions) {
        if (!finite(p.x) || !finite(p.y) || !finite(p.z)) throw std::invalid_argument("non-finite position");
    }
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        for (std::uint32_t v : mesh.triangles[t]) {
            if (v >= mesh.positions.size()) {
                throw std::invalid_argument("position index out of range in triangle " + std::to_string(t));
            }
        }
        for (const Vec2& q : (*mesh.corner_uv)[t]) {
            if (!finite(q.x) || !finite(q.y)) throw std::invalid_argument("non-finite UV in triangle " + std::to_string(t));
        }
    }
}

Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double norm(const Vec3& a) { return std::hypot(a.x, a.y, a.z); }

double cross2(const Vec2& o, const Vec2& a, const Vec2& b) {
    return checked((a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x), "UV cross product");
}

struct UnionFind {
    std::vector<std::size_t> parent;
    explicit UnionFind(std::size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), std::size_t{0}); }
    std::size_t find(std::size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(std::size_t a, std::size_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[std::max(a, b)] = std::min(a, b);
    }
};

// Jacobian of the affine map from the triangle's own 3D frame (metres) to pixel space; returns singular values.
void jacobian(const std::array<Vec3, 3>& p, const std::array<Vec2, 3>& uv, double w, double h,
              UvTriangleDiagnostic& d) {
    const Vec3 e1 = sub(p[1], p[0]);
    const Vec3 e2 = sub(p[2], p[0]);
    const Vec3 n = cross(e1, e2);
    const double l1 = norm(e1);
    const double twice_area = norm(n);
    // Local frame: x along e1, y in the triangle plane; e2 = (bx, by) with by = 2A / |e1| > 0.
    const double bx = checked(dot(e2, e1) / l1, "local frame");
    const double by = checked(twice_area / l1, "local frame");
    const double q1x = (uv[1].x - uv[0].x) * w, q1y = (uv[1].y - uv[0].y) * h;
    const double q2x = (uv[2].x - uv[0].x) * w, q2y = (uv[2].y - uv[0].y) * h;
    // J * [ (l1,0) (bx,by) ] = [ q1 q2 ]  ->  column0 = q1 / l1, column1 = (q2 - column0 * bx) / by.
    const double a = q1x / l1, c = q1y / l1;
    const double b = (q2x - a * bx) / by, dd = (q2y - c * bx) / by;
    const double e = (a + dd) / 2.0, f = (a - dd) / 2.0, g = (c + b) / 2.0, hh = (c - b) / 2.0;
    const double qn = std::hypot(e, hh), rn = std::hypot(f, g);
    const double s1 = checked(qn + rn, "Jacobian singular value");
    const double s2 = checked(std::abs(qn - rn), "Jacobian singular value");
    d.sigma_max_px_m = s1;
    d.sigma_min_px_m = s2;
    if (s2 > 0.0) d.anisotropy = checked(s1 / s2, "anisotropy");
    d.min_density_px_cm = s2 / 100.0;
    d.area_density_px_cm = checked(std::sqrt(s1) * std::sqrt(s2) / 100.0, "area density");
}

struct TileRange {
    bool valid{};
    std::int64_t u0{}, u1{}, v0{}, v1{};
};

// Tiles a triangle touches: its UV bounding box shrunk by tile_epsilon, so a corner on a tile line stays inside.
TileRange tiles_of(const std::array<Vec2, 3>& uv, double eps) {
    auto axis = [eps](double a, double b, double c, std::int64_t& lo, std::int64_t& hi) {
        const double mn = std::min({a, b, c}), mx = std::max({a, b, c});
        double flo = std::floor(mn + eps), fhi = std::floor(mx - eps);
        if (flo > fhi) flo = fhi = std::floor((mn + mx) / 2.0);
        if (!(flo >= -1.0 && fhi <= kMaxTileV + 1.0)) return false;
        lo = static_cast<std::int64_t>(flo);
        hi = static_cast<std::int64_t>(fhi);
        return true;
    };
    TileRange r;
    if (!axis(uv[0].x, uv[1].x, uv[2].x, r.u0, r.u1) || !axis(uv[0].y, uv[1].y, uv[2].y, r.v0, r.v1)) return r;
    r.valid = r.u0 >= 0 && r.u1 <= 9 && r.v0 >= 0 && static_cast<double>(r.v1) <= kMaxTileV &&
              (r.u1 - r.u0 + 1) * (r.v1 - r.v0 + 1) <= kMaxTilesPerTriangle;
    return r;
}

double point_segment(double px, double py, double ax, double ay, double bx, double by) {
    const double dx = bx - ax, dy = by - ay;
    const double len2 = dx * dx + dy * dy;
    double t = 0.0;
    if (len2 > 0.0) t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0, 1.0);
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

struct Segment {
    std::size_t island{};
    double x0{}, y0{}, x1{}, y1{};
};

double orient(double ax, double ay, double bx, double by, double cx, double cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

// Exact Euclidean distance between two closed segments: 0 on a proper crossing, else the closest endpoint projection.
double segment_distance(const Segment& s, const Segment& q) {
    const double o1 = orient(s.x0, s.y0, s.x1, s.y1, q.x0, q.y0);
    const double o2 = orient(s.x0, s.y0, s.x1, s.y1, q.x1, q.y1);
    const double o3 = orient(q.x0, q.y0, q.x1, q.y1, s.x0, s.y0);
    const double o4 = orient(q.x0, q.y0, q.x1, q.y1, s.x1, s.y1);
    if (((o1 > 0.0 && o2 < 0.0) || (o1 < 0.0 && o2 > 0.0)) && ((o3 > 0.0 && o4 < 0.0) || (o3 < 0.0 && o4 > 0.0))) {
        return 0.0;
    }
    return std::min({point_segment(q.x0, q.y0, s.x0, s.y0, s.x1, s.y1), point_segment(q.x1, q.y1, s.x0, s.y0, s.x1, s.y1),
                     point_segment(s.x0, s.y0, q.x0, q.y0, q.x1, q.y1), point_segment(s.x1, s.y1, q.x0, q.y0, q.x1, q.y1)});
}

using BucketKey = std::pair<std::uint32_t, int>; // (material_domain, udim)

struct PaddingState {
    std::uint64_t candidates{};
    std::uint64_t limit{};
    bool complete{true};
};

// Measures every pair of boundary segments of different islands in one bucket that lie within radius px.
// Returns the closest pair (if any within radius) and adds pairs under padding to close_pairs.
std::optional<IslandGap> measure_bucket(const BucketKey& key, const std::vector<Segment>& segs, double radius,
                                        double padding, PaddingState& state, std::vector<IslandGap>& close_pairs) {
    if (segs.size() < 2 || !state.complete) return std::nullopt;
    double minx = std::numeric_limits<double>::infinity(), miny = minx, maxx = -minx, maxy = -minx, max_ext = 0.0;
    for (const Segment& s : segs) {
        minx = std::min({minx, s.x0, s.x1});
        maxx = std::max({maxx, s.x0, s.x1});
        miny = std::min({miny, s.y0, s.y1});
        maxy = std::max({maxy, s.y0, s.y1});
        max_ext = std::max({max_ext, std::abs(s.x1 - s.x0), std::abs(s.y1 - s.y0)});
    }
    // Cell size bounds both the cells one segment covers (<= 17 x 17) and the grid extent (<= 65536 + 34 per axis).
    const double cell = std::max({radius, max_ext / 16.0, (maxx - minx) / 65536.0, (maxy - miny) / 65536.0});
    auto cell_of = [&](double v, double origin) {
        return static_cast<std::int64_t>(std::floor((v - origin) / cell));
    };
    auto key_of = [](std::int64_t cx, std::int64_t cy) {
        return (static_cast<std::uint64_t>(cx + 1) << 32) | static_cast<std::uint64_t>(cy + 1);
    };
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> grid;
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const Segment& s = segs[i];
        for (std::int64_t cx = cell_of(std::min(s.x0, s.x1), minx); cx <= cell_of(std::max(s.x0, s.x1), minx); ++cx) {
            for (std::int64_t cy = cell_of(std::min(s.y0, s.y1), miny); cy <= cell_of(std::max(s.y0, s.y1), miny); ++cy) {
                grid[key_of(cx, cy)].push_back(i);
            }
        }
    }
    std::optional<IslandGap> closest;
    std::map<std::pair<std::size_t, std::size_t>, double> pairs;
    std::vector<std::size_t> stamp(segs.size(), std::numeric_limits<std::size_t>::max());
    for (std::size_t i = 0; i < segs.size() && state.complete; ++i) {
        const Segment& s = segs[i];
        const std::int64_t cx0 = cell_of(std::min(s.x0, s.x1) - radius, minx);
        const std::int64_t cx1 = cell_of(std::max(s.x0, s.x1) + radius, minx);
        const std::int64_t cy0 = cell_of(std::min(s.y0, s.y1) - radius, miny);
        const std::int64_t cy1 = cell_of(std::max(s.y0, s.y1) + radius, miny);
        for (std::int64_t cx = cx0; cx <= cx1 && state.complete; ++cx) {
            for (std::int64_t cy = cy0; cy <= cy1 && state.complete; ++cy) {
                const auto it = grid.find(key_of(cx, cy));
                if (it == grid.end()) continue;
                for (std::size_t j : it->second) {
                    if (j <= i || stamp[j] == i || segs[j].island == s.island) continue;
                    stamp[j] = i;
                    if (state.candidates >= state.limit) {
                        state.complete = false;
                        break;
                    }
                    ++state.candidates;
                    const double d = checked(segment_distance(s, segs[j]), "segment distance");
                    if (d > radius) continue;
                    const auto pair = std::minmax(s.island, segs[j].island);
                    auto [pos, inserted] = pairs.emplace(pair, d);
                    if (!inserted) pos->second = std::min(pos->second, d);
                    if (!closest || d < closest->distance_px) {
                        closest = IslandGap{key.first, key.second, pair.first, pair.second, d};
                    }
                }
            }
        }
    }
    for (const auto& [pair, d] : pairs) {
        if (d < padding) close_pairs.push_back({key.first, key.second, pair.first, pair.second, d});
    }
    return closest;
}

} // namespace

UvIslandReport analyze_uv_islands(const IndexedMesh& mesh, const UvIslandOptions& options) {
    validate(mesh, options);
    const std::size_t n = mesh.triangles.size();
    const auto& uvs = *mesh.corner_uv;
    const double w = static_cast<double>(options.texture_width);
    const double h = static_cast<double>(options.texture_height);
    const double texels_sqrt = std::sqrt(w) * std::sqrt(h);
    const auto neighbors = edge_neighbors(mesh);

    // An edge is continuous when its position neighbour shares the material domain and both corner UVs.
    std::vector<std::array<bool, 3>> continuous(n, {false, false, false});
    std::vector<std::array<std::int64_t, 3>> neighbor_edge(n, {-1, -1, -1});
    UnionFind uf(n);
    for (std::size_t t = 0; t < n; ++t) {
        for (int k = 0; k < 3; ++k) {
            const std::int64_t nb = neighbors[t][k];
            if (nb < 0) continue;
            const auto o = static_cast<std::size_t>(nb);
            if (mesh.material_domain[o] != mesh.material_domain[t]) continue;
            const std::uint32_t a = mesh.triangles[t][k], b = mesh.triangles[t][(k + 1) % 3];
            int m = -1;
            for (int j = 0; j < 3; ++j) {
                const std::uint32_t c = mesh.triangles[o][j], d = mesh.triangles[o][(j + 1) % 3];
                if ((c == a && d == b) || (c == b && d == a)) m = j;
            }
            if (m < 0) continue;
            const int ca = mesh.triangles[o][m] == a ? m : (m + 1) % 3;
            const int cb = ca == m ? (m + 1) % 3 : m;
            auto same = [&](const Vec2& p, const Vec2& q) {
                return std::abs(p.x - q.x) <= options.uv_match_epsilon && std::abs(p.y - q.y) <= options.uv_match_epsilon;
            };
            if (!same(uvs[t][k], uvs[o][ca]) || !same(uvs[t][(k + 1) % 3], uvs[o][cb])) continue;
            continuous[t][k] = true;
            neighbor_edge[t][k] = m;
            uf.unite(t, o);
        }
    }

    UvIslandReport report;
    std::vector<std::size_t> island_of(n);
    std::unordered_map<std::size_t, std::size_t> root_to_island;
    for (std::size_t t = 0; t < n; ++t) {
        const std::size_t root = uf.find(t);
        auto [it, inserted] = root_to_island.emplace(root, report.islands.size());
        if (inserted) {
            report.islands.emplace_back();
            report.islands.back().material_domain = mesh.material_domain[t];
        }
        island_of[t] = it->second;
        report.islands[it->second].triangles.push_back(t);
    }

    // Per-triangle Jacobian, orientation and tiles.
    report.triangles.resize(n);
    std::vector<TileRange> tiles(n);
    for (std::size_t t = 0; t < n; ++t) {
        UvTriangleDiagnostic& d = report.triangles[t];
        d.triangle = t;
        d.island = island_of[t];
        const std::array<Vec3, 3> p{mesh.positions[mesh.triangles[t][0]], mesh.positions[mesh.triangles[t][1]],
                                    mesh.positions[mesh.triangles[t][2]]};
        d.area_m2 = checked(norm(cross(sub(p[1], p[0]), sub(p[2], p[0]))) / 2.0, "triangle area");
        d.signed_uv_area = cross2(uvs[t][0], uvs[t][1], uvs[t][2]) / 2.0;
        d.degenerate_geometry = !(d.area_m2 > options.geometry_area_epsilon_m2);
        d.degenerate_uv = !(std::abs(d.signed_uv_area) > options.uv_area_epsilon);
        d.flipped = d.signed_uv_area < -options.uv_area_epsilon;
        if (!d.degenerate_geometry) {
            jacobian(p, uvs[t], w, h, d);
            d.under_floor = *d.min_density_px_cm < options.density_floor_px_cm;
        }
        tiles[t] = tiles_of(uvs[t], options.tile_epsilon);
    }

    // Folds: across a continuous edge, both third corners on the same side of the shared UV edge.
    const double side_eps = 2.0 * options.uv_area_epsilon;
    for (std::size_t t = 0; t < n; ++t) {
        for (int k = 0; k < 3; ++k) {
            if (!continuous[t][k]) continue;
            const auto o = static_cast<std::size_t>(neighbors[t][k]);
            const auto m = static_cast<int>(neighbor_edge[t][k]);
            const Vec2& ua = uvs[t][k];
            const Vec2& ub = uvs[t][(k + 1) % 3];
            const double st = cross2(ua, ub, uvs[t][(k + 2) % 3]);
            const double so = cross2(ua, ub, uvs[o][(m + 2) % 3]);
            if ((st > side_eps && so > side_eps) || (st < -side_eps && so < -side_eps)) {
                report.triangles[t].folded = true;
                report.triangles[o].folded = true;
            }
        }
    }

    // Island aggregates.
    for (UvIsland& island : report.islands) {
        std::vector<int> udims;
        double border = std::numeric_limits<double>::infinity();
        for (std::size_t t : island.triangles) {
            const UvTriangleDiagnostic& d = report.triangles[t];
            island.uv_area = checked(island.uv_area + std::abs(d.signed_uv_area), "island UV area");
            island.area_m2 = checked(island.area_m2 + d.area_m2, "island area");
            if (d.min_density_px_cm &&
                (!island.min_local_density_px_cm || *d.min_density_px_cm < *island.min_local_density_px_cm)) {
                island.min_local_density_px_cm = d.min_density_px_cm;
            }
            if (d.anisotropy && (!island.max_anisotropy || *d.anisotropy > *island.max_anisotropy)) {
                island.max_anisotropy = d.anisotropy;
            }
            if (d.under_floor) island.under_floor_area_m2 += d.area_m2;
            island.flipped_triangles += d.flipped ? 1 : 0;
            island.folded_triangles += d.folded ? 1 : 0;
            island.degenerate_uv_triangles += d.degenerate_uv ? 1 : 0;
            const TileRange& r = tiles[t];
            if (!r.valid) {
                island.invalid_tile = true;
                continue;
            }
            for (std::int64_t tv = r.v0; tv <= r.v1; ++tv) {
                for (std::int64_t tu = r.u0; tu <= r.u1; ++tu) udims.push_back(static_cast<int>(1001 + tu + 10 * tv));
            }
        }
        std::sort(udims.begin(), udims.end());
        udims.erase(std::unique(udims.begin(), udims.end()), udims.end());
        island.udims = std::move(udims);
        island.crosses_tile_boundary = island.udims.size() > 1;
        if (island.area_m2 > options.geometry_area_epsilon_m2 && island.uv_area > options.uv_area_epsilon) {
            island.mean_density_px_cm =
                checked(std::sqrt(island.uv_area) / std::sqrt(island.area_m2) * texels_sqrt / 100.0, "island density");
        }
        if (island.udims.size() == 1 && !island.invalid_tile) {
            const int tile = island.udims.front() - 1001;
            const double tu = tile % 10, tv = tile / 10;
            for (std::size_t t : island.triangles) {
                for (const Vec2& q : uvs[t]) {
                    border = std::min({border, (q.x - tu) * w, (tu + 1.0 - q.x) * w, (q.y - tv) * h, (tv + 1.0 - q.y) * h});
                }
            }
            island.tile_border_distance_px = std::max(0.0, border);
        }
    }

    // Padding: boundary edges per (material domain, tile) in pixel space.
    std::map<BucketKey, std::vector<Segment>> buckets;
    std::map<BucketKey, std::vector<std::size_t>> bucket_islands;
    for (std::size_t t = 0; t < n; ++t) {
        const TileRange& r = tiles[t];
        if (!r.valid) continue;
        for (int k = 0; k < 3; ++k) {
            if (continuous[t][k]) continue;
            const Vec2& a = uvs[t][k];
            const Vec2& b = uvs[t][(k + 1) % 3];
            const Segment s{island_of[t], a.x * w, a.y * h, b.x * w, b.y * h};
            for (std::int64_t tv = r.v0; tv <= r.v1; ++tv) {
                for (std::int64_t tu = r.u0; tu <= r.u1; ++tu) {
                    const BucketKey key{mesh.material_domain[t], static_cast<int>(1001 + tu + 10 * tv)};
                    buckets[key].push_back(s);
                    bucket_islands[key].push_back(island_of[t]);
                }
            }
        }
    }
    PaddingState state;
    state.limit = options.max_padding_candidates;
    for (const auto& [key, segs] : buckets) {
        auto& ids = bucket_islands[key];
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        TilePadding tp;
        tp.material_domain = key.first;
        tp.udim = key.second;
        tp.islands = ids.size();
        if (ids.size() > 1) {
            tp.closest = measure_bucket(key, segs, options.gap_search_px, options.padding_px, state, report.close_pairs);
        }
        report.tile_padding.push_back(tp);
    }
    report.padding_complete = state.complete;
    report.padding_candidates = state.candidates;
    return report;
}

} // namespace uzasset
