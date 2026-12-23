#pragma once
// Binary glTF 2.0 (GLB) writer for an IndexedMesh: one node, one mesh, one primitive per material domain.
// Units are metres. glTF is right-handed +Y up; the caller states the basis of the source positions.
// Optionally skinned (a skin over the rig kernel's skeleton and weights, with joint nodes and inverse binds) and with
// MikkTSpace tangents.
#include "uzasset/indexed_mesh.hpp"
#include "uzasset/rig.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace uzasset {

enum class SourceBasis {
    gltf_y_up,     // positions and normals are written unchanged
    blender_z_up,  // right-handed +Z up, -Y forward: (x, y, z) -> (x, z, -y), a proper rotation (winding kept)
};

enum class NormalMode {
    none,      // no NORMAL attribute
    flat,      // per-triangle face normal from the (converted) positions; degenerate triangles are rejected
    provided,  // GlbWriteOptions::corner_normals, normalised; zero or nonfinite normals are rejected
};

// A skin over the rig kernel (rig.hpp): every bone becomes a joint, in skeleton order. Bind matrices and weights are in
// the source basis; the writer turns each bind with the rotation C applied to positions and normals: B' = C B C^T.
struct GlbSkin {
    rig::Skeleton skeleton;      // must pass rig::validate_skeleton with check_mirror off
    rig::VertexWeights weights;  // per mesh position (welded index): 1 to 8 influences, nonnegative, nonzero sum
    std::string skin_name{"skin"};
};

// A skinned GLB as read back by load_skinned_glb (gltf_skin_import.hpp), in file order.
struct SkinnedGlbJoint {
    std::string name;
    int parent{-1};                        // skin joint index of the parent node, -1 for none
    bool parent_outside_skin{};            // the node has a parent that is not a joint of the skin
    std::array<double, 16> world{};        // node world matrix composed from the file's TRS, glTF column-major
    std::array<double, 16> inverse_bind{}; // inverseBindMatrices entry, glTF column-major
};

struct SkinnedGlbFile {
    Mesh soup;  // triangles in file order: positions as written, TEXCOORD_0 in the file convention, material index
    // Per triangle corner, every JOINTS_n/WEIGHTS_n slot as (joint, weight), zero-weight slots included.
    std::vector<std::array<std::vector<std::pair<std::uint32_t, float>>, 3>> influences;
    std::vector<std::array<std::array<float, 3>, 3>> normals;   // empty without NORMAL
    std::vector<std::array<std::array<float, 4>, 3>> tangents;  // empty without TANGENT
    std::vector<SkinnedGlbJoint> joints;                        // skin joint order
    std::string joint_component;                                // "uint8" or "uint16"
    std::uint32_t influence_sets{};                             // JOINTS_n/WEIGHTS_n pairs per primitive
    bool mesh_node_identity{};  // the skinned mesh node carries no transform of its own
};

struct SkinRoundTripReport {
    bool ok{};
    std::vector<std::string> mismatches;  // empty when ok; at most a few entries per kind
    double max_uv_error{};
    double max_weight_sum_error{};    // |sum of a corner's weights - 1|
    double max_bind_error{};          // file joint world matrix vs the converted source bind, max element
    double max_inverse_bind_error{};  // inverseBind * world - identity, max element
    double max_rest_skin_error_m{};   // rest-pose linear blend skinning of every corner vs its position
    std::uint64_t corners{};
    std::uint32_t joints{};
    std::uint32_t influence_sets{};
    std::string joint_component;
};

// Textured PBR materials (metallic-roughness). Images are embedded PNG bytes; each bound role becomes one image, one
// texture and one bufferView (image/png), all textures sharing one sampler (linear, mipmapped, repeat).
enum class AlphaMode { opaque, mask, blend };
enum class TextureRole { base_color, normal, orm };

const char* alpha_mode_name(AlphaMode mode);    // "OPAQUE", "MASK", "BLEND"
const char* texture_role_name(TextureRole role);  // "base_color", "normal", "orm"

struct PngInfo {
    std::uint32_t width{}, height{};
    std::uint8_t bit_depth{}, color_type{};  // PNG IHDR codes: 2 = RGB, 6 = RGBA
};

// Validates and fully decodes a PNG from these bytes (the caller hashes and embeds the same bytes): the signature;
// every chunk inside the buffer with a matching CRC-32; IHDR first (13 bytes, nonzero size, a valid bit depth/colour
// type pair, compression/filter 0, no Adam7 interlacing); at least one IDAT; IEND last and empty with no byte after
// it; and the complete IDAT stream inflated and unfiltered by the pinned spng, row by row, to exactly
// height * ceil(width * channels * depth / 8) bytes. Fixed limits, checked from the IHDR before any decoder state or
// buffer exists: at most kMaxPngSide pixels per side and kMaxPngDecodedBytes of decoded data (one row buffer is the
// only allocation). Throws std::invalid_argument otherwise.
inline constexpr std::uint32_t kMaxPngSide = 16384;
inline constexpr std::uint64_t kMaxPngDecodedBytes = 2ull << 30;  // 16384 x 16384 RGBA 16-bit
PngInfo inspect_png(std::string_view bytes);

// The channel-layout rule per role. base_color: RGB or RGBA, 8-bit only (sRGB colour; 16-bit buys nothing and some
// importers convert it lossily), and RGBA when the material is MASK or BLEND (the cutout lives in the alpha channel).
// normal and orm: RGB, 8- or 16-bit (linear data; glTF allows 16-bit PNG and Unreal, Blender and three.js import it).
// Palette, grey, grey-alpha and an RGBA normal or ORM are refused. Throws std::invalid_argument naming `what`.
void check_png_role(const PngInfo& info, TextureRole role, AlphaMode alpha, const std::string& what);

struct GlbMaterial {
    std::string name;
    std::array<double, 4> base_color_factor{1.0, 1.0, 1.0, 1.0};
    double metallic_factor{1.0};   // multiplies ORM blue
    double roughness_factor{1.0};  // multiplies ORM green
    AlphaMode alpha_mode{AlphaMode::opaque};
    double alpha_cutoff{0.5};      // written only for MASK
    bool double_sided{false};      // hair cards and other single-sheet geometry
    // PNG bytes; empty = role not bound; any bound texture needs corner UVs (TEXCOORD_0). orm packs occlusion R, roughness G, metallic B (linear) and is bound both as
    // metallicRoughnessTexture and occlusionTexture. A bound normal map requires GlbWriteOptions::tangents.
    std::string base_color_png, normal_png, orm_png;
};

// The reimported file checked against the materials it was written from.
struct MaterialBinding {
    std::uint32_t material{};    // material index == domain
    std::string material_name;
    std::string role;            // base_color, normal, orm (metallicRoughness), occlusion
    std::int64_t texture{-1}, image{-1};
    std::string mime_type;
    std::string image_sha256;    // SHA-256 of the embedded bufferView bytes
    std::uint64_t bytes{};
};

struct MaterialVerificationReport {
    bool ok{};
    std::vector<std::string> mismatches;
    std::vector<MaterialBinding> bindings;  // material order, then role order
    std::uint32_t images{}, textures{}, samplers{};
};

// NORMAL and TANGENT read back per corner, triangles in file order (empty when the attribute is absent). Values are in
// the file basis; tangent w is the handedness.
struct GlbCornerAttributes {
    std::vector<std::array<std::array<double, 3>, 3>> normals;
    std::vector<std::array<std::array<double, 4>, 3>> tangents;
};

struct AttributeRoundTripReport {
    bool ok{};
    std::vector<std::string> mismatches;  // empty when ok; at most a few entries per kind
    double max_normal_error{};            // max component |file - expected| over every corner
    double max_tangent_error{};           // max xyz component |file - expected| over every corner
    std::uint64_t corners{};
};

// Float tolerances of the exact attribute comparison. The expected values are the float32 the writer computes, so a
// faithful file matches to rounding; a tampered unit direction differs by far more.
inline constexpr double kNormalTolerance = 1e-6;
inline constexpr double kTangentTolerance = 1e-5;

struct GlbWriteOptions {
    SourceBasis basis{SourceBasis::gltf_y_up};
    NormalMode normals{NormalMode::none};
    std::optional<std::vector<std::array<Vec3, 3>>> corner_normals;  // per triangle corner, source basis
    // material_names[d] names material d; missing or empty entries become "domain_<d>".
    std::vector<std::string> material_names;
    std::string mesh_name{"mesh"};
    // Optional reader (for example [](auto& p) { return load_gltf(p).mesh; }). When set, write_glb reloads the
    // staged file and publishes it only if compare_round_trip finds no mismatch.
    std::function<Mesh(const std::filesystem::path&)> reload;
    // Skinned output: JOINTS_n (uint8 up to 256 joints, else uint16) and WEIGHTS_n (float32, sum 1) per vertex, one
    // set per 4 influences; corners split at seams carry their position's weights. A skin with inverseBindMatrices
    // (float32, column-major) and one node per joint holding the local TRS of the bind pose under its parent joint;
    // the mesh node is skinned and carries no transform.
    std::optional<GlbSkin> skin;
    // MikkTSpace TANGENT (xyz, w = handedness) from the written positions and normals and the source (bottom-left) UVs,
    // so the bitangent points to +V as glTF's OpenGL-convention normal maps expect. Needs normals and corner UVs.
    bool tangents{false};
    // Reader of a skinned file (load_skinned_glb). With a skin it replaces `reload`: write_glb publishes only when
    // compare_skinned_round_trip finds no mismatch.
    std::function<SkinnedGlbFile(const std::filesystem::path&)> reload_skinned;
    // Textured materials, one per material domain (size == max domain + 1); when set they replace material_names.
    std::vector<GlbMaterial> materials;
    // Reader that verifies the staged file's materials (verify_textured_glb, gltf_skin_import.hpp); write_glb
    // publishes only when the report is ok.
    std::function<MaterialVerificationReport(const std::filesystem::path&)> reload_materials;
    // Reader of the staged file's per-corner NORMAL/TANGENT in file order (for a static file, from
    // load_gltf_with_normals, gltf_import.hpp); write_glb publishes only when compare_corner_attributes is ok.
    std::function<GlbCornerAttributes(const std::filesystem::path&)> reload_attributes;
};

struct GlbLayout {
    std::uint32_t material_count{};                  // max material domain + 1; material index == domain
    std::vector<std::uint32_t> primitive_domains;    // ascending, one primitive per domain present
    std::vector<std::uint32_t> triangle_order;       // file triangle i is source triangle triangle_order[i]
    std::uint64_t vertex_count{};                    // written vertices after splitting at UV/normal/tangent seams
    std::uint32_t joint_count{};                     // 0 without a skin
    std::uint32_t influence_sets{};                  // JOINTS_n/WEIGHTS_n pairs, 0 without a skin
};

struct RoundTripReport {
    bool ok{};
    std::vector<std::string> mismatches;  // empty when ok; at most a few entries per kind
    double max_uv_error{};                 // max |(1 - v_file) - v_source| and |u_file - u_source|
};

struct GlbWriteResult {
    std::filesystem::path output;
    std::uint64_t bytes{};
    GlbLayout layout;
    std::optional<RoundTripReport> round_trip;           // present when options.reload was set (then always ok)
    std::optional<SkinRoundTripReport> skin_round_trip;  // present when options.reload_skinned was used (then ok)
    std::optional<MaterialVerificationReport> material_verification;  // present with options.reload_materials (ok)
    std::optional<AttributeRoundTripReport> attribute_round_trip;     // present with options.reload_attributes (ok)
};

// Encodes the GLB in memory. Triangles are written grouped by ascending material domain, keeping their
// relative order (a stable sort; the source order survives when the source is already grouped). POSITION is
// float32 with accessor min/max; TEXCOORD_0 (when the mesh has corner UVs) uses the glTF top-left convention,
// v_file = 1 - v; corners are split where the written UV, normal or tangent differs, so UV seams survive. Indices
// are uint32. Throws std::invalid_argument for an empty mesh, inconsistent arrays, out-of-range indices, nonfinite
// values, values outside float32 range, more than 65536 material domains or invalid normals; with a skin, also for an
// invalid skeleton, more than 65536 joints, weights not matching the positions, more than 8 influences, a bad joint
// index, a negative or nonfinite weight or a zero sum; with tangents, for missing normals or UVs or a degenerate
// tangent.
std::string encode_glb(const IndexedMesh& mesh, const GlbWriteOptions& options = {}, GlbLayout* layout = nullptr);

// Compares a reloaded triangle soup (as returned by load_gltf, triangles in file order, TEXCOORD_0 in the file
// convention) with the source: welded connectivity, positions equal to the float32 of the converted source,
// TEXCOORD_0 equal to the written float32 values, material domains and the file triangle order. Normals are not
// part of the soup and are not compared here.
RoundTripReport compare_round_trip(const IndexedMesh& source, const Mesh& reloaded, const GlbWriteOptions& options = {});

// Verifies a skinned file read back against the source and options, with 1e-5 tolerances: the geometry of
// compare_round_trip; joint names, order and parents equal to the skeleton; each joint's world matrix (composed from
// the file's TRS chain) equal to the converted bind and inverse to its inverseBindMatrices entry; every corner's
// nonzero (joint, weight) slots equal to the written weights of its source position and summing to 1; rest-pose
// linear blend skinning reproducing every corner's position; NORMAL and TANGENT presence as requested, unit length,
// tangent handedness +-1 and tangent orthogonal to the normal; then their exact values by compare_corner_attributes.
SkinRoundTripReport compare_skinned_round_trip(const IndexedMesh& source, const SkinnedGlbFile& file,
                                               const GlbWriteOptions& options);

// Exact attribute verification, static or skinned: NORMAL presence as options.normals asks, and each written normal
// within kNormalTolerance (per component) of the converted, normalised float32 source normal of
// layout.triangle_order; with options.tangents, each TANGENT within kTangentTolerance of the MikkTSpace basis the
// writer derives from those normals and the source UVs, with equal handedness. compare_skinned_round_trip runs it too.
AttributeRoundTripReport compare_corner_attributes(const IndexedMesh& source, const GlbCornerAttributes& file,
                                                   const GlbWriteOptions& options);

// Encodes, stages next to output and moves it into place without replacing (MoveFileEx without
// MOVEFILE_REPLACE_EXISTING). Throws std::runtime_error if output exists, staging fails or the round trip of the
// staged file mismatches (the staging file is deleted). With a skin, `reload` is rejected (std::invalid_argument; the
// static reader refuses skins) and reload_skinned, when set, verifies the staged file.
GlbWriteResult write_glb(const IndexedMesh& mesh, const std::filesystem::path& output,
                         const GlbWriteOptions& options = {});

} // namespace uzasset
