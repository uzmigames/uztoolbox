#pragma once
#include "uzasset/fbx_scene.hpp"
#include "uzasset/surface_edit.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace uzasset {

// How far every joined place of a mesh has to go so that waves shorter than options.length, in metres, go and longer ones stay: a wave of that length
// keeps a half of its height, one of half the length 1/20, one of twice the length 0.98.
// The surface is solved as a sheet that is held by its own old form and resists bending: (M + t B) x = M x0 with M the area of each point and B its
// bending, the cotangent Laplacian squared, of the old form; the same once more for what went away gives the volume back.
// `free`: the places that may go; the others do not move. Held too: open rims, edges of three and more polygons, edges sharper than options.keep_angle
// (the surface may have a kink there; triangles without a usable normal are looked through), pieces shorter than the length, stretches whose girth is
// under 1.7 lengths (report.thin) and, without options.free_seams, the seams of UV and material (there it runs on).
std::vector<fbx::Double3> bending_ways(const fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<std::uint8_t>& free, const SmoothOptions& options,
                                       LengthReport& report);

} // namespace uzasset
