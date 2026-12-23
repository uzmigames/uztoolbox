#pragma once
// Layered thin-sheet and silhouette checks for decimation (robe technique layer gate).
// A layer is a label per triangle: the source's connected components (triangle_components) or caller-provided
// colour-ID layers. Every operation reads its meshes and never modifies them.
#include "uzasset/geometry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace uzasset {

struct LayerLabels {
    std::vector<std::uint32_t> labels; // per low triangle
    std::size_t by_vertices{};         // all three corners are source positions sharing one label
    std::size_t by_nearest{};          // fallback: label of the source triangle nearest to the centroid
    double nearest_max_distance_m{};   // largest centroid-to-source distance of the fallback (0 when none): how far the
                                       // correspondence had to reach; compare it with the layer gap before trusting it
};

// Carries source triangle labels to a low. A low triangle whose three corners are bitwise source positions takes
// the smallest label shared by source triangles at all three corners (exact for simplify results, whose positions
// are a subset of the source's). Any other triangle takes the label of the source triangle nearest to its centroid,
// ties to the lower source triangle index. Throws std::invalid_argument on invalid meshes, a label array of the
// wrong size or a source without triangles.
LayerLabels transfer_layer_labels(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels, const IndexedMesh& low);

struct LayerCrossingOptions {
    std::size_t max_pairs_tested{2'000'000}; // narrow-phase budget; exceeding it marks the counts incomplete (> 0)
};

struct LayerPairCount {
    std::uint32_t a{}, b{}; // a < b
    std::size_t pairs{};
};

struct LayerCount {
    std::uint32_t label{};
    std::size_t pairs{}; // crossing pairs with a triangle of another layer
};

struct LayerCrossingReport {
    std::size_t triangles{};
    std::size_t pairs_tested{};
    std::size_t cross_layer_pairs{};  // intersecting or touching triangle pairs with different labels
    std::size_t same_layer_pairs{};   // intersecting pairs inside one layer that share no position index
    std::vector<LayerPairCount> per_layer_pair; // sorted by (a, b), nonzero entries only
    std::vector<LayerCount> per_layer;          // sorted by label, nonzero entries only
    bool incomplete{false};                     // the pair budget ran out; the counts are lower bounds
};

// Triangle pairs of one mesh that intersect (floating-point plane-side and edge-through-triangle tests, touching
// included; pairs sharing a position index are skipped). Degenerate triangles (repeated index) are ignored.
// Throws std::invalid_argument on an invalid mesh, a label array of the wrong size or a zero budget.
LayerCrossingReport layer_crossings(const IndexedMesh& mesh, const std::vector<std::uint32_t>& labels,
                                    const LayerCrossingOptions& options = {});

struct LayerGapOptions {
    double max_source_gap_m{0.01};   // only points whose source gap is <= this are thin-sheet samples (> 0)
    double min_ratio{0.5};           // low gap / source gap below this is a collapse, in (0, 1]
    std::size_t samples_per_layer{20000}; // area-weighted samples per low layer, plus every referenced vertex
    std::uint64_t seed{0x5eed5eedu};
};

struct LayerGapReport {
    std::size_t samples{};          // low points evaluated (layers with at least one other layer)
    std::size_t thin_samples{};     // samples whose source gap is in (0, max_source_gap_m]
    std::size_t collapsed_samples{}; // thin samples with low gap / source gap < min_ratio
    double source_min_gap_m{std::numeric_limits<double>::infinity()}; // over thin samples
    double low_min_gap_m{std::numeric_limits<double>::infinity()};    // over thin samples
    double worst_ratio{std::numeric_limits<double>::infinity()};      // over thin samples
    Vec3 worst_point{};                  // low sample with the worst ratio
    std::uint32_t worst_layer{}, worst_other_layer{};
};

// For every low sample p of layer L: low gap = distance from p to the nearest low triangle of another layer;
// source gap = distance from q, the nearest point of the source's layer L to p, to the nearest source triangle of
// another layer. Throws std::invalid_argument on invalid meshes, label arrays of the wrong size or invalid options.
LayerGapReport layer_gaps(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels, const IndexedMesh& low,
                          const std::vector<std::uint32_t>& low_labels, const LayerGapOptions& options = {});

struct LayerCandidate {
    IndexedMesh mesh;
    std::vector<std::uint32_t> labels; // per triangle; empty = transfer_layer_labels from the source
};

struct LayerSearchOptions {
    std::size_t min_triangles{1};       // lowest target tried (>= 1, < source triangles)
    std::size_t tolerance_triangles{1}; // the search stops when the pass/fail bracket is this narrow (>= 1)
    double max_error_m{std::numeric_limits<double>::infinity()}; // per-layer measured max distance bound (> 0)
    std::size_t samples_per_layer{4000}; // surface_distance samples per side for each layer
    std::uint64_t seed{0x5eed5eedu};
    LayerCrossingOptions crossing;
};

struct LayerSearchPoint {
    std::size_t target_triangles{};
    std::size_t result_triangles{};
    std::size_t cross_layer_pairs{};
    bool crossings_incomplete{};
    double error_max_m{}; // worst layer; infinity when a source layer has no low triangle
    double error_p95_m{}; // worst layer
    bool passes{};        // result_triangles <= target, zero crossings, complete count and error_max_m <= max_error_m
};

struct LayerSearchResult {
    bool found{};                 // a passing target exists in [min_triangles, source triangles]
    std::size_t best_target{};    // smallest passing target in the final bracket
    std::size_t best_triangles{}; // its result triangle count
    std::vector<LayerSearchPoint> curve; // every evaluated target, sorted by target
    bool consistent{};            // no evaluated failure lies above an evaluated pass
};

using LayerCandidateFn = std::function<LayerCandidate(std::size_t target_triangles)>;

// Deterministic binary search for the smallest target triangle count whose candidate passes. The source count is
// evaluated first (a failing source ends the search with found = false), then min_triangles, then midpoints.
// The pass predicate is assumed monotone in the target; `consistent` reports whether the evaluated curve agrees.
// Throws std::invalid_argument on invalid meshes, labels or options.
LayerSearchResult search_layer_safe_count(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels,
                                          const LayerCandidateFn& candidate, const LayerSearchOptions& options);

// The same search with candidates from simplify(source) at each target (target_triangles and target_ratio of
// `simplify` are ignored).
LayerSearchResult search_decimation(const IndexedMesh& source, const std::vector<std::uint32_t>& source_labels,
                                    const SimplifyOptions& simplify_options, const LayerSearchOptions& options);

struct SilhouetteOptions {
    std::vector<Vec3> views;      // view directions (nonzero); empty = the three axes and the four body diagonals
    std::uint32_t resolution{512}; // pixels along the longer side of the shared projected bounds, in [16, 8192]
    bool keep_masks{false};        // keep each view's source and low masks for silhouette_preview_rgb / _png
};

struct SilhouetteView {
    Vec3 direction{};       // normalised
    double pixel_size_m{};
    std::uint32_t width{}, height{};
    std::size_t source_pixels{}, low_pixels{}, difference_pixels{}; // difference = symmetric difference
    double source_area_m2{}, low_area_m2{}, difference_area_m2{};
    double relative_difference{}; // difference / source pixels (0 without difference, infinity when only the low has pixels)
    std::vector<std::uint8_t> source_mask, low_mask; // keep_masks only: 0/1 per pixel, row-major, row 0 at the lowest image v
};

struct SilhouetteReport {
    std::vector<SilhouetteView> views;
    double max_relative_difference{};
    double max_difference_area_m2{};
};

// Orthographic silhouettes rasterised at pixel centres (inclusive edges) on one grid per view that spans both
// meshes' projected bounds. Throws std::invalid_argument on invalid meshes, meshes without triangles or options.
SilhouetteReport silhouette_difference(const IndexedMesh& source, const IndexedMesh& low, const SilhouetteOptions& options = {});

// Headless comparison preview of one view kept with keep_masks: 8-bit RGB, row 0 at the top (highest image v).
// Both meshes = kPreviewBoth, source only = kPreviewSourceOnly (the low lost it), low only = kPreviewLowOnly (the low
// added it), neither = black. Throws std::invalid_argument when the view has no kept masks of width * height pixels.
inline constexpr std::array<std::uint8_t, 3> kPreviewBoth{170, 170, 170};
inline constexpr std::array<std::uint8_t, 3> kPreviewSourceOnly{230, 40, 40};
inline constexpr std::array<std::uint8_t, 3> kPreviewLowOnly{40, 110, 240};
std::vector<std::uint8_t> silhouette_preview_rgb(const SilhouetteView& view);

// The same preview encoded as an 8-bit RGB PNG by the pinned spng (deterministic bytes for the same view).
std::string silhouette_preview_png(const SilhouetteView& view);

} // namespace uzasset
