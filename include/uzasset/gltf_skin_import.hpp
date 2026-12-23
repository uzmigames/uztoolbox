#pragma once
// Reader of a skinned binary glTF (GLB) written by write_glb with a skin, for the reimport verification
// (compare_skinned_round_trip). Built on the pinned cgltf, whose implementation lives in gltf_import.cpp: link this
// file together with gltf_import.cpp.
#include "uzasset/gltf_write.hpp"

#include <filesystem>

namespace uzasset {

// Reads a self-contained GLB (one embedded BIN buffer, at most 256 MiB) that passes cgltf_validate and holds exactly
// one mesh node, skinned, with triangle primitives. Returns its triangles in file order with every corner's POSITION,
// TEXCOORD_0, NORMAL, TANGENT and JOINTS_n/WEIGHTS_n slots, and the skin's joints with their parent joints, world
// matrices composed in double from the file's local transforms, and inverse bind matrices. Throws std::runtime_error
// on anything else (external or data URIs, several meshes or skins, missing or malformed accessors, sparse or
// compressed data, required extensions).
SkinnedGlbFile load_skinned_glb(const std::filesystem::path& path);

// Reimport check of a textured GLB written by write_glb with materials: the file passes cgltf_validate and holds one
// material per entry of `materials`, each with the same name, base colour/metallic/roughness factors, alpha mode,
// alpha cutoff (MASK) and doubleSided; every bound role resolves material -> texture -> image -> bufferView with
// mimeType image/png and bytes whose SHA-256 equals the source PNG's; unbound roles are absent; ORM is bound as both
// metallicRoughness and occlusion on one image; every primitive using a material with a normal map has TANGENT.
// Factors compare within 1e-6. Throws std::runtime_error when the file cannot be read or parsed.
MaterialVerificationReport verify_textured_glb(const std::filesystem::path& path,
                                               const std::vector<GlbMaterial>& materials);

} // namespace uzasset
