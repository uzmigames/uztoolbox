#pragma once
// UV island connectivity and pixel-space diagnostics on an IndexedMesh: per-triangle Jacobian (singular values,
// anisotropy, direction-wise minimum density), flips and folds, per-island tiles/areas/densities, and the padding
// between boundary edges of different islands per UDIM tile and material domain.
#include "uzasset/indexed_mesh.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace uzasset {

struct UvIslandOptions {
    std::uint32_t texture_width{4096};
    std::uint32_t texture_height{4096};
    double uv_match_epsilon{1e-7};            // corner UVs equal across a shared edge (UV units, per axis)
    double uv_area_epsilon{1e-12};            // |signed UV area| at or below this is degenerate
    double geometry_area_epsilon_m2{1e-14};   // 3D area at or below this is degenerate (no Jacobian)
    double tile_epsilon{1e-7};                // a UV within this of a tile line does not enter the next tile
    double density_floor_px_cm{30.0};         // local floor applied to the minimum singular value
    double padding_px{16.0};                  // island pairs closer than this are reported (>= 0)
    double gap_search_px{64.0};               // distances are measured exactly up to this radius (>= padding_px, > 0)
    std::uint64_t max_padding_candidates{2000000}; // bound on segment-pair tests; exceeding it marks padding incomplete
};

struct UvTriangleDiagnostic {
    std::size_t triangle{};
    std::size_t island{};
    double area_m2{};
    double signed_uv_area{};                       // UV units^2, positive = counter-clockwise
    std::optional<double> sigma_max_px_m;          // Jacobian singular values, pixels per metre (3D -> pixel)
    std::optional<double> sigma_min_px_m;
    std::optional<double> anisotropy;              // sigma_max / sigma_min; absent when sigma_min is 0
    std::optional<double> min_density_px_cm;       // sigma_min / 100: the worst direction
    std::optional<double> area_density_px_cm;      // sqrt(sigma_max * sigma_min) / 100 = sqrt(uv_area*W*H/area)/100
    bool degenerate_geometry{};
    bool degenerate_uv{};
    bool flipped{};       // signed UV area below -uv_area_epsilon
    bool folded{};        // an island neighbour across a shared edge lies on the same UV side of that edge
    bool under_floor{};   // min_density_px_cm below density_floor_px_cm
};

struct UvIsland {
    std::uint32_t material_domain{};
    std::vector<std::size_t> triangles;            // ascending
    std::vector<int> udims;                        // ascending valid tiles touched (1001 + u + 10 v)
    bool crosses_tile_boundary{};                  // touches more than one tile
    bool invalid_tile{};                           // a triangle outside u 0..10, v >= 0 or spanning > 100 tiles
                                                   // (its edges are left out of the padding measurement)
    double uv_area{};                              // sum of |signed UV area|
    double area_m2{};
    std::optional<double> mean_density_px_cm;      // sqrt(uv_area * W * H / area_m2) / 100
    std::optional<double> min_local_density_px_cm; // minimum over triangles of sigma_min / 100
    std::optional<double> max_anisotropy;          // over triangles with sigma_min > 0
    double under_floor_area_m2{};
    std::size_t flipped_triangles{};
    std::size_t folded_triangles{};
    std::size_t degenerate_uv_triangles{};
    std::optional<double> tile_border_distance_px; // single valid tile only: closest corner to the tile border
};

struct IslandGap {
    std::uint32_t material_domain{};
    int udim{};
    std::size_t first_island{}, second_island{};   // first < second
    double distance_px{};                          // exact minimum boundary-edge distance in that tile
};

struct TilePadding {
    std::uint32_t material_domain{};
    int udim{};
    std::size_t islands{};                         // islands with boundary edges in this tile and domain
    std::optional<IslandGap> closest;              // absent when no two islands are within gap_search_px
};

struct UvIslandReport {
    std::vector<UvTriangleDiagnostic> triangles;   // one per mesh triangle, same order
    std::vector<UvIsland> islands;                 // ordered by smallest triangle id
    std::vector<TilePadding> tile_padding;         // ordered by (material_domain, udim)
    std::vector<IslandGap> close_pairs;            // distance_px < padding_px, ordered by (domain, udim, pair)
    bool padding_complete{true};
    std::uint64_t padding_candidates{};
};

// Islands: triangles joined across a manifold position edge (edge_neighbors) whose corner UVs match at both ends
// within uv_match_epsilon and whose material_domain is equal. Throws std::invalid_argument for invalid options,
// an empty mesh, missing corner UVs, inconsistent array sizes, out-of-range indices or nonfinite values.
UvIslandReport analyze_uv_islands(const IndexedMesh& mesh, const UvIslandOptions& options = {});

} // namespace uzasset
