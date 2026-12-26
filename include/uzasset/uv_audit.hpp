#pragma once
// The audit of a finished UV layout, on one tile: stretch and density weighted by area, exact overlap of triangles
// (neighbours included), islands and the gaps between them. The numbers are those of our gate Pipeline/uv/validate_uv_mesh.py:
// the same thresholds, formulas and order of the operations, so that a layout gets the same verdict from both.
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

struct UvOverlap {
    std::size_t first{}, second{};  // triangles, first < second
    double area{};                  // of the sheet, which is 1
};

struct UvAudit {
    std::vector<std::size_t> island_triangles;  // triangles of every island, ascending
    std::size_t zero_area{};                    // |area| in the UV below 1e-12
    std::size_t flipped{};                      // area in the UV below -1e-12
    std::size_t outside{};                      // a corner more than 1e-7 outside 0..1
    std::vector<UvOverlap> overlaps;            // over 1e-12, by first, then second
    double overlap_area{};
    // Over the triangles with an area in space (m2) and in the UV above 1e-14; none: no such triangle. Rounded to 0.0001.
    std::optional<std::array<double, 4>> anisotropy;  // percentiles 50, 90, 95, 99 by area
    std::optional<std::array<double, 3>> density;     // px/cm, percentiles 10, 50, 90 by area
    std::optional<double> over_twice_stretched;       // share of the surface with an anisotropy above 2
    std::optional<double> under_floor;                // share of the surface below the floor; also none without a floor
    std::optional<double> global_density;             // px/cm; none: no area in space
    double occupancy{};                               // sum of |area| in the UV
    double island_gap_px{};                           // between the borders of two islands; the whole side when there is no second one nearer
    double tile_border_px{};                          // negative outside the tile
    std::string geometry_sha256, uv_sha256;           // positions (f64) then corners (i64); UV of every corner (f64)
    bool pass{};  // no overlap, flip, zero area or corner outside, gap >= 15.9 px, border >= 7.9 px, anisotropy p90 <= 1.3
};

// Islands: triangles that share an edge, the UV of its ends equal to six decimals. The material domains are not looked at.
// Throws std::invalid_argument for a mesh without triangles or UV, an index out of range, a nonfinite value or a resolution of 0.
UvAudit audit_uv(const IndexedMesh& mesh, std::uint32_t resolution, std::optional<double> density_floor_px_cm = {});

} // namespace uzasset
