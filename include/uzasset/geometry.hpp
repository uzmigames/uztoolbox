#pragma once
// Geometry validation, non-destructive simplification with protected attributes and measured LOD chains.
// Every operation reads an IndexedMesh and never modifies it; results are new meshes plus measured reports.
#include "uzasset/indexed_mesh.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace uzasset {

struct Aabb {
    Vec3 min{}, max{};
};

struct ValidationOptions {
    double zero_area_epsilon_m2{1e-14};       // a triangle with distinct indices and area <= this is degenerate
    bool self_intersections{false};           // run the optional self-intersection search
    std::size_t max_intersection_pairs{2'000'000}; // narrow-phase budget; exceeding it marks the count incomplete
};

struct ComponentInfo {
    std::uint32_t first_triangle{};  // lowest triangle index of the component; components are ordered by it
    std::size_t triangles{};
    std::size_t vertices{};
    double area_m2{};
};

struct ValidationReport {
    std::size_t triangles{};
    std::size_t vertices{};              // positions in the mesh
    std::size_t referenced_vertices{};   // positions used by at least one triangle
    std::vector<ComponentInfo> components; // connected through shared position indices
    std::size_t repeated_index_triangles{}; // a position index used twice in one triangle
    std::size_t zero_area_triangles{};      // distinct indices but area <= zero_area_epsilon_m2
    std::size_t edges{};                    // undirected position edges of non-repeated corners
    std::size_t boundary_edges{};           // used by one triangle
    std::size_t non_manifold_edges{};       // used by three or more triangles
    std::size_t inconsistent_winding_edges{}; // used by two triangles that traverse it in the same direction
    Aabb bounds{};                          // of referenced positions; zero box for an empty mesh
    double surface_area_m2{};
    bool self_intersections_checked{false};
    std::size_t self_intersecting_pairs{};  // triangle pairs sharing no position index that intersect or touch
    std::size_t intersection_pairs_tested{};
    bool self_intersections_incomplete{false}; // the pair budget ran out; the count is a lower bound
};

// Throws std::invalid_argument on out-of-range indices, nonfinite positions, mismatched per-triangle arrays or
// invalid options.
ValidationReport validate(const IndexedMesh& mesh, const ValidationOptions& options = {});

// Connected component of every triangle (position connectivity), numbered in order of first triangle.
std::vector<std::uint32_t> triangle_components(const IndexedMesh& mesh);

enum class SeamPolicy {
    CollapseAlong, // seam and material-boundary vertices may only collapse onto neighbours on the same seam
    Lock,          // seam and material-boundary vertices never move
};

struct SimplifyOptions {
    std::size_t target_triangles{0};  // when nonzero it wins over target_ratio; must not exceed the source count
    double target_ratio{1.0};         // (0, 1], used when target_triangles is 0
    double max_error_m{std::numeric_limits<double>::infinity()}; // simplifier error bound in metres (> 0)
    double uv_weight{1.0};            // weight of corner UVs in the simplifier error metric (>= 0)
    bool lock_borders{true};          // open borders never move
    SeamPolicy seams{SeamPolicy::CollapseAlong};
    // UV legality guard (meshes with corner UVs; uv_texture_px 0 = off). The simplifier only weighs UVs in its error, so
    // its connectivity can build near-line or zero-area UV triangles from unchanged source corners. With the guard, every
    // triangle the simplifier rebuilt (not a source triangle) must turn the way its oriented corners agree on (a render
    // vertex is oriented when all its incident source triangles with UV area turn one way; mirrored charts touching at a
    // shared vertex leave it unoriented, so it never votes, and a rebuilt triangle without an agreeing oriented corner is
    // refused), keep a |UV area| above uv_area_epsilon and a local density (Jacobian sigma_min / 100, the uv.islands
    // definition) of at least uv_density_floor_px_cm at uv_texture_px x uv_texture_px; an illegal one locks its corners
    // and their source 1-ring (the bounds-doubling lock when nothing there is left to lock) and the simplifier reruns
    // from the original, so the target may then be missed (target_met false). Corner UVs are always copied unchanged
    // from source corners.
    std::uint32_t uv_texture_px{0};
    double uv_density_floor_px_cm{1.0};  // > 0
    double uv_area_epsilon{1e-12};       // > 0, UV units squared
};

inline constexpr std::uint32_t kNoSourceTriangle = 0xffffffffu;

struct SimplifyResult {
    // Positions are an exact subset of the source positions; corner UVs and materials are copied from source
    // corners. source_triangle carries the source's value for a triangle whose three corners are unchanged and
    // kNoSourceTriangle for a triangle the simplifier rebuilt.
    IndexedMesh mesh;
    std::size_t source_triangles{};
    std::size_t target_triangles{};
    std::size_t result_triangles{};
    bool target_met{};
    double simplifier_error_m{};          // meshoptimizer's own error estimate, not a measured distance
    std::vector<std::uint32_t> locked_components; // source components fully locked because they would vanish
    std::size_t locked_positions{};       // source positions locked around non-manifold edges the simplifier created
                                          // and around pieces it pinched off a source component
    std::size_t relocked_split_pieces{};  // pinched-off pieces found (all rounds); 0 in the result when it converged
    std::size_t passes{};                 // simplifier runs (1 + one per lock round: vanishing components or
                                          // created non-manifold edges)
    std::size_t dropped_fin_pairs{};      // back-to-back triangle pairs the simplifier created and simplify removed
                                          // (last pass); pairs already in the source are kept
    std::size_t uv_illegal_candidates{};  // rebuilt triangles the UV legality guard rejected, summed over all passes
    std::size_t uv_illegal_in_result{};   // rejected triangles left in the returned mesh: 0 whenever the loop ends (the
                                          // locks stop growing only on a pass without one, and with every position locked
                                          // nothing is rebuilt); the operations still gate it on its own
    std::size_t uv_unoriented_vertices{}; // source render vertices without one chart orientation (mirrored charts
                                          // touching there, or no UV area): they never vote (guard on only)
};

// Throws std::invalid_argument on invalid options or input.
SimplifyResult simplify(const IndexedMesh& mesh, const SimplifyOptions& options);

struct DistanceStats {
    std::size_t samples{};
    double max_m{}, p95_m{}, mean_m{};
};

// Two-sided distance: points sampled on each surface (every referenced vertex plus area-weighted deterministic
// samples) against the nearest triangle of the other surface.
struct SurfaceDistance {
    DistanceStats a_to_b, b_to_a;
    std::size_t samples{};  // both directions
    double max_m{};         // symmetric Hausdorff estimate
    double p95_m{};         // over both directions' samples
};

// Throws std::invalid_argument when a mesh has no positive-area triangle or samples_per_side is 0.
SurfaceDistance surface_distance(const IndexedMesh& a, const IndexedMesh& b, std::size_t samples_per_side = 20000,
                                 std::uint64_t seed = 0x5eed5eedu);

// For every point the distance to the nearest point of the surface. Throws std::invalid_argument for a surface without a
// positive-area triangle and for a nonfinite point.
std::vector<double> distances_to_surface(const std::vector<Vec3>& points, const IndexedMesh& surface);

struct LodOptions {
    std::vector<double> ratios;        // strictly decreasing, each in (0, 1]
    SimplifyOptions simplify;          // target_triangles and target_ratio are ignored; each level uses its ratio
    std::size_t samples_per_side{20000};
    std::uint64_t seed{0x5eed5eedu};
};

struct LodLevel {
    double ratio{};
    SimplifyResult result;   // simplified from the previous level (cascade); ratio 1.0 is an exact copy
    SurfaceDistance error;   // measured against the original source
};

struct LodChain {
    std::size_t source_triangles{};
    std::vector<LodLevel> levels;
    bool error_non_decreasing{};  // max and p95 never decrease along the chain
};

// Throws std::invalid_argument on invalid options or input.
LodChain build_lod_chain(const IndexedMesh& mesh, const LodOptions& options);

// ---- Defect comparisons shared by the geometry operations (reported and gated; a gate never passes on a lower bound)
struct UvDefectCounts {
    bool checked{};                 // the mesh has corner UVs and was counted
    std::size_t flipped{};          // signed UV area below -epsilon
    std::size_t folded{};           // an island neighbour across a shared edge on the same UV side of it
    std::size_t degenerate{};       // |signed UV area| at or below epsilon (a collapsed UV triangle)
    std::size_t under_floor{};      // local density (Jacobian sigma_min) under the floor at the texture size (0 when
                                    // texture_px is 0)
    std::size_t overlap_pairs{};    // positive-area same-material overlaps (inspect_uv)
    bool overlap_complete{true};    // false: overlap_pairs is a lower bound, the candidate budget ran out
};

// Counts the UV defects of a mesh with corner UVs, the local density floor at texture_px x texture_px included
// (texture_px 0: no density count). A mesh without UVs returns checked = false. Throws std::invalid_argument on an
// invalid mesh, a zero budget or a nonpositive floor.
UvDefectCounts uv_defect_counts(const IndexedMesh& mesh, std::uint64_t max_overlap_candidates = 2'000'000,
                                std::uint32_t texture_px = 4096, double density_floor_px_cm = 1.0);

struct DefectComparison {
    bool conclusive{};  // every compared count was complete on both sides
    bool added{};       // the result holds more of some defect than the source, on the counts available
    bool passed() const { return conclusive && !added; }
};

// Result against source: flipped, folded, degenerate, under-floor and overlap pairs each at most the source's. Not conclusive when
// the two sides were not both checked or either overlap search was capped. Two unchecked meshes (no UVs) are
// conclusive with nothing added.
DefectComparison compare_uv_defects(const UvDefectCounts& result, const UvDefectCounts& source);

// Repeated-index, zero-area, non-manifold and inconsistent-winding edge counts each at most the source's; the
// self-intersecting pairs too when the search ran. Not conclusive when only one side was searched or a search was
// incomplete (its count is a lower bound).
DefectComparison compare_topology_defects(const ValidationReport& result, const ValidationReport& source);

// ---- Voxel remesh (phase20 1.3; panel decision 2026-11-02, unanimous: native, no new dependency) -------------------
// The native port of the proven Blender route (Pipeline/retopology/retopo_voxel_low.py: voxel remesh -> corrective
// smooth -> collapse decimation -> shrinkwrap), for closed solids (anatomy, hard surface): never for thin layered
// garments, whose two sheets merge below the voxel size (the robe technique uses plain collapse with the layer gate).
//
// Method: a uniform lattice of voxel_size_m over the source bounds (two cells of padding, the origin offset by a
// fixed fraction of a cell so lattice points avoid round source coordinates). Every lattice corner is classified
// inside or outside by the crossings of the source along the three axis-aligned rays through it (triangles rasterised
// with a top-left fill rule, so a ray through a shared edge or vertex is counted once per sheet); the three rays vote
// and the majority wins (disputed_corners counts the disagreements: open meshes and fins show up there). Fill rule:
// even-odd (parity) or non-zero winding (signed crossings from the triangle orientation: nested and overlapping
// parts form their union); `automatic` takes non-zero when the source has no inconsistently wound edge, even-odd
// otherwise. The surface is the zero set of the signed distance (the sign from the classification, the magnitude the
// exact distance to the source) extracted by marching tetrahedra on the Kuhn triangulation of each cell (six
// tetrahedra, no ambiguous case, consistent across cells), with the iso-vertex interpolated along each bipolar edge
// (clamped to [0.001, 0.999] of the edge, so vertices never coincide): a closed, consistently outward-wound,
// manifold surface for any classification. Then `smooth_iterations` passes of the simple Laplacian (the Blender
// corrective smooth with smooth_type SIMPLE and only_smooth, factor smooth_factor) and, with target_triangles > 0,
// `simplify` to that count (borders free; the extracted mesh has none). meshoptimizer keeps a subset of the
// positions, so Blender's shrinkwrap back onto the voxel surface is a no-op here and is not repeated; with
// project_to_source the decimated vertices are instead moved to their nearest point on the source (removes the
// shrinkage of the smoothing on convex parts; a noisy source pulls the noise back).
//
// Limits: closed solids only (an open sheet is classified by majority and mostly vanishes; reported, never hidden);
// features and gaps smaller than the voxel merge (teeth, finger joints: pick the voxel per creature and count the
// digits afterwards, run.py count); hidden parts inside other parts are unioned by the non-zero rule; triangles, not a
// quad flow. Memory: the lattice is processed slab by slab (two corner slices and seven per-slab edge tables), the
// per-axis crossing lists are proportional to the surface area over the cell area, and the extracted mesh is held
// whole; max_cells refuses a lattice beyond its budget before anything is allocated.
enum class FillRule : std::uint8_t { automatic, even_odd, non_zero };

struct VoxelRemeshOptions {
    double voxel_size_m{0.0};                 // > 0, required
    std::size_t max_cells{256ull << 20};      // lattice cells (padding included) accepted before refusing
    FillRule fill_rule{FillRule::automatic};
    std::uint32_t smooth_iterations{2};       // Laplacian passes after the extraction (0 = none)
    double smooth_factor{0.5};                // 0..1, the fraction moved toward the neighbour mean per pass
    std::size_t target_triangles{0};          // 0 = the extracted surface; else simplify() to this count
    bool project_to_source{false};            // move the final vertices to their nearest point on the source
    std::uint32_t threads{0};                 // 0 = std::thread::hardware_concurrency()
};

struct VoxelRemeshResult {
    IndexedMesh mesh;                          // material_domain all 0, no UVs, source_triangle empty
    Vec3 origin{};                             // lattice corner (0, 0, 0)
    std::array<std::size_t, 3> cells{};        // lattice cells per axis, padding included
    FillRule fill_rule{};                      // the rule applied (automatic resolved)
    std::size_t corners{};                     // lattice corners classified
    std::size_t inside_corners{};
    std::size_t disputed_corners{};            // corners where the three axis rays disagreed (majority taken)
    std::size_t surface_cells{};               // cells with corners of both signs
    std::size_t extracted_triangles{}, extracted_vertices{};  // before smoothing and decimation
    bool decimated{};                          // target_triangles > 0 and below the extracted count
    bool target_met{true};
    std::size_t simplify_passes{};
    std::size_t degenerate_triangles_collapsed{};  // triangles removed by collapse_degenerate_triangles after decimation
    std::size_t degenerate_triangles_kept{};       // zero-area triangles left because no topology-safe collapse existed
    double seconds{};
};

// A decimation of lattice-aligned geometry can leave triangles of zero area: without smoothing, the extracted vertices
// of a planar face that lie on one lattice plane are collinear, and meshoptimizer's float32 flip test can let such a
// triangle through. The post-pass below removes them without ever changing the topology class of a closed 2-manifold.
struct DegenerateCollapseReport {
    std::size_t collapses{};            // edge collapses applied
    std::size_t collapsed_triangles{};  // triangles removed by them
    std::size_t kept_zero_area{};       // zero-area triangles left (every one was refused: no safe collapse)
    std::size_t rounds{};               // rounds that applied at least one collapse
};

// Removes the zero-area triangles (distinct indices, area <= epsilon_m2) by collapsing each one's shortest edge (u, v)
// onto u, only when the collapse is topology-safe (the link condition): every edge at u and at v is used by exactly
// two triangles, the edge itself by two triangles that traverse it in opposite directions with distinct apexes a and
// b, the common neighbours of u and v are exactly {a, b}, and a and b do not form triangles with both u and v. An
// unsafe collapse is refused and its triangle stays (and is counted), so a zero-area gate fails instead of a
// non-manifold result passing. The collapses of one round touch disjoint closed neighbourhoods; rounds repeat until
// none applies. Corner UVs are dropped when anything collapses; unreferenced positions are compacted. Throws
// std::invalid_argument for a negative or nonfinite epsilon or an invalid mesh, and std::logic_error if the mesh gained
// a non-manifold edge (an invariant guard).
DegenerateCollapseReport collapse_degenerate_triangles(IndexedMesh& mesh, double epsilon_m2);

// Throws std::invalid_argument on invalid options, an empty or nonfinite mesh, or a lattice beyond max_cells
// (the message names the cell count and the budget). Deterministic: the same bytes for any thread count.
VoxelRemeshResult voxel_remesh(const IndexedMesh& mesh, const VoxelRemeshOptions& options);

} // namespace uzasset
