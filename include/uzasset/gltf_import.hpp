#pragma once
#include "uzasset/inspection.hpp"
#include <filesystem>

namespace uzasset {
struct SourceFile { std::string path, sha256; std::uint64_t bytes{}; };
struct LoadedMesh {
    Mesh mesh;
    std::vector<SourceFile> source_files;
    std::vector<std::string> limitations;
    bool has_mirrored_transforms{};
};
// Raw reader: TEXCOORD_0 exactly as stored in the file (glTF top-left origin). For writers and file comparisons.
LoadedMesh load_gltf(const std::filesystem::path& path);

// The project UV convention, shared by every operation that reads UVs: Blender/UDIM bottom-left origin.
inline constexpr const char* kUdimUvContract =
    "TEXCOORD_0 converted from the glTF top-left origin to the bottom-left UDIM convention (v' = 1 - v)";
// The one loader for UV analysis: load_gltf, then TEXCOORD_0 converted per kUdimUvContract, so a glTF exported
// by Blender reads with Blender's UVs (front-facing winding positive, UDIM rows by Blender v tile).
LoadedMesh load_gltf_udim(const std::filesystem::path& path);

// Opt-in rich static import for export in normal-preserve mode. `loaded` is exactly what load_gltf returns (same
// triangles, order, positions and raw TEXCOORD_0); corner_normals[t][k] is the NORMAL of corner k of loaded triangle t,
// transformed by the inverse-transpose of its node's evaluated world matrix and normalised. Refuses (runtime_error) a
// primitive without NORMAL, a mix of primitives with and without it (no silent fallback to generated normals), an
// invalid NORMAL accessor, a zero or nonfinite normal, and a singular or nonfinite mesh-node transform.
// corner_tangents carries the file's TANGENT per corner (xyz transformed by the world matrix and normalised, w kept)
// when every primitive has one, and is empty otherwise; it is read for verification, not preserved by export.
struct RichStaticMesh {
    LoadedMesh loaded;
    std::vector<std::array<Vec3, 3>> corner_normals;
    std::vector<std::array<std::array<double, 4>, 3>> corner_tangents;
};
RichStaticMesh load_gltf_with_normals(const std::filesystem::path& path);

// Every glTF/GLB parse runs this first: the JSON (the GLB's first chunk, or the whole .gltf text) may nest objects and
// arrays at most kGltfJsonDepthLimit levels. cgltf's tokenizer has no depth bound and its work grows superlinearly with
// nesting (100,000 levels took 8.6 s), so a deeper file is refused (runtime_error) by one linear scan before parsing.
inline constexpr std::size_t kGltfJsonDepthLimit = 64;
void require_bounded_gltf_json(const void* data, std::size_t size);
// True when objects and arrays nest more than `limit` levels anywhere in the text (brackets inside strings do not
// count). One linear scan; malformed JSON is left to the parser. nlohmann's parse callback, the other way to bound
// depth, made parsing an 8 MB job report 44 times slower (3.2 s against 73 ms).
bool json_nesting_exceeds(const void* data, std::size_t size, std::size_t limit);
}
