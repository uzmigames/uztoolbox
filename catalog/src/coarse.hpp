// Fewer triangles for the shadows of a picture that moves. A shadow map of a thousand dots across cannot show what is smaller than one of them, so the corners that lie in the same small cube become one, in their
// middle, and triangles whose corners ran together go. Nothing of it is ever seen itself, and a picture at rest takes its shadows from the whole mesh.
#pragma once
#include "model.hpp"

#include <atomic>

namespace catalog {

struct Coarse {
    struct Part { std::uint32_t first = 0, count = 0; int base = 0; };
    std::vector<DirectX::XMFLOAT3> places;
    std::vector<std::uint32_t> corners;
    std::vector<Part> parts;   // as many as the mesh has draws; empty for those that were not asked for
    float away = 0;            // metres from it to the whole mesh, across the surface: 99 of 100 corners lie nearer
};
// scales: of each draw, how many metres one of its units is, 0 for a draw that is left out. cell: metres. stop is looked at all the time; then what comes back is empty.
Coarse coarser(const Mesh& mesh, const std::vector<float>& scales, float cell, const std::atomic<bool>& stop);

}  // namespace catalog
