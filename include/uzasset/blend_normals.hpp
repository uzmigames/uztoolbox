#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Corner normals in the packed form of a .blend: two whole numbers of 16 bits a corner, a direction relative to the faces round
// the point. Blender turns such normals with the pose; normals stored as vectors stay as they are in the rest pose.
// The rule was found by writing pairs into a mesh and reading the normals back (docs/blend-export.md, "Normals").
namespace uzasset::blend {

struct NormalSurface {
    std::span<const std::array<float, 3>> points;
    std::span<const std::int32_t> face_offsets;      // One more than there are faces
    std::span<const std::int32_t> corner_vertex;
    std::span<const std::int32_t> corner_edge;       // The edge from this corner to the next one of its face
    std::size_t edges = 0;
    std::span<const std::uint8_t> flat;              // One per face; empty: all smooth
};

struct PackedNormals {
    std::vector<std::array<std::int16_t, 2>> pairs;  // One per corner
    std::vector<std::uint8_t> sharp;                 // One per edge: the normals of its two faces part here
    std::size_t split = 0;                           // Points whose faces nearly cancel each other: every corner stands alone there
    std::size_t unsure = 0;                          // Points where Blender's own rounding may turn the normal by 0.01 to 1 degree
    double largest = 0;                              // Largest angle between a wanted normal and the packed one, in degrees, those points apart
};

PackedNormals pack_normals(const NormalSurface& surface, std::span<const std::array<double, 3>> corner_normals);
std::vector<std::array<double, 3>> unpack_normals(const NormalSurface& surface, std::span<const std::uint8_t> sharp, std::span<const std::array<std::int16_t, 2>> pairs);

}  // namespace uzasset::blend
