#include "uzasset/uv_charts.hpp"

#include "uzasset/uv_islands.hpp"

#include "xatlas.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace uzasset {
namespace {

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<std::uint64_t>(a) << 32) | b;
}

void validate(const IndexedMesh& mesh, const UvChartOptions& o) {
    if (o.texture_resolution < 64 || o.texture_resolution > 32768)
        throw std::invalid_argument("texture_resolution must be within 64..32768");
    if (o.padding_px >= o.texture_resolution / 4) throw std::invalid_argument("padding_px must be below a quarter of the tile");
    if (!std::isfinite(o.target_density_px_cm) || !(o.target_density_px_cm > 0.0))
        throw std::invalid_argument("target_density_px_cm must be positive and finite");
    if (!std::isfinite(o.density_floor_px_cm) || !(o.density_floor_px_cm > 0.0))
        throw std::invalid_argument("density_floor_px_cm must be positive and finite");
    if (o.density_floor_px_cm > o.target_density_px_cm)
        throw std::invalid_argument("density_floor_px_cm must not exceed target_density_px_cm");
    if (o.max_tiles_per_set == 0 || o.max_tiles_per_set > 1000) throw std::invalid_argument("max_tiles_per_set must be within 1..1000");
    if (o.max_density_attempts == 0 || o.max_density_attempts > 16)
        throw std::invalid_argument("max_density_attempts must be within 1..16");
    if (mesh.triangles.empty()) throw std::invalid_argument("mesh has no triangles");
    if (mesh.material_domain.size() != mesh.triangles.size())
        throw std::invalid_argument("material_domain must hold one entry per triangle");
    if (mesh.positions.size() > UINT32_MAX || mesh.triangles.size() > UINT32_MAX / 3)
        throw std::invalid_argument("mesh exceeds 32-bit index range");
    for (const Vec3& p : mesh.positions)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument("nonfinite position");
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= mesh.positions.size()) throw std::invalid_argument("triangle index out of range");
}

struct DisjointSet {
    std::vector<std::uint32_t> parent;
    explicit DisjointSet(std::size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
    std::uint32_t find(std::uint32_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    }
    void join(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[std::max(a, b)] = std::min(a, b); // smallest root: independent of join order
    }
};

// Chart groups for xatlas: triangles connected through unlocked edges of the same material domain.
// xatlas never puts faces of different groups in one chart, so domain borders and closed locked loops are cuts.
std::vector<std::uint32_t> chart_groups(const IndexedMesh& mesh, const std::unordered_set<std::uint64_t>& locked) {
    const auto neighbors = edge_neighbors(mesh);
    DisjointSet sets(mesh.triangles.size());
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const std::int64_t n = neighbors[t][k];
            if (n < 0) continue;
            const auto& tri = mesh.triangles[t];
            if (locked.count(edge_key(tri[k], tri[(k + 1) % 3]))) continue;
            if (mesh.material_domain[t] != mesh.material_domain[static_cast<std::size_t>(n)]) continue;
            sets.join(t, static_cast<std::uint32_t>(n));
        }
    std::vector<std::uint32_t> group(mesh.triangles.size());
    std::unordered_map<std::uint32_t, std::uint32_t> dense;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t) {
        const auto [it, inserted] = dense.try_emplace(sets.find(t), static_cast<std::uint32_t>(dense.size()));
        group[t] = it->second;
    }
    return group;
}

// Chart vertices handed to xatlas: the welded position index, except at vertices of locked edges, where the corner
// fans separated by locked edges each become their own vertex. xatlas joins vertices whose float positions are exactly
// equal (its colocal hash), and an isometric flattening keeps the two sides of a slit in a developable region at the
// same UV, so the charting copy of every split fan vertex is pushed into its own fan by half a texel (at most a tenth
// of its shortest fan edge): the cut opens by about one texel. Only the xatlas input moves; output positions are the
// mesh's own. Returned UVs are per triangle corner as before.
struct CornerVertices {
    std::vector<std::array<std::uint32_t, 3>> id;  // per triangle corner
    std::vector<std::uint32_t> source;             // per id: welded position index
    std::vector<std::uint32_t> copy;               // per id: 0 = the position itself, k = k-th separated fan
    std::vector<Vec3> push;                        // per id: unit direction into its fan (zero when not split)
    std::vector<double> push_cap_m;                // per id: largest push, metres
};

CornerVertices corner_vertices(const IndexedMesh& mesh, const std::unordered_set<std::uint64_t>& locked) {
    CornerVertices cv;
    cv.id = mesh.triangles;
    cv.source.resize(mesh.positions.size());
    std::iota(cv.source.begin(), cv.source.end(), 0u);
    cv.copy.assign(mesh.positions.size(), 0);
    cv.push.assign(mesh.positions.size(), Vec3{0.0, 0.0, 0.0});
    cv.push_cap_m.assign(mesh.positions.size(), 0.0);
    if (locked.empty()) return cv;
    std::vector<bool> on_seam(mesh.positions.size(), false);
    for (const auto& t : mesh.triangles)
        for (int k = 0; k < 3; ++k)
            if (locked.count(edge_key(t[k], t[(k + 1) % 3]))) on_seam[t[k]] = on_seam[t[(k + 1) % 3]] = true;
    // Corners of a seam vertex join across every unlocked edge they share (non-manifold edges included).
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> edge_tris;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = mesh.triangles[t][k], b = mesh.triangles[t][(k + 1) % 3];
            if (a != b && (on_seam[a] || on_seam[b])) edge_tris[edge_key(a, b)].push_back(t);
        }
    DisjointSet corners(mesh.triangles.size() * 3);
    const auto corner_of = [&](std::uint32_t t, std::uint32_t v) {
        for (std::uint32_t k = 0; k < 3; ++k)
            if (mesh.triangles[t][k] == v) return t * 3 + k;
        return UINT32_MAX;
    };
    for (const auto& [key, tris] : edge_tris) {
        if (locked.count(key)) continue;
        for (const std::uint32_t v : {static_cast<std::uint32_t>(key >> 32), static_cast<std::uint32_t>(key & 0xffffffffu)}) {
            if (!on_seam[v]) continue;
            for (std::size_t i = 1; i < tris.size(); ++i) corners.join(corner_of(tris[0], v), corner_of(tris[i], v));
        }
    }
    // The fan holding the smallest corner keeps the position index; every other fan gets a new vertex id.
    std::unordered_map<std::uint32_t, std::uint32_t> fan_id;  // corner-set root -> vertex id
    std::vector<std::uint32_t> copies(mesh.positions.size(), 0);
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        for (std::uint32_t k = 0; k < 3; ++k) {
            const std::uint32_t v = mesh.triangles[t][k];
            if (!on_seam[v]) continue;
            const auto [it, inserted] = fan_id.try_emplace(corners.find(t * 3 + k), 0u);
            if (inserted) {
                if (copies[v] == 0) it->second = v;
                else {
                    it->second = static_cast<std::uint32_t>(cv.source.size());
                    cv.source.push_back(v);
                    cv.copy.push_back(copies[v]);
                }
                ++copies[v];
            }
            cv.id[t][k] = it->second;
        }
    // Push direction of each fan of a split vertex: toward the mean of its triangles' centroids.
    cv.push.assign(cv.source.size(), Vec3{0.0, 0.0, 0.0});
    cv.push_cap_m.assign(cv.source.size(), 0.0);
    std::vector<Vec3> sum(cv.source.size(), Vec3{0.0, 0.0, 0.0});
    std::vector<double> shortest(cv.source.size(), std::numeric_limits<double>::infinity());
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        for (std::uint32_t k = 0; k < 3; ++k) {
            const std::uint32_t v = mesh.triangles[t][k];
            if (!on_seam[v] || copies[v] < 2) continue;
            const std::uint32_t id = cv.id[t][k];
            const Vec3& a = mesh.positions[v];
            for (std::uint32_t j = 1; j < 3; ++j) {
                const Vec3& b = mesh.positions[mesh.triangles[t][(k + j) % 3]];
                sum[id] = {sum[id].x + (b.x - a.x), sum[id].y + (b.y - a.y), sum[id].z + (b.z - a.z)};
                shortest[id] = std::min(shortest[id], std::hypot(b.x - a.x, b.y - a.y, b.z - a.z));
            }
        }
    for (std::size_t id = 0; id < cv.source.size(); ++id) {
        const double len = std::hypot(sum[id].x, sum[id].y, sum[id].z);
        if (!(len > 0.0) || !std::isfinite(shortest[id])) continue;
        cv.push[id] = {sum[id].x / len, sum[id].y / len, sum[id].z / len};
        cv.push_cap_m[id] = 0.1 * shortest[id];
    }
    return cv;
}

float nudged(float x, std::uint32_t copy) {
    for (std::uint32_t i = 0; i < copy; ++i) x = std::nextafter(x, std::numeric_limits<float>::infinity());
    return x;
}

constexpr double kFloatMargin = 1e-4;
constexpr double kRaiseMargin = 1e-3;
constexpr double kUvAreaEpsilon = 1e-12;          // matches the InspectionOptions defaults
constexpr double kGeometryAreaEpsilon = 1e-14;
constexpr std::uint32_t kMaxSplitRounds = 4;

// Half the requested gap is dilated around every chart (two charts sit a full gap apart) and half stays at tile borders.
std::uint32_t half_gap(const UvChartOptions& o) { return (o.padding_px + 1) / 2; }

// Largest chart side, in centimetres, that fits one tile at the density with its padding.
double tile_side_cm(const UvChartOptions& o, double texels_per_cm) {
    return static_cast<double>(o.texture_resolution - 4 * half_gap(o) - 2) / texels_per_cm;
}

// Gives the faces of each oversized group new groups by a cubic grid of the given cell, by triangle centroid.
void split_groups(const IndexedMesh& mesh, std::vector<std::uint32_t>& group, const std::set<std::uint32_t>& oversized, double cell) {
    std::uint32_t next = *std::max_element(group.begin(), group.end()) + 1;
    std::map<std::array<std::int64_t, 4>, std::uint32_t> ids;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        if (!oversized.count(group[t])) continue;
        const Vec3& a = mesh.positions[mesh.triangles[t][0]];
        const Vec3& b = mesh.positions[mesh.triangles[t][1]];
        const Vec3& c = mesh.positions[mesh.triangles[t][2]];
        const std::array<std::int64_t, 4> key{group[t], static_cast<std::int64_t>(std::floor((a.x + b.x + c.x) / 3.0 / cell)),
                                              static_cast<std::int64_t>(std::floor((a.y + b.y + c.y) / 3.0 / cell)),
                                              static_cast<std::int64_t>(std::floor((a.z + b.z + c.z) / 3.0 / cell))};
        const auto [it, inserted] = ids.try_emplace(key, next);
        if (inserted) ++next;
        group[t] = it->second;
    }
}

struct PackedSet {
    std::vector<std::array<Vec2, 3>> uv;     // per subset triangle, tile offset applied
    std::vector<std::uint32_t> chart;        // per subset triangle, local chart index or kNoChart
    std::uint32_t chart_count{};
    std::uint32_t atlas_count{};
};

struct AtlasDeleter {
    void operator()(xatlas::Atlas* a) const { xatlas::Destroy(a); }
};

PackedSet pack_subset(const IndexedMesh& mesh, const CornerVertices& cv, const std::vector<std::uint32_t>& tris,
                      const std::vector<std::uint32_t>& group, double texels_per_cm, const UvChartOptions& o) {
    std::unordered_map<std::uint32_t, std::uint32_t> local;
    std::vector<float> positions;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> materials;
    indices.reserve(tris.size() * 3);
    materials.reserve(tris.size());
    for (std::uint32_t t : tris) {
        for (std::uint32_t v : cv.id[t]) {
            const auto [it, inserted] = local.try_emplace(v, static_cast<std::uint32_t>(local.size()));
            if (inserted) {
                const Vec3& p = mesh.positions[cv.source[v]];
                const double push_cm = std::min(0.5 / texels_per_cm, cv.push_cap_m[v] * 100.0);
                // Centimetres: xatlas ignores faces under FLT_EPSILON area in its own units (1.2e-11 m2 here).
                positions.insert(positions.end(), {nudged(static_cast<float>(p.x * 100.0 + cv.push[v].x * push_cm), cv.copy[v]),
                                                   static_cast<float>(p.y * 100.0 + cv.push[v].y * push_cm),
                                                   static_cast<float>(p.z * 100.0 + cv.push[v].z * push_cm)});
            }
            indices.push_back(it->second);
        }
        materials.push_back(group[t]);
    }

    std::unique_ptr<xatlas::Atlas, AtlasDeleter> atlas(xatlas::Create());
    xatlas::MeshDecl decl;
    decl.vertexPositionData = positions.data();
    decl.vertexPositionStride = sizeof(float) * 3;
    decl.vertexCount = static_cast<std::uint32_t>(local.size());
    decl.indexData = indices.data();
    decl.indexCount = static_cast<std::uint32_t>(indices.size());
    decl.indexFormat = xatlas::IndexFormat::UInt32;
    decl.faceMaterialData = materials.data();
    const xatlas::AddMeshError error = xatlas::AddMesh(atlas.get(), decl);
    if (error != xatlas::AddMeshError::Success)
        throw std::runtime_error(std::string("xatlas rejected the mesh: ") + xatlas::StringForEnum(error));

    const std::uint32_t gap = half_gap(o);
    const std::uint32_t usable = o.texture_resolution - 2 * gap;
    // Limit grown charts so they fit a tile at the density: xatlas would otherwise shrink them.
    // Flat regions ignore these limits in xatlas; the caller splits them when they come back shrunk.
    const double side_cm = tile_side_cm(o, texels_per_cm);
    xatlas::ChartOptions chart_options;
    chart_options.fixWinding = true;
    chart_options.maxChartArea = static_cast<float>(0.5 * side_cm * side_cm);
    chart_options.maxBoundaryLength = static_cast<float>(2.0 * side_cm);
    xatlas::ComputeCharts(atlas.get(), chart_options);

    xatlas::PackOptions pack;
    pack.padding = gap;
    pack.texelsPerUnit = static_cast<float>(texels_per_cm);
    pack.resolution = usable;
    pack.bilinear = true;
    pack.rotateCharts = false;       // xatlas "rotation" transposes, which mirrors UV winding
    pack.rotateChartsToAxis = true;  // proper rotation to the chart's bounding box axis
    pack.bruteForce = o.brute_force_packing;
    xatlas::PackCharts(atlas.get(), pack);
    if (atlas->meshCount != 1 || atlas->width != usable) throw std::runtime_error("xatlas produced an unexpected atlas layout");

    const xatlas::Mesh& out = atlas->meshes[0];
    if (out.indexCount != indices.size()) throw std::runtime_error("xatlas output face count differs from input");
    PackedSet set;
    set.chart_count = out.chartCount;
    set.atlas_count = atlas->atlasCount;
    set.uv.resize(tris.size());
    set.chart.resize(tris.size());
    const double r = static_cast<double>(o.texture_resolution);
    for (std::size_t f = 0; f < tris.size(); ++f) {
        const xatlas::Vertex& first = out.vertexArray[out.indexArray[f * 3]];
        if (first.atlasIndex < 0 || first.chartIndex < 0) { // zero-area face xatlas does not atlas; placed by the caller
            set.chart[f] = kNoChart;
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            const xatlas::Vertex& v = out.vertexArray[out.indexArray[f * 3 + k]];
            if (v.atlasIndex != first.atlasIndex || v.chartIndex != first.chartIndex)
                throw std::runtime_error("xatlas split one triangle across charts");
            const int tile = v.atlasIndex;
            set.uv[f][k] = {(static_cast<double>(v.uv[0]) + gap) / r + tile % 10, (static_cast<double>(v.uv[1]) + gap) / r + tile / 10};
        }
        set.chart[f] = static_cast<std::uint32_t>(first.chartIndex);
    }
    return set;
}

double triangle_area(const IndexedMesh& m, std::size_t t) {
    const Vec3& a = m.positions[m.triangles[t][0]];
    const Vec3& b = m.positions[m.triangles[t][1]];
    const Vec3& c = m.positions[m.triangles[t][2]];
    const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
    const double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
    return std::hypot(uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx) / 2.0;
}

double uv_area(const std::array<Vec2, 3>& q) {
    return std::abs((q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[1].y - q[0].y) * (q[2].x - q[0].x)) / 2.0;
}

int udim_of(const std::array<Vec2, 3>& q) {
    const double cu = (q[0].x + q[1].x + q[2].x) / 3.0, cv = (q[0].y + q[1].y + q[2].y) / 3.0;
    return 1001 + static_cast<int>(std::floor(cu)) + 10 * static_cast<int>(std::floor(cv));
}

} // namespace

UvChartResult generate_uv_charts(const IndexedMesh& mesh, const UvChartOptions& options) {
    validate(mesh, options);
    std::unordered_set<std::uint64_t> all_edges;
    for (const auto& t : mesh.triangles)
        for (int k = 0; k < 3; ++k) all_edges.insert(edge_key(t[k], t[(k + 1) % 3]));
    std::unordered_set<std::uint64_t> locked;
    for (const auto& e : options.locked_seam_edges) {
        if (e[0] >= mesh.positions.size() || e[1] >= mesh.positions.size() || e[0] == e[1])
            throw std::invalid_argument("locked seam edge has an invalid position index");
        const std::uint64_t key = edge_key(e[0], e[1]);
        if (!all_edges.count(key)) throw std::invalid_argument("locked seam edge is not an edge of the mesh");
        locked.insert(key);
    }
    std::vector<std::uint32_t> group = chart_groups(mesh, locked);
    const CornerVertices cv = corner_vertices(mesh, locked);

    // Tile sets: one for everything, or one per material domain in ascending domain order.
    std::map<std::uint32_t, std::vector<std::uint32_t>> sets;
    for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
        sets[options.tile_sets == TileSetMode::shared ? 0u : mesh.material_domain[t]].push_back(t);

    UvChartResult result;
    result.mesh = mesh;
    result.mesh.corner_uv.emplace(mesh.triangles.size());
    result.triangle_chart.assign(mesh.triangles.size(), 0);
    const double res = static_cast<double>(options.texture_resolution);
    std::vector<double> area(mesh.triangles.size());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) area[t] = triangle_area(mesh, t);

    double applied = options.target_density_px_cm;
    std::uint32_t raises = 0;
    for (;;) {
        result.applied_density_px_cm = applied;
        result.density_attempts = raises + 1;
        result.chart_count = 0;
        // xatlas stores UVs as float32 texels; the margin keeps quantization from dipping under the target.
        const double texels_per_cm = applied * (1.0 + kFloatMargin);
        // Bounded packing: refuse before allocating tiles when even a perfect packing exceeds the limit.
        const double usable_px = static_cast<double>(options.texture_resolution - 2 * half_gap(options));
        for (const auto& [set_id, tris] : sets) {
            double set_area_cm2 = 0.0;
            for (std::uint32_t t : tris) set_area_cm2 += area[t] * 1e4;
            const double lower_bound = std::ceil(set_area_cm2 * texels_per_cm * texels_per_cm / (usable_px * usable_px));
            if (lower_bound > options.max_tiles_per_set && result.incomplete_reason.empty())
                result.incomplete_reason = "tile set " + std::to_string(set_id) + " needs at least " + std::to_string(static_cast<long long>(lower_bound)) +
                                           " tiles, above max_tiles_per_set";
        }
        if (!result.incomplete_reason.empty()) break;
        for (const auto& [set_id, tris] : sets) {
            const PackedSet packed = pack_subset(mesh, cv, tris, group, texels_per_cm, options);
            if (packed.atlas_count > options.max_tiles_per_set && result.incomplete_reason.empty())
                result.incomplete_reason = "tile set " + std::to_string(set_id) + " needs " + std::to_string(packed.atlas_count) +
                                           " tiles, above max_tiles_per_set";
            for (std::size_t f = 0; f < tris.size(); ++f) {
                (*result.mesh.corner_uv)[tris[f]] = packed.uv[f];
                result.triangle_chart[tris[f]] = packed.chart[f] == kNoChart ? kNoChart : result.chart_count + packed.chart[f];
            }
            result.chart_count += packed.chart_count;
        }
        if (!result.incomplete_reason.empty()) break;

        // A chart under the density was shrunk by xatlas to fit one tile: split its group spatially and repack.
        std::vector<double> chart_area(result.chart_count, 0.0), chart_uv(result.chart_count, 0.0);
        double min_density = applied;
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
            if (result.triangle_chart[t] == kNoChart) continue;
            const double uv = uv_area((*result.mesh.corner_uv)[t]);
            chart_area[result.triangle_chart[t]] += area[t];
            chart_uv[result.triangle_chart[t]] += uv;
            if (area[t] > kGeometryAreaEpsilon && uv > kUvAreaEpsilon)
                min_density = std::min(min_density, std::sqrt(uv / area[t]) * res / 100.0);
        }
        std::set<std::uint32_t> oversized;
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
            const std::uint32_t c = result.triangle_chart[t];
            if (c != kNoChart && chart_area[c] > 0.0 && std::sqrt(chart_uv[c] / chart_area[c]) * res / 100.0 < 0.99 * applied) oversized.insert(group[t]);
        }
        if (!oversized.empty()) {
            if (result.split_rounds == kMaxSplitRounds) {
                result.incomplete_reason = std::to_string(oversized.size()) + " chart group(s) still exceed one tile after " +
                                           std::to_string(kMaxSplitRounds) + " split rounds";
                break;
            }
            ++result.split_rounds;
            // Pieces sized so 2^round x 2^round of them, each with its padding, fill one tile. Binning by centroid lets a
            // piece reach one triangle edge beyond its cell, so the cell is shortened by the longest edge involved.
            const double piece_px = usable_px / static_cast<double>(1u << result.split_rounds) - 2.0 * half_gap(options) - 4.0;
            double longest = 0.0;
            for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
                if (oversized.count(group[t]))
                    for (int k = 0; k < 3; ++k) {
                        const Vec3& a = mesh.positions[mesh.triangles[t][k]];
                        const Vec3& b = mesh.positions[mesh.triangles[t][(k + 1) % 3]];
                        longest = std::max(longest, std::hypot(a.x - b.x, a.y - b.y, a.z - b.z));
                    }
            const double cell = piece_px / texels_per_cm / 100.0 - longest;
            if (!(cell > 0.0)) {
                result.incomplete_reason = "a triangle is too large to fit one tile at the density";
                break;
            }
            split_groups(mesh, group, oversized, cell);
            continue;
        }
        if (min_density >= options.density_floor_px_cm) break;
        if (raises + 1 >= options.max_density_attempts) {
            result.incomplete_reason = "triangles stay under the density floor after " + std::to_string(raises + 1) + " density attempts";
            break;
        }
        // Raise every chart together, keeping one physical density, so the most compressed triangle reaches the floor.
        ++raises;
        applied *= options.density_floor_px_cm / min_density * (1.0 + kRaiseMargin);
    }

    // Faces xatlas ignored (zero area in its precision) take no texels: collapse each onto one UV point of a
    // neighbouring charted corner, or the first tile's corner, so they never straddle or overlap.
    std::unordered_map<std::uint32_t, Vec2> charted_uv;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
        if (result.triangle_chart[t] != kNoChart)
            for (int k = 0; k < 3; ++k) charted_uv.try_emplace(mesh.triangles[t][k], (*result.mesh.corner_uv)[t][k]);
    std::vector<bool> ignored(mesh.triangles.size(), false);
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        if (result.triangle_chart[t] != kNoChart) continue;
        ignored[t] = true;
        ++result.verification.degenerate_faces;
        Vec2 point{half_gap(options) / res, half_gap(options) / res};
        for (int k = 2; k >= 0; --k) {
            const auto it = charted_uv.find(mesh.triangles[t][k]);
            if (it != charted_uv.end()) point = it->second;
        }
        (*result.mesh.corner_uv)[t] = {point, point, point};
    }

    InspectionOptions inspect;
    inspect.texture_width = inspect.texture_height = options.texture_resolution;
    inspect.density_floor_px_cm = options.density_floor_px_cm;
    inspect.uv_area_epsilon = kUvAreaEpsilon;
    inspect.geometry_area_epsilon_m2 = kGeometryAreaEpsilon;
    inspect.max_overlap_candidates = std::max<std::uint64_t>(2000000, 256ull * mesh.triangles.size());
    Mesh soup = to_soup(result.mesh);
    if (options.tile_sets == TileSetMode::shared)
        for (Triangle& t : soup.triangles) t.material_domain = 0; // shared tiles: every domain must avoid every other
    const InspectionReport report = inspect_uv(soup, inspect);

    // Statistics and verification on the final UVs.
    double total_area = 0.0, total_texels = 0.0;
    std::map<std::pair<std::uint32_t, int>, UvTileStats> tiles;
    std::map<std::pair<std::uint32_t, int>, std::unordered_set<std::uint32_t>> tile_charts;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const auto& q = (*result.mesh.corner_uv)[t];
        const std::uint32_t set_id = options.tile_sets == TileSetMode::shared ? 0u : mesh.material_domain[t];
        const auto key = std::make_pair(set_id, udim_of(q));
        UvTileStats& s = tiles[key];
        s.tile_set = set_id;
        s.udim = key.second;
        ++s.triangle_count;
        s.occupancy += uv_area(q);
        if (result.triangle_chart[t] != kNoChart) tile_charts[key].insert(result.triangle_chart[t]);
        total_area += area[t];
        total_texels += uv_area(q);
    }
    for (auto& [key, s] : tiles) {
        s.chart_count = static_cast<std::uint32_t>(tile_charts[key].size());
        result.tiles.push_back(s);
    }
    result.mean_density_px_cm = total_area > 0.0 ? std::sqrt(total_texels / total_area) * res / 100.0 : 0.0;
    result.min_density_px_cm = report.minimum_density_px_cm.value_or(0.0);

    UvChartVerification& v = result.verification;
    v.overlaps = report.overlaps.size();
    v.overlap_complete = report.overlap_complete;
    v.under_floor_area_m2 = report.under_floor_area_m2;
    for (const FaceDiagnostic& f : report.faces)
        for (const std::string& issue : f.issues) {
            if (issue == "flipped_uv") ++v.flipped;
            else if (issue == "tile_straddle" || issue == "invalid_tile") ++v.tile_straddles;
            else if (issue == "degenerate_uv" && !ignored[f.triangle]) ++v.degenerate_uv;
        }
    // A locked seam is cut when no two triangles on it share both endpoint UVs.
    std::unordered_map<std::uint64_t, std::vector<std::array<Vec2, 2>>> sides;
    for (std::size_t t = 0; t < mesh.triangles.size() && !locked.empty(); ++t)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = mesh.triangles[t][k], b = mesh.triangles[t][(k + 1) % 3];
            const std::uint64_t key = edge_key(a, b);
            if (!locked.count(key)) continue;
            const Vec2 ua = (*result.mesh.corner_uv)[t][k], ub = (*result.mesh.corner_uv)[t][(k + 1) % 3];
            sides[key].push_back(a < b ? std::array<Vec2, 2>{ua, ub} : std::array<Vec2, 2>{ub, ua});
        }
    for (const auto& [key, list] : sides) {
        bool shared = false;
        for (std::size_t i = 0; i < list.size() && !shared; ++i)
            for (std::size_t j = i + 1; j < list.size() && !shared; ++j)
                shared = list[i][0].x == list[j][0].x && list[i][0].y == list[j][0].y && list[i][1].x == list[j][1].x &&
                         list[i][1].y == list[j][1].y;
        if (shared) ++v.locked_edges_uncut;
    }
    v.passed = v.overlaps == 0 && v.overlap_complete && v.flipped == 0 && v.tile_straddles == 0 && v.degenerate_uv == 0 &&
               v.under_floor_area_m2 == 0.0 && v.locked_edges_uncut == 0;
    if (result.incomplete_reason.empty() && !v.passed) result.incomplete_reason = "verification failed";
    result.complete = result.incomplete_reason.empty();
    return result;
}

// ---- Layout repairs: free-space packing of moved islands, every other island bitwise kept ----

namespace {

constexpr double kUvMatchEpsilon = 1e-7;  // corner UVs equal across an edge (uv_islands default)

struct TileKey {
    std::uint32_t set{};
    int u{}, v{};
    bool operator<(const TileKey& o) const { return std::tie(set, v, u) < std::tie(o.set, o.v, o.u); }
    bool operator==(const TileKey& o) const { return set == o.set && u == o.u && v == o.v; }
    int udim() const { return 1001 + u + 10 * v; }
};

TileKey tile_of(const std::array<Vec2, 3>& q, std::uint32_t set) {
    const double cu = (q[0].x + q[1].x + q[2].x) / 3.0, cv = (q[0].y + q[1].y + q[2].y) / 3.0;
    return {set, static_cast<int>(std::floor(cu)), static_cast<int>(std::floor(cv))};
}

void validate_pack(const UvRepairPackOptions& p) {
    if (p.texture_resolution < 64 || p.texture_resolution > 32768) throw std::invalid_argument("texture_resolution must be within 64..32768");
    if (p.cell_px == 0 || p.cell_px > p.texture_resolution / 16) throw std::invalid_argument("cell_px must be within 1..resolution/16");
    if (p.gap_px >= p.texture_resolution / 4) throw std::invalid_argument("gap_px must be below a quarter of the tile");
    if (p.border_px >= p.texture_resolution / 4) throw std::invalid_argument("border_px must be below a quarter of the tile");
    if (p.max_new_tiles > 100) throw std::invalid_argument("max_new_tiles must be within 0..100");
}

void validate_indexed(const IndexedMesh& mesh, const char* what) {
    const std::string name(what);
    if (mesh.triangles.empty()) throw std::invalid_argument(name + " has no triangles");
    if (mesh.material_domain.size() != mesh.triangles.size()) throw std::invalid_argument(name + ": material_domain must hold one entry per triangle");
    if (mesh.positions.size() > UINT32_MAX || mesh.triangles.size() > UINT32_MAX / 3) throw std::invalid_argument(name + " exceeds 32-bit index range");
    for (const Vec3& p : mesh.positions)
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) throw std::invalid_argument(name + ": nonfinite position");
    for (const auto& t : mesh.triangles)
        for (std::uint32_t i : t)
            if (i >= mesh.positions.size()) throw std::invalid_argument(name + ": triangle index out of range");
    if (mesh.corner_uv) {
        if (mesh.corner_uv->size() != mesh.triangles.size()) throw std::invalid_argument(name + ": corner_uv must hold one entry per triangle");
        for (const auto& q : *mesh.corner_uv)
            for (const Vec2& c : q)
                if (!std::isfinite(c.x) || !std::isfinite(c.y)) throw std::invalid_argument(name + ": nonfinite UV");
    }
}

// Square occupancy grid, row = v, column = u, in cells of the tile.
struct Grid {
    int w{}, h{};
    std::vector<std::uint8_t> cells;
    Grid(int width, int height) : w(width), h(height), cells(static_cast<std::size_t>(width) * height, 0) {}
    std::uint8_t& at(int x, int y) { return cells[static_cast<std::size_t>(y) * w + x]; }
    std::uint8_t at(int x, int y) const { return cells[static_cast<std::size_t>(y) * w + x]; }
};

// Conservative raster: every cell the triangle (in cell units) touches; the edge functions are inflated by 0.75 cell,
// beyond the half diagonal, as uv_free_space_pack.py.
void raster(Grid& g, const std::array<Vec2, 3>& t) {
    const double minx = std::min({t[0].x, t[1].x, t[2].x}), maxx = std::max({t[0].x, t[1].x, t[2].x});
    const double miny = std::min({t[0].y, t[1].y, t[2].y}), maxy = std::max({t[0].y, t[1].y, t[2].y});
    const int x0 = static_cast<int>(std::clamp(std::floor(minx), 0.0, static_cast<double>(g.w)));
    const int y0 = static_cast<int>(std::clamp(std::floor(miny), 0.0, static_cast<double>(g.h)));
    const int x1 = static_cast<int>(std::clamp(std::floor(maxx) + 1.0, 0.0, static_cast<double>(g.w)));
    const int y1 = static_cast<int>(std::clamp(std::floor(maxy) + 1.0, 0.0, static_cast<double>(g.h)));
    const double area = (t[1].x - t[0].x) * (t[2].y - t[0].y) - (t[2].x - t[0].x) * (t[1].y - t[0].y);
    const double sgn = area >= 0.0 ? 1.0 : -1.0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const double px = x + 0.5, py = y + 0.5;
            bool inside = true;
            for (int i = 0; i < 3 && inside; ++i) {
                const Vec2 a = t[i], b = t[(i + 1) % 3];
                const double e = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
                inside = sgn * e >= -0.75 * std::hypot(b.x - a.x, b.y - a.y);
            }
            if (inside) g.at(x, y) = 1;
        }
}

// Chebyshev dilation by r cells (square structuring element applied r times), separable.
void dilate(Grid& g, int r) {
    if (r <= 0) return;
    std::vector<int> count;
    Grid tmp(g.w, g.h);
    for (int y = 0; y < g.h; ++y) {
        count.assign(static_cast<std::size_t>(g.w) + 1, 0);
        for (int x = 0; x < g.w; ++x) count[x + 1] = count[x] + g.at(x, y);
        for (int x = 0; x < g.w; ++x) tmp.at(x, y) = count[std::min(g.w, x + r + 1)] - count[std::max(0, x - r)] > 0;
    }
    for (int x = 0; x < g.w; ++x) {
        count.assign(static_cast<std::size_t>(g.h) + 1, 0);
        for (int y = 0; y < g.h; ++y) count[y + 1] = count[y] + tmp.at(x, y);
        for (int y = 0; y < g.h; ++y) g.at(x, y) = count[std::min(g.h, y + r + 1)] - count[std::max(0, y - r)] > 0;
    }
}

Vec2 rotate(Vec2 p, int quarter) {  // proper rotation by quarter * 90 degrees, counter-clockwise: winding kept
    switch (quarter) {
    case 1: return {-p.y, p.x};
    case 2: return {-p.x, -p.y};
    case 3: return {p.y, -p.x};
    default: return p;
    }
}

// An island that leaves its place: shape in tile-local UV units (already scaled), placed by the packer.
struct Moving {
    std::vector<std::uint32_t> tris;
    std::vector<std::array<Vec2, 3>> shape;
    std::uint32_t set{};
    std::optional<TileKey> home;  // the tile it is tried in first
    double uv_area{};
    bool placed{};
};

class FreeSpacePacker {
public:
    FreeSpacePacker(const UvRepairPackOptions& o, const IndexedMesh& mesh, std::vector<std::array<Vec2, 3>>& uv,
                    std::vector<Moving>& moving, std::vector<bool> pending)
        : o_(o), mesh_(mesh), uv_(uv), moving_(moving), pending_(std::move(pending)) {
        n_ = static_cast<int>(o.texture_resolution / o.cell_px);
        gap_cells_ = static_cast<int>(std::ceil(static_cast<double>(o.gap_px) / o.cell_px)) + 1;
        border_cells_ = static_cast<int>(std::ceil(static_cast<double>(o.border_px) / o.cell_px)) + 1;
    }

    std::uint32_t set_of(std::size_t t) const { return o_.tile_sets == TileSetMode::shared ? 0u : mesh_.material_domain[t]; }

    // Packs every pending island; returns the UDIMs opened per tile set and the count left unplaced.
    void run(std::vector<int>& new_tiles, std::size_t& overflow, std::size_t& unplaced) {
        std::map<std::uint32_t, std::vector<std::size_t>> by_set;
        for (std::size_t i = 0; i < moving_.size(); ++i) by_set[moving_[i].set].push_back(i);
        for (const auto& [set, islands] : by_set) {
            std::set<TileKey> existing;
            for (std::size_t t = 0; t < uv_.size(); ++t)
                if (!pending_[t] && set_of(t) == set) existing.insert(tile_of(uv_[t], set));
            for (std::size_t i : islands)
                if (moving_[i].home) existing.insert(*moving_[i].home);
            // 1. Each island into its own tile.
            std::map<TileKey, std::vector<std::size_t>> by_home;
            std::vector<std::size_t> left;
            for (std::size_t i : islands) {
                if (moving_[i].home) by_home[*moving_[i].home].push_back(i);
                else left.push_back(i);
            }
            for (const auto& [tile, keys] : by_home) pack_into(tile, keys, left);
            overflow += left.size();
            // 2. The two emptiest existing tiles (fewest placed triangles), then 3. new tiles after the last one.
            std::vector<std::pair<std::size_t, TileKey>> fill;
            for (const TileKey& tile : existing) {
                std::size_t count = 0;
                for (std::size_t t = 0; t < uv_.size(); ++t)
                    if (!pending_[t] && set_of(t) == set && tile_of(uv_[t], set) == tile) ++count;
                fill.push_back({count, tile});
            }
            std::sort(fill.begin(), fill.end());
            for (std::size_t k = 0; k < fill.size() && k < 2 && !left.empty(); ++k) {
                std::vector<std::size_t> keys;
                keys.swap(left);
                pack_into(fill[k].second, keys, left);
            }
            int last = 1000;
            for (const TileKey& tile : existing) last = std::max(last, tile.udim());
            for (std::uint32_t opened = 0; opened < o_.max_new_tiles && !left.empty(); ++opened) {
                ++last;
                const TileKey tile{set, (last - 1001) % 10, (last - 1001) / 10};
                new_tiles.push_back(last);
                std::vector<std::size_t> keys;
                keys.swap(left);
                pack_into(tile, keys, left);
            }
            unplaced += left.size();
        }
    }

private:
    struct Mask {
        int w{}, h{};
        std::vector<std::vector<std::pair<int, int>>> runs;  // per row: [begin, end) occupied columns
        Grid grid{0, 0};
    };

    Grid occupancy(const TileKey& tile) const {
        Grid g(n_, n_);
        const double scale = n_;
        for (std::size_t t = 0; t < uv_.size(); ++t) {
            if (pending_[t] || set_of(t) != tile.set || !(tile_of(uv_[t], tile.set) == tile)) continue;
            std::array<Vec2, 3> q;
            for (int k = 0; k < 3; ++k) q[k] = {(uv_[t][k].x - tile.u) * scale, (uv_[t][k].y - tile.v) * scale};
            raster(g, q);
        }
        dilate(g, gap_cells_);
        for (int y = 0; y < n_; ++y)
            for (int x = 0; x < n_; ++x)
                if (x < border_cells_ || y < border_cells_ || x >= n_ - border_cells_ || y >= n_ - border_cells_) g.at(x, y) = 1;
        return g;
    }

    static std::vector<int> row_prefix(const Grid& g) {
        std::vector<int> pre(static_cast<std::size_t>(g.w + 1) * g.h, 0);
        for (int y = 0; y < g.h; ++y)
            for (int x = 0; x < g.w; ++x) pre[static_cast<std::size_t>(y) * (g.w + 1) + x + 1] = pre[static_cast<std::size_t>(y) * (g.w + 1) + x] + g.at(x, y);
        return pre;
    }

    // Lowest row, then leftmost cell where the mask meets no occupied cell; nullopt when none.
    std::optional<std::pair<int, int>> search(const std::vector<int>& pre, const Mask& m) const {
        const auto row_sum = [&](int y, int x0, int x1) {
            const std::size_t base = static_cast<std::size_t>(y) * (n_ + 1);
            return pre[base + x1] - pre[base + x0];
        };
        for (int y = 0; y + m.h <= n_; ++y)
            for (int x = 0; x + m.w <= n_; ++x) {
                bool free = true;
                for (int r = 0; r < m.h && free; ++r)
                    for (const auto& [c0, c1] : m.runs[r])
                        if (row_sum(y + r, x + c0, x + c1) != 0) {
                            free = false;
                            break;
                        }
                if (free) return std::make_pair(y, x);
            }
        return std::nullopt;
    }

    // Places `keys` (largest UV area first) into the free space of `tile`; the ones that do not fit go to `left`.
    void pack_into(const TileKey& tile, std::vector<std::size_t> keys, std::vector<std::size_t>& left) {
        Grid occ = occupancy(tile);
        std::stable_sort(keys.begin(), keys.end(), [&](std::size_t a, std::size_t b) { return moving_[a].uv_area > moving_[b].uv_area; });
        const double scale = n_;
        for (std::size_t key : keys) {
            Moving& island = moving_[key];
            const std::vector<int> pre = row_prefix(occ);
            struct Best { int y, x, quarter; Vec2 lo; Mask mask; };
            std::optional<Best> best;
            for (int quarter = 0; quarter < 4; ++quarter) {
                Vec2 lo{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
                Vec2 hi{-lo.x, -lo.y};
                for (const auto& tri : island.shape)
                    for (const Vec2& p : tri) {
                        const Vec2 r = rotate(p, quarter);
                        lo = {std::min(lo.x, r.x), std::min(lo.y, r.y)};
                        hi = {std::max(hi.x, r.x), std::max(hi.y, r.y)};
                    }
                const double ex = std::ceil((hi.x - lo.x) * scale) + 2.0, ey = std::ceil((hi.y - lo.y) * scale) + 2.0;
                if (!(ex < n_ && ey < n_)) continue;
                Mask m;
                m.w = static_cast<int>(ex) + 1;
                m.h = static_cast<int>(ey) + 1;
                m.grid = Grid(m.w, m.h);
                for (const auto& tri : island.shape) {
                    std::array<Vec2, 3> q;
                    for (int k = 0; k < 3; ++k) {
                        const Vec2 r = rotate(tri[k], quarter);
                        q[k] = {(r.x - lo.x) * scale, (r.y - lo.y) * scale};
                    }
                    raster(m.grid, q);
                }
                m.runs.resize(m.h);
                for (int y = 0; y < m.h; ++y)
                    for (int x = 0; x < m.w;) {
                        if (!m.grid.at(x, y)) {
                            ++x;
                            continue;
                        }
                        int e = x;
                        while (e < m.w && m.grid.at(e, y)) ++e;
                        m.runs[y].push_back({x, e});
                        x = e;
                    }
                if (m.w > n_ || m.h > n_) continue;
                const auto found = search(pre, m);
                if (found && (!best || std::make_pair(found->first, found->second) < std::make_pair(best->y, best->x)))
                    best = Best{found->first, found->second, quarter, lo, std::move(m)};
            }
            if (!best) {
                left.push_back(key);
                continue;
            }
            // Occupy the placed island dilated by the gap.
            Grid padded(best->mask.w + 2 * gap_cells_, best->mask.h + 2 * gap_cells_);
            for (int y = 0; y < best->mask.h; ++y)
                for (int x = 0; x < best->mask.w; ++x)
                    if (best->mask.grid.at(x, y)) padded.at(x + gap_cells_, y + gap_cells_) = 1;
            dilate(padded, gap_cells_);
            for (int y = 0; y < padded.h; ++y)
                for (int x = 0; x < padded.w; ++x) {
                    const int gx = best->x - gap_cells_ + x, gy = best->y - gap_cells_ + y;
                    if (padded.at(x, y) && gx >= 0 && gy >= 0 && gx < n_ && gy < n_) occ.at(gx, gy) = 1;
                }
            const Vec2 offset{best->x / scale + tile.u, best->y / scale + tile.v};
            for (std::size_t f = 0; f < island.tris.size(); ++f) {
                for (int k = 0; k < 3; ++k) {
                    const Vec2 r = rotate(island.shape[f][k], best->quarter);
                    uv_[island.tris[f]][k] = {r.x - best->lo.x + offset.x, r.y - best->lo.y + offset.y};
                }
                pending_[island.tris[f]] = false;
            }
            island.placed = true;
        }
    }

    const UvRepairPackOptions& o_;
    const IndexedMesh& mesh_;
    std::vector<std::array<Vec2, 3>>& uv_;
    std::vector<Moving>& moving_;
    std::vector<bool> pending_;
    int n_{}, gap_cells_{}, border_cells_{};
};

double shape_area(const std::vector<std::array<Vec2, 3>>& shape) {
    double a = 0.0;
    for (const auto& q : shape) a += uv_area(q);
    return a;
}

// Jacobian sigma_min of a triangle's 3D -> pixel map, px/cm; 0 for degenerate geometry or UV.
double local_density_px_cm(const IndexedMesh& m, std::size_t t, const std::array<Vec2, 3>& q, double res) {
    const Vec3& p0 = m.positions[m.triangles[t][0]];
    const Vec3& p1 = m.positions[m.triangles[t][1]];
    const Vec3& p2 = m.positions[m.triangles[t][2]];
    const Vec3 e1{p1.x - p0.x, p1.y - p0.y, p1.z - p0.z}, e2{p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
    const double l1 = std::hypot(e1.x, e1.y, e1.z);
    if (!(l1 > 0.0)) return 0.0;
    const Vec3 x{e1.x / l1, e1.y / l1, e1.z / l1};
    const double bx = e2.x * x.x + e2.y * x.y + e2.z * x.z;
    const Vec3 r{e2.x - bx * x.x, e2.y - bx * x.y, e2.z - bx * x.z};
    const double by = std::hypot(r.x, r.y, r.z);
    if (!(by > 0.0)) return 0.0;
    // J * [[l1, bx], [0, by]] = [du1 du2] (pixels)
    const double du1x = (q[1].x - q[0].x) * res, du1y = (q[1].y - q[0].y) * res;
    const double du2x = (q[2].x - q[0].x) * res, du2y = (q[2].y - q[0].y) * res;
    const double a = du1x / l1, c = du1y / l1;
    const double b = (du2x - a * bx) / by, d = (du2y - c * bx) / by;
    const double e = a * a + b * b + c * c + d * d, det = std::abs(a * d - b * c);
    const double disc = std::sqrt(std::max(0.0, e * e - 4.0 * det * det));
    return std::sqrt(std::max(0.0, (e - disc) / 2.0)) / 100.0;
}

UvRepairVerification verify_layout(const IndexedMesh& m, const std::vector<bool>& moved, const UvRepairPackOptions& p, double floor,
                                   bool floor_on_all) {
    UvRepairVerification v;
    IndexedMesh view = m;
    if (p.tile_sets == TileSetMode::shared) std::fill(view.material_domain.begin(), view.material_domain.end(), 0u);
    InspectionOptions in;
    in.texture_width = in.texture_height = p.texture_resolution;
    in.density_floor_px_cm = floor;
    in.uv_area_epsilon = kUvAreaEpsilon;
    in.geometry_area_epsilon_m2 = kGeometryAreaEpsilon;
    in.max_overlap_candidates = std::max<std::uint64_t>(2000000, 256ull * m.triangles.size());
    const InspectionReport report = inspect_uv(to_soup(view), in);
    v.overlaps = report.overlaps.size();
    v.overlap_complete = report.overlap_complete;
    for (const FaceDiagnostic& f : report.faces)
        for (const std::string& issue : f.issues) {
            if (issue == "flipped_uv") ++v.flipped;
            else if (issue == "tile_straddle" || issue == "invalid_tile") ++v.tile_straddles;
            else if (issue == "degenerate_uv" && f.area_m2 > kGeometryAreaEpsilon) ++v.degenerate_uv;
        }
    UvIslandOptions io;
    io.texture_width = io.texture_height = p.texture_resolution;
    io.density_floor_px_cm = floor;
    io.padding_px = static_cast<double>(p.gap_px);
    io.gap_search_px = std::max(64.0, io.padding_px);
    io.max_padding_candidates = std::max<std::uint64_t>(io.max_padding_candidates, 256ull * m.triangles.size());
    const UvIslandReport islands = analyze_uv_islands(view, io);
    std::vector<bool> island_moved(islands.islands.size(), false);
    for (std::size_t i = 0; i < islands.islands.size(); ++i) {
        const UvIsland& isl = islands.islands[i];
        v.under_floor_area_m2 += isl.under_floor_area_m2;
        for (std::size_t t : isl.triangles) island_moved[i] = island_moved[i] || moved[t];
        if (island_moved[i]) v.under_floor_area_m2_moved += isl.under_floor_area_m2;
        if (isl.min_local_density_px_cm && (!v.min_local_density_px_cm || *isl.min_local_density_px_cm < *v.min_local_density_px_cm))
            v.min_local_density_px_cm = isl.min_local_density_px_cm;
    }
    for (const IslandGap& g : islands.close_pairs) v.close_pairs_moved += island_moved[g.first_island] || island_moved[g.second_island];
    v.padding_complete = islands.padding_complete;
    v.passed = v.overlaps == 0 && v.overlap_complete && v.flipped == 0 && v.tile_straddles == 0 && v.degenerate_uv == 0 &&
               (floor_on_all ? v.under_floor_area_m2 : v.under_floor_area_m2_moved) == 0.0 && v.close_pairs_moved == 0 &&
               v.padding_complete;
    return v;
}

using EdgeTris = std::unordered_map<std::uint64_t, std::vector<std::uint32_t>>;

EdgeTris edge_triangles(const IndexedMesh& m) {
    EdgeTris out;
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = m.triangles[t][k], b = m.triangles[t][(k + 1) % 3];
            if (a != b) out[edge_key(a, b)].push_back(t);
        }
    return out;
}

// The corner UV of triangle t at position index v.
const Vec2& uv_at(const IndexedMesh& m, const std::vector<std::array<Vec2, 3>>& uv, std::uint32_t t, std::uint32_t v) {
    for (int k = 0; k < 3; ++k)
        if (m.triangles[t][k] == v) return uv[t][k];
    throw std::logic_error("corner not in triangle");
}

bool near(const Vec2& a, const Vec2& b, double eps) { return std::abs(a.x - b.x) <= eps && std::abs(a.y - b.y) <= eps; }

} // namespace

UvFloorRepairResult repair_uv_density_floor(const IndexedMesh& mesh, const UvFloorRepairOptions& o) {
    validate_pack(o.pack);
    if (!std::isfinite(o.density_floor_px_cm) || !(o.density_floor_px_cm > 0.0)) throw std::invalid_argument("density_floor_px_cm must be positive and finite");
    if (!std::isfinite(o.floor_margin) || o.floor_margin < 1.0 || o.floor_margin > 2.0) throw std::invalid_argument("floor_margin must be within 1..2");
    if (!std::isfinite(o.max_scale) || o.max_scale < 1.0 || o.max_scale > 16.0) throw std::invalid_argument("max_scale must be within 1..16");
    validate_indexed(mesh, "mesh");
    if (!mesh.corner_uv) throw std::invalid_argument("mesh has no corner UVs");

    UvIslandOptions io;
    io.texture_width = io.texture_height = o.pack.texture_resolution;
    io.density_floor_px_cm = o.density_floor_px_cm;
    const UvIslandReport before = analyze_uv_islands(mesh, io);

    UvFloorRepairResult result;
    result.mesh = mesh;
    auto& uv = *result.mesh.corner_uv;
    const std::size_t count = mesh.triangles.size();
    result.islands_before = before.islands.size();
    for (const UvIsland& i : before.islands) result.under_floor_area_m2_before += i.under_floor_area_m2;
    const double target = o.density_floor_px_cm * o.floor_margin;

    // Local density per triangle: the Jacobian's worst direction (sigma_min / 100), positive-area geometry only.
    std::vector<double> local(count, -1.0);
    for (const UvTriangleDiagnostic& d : before.triangles) {
        if (d.degenerate_geometry) continue;
        if (d.degenerate_uv || !d.min_density_px_cm || !(*d.min_density_px_cm > 0.0)) ++result.unrepairable_triangles;
        else local[d.triangle] = *d.min_density_px_cm;
    }

    const EdgeTris edges = edge_triangles(mesh);
    std::vector<Moving> moving;
    const auto set_of = [&](std::size_t t) { return o.pack.tile_sets == TileSetMode::shared ? 0u : mesh.material_domain[t]; };
    const auto add_piece = [&](std::vector<std::uint32_t> tris, double scale) {
        Moving m;
        m.set = set_of(tris[0]);
        m.home = tile_of(uv[tris[0]], m.set);
        // Scaled about the mean of the corners, in the home tile's frame.
        Vec2 c{0.0, 0.0};
        for (std::uint32_t t : tris)
            for (const Vec2& p : uv[t]) c = {c.x + p.x - m.home->u, c.y + p.y - m.home->v};
        c = {c.x / (3.0 * tris.size()), c.y / (3.0 * tris.size())};
        for (std::uint32_t t : tris) {
            std::array<Vec2, 3> q;
            for (int k = 0; k < 3; ++k)
                q[k] = {c.x + (uv[t][k].x - m.home->u - c.x) * scale, c.y + (uv[t][k].y - m.home->v - c.y) * scale};
            m.shape.push_back(q);
        }
        m.tris = std::move(tris);
        m.uv_area = shape_area(m.shape);
        result.largest_scale = std::max(result.largest_scale, scale);
        moving.push_back(std::move(m));
    };

    for (const UvIsland& island : before.islands) {
        double low = std::numeric_limits<double>::infinity();
        for (std::size_t t : island.triangles)
            if (local[t] > 0.0) low = std::min(low, local[t]);
        if (!(low < target)) continue;  // no measurable triangle, or already at floor x margin
        const double need = target / low;
        const double scale = std::min(need, o.max_scale);
        result.capped_islands += need >= o.max_scale;
        // Triangles still under the floor at the island's scale leave it as single-triangle islands at the target.
        std::unordered_set<std::uint32_t> rest;
        for (std::size_t t : island.triangles) {
            if (local[t] > 0.0 && local[t] * scale < o.density_floor_px_cm) {
                add_piece({static_cast<std::uint32_t>(t)}, target / local[t]);
                ++result.detached_triangles;
            } else {
                rest.insert(static_cast<std::uint32_t>(t));
            }
        }
        // What is left splits into its edge-connected pieces (UVs equal across the shared edge).
        DisjointSet pieces(count);
        for (std::uint32_t t : rest)
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t a = mesh.triangles[t][k], b = mesh.triangles[t][(k + 1) % 3];
                if (a == b) continue;
                for (std::uint32_t n : edges.at(edge_key(a, b)))
                    if (n != t && rest.count(n) && near(uv_at(mesh, uv, t, a), uv_at(mesh, uv, n, a), kUvMatchEpsilon) &&
                        near(uv_at(mesh, uv, t, b), uv_at(mesh, uv, n, b), kUvMatchEpsilon))
                        pieces.join(t, n);
            }
        std::map<std::uint32_t, std::vector<std::uint32_t>> groups;
        for (std::size_t t : island.triangles)
            if (rest.count(static_cast<std::uint32_t>(t))) groups[pieces.find(static_cast<std::uint32_t>(t))].push_back(static_cast<std::uint32_t>(t));
        if (groups.size() > 1) result.charts_split += groups.size() - 1;
        for (auto& [root, tris] : groups) add_piece(std::move(tris), scale);
    }
    result.scaled_islands = moving.size();

    std::vector<bool> pending(count, false), moved(count, false);
    for (const Moving& m : moving)
        for (std::uint32_t t : m.tris) pending[t] = moved[t] = true;
    FreeSpacePacker packer(o.pack, mesh, uv, moving, pending);
    packer.run(result.new_tiles, result.overflow, result.unplaced);
    for (bool m : moved) result.moved_triangles += m;
    result.kept_triangles = count - result.moved_triangles;
    result.verification = verify_layout(result.mesh, moved, o.pack, o.density_floor_px_cm, true);
    result.passed = result.unplaced == 0 && result.unrepairable_triangles == 0 && result.verification.passed;
    return result;
}

UvRegionRepairResult repair_uv_changed_region(const IndexedMesh& mesh, const IndexedMesh& previous,
                                              const std::vector<std::uint32_t>& changed, const UvRegionRepairOptions& o) {
    validate_pack(o.pack);
    if (!std::isfinite(o.target_density_px_cm) || !(o.target_density_px_cm > 0.0)) throw std::invalid_argument("target_density_px_cm must be positive and finite");
    if (!std::isfinite(o.density_floor_px_cm) || !(o.density_floor_px_cm > 0.0)) throw std::invalid_argument("density_floor_px_cm must be positive and finite");
    if (o.density_floor_px_cm > o.target_density_px_cm) throw std::invalid_argument("density_floor_px_cm must not exceed target_density_px_cm");
    validate_indexed(mesh, "mesh");
    validate_indexed(previous, "previous");
    if (!previous.corner_uv) throw std::invalid_argument("previous has no corner UVs");
    const std::size_t count = mesh.triangles.size();
    std::vector<bool> is_changed(count, false);
    for (std::uint32_t t : changed) {
        if (t >= count) throw std::invalid_argument("changed triangle " + std::to_string(t) + " is out of range");
        is_changed[t] = true;
    }

    UvRegionRepairResult result;
    result.mesh = mesh;
    result.mesh.corner_uv.emplace(count);
    auto& uv = *result.mesh.corner_uv;
    const auto& prev_uv = *previous.corner_uv;

    // Kept triangles: the same positions in the same cyclic order and domain in `previous` give their UVs bitwise.
    const auto pos_key = [](const IndexedMesh& m, std::uint32_t t) {
        std::array<std::array<double, 3>, 3> p;
        for (int k = 0; k < 3; ++k) {
            const Vec3& v = m.positions[m.triangles[t][k]];
            p[k] = {v.x, v.y, v.z};
        }
        std::sort(p.begin(), p.end());
        return p;
    };
    std::map<std::array<std::array<double, 3>, 3>, std::vector<std::uint32_t>> by_positions;
    for (std::uint32_t p = 0; p < previous.triangles.size(); ++p) by_positions[pos_key(previous, p)].push_back(p);
    std::vector<bool> used(previous.triangles.size(), false);
    std::vector<std::uint32_t> match(count, UINT32_MAX);
    const auto same = [](const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    for (std::uint32_t t = 0; t < count; ++t) {
        if (is_changed[t]) continue;
        const auto it = by_positions.find(pos_key(mesh, t));
        if (it != by_positions.end())
            for (std::uint32_t p : it->second) {
                if (used[p] || previous.material_domain[p] != mesh.material_domain[t]) continue;
                for (int r = 0; r < 3 && match[t] == UINT32_MAX; ++r) {
                    bool ok = true;
                    for (int k = 0; k < 3 && ok; ++k)
                        ok = same(mesh.positions[mesh.triangles[t][k]], previous.positions[previous.triangles[p][(k + r) % 3]]);
                    if (!ok) continue;
                    match[t] = p;
                    used[p] = true;
                    for (int k = 0; k < 3; ++k) uv[t][k] = prev_uv[p][(k + r) % 3];
                }
                if (match[t] != UINT32_MAX) break;
            }
        if (match[t] == UINT32_MAX)
            throw std::invalid_argument("triangle " + std::to_string(t) + " is not listed as changed but has no identical triangle in previous");
    }

    // Islands of the kept triangles (edge-connected, equal corner UVs, same domain).
    const EdgeTris edges = edge_triangles(mesh);
    DisjointSet kept_sets(count);
    for (const auto& [key, tris] : edges)
        for (std::size_t i = 0; i < tris.size(); ++i)
            for (std::size_t j = i + 1; j < tris.size(); ++j) {
                const std::uint32_t a = tris[i], b = tris[j];
                if (is_changed[a] || is_changed[b] || mesh.material_domain[a] != mesh.material_domain[b]) continue;
                const std::uint32_t va = static_cast<std::uint32_t>(key >> 32), vb = static_cast<std::uint32_t>(key & 0xffffffffu);
                if (near(uv_at(mesh, uv, a, va), uv_at(mesh, uv, b, va), kUvMatchEpsilon) &&
                    near(uv_at(mesh, uv, a, vb), uv_at(mesh, uv, b, vb), kUvMatchEpsilon))
                    kept_sets.join(a, b);
            }
    // In `previous`, which position edges were interior to an island: two triangles share it with equal corner UVs.
    using PosEdge = std::array<std::array<double, 3>, 2>;
    const auto pos_edge = [](const Vec3& a, const Vec3& b) {
        PosEdge e{{{a.x, a.y, a.z}, {b.x, b.y, b.z}}};
        if (e[1] < e[0]) std::swap(e[0], e[1]);
        return e;
    };
    std::map<PosEdge, std::vector<std::pair<std::uint32_t, std::array<Vec2, 2>>>> prev_edges;
    for (std::uint32_t p = 0; p < previous.triangles.size(); ++p)
        for (int k = 0; k < 3; ++k) {
            const Vec3& a = previous.positions[previous.triangles[p][k]];
            const Vec3& b = previous.positions[previous.triangles[p][(k + 1) % 3]];
            const PosEdge e = pos_edge(a, b);
            const bool forward = e[0] == std::array<double, 3>{a.x, a.y, a.z};
            const Vec2 ua = prev_uv[p][k], ub = prev_uv[p][(k + 1) % 3];
            prev_edges[e].push_back({p, forward ? std::array<Vec2, 2>{ua, ub} : std::array<Vec2, 2>{ub, ua}});
        }
    const auto interior_in_previous = [&](std::uint32_t p, const Vec3& a, const Vec3& b) {
        const auto it = prev_edges.find(pos_edge(a, b));
        if (it == prev_edges.end()) return false;
        const std::array<Vec2, 2>* own = nullptr;
        for (const auto& [q, ends] : it->second)
            if (q == p) own = &ends;
        if (!own) return false;
        for (const auto& [q, ends] : it->second)
            if (q != p && near(ends[0], (*own)[0], kUvMatchEpsilon) && near(ends[1], (*own)[1], kUvMatchEpsilon)) return true;
        return false;
    };
    std::set<std::uint32_t> touched;  // kept-island roots
    for (std::uint32_t c = 0; c < count; ++c) {
        if (!is_changed[c]) continue;
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = mesh.triangles[c][k], b = mesh.triangles[c][(k + 1) % 3];
            if (a == b) continue;
            for (std::uint32_t t : edges.at(edge_key(a, b)))
                if (!is_changed[t] && interior_in_previous(match[t], mesh.positions[a], mesh.positions[b])) touched.insert(kept_sets.find(t));
        }
    }
    std::set<std::uint32_t> kept_roots;
    std::vector<bool> recharted(count, false);
    for (std::uint32_t t = 0; t < count; ++t) {
        if (is_changed[t]) {
            recharted[t] = true;
            ++result.changed_triangles;
            continue;
        }
        const std::uint32_t root = kept_sets.find(t);
        kept_roots.insert(root);
        recharted[t] = touched.count(root) > 0;
    }
    result.islands_moved = touched.size();
    result.islands_kept = kept_roots.size() - touched.size();

    std::vector<std::uint32_t> tris;
    for (std::uint32_t t = 0; t < count; ++t)
        if (recharted[t]) tris.push_back(t);
    result.recharted_triangles = tris.size();
    result.kept_triangles = count - tris.size();

    std::vector<Moving> moving;
    std::vector<std::uint32_t> degenerate;
    if (!tris.empty()) {
        UvChartOptions co;
        co.texture_resolution = o.pack.texture_resolution;
        co.padding_px = std::min<std::uint32_t>(o.pack.gap_px, o.pack.texture_resolution / 4 - 1);
        co.target_density_px_cm = o.target_density_px_cm;
        co.density_floor_px_cm = o.density_floor_px_cm;
        const std::vector<std::uint32_t> group = chart_groups(mesh, {});
        const CornerVertices cv = corner_vertices(mesh, {});
        // Charted at the target; raised together (at most 4 packings) until the least dense triangle reaches the floor.
        PackedSet packed;
        double applied = o.target_density_px_cm;
        for (std::uint32_t attempt = 0;; ++attempt) {
            packed = pack_subset(mesh, cv, tris, group, applied * (1.0 + kFloatMargin), co);
            result.applied_density_px_cm = applied;
            result.density_attempts = attempt + 1;
            double low = std::numeric_limits<double>::infinity();
            for (std::size_t f = 0; f < tris.size(); ++f)
                if (packed.chart[f] != kNoChart && triangle_area(mesh, tris[f]) > kGeometryAreaEpsilon)
                    low = std::min(low, local_density_px_cm(mesh, tris[f], packed.uv[f], o.pack.texture_resolution));
            if (!(low < o.density_floor_px_cm) || attempt + 1 >= 4 || !(low > 0.0)) break;
            applied *= o.density_floor_px_cm / low * (1.0 + kRaiseMargin);
        }
        std::map<std::uint32_t, std::size_t> chart_index;
        for (std::size_t f = 0; f < tris.size(); ++f) {
            const std::uint32_t t = tris[f];
            if (packed.chart[f] == kNoChart) {
                degenerate.push_back(t);
                continue;
            }
            const auto [it, inserted] = chart_index.try_emplace(packed.chart[f], moving.size());
            if (inserted) {
                Moving m;
                m.set = o.pack.tile_sets == TileSetMode::shared ? 0u : mesh.material_domain[t];
                moving.push_back(std::move(m));
            }
            Moving& m = moving[it->second];
            const TileKey atlas = tile_of(packed.uv[f], 0);
            std::array<Vec2, 3> q;
            for (int k = 0; k < 3; ++k) q[k] = {packed.uv[f][k].x - atlas.u, packed.uv[f][k].y - atlas.v};
            m.tris.push_back(t);
            m.shape.push_back(q);
            // Home: the tile the first re-charted kept triangle of this chart occupied in the previous layout.
            if (!m.home && !is_changed[t]) m.home = tile_of(uv[t], m.set);
        }
        // An atlas chart's triangles share one atlas tile; keep each shape in that tile's frame.
        for (Moving& m : moving) m.uv_area = shape_area(m.shape);
    }
    result.new_charts = moving.size();

    std::vector<bool> pending(count, false);
    for (std::uint32_t t : tris) pending[t] = true;
    std::size_t overflow = 0;
    FreeSpacePacker packer(o.pack, result.mesh, uv, moving, pending);
    packer.run(result.new_tiles, overflow, result.unplaced);

    // Zero-area faces xatlas leaves uncharted collapse onto a placed corner at one of their positions.
    for (std::uint32_t t : degenerate) {
        ++result.degenerate_faces;
        const double border = static_cast<double>(o.pack.border_px) / o.pack.texture_resolution;
        Vec2 point{border, border};
        bool found = false;
        for (int k = 0; k < 3 && !found; ++k) {
            const std::uint32_t v = mesh.triangles[t][k];
            for (std::uint32_t n = 0; n < count && !found; ++n) {
                if (n == t || std::find(degenerate.begin(), degenerate.end(), n) != degenerate.end()) continue;
                for (int j = 0; j < 3 && !found; ++j)
                    if (mesh.triangles[n][j] == v) {
                        point = uv[n][j];
                        found = true;
                    }
            }
        }
        uv[t] = {point, point, point};
    }

    result.verification = verify_layout(result.mesh, recharted, o.pack, o.density_floor_px_cm, false);
    result.passed = result.unplaced == 0 && result.verification.passed;
    return result;
}


// ---- Composed charts and local floor ----

namespace {

UvIslandReport analyze_density(const IndexedMesh& mesh, std::uint32_t resolution, double floor_px_cm) {
    UvIslandOptions io;
    io.texture_width = io.texture_height = resolution;
    io.density_floor_px_cm = floor_px_cm;
    io.max_padding_candidates = std::max<std::uint64_t>(io.max_padding_candidates, 256ull * mesh.triangles.size());
    return analyze_uv_islands(mesh, io);
}

std::vector<UvDomainDensity> domain_density(const IndexedMesh& mesh, const UvIslandReport& report, double resolution) {
    struct Acc {
        UvDomainDensity d;
        double texels{};
        std::vector<std::pair<double, double>> aniso;  // (anisotropy, area)
    };
    std::map<std::uint32_t, Acc> by_domain;
    const auto lower = [](std::optional<double>& slot, double value) {
        if (!slot || value < *slot) slot = value;
    };
    for (const UvTriangleDiagnostic& t : report.triangles) {
        if (t.degenerate_geometry) continue;
        Acc& a = by_domain[mesh.material_domain[t.triangle]];
        a.d.material_domain = mesh.material_domain[t.triangle];
        ++a.d.triangles;
        a.d.area_m2 += t.area_m2;
        a.texels += std::abs(t.signed_uv_area);
        if (t.area_density_px_cm) lower(a.d.min_area_density_px_cm, *t.area_density_px_cm);
        lower(a.d.min_local_density_px_cm, t.min_density_px_cm.value_or(0.0));
        if (t.under_floor) {
            ++a.d.under_floor_triangles;
            a.d.under_floor_area_m2 += t.area_m2;
        }
        if (t.anisotropy) a.aniso.emplace_back(*t.anisotropy, t.area_m2);
    }
    std::vector<UvDomainDensity> out;
    for (auto& [domain, a] : by_domain) {
        if (a.d.area_m2 > 0.0) a.d.mean_area_density_px_cm = std::sqrt(a.texels / a.d.area_m2) * resolution / 100.0;
        std::sort(a.aniso.begin(), a.aniso.end());
        double total = 0.0, running = 0.0;
        for (const auto& entry : a.aniso) total += entry.second;
        for (const auto& entry : a.aniso) {
            running += entry.second;
            if (running >= 0.9 * total) {
                a.d.anisotropy_p90 = entry.first;
                break;
            }
        }
        out.push_back(a.d);
    }
    return out;
}

} // namespace

std::vector<UvDomainDensity> measure_uv_domain_density(const IndexedMesh& mesh, std::uint32_t resolution, double floor_px_cm) {
    return domain_density(mesh, analyze_density(mesh, resolution, floor_px_cm), resolution);
}

UvChartsFloorResult generate_uv_charts_floor(const IndexedMesh& mesh, const UvChartOptions& charts, const UvFloorRepairOptions& repair,
                                             double max_stretch_p90) {
    if (!std::isfinite(max_stretch_p90) || max_stretch_p90 < 1.0) throw std::invalid_argument("max_stretch_p90 must be finite and >= 1");
    if (repair.pack.texture_resolution != charts.texture_resolution || repair.pack.tile_sets != charts.tile_sets ||
        repair.density_floor_px_cm != charts.density_floor_px_cm)
        throw std::invalid_argument("the floor repair must use the charts' texture_resolution, tile sets and density floor");
    UvChartsFloorResult result;
    result.charts = generate_uv_charts(mesh, charts);
    const double res = charts.texture_resolution, floor = charts.density_floor_px_cm;
    const UvIslandReport before = analyze_density(result.charts.mesh, charts.texture_resolution, floor);
    result.before = domain_density(result.charts.mesh, before, res);
    for (const UvDomainDensity& d : result.before) result.under_floor_triangles_before += d.under_floor_triangles;
    if (!result.charts.complete) {
        result.mesh = result.charts.mesh;
        result.after = result.before;
        result.under_floor_triangles_after = result.under_floor_triangles_before;
        result.refusal = "charts incomplete: " + result.charts.incomplete_reason;
        return result;
    }
    result.repair = repair_uv_density_floor(result.charts.mesh, repair);
    result.mesh = result.repair->mesh;
    const UvIslandReport after = analyze_density(result.mesh, charts.texture_resolution, floor);
    result.after = domain_density(result.mesh, after, res);
    for (const UvDomainDensity& d : result.after) {
        result.under_floor_triangles_after += d.under_floor_triangles;
        if (d.min_local_density_px_cm && (!result.min_local_density_px_cm || *d.min_local_density_px_cm < *result.min_local_density_px_cm))
            result.min_local_density_px_cm = d.min_local_density_px_cm;
        if (d.anisotropy_p90) {
            if (!result.max_anisotropy_p90 || *d.anisotropy_p90 > *result.max_anisotropy_p90) result.max_anisotropy_p90 = d.anisotropy_p90;
            result.domains_over_stretch += *d.anisotropy_p90 > max_stretch_p90;
        }
    }
    for (std::size_t t = 0; t < before.triangles.size(); ++t)
        result.fixed_triangles += before.triangles[t].under_floor && !after.triangles[t].under_floor;
    if (result.min_local_density_px_cm && *result.min_local_density_px_cm < floor) result.shortfall_px_cm = floor - *result.min_local_density_px_cm;

    // Final tiles, as uv.charts reports them: triangles, islands and occupancy per (tile set, UDIM).
    std::map<TileKey, UvTileStats> tiles;
    std::map<TileKey, std::set<std::size_t>> tile_islands;
    for (std::size_t t = 0; t < result.mesh.triangles.size(); ++t) {
        const auto& q = (*result.mesh.corner_uv)[t];
        const TileKey key = tile_of(q, charts.tile_sets == TileSetMode::shared ? 0u : result.mesh.material_domain[t]);
        UvTileStats& s = tiles[key];
        s.tile_set = key.set;
        s.udim = key.udim();
        ++s.triangle_count;
        s.occupancy += uv_area(q);
        tile_islands[key].insert(after.triangles[t].island);
    }
    std::map<std::uint32_t, std::uint32_t> per_set;
    for (auto& [key, s] : tiles) {
        s.chart_count = static_cast<std::uint32_t>(tile_islands[key].size());
        result.tiles.push_back(s);
        ++per_set[key.set];
    }
    std::sort(result.tiles.begin(), result.tiles.end(),
              [](const UvTileStats& a, const UvTileStats& b) { return std::tie(a.tile_set, a.udim) < std::tie(b.tile_set, b.udim); });
    for (const auto& [set, n] : per_set) result.sets_over_tile_limit += n > charts.max_tiles_per_set;

    const UvFloorRepairResult& r = *result.repair;
    std::string why;
    if (r.unplaced) why += std::to_string(r.unplaced) + " island(s) found no free space within max_new_tiles; ";
    if (r.unrepairable_triangles) why += std::to_string(r.unrepairable_triangles) + " triangle(s) with zero UV area; ";
    if (result.under_floor_triangles_after)
        why += std::to_string(result.under_floor_triangles_after) + " triangle(s) still under the local floor (shortfall " +
               std::to_string(result.shortfall_px_cm) + " px/cm); ";
    if (!r.verification.passed) why += "layout verification failed; ";
    if (result.sets_over_tile_limit) why += std::to_string(result.sets_over_tile_limit) + " tile set(s) exceed max_tiles_per_set; ";
    if (result.domains_over_stretch)
        why += std::to_string(result.domains_over_stretch) + " material domain(s) over the stretch limit (anisotropy p90 " +
               std::to_string(*result.max_anisotropy_p90) + " > " + std::to_string(max_stretch_p90) + "); ";
    if (!r.passed && why.empty()) why = "floor repair failed; ";
    if (!why.empty()) result.refusal = why.substr(0, why.size() - 2);
    result.passed = result.refusal.empty();
    return result;
}

} // namespace uzasset
