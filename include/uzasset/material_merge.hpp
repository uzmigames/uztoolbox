#pragma once
// Several pieces with several materials as one mesh with one material: one skeleton, one sheet for the UV islands of all
// levels of detail, the old UV beside the new, and the ranges that say which triangles came from which piece. The maps
// are painted afterwards by UzPainter from the plan that material.merge writes (docs/material-merge.md).
#include "uzasset/fbx_scene.hpp"
#include "uzasset/uv_pack.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace uzasset::material {

inline constexpr const char* kNewUv = "UVMap";
inline constexpr const char* kOldUv = "OldUV";
inline constexpr double kRestPlaceMm = 0.01, kRestTurn = 1e-5;  // how far one bone of two pieces may lie apart at rest

struct Material {
    std::uint32_t width{}, height{};  // of its largest map
    bool bake_repeat{};               // UV outside 0 to 1 is wanted
    bool opaque{};                    // the alpha of the file does not count
    std::string leave_out;            // the reason; empty: it is merged when it can be
    bool drop{};                      // left out, and not in the delivery either
};

struct Slot {
    std::string material, region;
};

struct Piece {
    std::string id;
    double weight{1};                   // its share of the sheet against the others
    std::map<std::string, Slot> slots;  // by the name of the slot in the file; one that is not here keeps its name
    std::vector<fbx::Scene> levels;     // the finest first
};

struct Options {
    std::string name;
    std::uint32_t sheet{4096}, gutter{16};
    unsigned threads{};
};

struct Range {
    std::size_t first{}, count{};  // triangles
    std::string material, piece, region;
};

struct Level {
    fbx::Scene plan;              // what is merged, with the old UV in a second layer
    fbx::Scene delivery;          // the same triangles without it, then the parts that are left out
    std::vector<Range> ranges;    // of both
    std::vector<Range> left_out;  // of the delivery, after the ranges
};

struct Part {
    std::string piece, material;
    std::size_t triangles{};  // on the finest level that has it
    double surface_cm2{}, texels_per_cm{}, texels_per_cm_after{};
    std::size_t clusters{};
};

struct LeftOut {
    std::string piece, material, reason;
    bool dropped{};
};

struct Merged {
    std::vector<Level> levels;
    std::vector<Part> parts;
    std::vector<LeftOut> left_out;
    std::vector<std::string> warnings;
    bool two_sided{};
    std::size_t clusters{};
    double covered{};       // the share of the sheet that a triangle touches
    double pack_seconds{};
};

using Packer = std::function<uv::PackResult(std::span<const uv::PackTriangle>, std::span<const uv::PackSource>, const uv::PackOptions&)>;

// Throws std::invalid_argument for what cannot be merged without a change of the model: morphs, polygons that are not
// triangles, no normals or no UV, skinned pieces beside stiff ones, a bone with two places or two parents, a slot
// without a material. Throws std::runtime_error when the islands do not fit or the packer breaks its word.
Merged merge(const std::vector<Piece>& pieces, const std::map<std::string, Material>& materials, const Options& options,
             const Packer& packer = uv::pack_clusters);

// A written mesh, read again, against its sources: every triangle of every range has the points, normals, old UV,
// colours and weights by name of the bone that the piece has, and its new UV is the old one turned and scaled, never
// mirrored. Empty: equal. `level` is the level of the merged model.
std::vector<std::string> compare(const std::vector<Piece>& pieces, const std::map<std::string, Material>& materials, const Merged& merged,
                                 const Options& options, std::size_t level, const fbx::Scene& written, bool plan);

} // namespace uzasset::material
