#pragma once
// Shared indexed mesh for the native operations (geometry, UV, bake, rig, hair, assembly).
// Positions are welded in metres; UVs stay per triangle corner, so UV seams survive welding.
#include "uzasset/inspection.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace uzasset {

struct IndexedMesh {
    std::vector<Vec3> positions;                              // welded, metres
    std::vector<std::array<std::uint32_t, 3>> triangles;      // indices into positions, source winding kept
    std::vector<std::uint32_t> material_domain;               // per triangle
    std::optional<std::vector<std::array<Vec2, 3>>> corner_uv; // per triangle corner; present only if every source triangle has UV
    std::vector<std::uint32_t> source_triangle;               // index of the triangle in the source Mesh
};

// Welds equal positions. tolerance_m == 0 merges only bitwise-equal coordinates; a positive tolerance merges
// positions closer than it (each vertex joins the first earlier vertex within the tolerance). Throws
// std::invalid_argument on a negative or nonfinite tolerance, nonfinite positions or mixed UV presence.
IndexedMesh weld(const Mesh& mesh, double tolerance_m = 0.0);

// The inverse view: one Triangle per indexed triangle, same order, positions and corner UVs.
Mesh to_soup(const IndexedMesh& mesh);

inline constexpr std::int64_t kBoundaryEdge = -1;     // no other triangle shares the edge
inline constexpr std::int64_t kNonManifoldEdge = -2;  // three or more triangles share the edge

// For triangle t and its edge k (corners k and (k+1)%3), the single other triangle sharing that undirected
// position edge, kBoundaryEdge or kNonManifoldEdge. Degenerate edges (same index twice) count as boundary.
std::vector<std::array<std::int64_t, 3>> edge_neighbors(const IndexedMesh& mesh);

} // namespace uzasset
