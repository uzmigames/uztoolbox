#pragma once
// Fixed UV checker evidence: one RGBA8 PNG per used UDIM tile, rasterized on the CPU from the corner UVs of an
// IndexedMesh (UDIM convention: tile 1001 + u + 10 v, v' up; image row 0 is the top of the tile, v' = tile + 1).
// Inside every covered triangle a UV-space checker of fixed cell size; triangle edges outlined; triangles under the
// local (Jacobian sigma_min) density floor and flipped triangles tinted. Uncovered texels stay transparent.
// Evidence only, never artistic acceptance.
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uzasset {

using Rgba8 = std::array<std::uint8_t, 4>;

// The documented colour legend. The checker cell with (column + row) even is the light shade.
inline constexpr Rgba8 kCheckerLight{200, 200, 200, 255};
inline constexpr Rgba8 kCheckerDark{96, 96, 96, 255};
inline constexpr Rgba8 kUnderFloorLight{255, 150, 40, 255};  // orange: min_density_px_cm below the floor
inline constexpr Rgba8 kUnderFloorDark{170, 80, 0, 255};
inline constexpr Rgba8 kFlippedLight{80, 160, 255, 255};     // blue: negative signed UV area; wins over under-floor
inline constexpr Rgba8 kFlippedDark{0, 70, 170, 255};
inline constexpr Rgba8 kEdge{0, 0, 0, 255};                  // texels within edge_px of a triangle edge
inline constexpr Rgba8 kUncovered{0, 0, 0, 0};

struct UvCheckerOptions {
    std::uint32_t tile_px{1024};              // square PNG side per UDIM tile
    std::uint32_t cell_px{32};                // checker cell side in PNG texels
    std::uint32_t texture_resolution{4096};   // texture side the local density is measured at
    double density_floor_px_cm{30.0};         // local (sigma_min) floor at texture_resolution
    double edge_px{1.0};                      // outline half-width, PNG texels from the edge line inside the triangle
};

struct UvCheckerTile {
    int udim{};
    std::uint32_t size{};                     // tile_px
    std::string png;                          // encoded RGBA8 bytes
    std::size_t triangles{};                  // triangles whose UV box touches this tile
    std::size_t covered_triangles{};          // of those, triangles that cover at least one texel centre
    std::size_t under_floor_triangles{};      // of the touching triangles
    std::size_t flipped_triangles{};          // of the touching triangles
    std::uint64_t covered_pixels{};
    double covered_fraction{};                // covered_pixels / tile_px^2
};

struct UvCheckerResult {
    std::vector<UvCheckerTile> tiles;         // ascending udim, only tiles touched by a triangle
    std::size_t triangles{};
    std::size_t under_floor_triangles{};
    std::size_t flipped_triangles{};
    std::size_t outside_tiles_triangles{};    // UV box outside u 0..10, v >= 0 or spanning more than 100 tiles: not drawn
};

// Throws std::invalid_argument for invalid options (tile_px 1..16384, cell_px 1..tile_px, edge_px >= 0, floor >= 0)
// or a mesh without corner UVs; analyze_uv_islands rejects inconsistent or nonfinite meshes.
UvCheckerResult render_uv_checker(const IndexedMesh& mesh, const UvCheckerOptions& options = {});

} // namespace uzasset
