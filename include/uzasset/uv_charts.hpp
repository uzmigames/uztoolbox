#pragma once
// Automatic UV charts (pinned xatlas) and UDIM packing at a physical texel density target.
// Positions are never changed; only corner UVs are produced.
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

enum class TileSetMode {
    shared,               // every material domain packs into one set of tiles 1001, 1002, ...
    per_material_domain,  // each material domain is its own texture set and starts at tile 1001
};

inline constexpr std::uint32_t kNoChart = UINT32_MAX; // triangle_chart of a zero-area face xatlas leaves uncharted

struct UvChartOptions {
    std::uint32_t texture_resolution{4096};  // square tile, texels per side
    std::uint32_t padding_px{16};            // minimum gap between charts in texels; half of it stays at tile borders
    double target_density_px_cm{30.0};       // every chart is scaled to this physical density (area-weighted)
    double density_floor_px_cm{30.0};        // no triangle may end below it; must be <= target
    TileSetMode tile_sets{TileSetMode::shared};
    // Caller-locked cuts as welded position index pairs (either order). Each must be an edge of the mesh. Every locked
    // edge is cut, also an open cut that does not split its region (a sleeve seam): the corners on each side of the
    // locked edges become separate chart vertices before charting.
    std::vector<std::array<std::uint32_t, 2>> locked_seam_edges;
    std::uint32_t max_tiles_per_set{100};    // bounded packing: more tiles than this makes the result incomplete
    std::uint32_t max_density_attempts{4};   // global density raises allowed to lift distorted triangles to the floor
    bool brute_force_packing{false};         // exhaustive chart placement: tighter, slower
};

struct UvTileStats {
    std::uint32_t tile_set{};       // material domain in per_material_domain mode, 0 in shared mode
    int udim{};
    std::uint32_t chart_count{};
    std::uint32_t triangle_count{};
    double occupancy{};             // summed UV triangle area inside the tile (tile area = 1)
};

struct UvChartVerification {
    std::size_t overlaps{};                // same-tile UV overlaps (all domains together in shared mode)
    bool overlap_complete{true};
    std::size_t flipped{};
    std::size_t tile_straddles{};
    std::size_t degenerate_uv{};           // zero UV area on charted triangles
    std::size_t degenerate_faces{};        // faces xatlas leaves uncharted (area <= 1.2e-11 m2), collapsed to one UV point
    double under_floor_area_m2{};
    std::size_t locked_edges_uncut{};      // locked seams whose two sides still share UVs
    bool passed{};
};

struct UvChartResult {
    IndexedMesh mesh;                          // copy of the input, positions untouched, new corner UVs
    std::vector<std::uint32_t> triangle_chart; // global chart id per triangle, kNoChart for degenerate faces
    std::uint32_t chart_count{};
    std::vector<UvTileStats> tiles;            // ordered by tile set, then UDIM
    double applied_density_px_cm{};            // density the charts were scaled to (>= target)
    std::uint32_t density_attempts{};          // packings at distinct densities (1 = target was enough)
    std::uint32_t split_rounds{};              // rounds that split charts too large for one tile (flat regions)
    double min_density_px_cm{};
    double mean_density_px_cm{};               // sqrt(total texel area / total surface area), px/cm
    UvChartVerification verification;
    bool complete{};
    std::string incomplete_reason;             // empty when complete
};

// Throws std::invalid_argument for invalid options or input (empty mesh, bad locked edge) and
// std::runtime_error when xatlas rejects the mesh. Deterministic for identical input and options.
UvChartResult generate_uv_charts(const IndexedMesh& mesh, const UvChartOptions& options = {});

// ---- Repairs of an existing layout: islands move into the free space of their tiles, every other island keeps its
// UVs bitwise. Free-space packing (port of Pipeline/uv/uv_free_space_pack.py): conservative raster occupancy of the
// locked islands at cell_px, dilated by the gap with a square structuring element, tile border reserved; each moving
// island, largest first, tries the 4 proper rotations and takes the lowest row, then leftmost free position.
struct UvRepairPackOptions {
    std::uint32_t texture_resolution{4096};
    std::uint32_t gap_px{18};       // minimum gap from a moved island to any other island, texels
    std::uint32_t border_px{10};    // reserved at the tile borders, texels
    std::uint32_t cell_px{4};       // occupancy cell, texels (4: a 1024 grid at 4096)
    TileSetMode tile_sets{TileSetMode::shared};  // shared: every domain avoids every other in a tile
    std::uint32_t max_new_tiles{3}; // islands that fit no existing tile open at most this many tiles after the last
};

struct UvRepairVerification {
    std::size_t overlaps{};
    bool overlap_complete{true};
    std::size_t flipped{};
    std::size_t tile_straddles{};
    std::size_t degenerate_uv{};             // zero UV area on positive-area geometry
    double under_floor_area_m2{};            // local density: Jacobian sigma_min under the floor (uv_islands)
    double under_floor_area_m2_moved{};      // the same over moved islands (the region repair gates on this only)
    std::optional<double> min_local_density_px_cm;
    std::size_t close_pairs_moved{};         // island pairs closer than gap_px with a moved island among them
    bool padding_complete{true};
    bool passed{};
};

struct UvFloorRepairOptions {
    UvRepairPackOptions pack;
    double density_floor_px_cm{30.0};
    double floor_margin{1.02};  // islands are lifted to floor x margin
    double max_scale{1.3};      // island scale cap; triangles still under the floor at the cap are detached
};

struct UvFloorRepairResult {
    IndexedMesh mesh;                     // positions untouched; moved islands get new UVs, the rest are bitwise kept
    std::size_t islands_before{};
    std::size_t scaled_islands{};         // islands moved (scaled pieces and detached triangles)
    std::size_t capped_islands{};         // held at max_scale
    double largest_scale{1.0};
    std::size_t detached_triangles{};     // single-triangle islands scaled to floor x margin
    std::size_t charts_split{};           // extra edge-connected pieces after detachment
    std::size_t unrepairable_triangles{}; // positive area but zero UV area: no scale lifts them
    std::size_t overflow{};               // islands that did not fit their own tile
    std::vector<int> new_tiles;           // UDIMs opened after the last tile of their tile set
    std::size_t unplaced{};
    std::size_t moved_triangles{}, kept_triangles{};
    double under_floor_area_m2_before{};
    UvRepairVerification verification;
    bool passed{};                        // nothing unplaced, no surface under the floor, verification clean
};

// Local density floor repair (port of Pipeline/uv/uv_local_floor_blender.py). Requires corner UVs. An island whose
// least dense positive-area triangle (Jacobian sigma_min) is under floor x margin is scaled about its centre until it
// reaches it, at most max_scale; triangles still under the floor become single-triangle islands scaled to the target;
// the rest of such a chart is split into edge-connected pieces. Moved islands are packed into their own tile, then
// the two emptiest tiles, then up to max_new_tiles new tiles. Throws std::invalid_argument for invalid options/input.
UvFloorRepairResult repair_uv_density_floor(const IndexedMesh& mesh, const UvFloorRepairOptions& options = {});

struct UvRegionRepairOptions {
    UvRepairPackOptions pack;
    double target_density_px_cm{30.0};  // re-charted islands are charted at this density
    double density_floor_px_cm{30.0};   // verification floor; must not exceed the target
};

struct UvRegionRepairResult {
    IndexedMesh mesh;                     // the new mesh with corner UVs
    std::size_t changed_triangles{};
    std::size_t recharted_triangles{};    // changed triangles plus the islands touching them
    std::size_t kept_triangles{};         // UVs copied bitwise from the previous layout
    std::size_t islands_kept{};           // previous islands left in place
    std::size_t islands_moved{};          // previous islands re-charted because a changed triangle touched them
    std::size_t new_charts{};
    double applied_density_px_cm{};       // density of the re-charted islands (raised from the target if needed)
    std::uint32_t density_attempts{};
    std::size_t degenerate_faces{};       // zero-area faces collapsed to one UV point
    std::vector<int> new_tiles;
    std::size_t unplaced{};
    UvRepairVerification verification;
    bool passed{};
};

// Changed-region repair. `previous` is the charted layout (corner UVs required); `mesh` is the edited geometry in the
// same metre frame. Every triangle of `mesh` not listed in `changed` must have a triangle of `previous` with the same
// three positions in the same cyclic order and the same material domain: it keeps those UVs bitwise. A kept island
// that continued (in `previous`) across an edge now shared with a changed triangle is re-charted with the changed
// triangles (xatlas at the target density) and packed into free space; all other islands stay. Throws
// std::invalid_argument for invalid options, an index out of range or an unlisted triangle without a match.
UvRegionRepairResult repair_uv_changed_region(const IndexedMesh& mesh, const IndexedMesh& previous,
                                              const std::vector<std::uint32_t>& changed,
                                              const UvRegionRepairOptions& options = {});

// ---- Composed charts and local floor: uv.charts gates its floor on area density, so a chart may hold triangles under
// the local (Jacobian sigma_min) floor; the floor repair then lifts them on the same layout in memory.
struct UvDomainDensity {
    std::uint32_t material_domain{};
    std::size_t triangles{};                     // positive-area triangles measured
    double area_m2{};
    std::optional<double> mean_area_density_px_cm;  // sqrt(texel area / surface area) / 100
    std::optional<double> min_area_density_px_cm;   // per triangle sqrt(sigma_max * sigma_min) / 100
    std::optional<double> min_local_density_px_cm; // per triangle sigma_min / 100
    std::size_t under_floor_triangles{};         // local density under the floor
    double under_floor_area_m2{};
    std::optional<double> anisotropy_p90;        // area-weighted over triangles with sigma_min > 0
};

// Per material domain density of a layout (analyze_uv_islands Jacobian at `resolution`), ordered by domain.
std::vector<UvDomainDensity> measure_uv_domain_density(const IndexedMesh& mesh, std::uint32_t resolution, double floor_px_cm);

struct UvChartsFloorResult {
    UvChartResult charts;                        // the uv.charts layout and its area-density verification
    std::optional<UvFloorRepairResult> repair;   // absent when the charts were incomplete
    IndexedMesh mesh;                            // final layout (the charts' when the repair did not run)
    std::vector<UvDomainDensity> before, after;  // charts layout, final layout
    std::size_t under_floor_triangles_before{};
    std::size_t under_floor_triangles_after{};
    std::size_t fixed_triangles{};               // under the floor before, at or above it after
    std::vector<UvTileStats> tiles;              // final tiles, ordered by tile set, then UDIM
    std::size_t sets_over_tile_limit{};          // tile sets holding more than max_tiles_per_set tiles
    std::optional<double> min_local_density_px_cm;  // final layout
    double shortfall_px_cm{};                    // floor minus the final minimum local density when under it, else 0
    std::size_t domains_over_stretch{};          // final domains whose anisotropy p90 exceeds max_stretch_p90
    std::optional<double> max_anisotropy_p90;    // largest final per-domain anisotropy p90
    bool passed{};
    std::string refusal;                         // empty when passed
};

// uv.charts, then repair_uv_density_floor on its result. The repair packs at the charts' resolution, tile-set mode
// and density floor (`repair.pack.texture_resolution`, `repair.pack.tile_sets` and `repair.density_floor_px_cm` must
// equal the chart options'). Passes only when the charts are complete, the repair passes (local floor on every
// triangle, no overlap, flip, straddle or close moved pair, nothing unplaced), no tile set exceeds max_tiles_per_set
// and no material domain's final area-weighted anisotropy p90 exceeds max_stretch_p90 (>= 1, finite). Throws
// std::invalid_argument for invalid or inconsistent options. Deterministic.
UvChartsFloorResult generate_uv_charts_floor(const IndexedMesh& mesh, const UvChartOptions& charts, const UvFloorRepairOptions& repair,
                                             double max_stretch_p90 = 1.3);

} // namespace uzasset
