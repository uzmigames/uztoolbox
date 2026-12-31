#pragma once
// Packs the UV of several sources, over all their levels of detail, into one square sheet. What belongs together in the
// old UV keeps one place in the new one; the scale is the largest at which everything fits.
// The result has the same bytes on every run and with any number of threads.
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace uzasset::uv {

struct PackTriangle {
    std::array<std::array<double, 2>, 3> uv{};  // in texels of the old maps: u * width, v * height
    std::uint32_t source{};                     // index into the sources
};

struct PackSource {
    double texels_per_cm{};  // the mean density of the source on its old maps; positive
    double weight{1.0};      // how dense beside the others; positive
};

struct PackOptions {
    std::uint32_t sheet{4096};  // side of the new sheet in texels, 64 to 16384 and even
    std::uint32_t gutter{16};   // free texels between two clusters, at least; half of it stays free at the border
    unsigned threads{0};        // at most this many; 0: as many as the machine has
};

// new = turn(old * scale) + (dx, dy), in texels of the new sheet, never mirrored.
// One quarter turn is (x, y) -> (-y, x), two are (-x, -y), three are (y, -x).
struct PackPlacement {
    double scale{1.0};
    int quarter_turns{};  // 0 to 3
    double dx{}, dy{};
};

struct PackResult {
    std::vector<std::uint32_t> cluster_of_triangle;  // index into placement, numbered by the first triangle
    std::vector<PackPlacement> placement;
    std::vector<double> source_scale;  // new texels per old texel, at most 1; 0: a source without triangles
    double fill{};                     // share of the sheet's texels that a triangle touches
    double seconds{};                  // the only value that differs between two runs
};

// A cluster holds the triangles of one source that share a UV point (to 1/256 texel) or overlap in the old UV by more
// than 1/100 texel. All clusters of a source get one scale, min(k * weight / texels_per_cm, 1), with the largest k that
// fits (to 0.3 %). At scale 1 the offsets are whole texels, so that the old texels can be copied as they are.
// Throws std::invalid_argument for wrong input and std::runtime_error when nothing fits.
PackResult pack_clusters(std::span<const PackTriangle> triangles, std::span<const PackSource> sources, const PackOptions& options);

} // namespace uzasset::uv
