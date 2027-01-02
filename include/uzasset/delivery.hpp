#pragma once
// Derived creature delivery (phase26 1.1-1.2): consolidation of separate authoring pieces into one combined skinned
// mesh with source lineage, delivery texture conversion, sockets, simple collision and skinned LODs.
//
// Everything here is derived. Pieces are read and never modified: the combined mesh, its materials, its lineage and
// every delivery file are new data, and a changed piece makes the lineage stale (check_lineage) so the derivative
// must be rebuilt. Units are metres; matrices are row-major 4x4 acting on column vectors (rig.hpp).
#include "uzasset/geometry.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/rig.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::delivery {

// ---- 1.1 Consolidation --------------------------------------------------------------------------------------------

// One authoring source as it enters a delivery: anatomy, a garment or an equipment item.
struct Piece {
    std::string name;            // unique in a delivery, [A-Za-z0-9_.-], 1..128 characters; the lineage key
    std::string source_sha256;   // 64 lowercase hex characters of the source file the piece was read from
    IndexedMesh mesh;            // in the piece's own source frame (an equipment item: its grip/headband pivot frame)
    // Rigid move (rotation + translation, determinant +1, no scale) from the source frame into the creature's
    // armature frame. Identity for anatomy and garments already aligned; the hand-socket placement for an item.
    rig::Mat4 placement{rig::kIdentity};
    std::optional<std::vector<std::array<Vec3, 3>>> corner_normals;  // per triangle corner, source frame
    rig::Skeleton skeleton;      // the bones its weights name; each must equal the delivery skeleton's bone (name,
                                 // parent name, bind) within ConsolidationOptions::bind_tolerance
    rig::VertexWeights weights;  // per mesh position, bone indices into `skeleton`
    std::vector<GlbMaterial> materials;  // one per material domain (size == max domain + 1)
};

struct ConsolidationOptions {
    double bind_tolerance{1e-6};  // per matrix element, piece bind vs delivery bind
};

// The material descriptor without its name: factors, alpha mode, cutoff (MASK only), double-sidedness and the SHA-256
// of each bound PNG (or "-" for an unbound role). Two materials merge only when these are equal.
std::string material_descriptor(const GlbMaterial& material);
std::string material_descriptor_sha256(const GlbMaterial& material);

// SHA-256 of a canonical serialisation of everything consolidation reads from the piece: name, source hash,
// placement, positions, triangles, domains, corner UVs, corner normals, skeleton, weights and material descriptors
// (names included). Positions and weights are serialised as exact IEEE-754 bit patterns.
std::string piece_content_sha256(const Piece& piece);

struct PieceLineage {
    std::string name;
    std::string source_sha256;
    std::string content_sha256;
    std::uint32_t first_position{}, positions{};
    std::uint32_t first_triangle{}, triangles{};
    std::vector<std::uint32_t> material_map;  // piece domain -> combined material
};

struct MaterialLineage {
    std::string name;                // the name of the first piece material with this descriptor
    std::string descriptor_sha256;
    std::vector<std::string> sources;  // "<piece>/<domain>" of every merged piece material, piece order
};

struct Consolidated {
    // Pieces appended in order; positions are never welded across pieces (coincident skinned vertices stay
    // distinct), so this is an append, not a boolean union. source_triangle is the triangle index inside its piece.
    IndexedMesh mesh;
    std::vector<std::uint32_t> triangle_piece;  // piece index per triangle
    std::optional<std::vector<std::array<Vec3, 3>>> corner_normals;  // present when every piece has normals
    rig::VertexWeights weights;                 // per combined position, delivery skeleton bone indices
    std::vector<GlbMaterial> materials;         // merged, one per combined domain, first-appearance order
    std::vector<PieceLineage> pieces;
    std::vector<MaterialLineage> material_lineage;
    std::string skeleton_sha256;                // SHA-256 of rig::skeleton_to_json(skeleton)
    std::string lineage_sha256;                 // SHA-256 of the skeleton hash and every piece content hash, in order
};

// Appends the pieces into one combined skinned mesh over `skeleton` (rig::validate_skeleton without mirror check,
// at least one deform bone). Each piece's placement is applied to a copy of its positions and normals; weights are
// remapped from the piece skeleton to the delivery skeleton by bone name; materials with an equal descriptor merge
// into one section, distinct descriptors stay separate sections (a MASK hair card never merges with an opaque skin).
// Throws std::invalid_argument for: no pieces, a bad or duplicate piece name, a malformed source hash, an invalid
// mesh, mixed UV or normal presence across pieces, a non-rigid placement, a piece bone missing from the delivery
// skeleton or with a different parent or bind, weights that are not one list per position or fail
// rig::diagnose_weights (max 8 influences), a material count that does not match the domains, two distinct
// descriptors with the same material name, or more than 2^32 - 1 positions or triangles.
Consolidated consolidate(const std::vector<Piece>& pieces, const rig::Skeleton& skeleton,
                         const ConsolidationOptions& options = {});

// Schema "uzasset.delivery-lineage/1": skeleton hash, lineage hash, pieces and materials as recorded.
nlohmann::json lineage_json(const Consolidated& combined);

struct LineageCheck {
    bool current{};                     // nothing below is set
    bool skeleton_changed{};
    std::vector<std::string> changed;   // recorded pieces whose content hash differs now
    std::vector<std::string> missing;   // recorded pieces not given now
    std::vector<std::string> added;     // given pieces not recorded
    bool order_changed{};               // same pieces, different order (the combined layout would differ)
};

// Compares a recorded lineage with the pieces and skeleton as they are now. A derivative whose check is not current
// is invalid and must be rebuilt by consolidate. Throws std::invalid_argument for a malformed lineage document.
LineageCheck check_lineage(const nlohmann::json& lineage, const std::vector<Piece>& pieces,
                           const rig::Skeleton& skeleton);

// ---- 1.2 Delivery textures ----------------------------------------------------------------------------------------

enum class TextureEncoding {
    srgb_color,  // RGB averaged in linear light (exact sRGB transfer functions), alpha averaged as stored
    linear,      // every channel averaged as stored (ORM, masks)
    normal,      // RGB decoded to [-1, 1], averaged, renormalised (a zero mean becomes +Z), re-encoded
};

struct DownsampledPng {
    std::string png;
    PngInfo info;
    std::uint32_t factor_x{}, factor_y{};  // source side / target side
    std::string sha256;
};

// Deterministic box downsample of a validated PNG (inspect_png) to width x height, which must divide the source
// sides exactly. RGB and RGBA, 8- or 16-bit in; out at `bit_depth` 8 or 16 with the source channel layout, written by
// the pinned spng (no ancillary chunks, so equal inputs give equal bytes). Values are averaged in double and rounded
// half up. normal accepts RGB only. Throws std::invalid_argument for a bad PNG, a non-dividing size, a zero target or
// an unsupported layout; std::runtime_error when spng fails.
DownsampledPng downsample_png(std::string_view png, std::uint32_t width, std::uint32_t height,
                              TextureEncoding encoding, std::uint8_t bit_depth);

struct TextureDelivery {
    std::uint32_t max_side{2048};      // every bound texture larger than this is box-downsampled to fit it
    std::uint8_t normal_bit_depth{8};  // 8 or 16; base colour is always 8-bit (check_png_role)
    std::uint8_t orm_bit_depth{8};     // 8 or 16
};

// A copy of `material` with each bound PNG converted per `delivery`: base colour as srgb_color at 8 bits, normal as
// normal and ORM as linear at their declared depths. A texture already within max_side is re-encoded only when its bit
// depth differs. The source material is not modified. Throws as downsample_png, or std::invalid_argument when a
// side does not reach max_side by halving (factors must be powers of two).
GlbMaterial deliver_material(const GlbMaterial& material, const TextureDelivery& delivery);

// ---- 1.2 Atlas ----------------------------------------------------------------------------------------------------

// Material sections combined into one atlas material.
struct AtlasGroup {
    std::string name;                   // the atlas material's name; must not collide with a kept material
    std::vector<std::uint32_t> members; // material indices (domains), at least two, each in one group only
};

struct AtlasOptions {
    // Every corner UV of a member must lie in [0, 1] and at least this many texels (at the member's texture size)
    // inside its tile, so bilinear filtering and the first mip levels do not read a neighbouring tile.
    double min_border_texels{4.0};
};

struct AtlasPlacement {
    std::uint32_t source_material{}, atlas_material{};
    std::uint32_t tile_x{}, tile_y{};  // tile column, and tile row from the image top
    std::uint32_t columns{}, rows{};   // the group's grid
    double min_border_texels{};        // measured over the member's corner UVs
};

struct AtlasResult {
    IndexedMesh mesh;                       // a copy: member UVs moved into their tiles, domains renumbered
    std::optional<std::vector<std::array<Vec3, 3>>> corner_normals;  // the input normals, unchanged
    std::vector<GlbMaterial> materials;     // kept materials in order, each group at its first member's position
    std::vector<std::uint32_t> material_map;  // old domain -> new domain
    std::vector<AtlasPlacement> placements;
};

// Packs each group's textures into one grid atlas per role, texel for texel: cols and rows are the powers of two
// that hold the members (cols >= rows), every member's texture keeps its pixels in its own tile, unused tiles are
// black, and member corner UVs map exactly onto their tile ((u + col) / cols, (v + rows - 1 - row) / rows in the
// bottom-left convention). Members must agree on alpha mode, cutoff, double-sidedness and factors, bind the same
// roles, and have the same size, bit depth and channel layout per role. Throws std::invalid_argument when they do
// not, when a member has a UV outside [0, 1] or closer than min_border_texels to its tile edge, when the mesh has no
// UVs, or when an atlas would exceed kMaxPngSide.
AtlasResult atlas_sections(const IndexedMesh& mesh, const std::optional<std::vector<std::array<Vec3, 3>>>& corner_normals,
                           const std::vector<GlbMaterial>& materials, const std::vector<AtlasGroup>& groups,
                           const AtlasOptions& options = {});

// ---- 1.2 Sockets --------------------------------------------------------------------------------------------------

// A named transform on the skeleton: `transform` is the socket frame in armature space (source basis), rigid.
// In the file it becomes a node named `name`, child of the joint node of `bone`, holding its local TRS.
struct Socket {
    std::string name;  // unique; must not collide with a bone name
    std::string bone;
    rig::Mat4 transform{rig::kIdentity};
};

struct SocketReport {
    std::string name, bone;
    std::uint32_t node{};
    double max_world_error{};  // file world matrix vs the converted socket transform, max element
};

// ---- 1.2 Collision ------------------------------------------------------------------------------------------------

// A declared collision part: the axis-aligned box (armature frame) of the combined positions of the named pieces,
// carried by `bone`.
struct CollisionPart {
    std::string name;
    std::vector<std::string> pieces;
    std::string bone;
};

struct CollisionShape {
    std::string name;
    std::string mesh_name;  // UCX_<base>_<NN>, NN from 00 in declaration order
    std::string bone;
    Aabb box;
    IndexedMesh mesh;       // 8 positions, 12 outward-facing triangles, domain 0, no UV
};

// Throws std::invalid_argument for an empty or duplicate part name, an unknown piece or bone, a part without pieces,
// a box with a zero extent or more than 100 parts.
std::vector<CollisionShape> collision_boxes(const Consolidated& combined, const rig::Skeleton& skeleton,
                                            const std::vector<CollisionPart>& parts, const std::string& base_name);

// ---- 1.2 Skinned LODs ---------------------------------------------------------------------------------------------

struct SkinnedLod {
    double ratio{};
    IndexedMesh mesh;            // a simplified copy; positions are an exact subset of the combined positions
    rig::VertexWeights weights;  // the weights of the combined position each LOD position came from
    SurfaceDistance error;       // measured against the combined mesh
    bool target_met{};
};

// build_lod_chain on the combined mesh, then each LOD position is mapped back to its combined position by exact
// coordinates. Throws std::invalid_argument as build_lod_chain, or when a LOD position matches several combined
// positions with different weights (coincident vertices of different pieces cannot be told apart).
std::vector<SkinnedLod> skinned_lods(const Consolidated& combined, const LodOptions& options);

// ---- Delivery files -----------------------------------------------------------------------------------------------

struct DeliveryWriteOptions {
    SourceBasis basis{SourceBasis::blender_z_up};
    bool preserve_normals{true};  // the combined corner normals when present; otherwise flat normals
    bool tangents{true};          // needs UVs; required when a material has a normal map
    std::string mesh_name{"mesh"};
    std::string skin_name;        // the skin's name; empty: SK_<name> from a SKM_<name> mesh name (else SK_<mesh_name>)
    std::vector<Socket> sockets;
    // Required readers (the static library does not link cgltf): load_skinned_glb and verify_textured_glb.
    std::function<SkinnedGlbFile(const std::filesystem::path&)> reload_skinned;
    std::function<MaterialVerificationReport(const std::filesystem::path&, const std::vector<GlbMaterial>&)>
        verify_materials;
};

struct DeliveryWriteResult {
    std::filesystem::path output;
    std::uint64_t bytes{};
    GlbLayout layout;
    SkinRoundTripReport skin;
    MaterialVerificationReport materials;
    std::vector<SocketReport> sockets;
};

// Writes one skinned, textured GLB of a mesh over the skeleton with its materials and sockets: encode_glb, socket
// nodes appended to the glTF JSON (the binary chunk is unchanged), staged next to `output`, then verified by reading
// the staged file back: compare_skinned_round_trip, verify_materials, and every socket node's parent joint and world
// matrix within 1e-5 of the converted socket transform. Published by a no-replace move only when all pass; the
// staging file is removed otherwise. Throws std::invalid_argument for invalid input or missing readers and
// std::runtime_error when the output exists or a verification fails.
DeliveryWriteResult write_skinned_delivery(const IndexedMesh& mesh, const rig::Skeleton& skeleton,
                                           const rig::VertexWeights& weights,
                                           const std::optional<std::vector<std::array<Vec3, 3>>>& corner_normals,
                                           const std::vector<GlbMaterial>& materials,
                                           const std::filesystem::path& output, const DeliveryWriteOptions& options);

// Writes one collision shape as its own static GLB (mesh named shape.mesh_name, flat normals), reload-verified by
// `reload` (load_gltf) through write_glb.
GlbWriteResult write_collision(const CollisionShape& shape, const std::filesystem::path& output, SourceBasis basis,
                               const std::function<Mesh(const std::filesystem::path&)>& reload);

// ---- 1.3 UzEngine cook (panel decision 2026-11-02: Q3 A) -------------------------------------------------------------
// The engine formats as the UzEngine runtime source defines them (read-only, commit kUzEngineContractCommit), not as
// its docs describe them: `.uzmesh` UZMS v2 with the runtime vertex of 48 bytes (position, normal, uv, tangent xyzw)
// or the skinned vertex of 56 bytes (plus 4 x uint8 bone indices and 4 x uint8 weights summing to 255, flag 0x1, a
// skeleton path appended), `.uzskel` UZSK v1 (bone name, parent int16, local bind TRS; at most 256 bones) and
// `.uztexture` UZTX v1 (header, mip table, RGBA8 or BC1/3/4/5/7 mip blobs, sRGB flag). The docs' JSON `.uzskeleton`
// does not exist in the engine code and is not written.
//
// Version handshake: the writer pins the SHA-256 of the four engine headers it follows; check_engine_headers rehashes
// them in a given engine tree and reports drift per file; describe_engine_drift says it in one line, with the commit and
// the hashes of both sides. A matching pin proves agreement with those headers, never an engine load, which stays an
// explicit external gate. At this commit the engine also reads UZMS v3 (an optional UV1 stream, flag 0x2) and the texture
// formats 6 (BC6H) and 7 (RGBA16F); neither is written here, and v2 and the formats 0 to 5 are read as before.

inline constexpr const char* kUzEngineContractCommit = "23d62daf5a9be06c343710a484835f65e316614a";

struct EngineHeaderPin {
    const char* relative_path;  // under the engine's runtime/ folder
    const char* sha256;
    std::uint64_t bytes;
};
const std::vector<EngineHeaderPin>& uzengine_header_pins();

struct EngineHeaderCheck {
    std::string relative_path, pinned_sha256, actual_sha256;
    bool present{}, matches{};
};
struct EngineContractCheck {
    bool checked{};  // an engine tree was given
    bool drift{};    // any pinned header missing or different
    std::string engine_commit;  // what the engine tree has checked out; empty when it is no git checkout
    std::vector<EngineHeaderCheck> headers;
};
EngineContractCheck check_engine_headers(const std::filesystem::path& engine_runtime_dir);
// Empty without drift, else one line: the pinned commit and the engine's, then for each differing header both SHA-256.
std::string describe_engine_drift(const EngineContractCheck& check);

inline constexpr std::uint32_t kUzMeshMagic = 0x534D5A55;      // "UZMS"
inline constexpr std::uint32_t kUzMeshVersion = 2;
inline constexpr std::uint32_t kUzMeshFlagSkinned = 0x1;
inline constexpr std::uint32_t kUzMeshAlignment = 64;
inline constexpr std::uint32_t kUzVertexStride = 48;
inline constexpr std::uint32_t kUzSkinnedVertexStride = 56;
inline constexpr std::uint32_t kUzSkelMagic = 0x4B535A55;      // "UZSK"
inline constexpr std::uint32_t kUzSkelVersion = 1;
inline constexpr std::uint32_t kUzSkelMaxBones = 256;
inline constexpr std::uint32_t kUzTextureMagic = 0x5A585455;   // "UZTX"
inline constexpr std::uint32_t kUzTextureVersion = 1;
inline constexpr std::uint32_t kUzTextureFlagSrgb = 0x1;

struct UzVertex {
    std::array<float, 3> position{};  // engine space, centimetres
    std::array<float, 3> normal{};
    std::array<float, 2> uv{};        // top-left origin, as glTF stores it
    std::array<float, 4> tangent{};   // xyz + handedness w
    std::array<std::uint8_t, 4> bone_indices{};
    std::array<std::uint8_t, 4> bone_weights{};  // sum 255 for a skinned vertex
};
struct UzSubmesh {
    std::uint32_t vertex_offset{}, index_offset{}, index_count{}, material_index{};
};
struct UzLod {
    std::uint32_t level{}, submesh_offset{}, submesh_count{};
    float screen_height_threshold{};
};
struct UzMeshDocument {
    bool skinned{};
    std::vector<UzVertex> vertices;
    std::vector<std::uint32_t> indices;  // triangles, three per face, engine (clockwise) winding
    std::vector<UzLod> lods;
    std::vector<UzSubmesh> submeshes;
    std::string skeleton_path;           // skinned only: the `.uzskel` next to the mesh
};
// The UZMS bytes of `doc` (uint16 indices when every vertex fits, else uint32). Throws std::invalid_argument for an
// empty or inconsistent document (indices out of range, submesh ranges outside the index data, LOD ranges that do not
// cover every submesh exactly once, a skinned document without a skeleton path or with weights not summing to 255, a
// skeleton path over 4095 bytes, more than 2^32 - 1 vertices or indices).
std::string encode_uzmesh(const UzMeshDocument& doc);
// Reads UZMS bytes with the engine's validation rules (uzmesh_format.h: size, magic, version, known flags, strides,
// offsets, submesh sums, skeleton path) plus the runtime layout (vertex stride 48, or 56 with the skinned flag), 64-byte
// aligned data, submesh and LOD ranges, indices below the vertex count and skinned weights summing to 255. Throws
// std::invalid_argument naming the rule.
UzMeshDocument decode_uzmesh(std::string_view bytes);

struct UzSkelBone {
    std::string name;
    int parent{-1};
    std::array<float, 3> translation{};         // local bind, engine space, centimetres
    std::array<float, 4> rotation{0, 0, 0, 1};  // unit quaternion x, y, z, w
    std::array<float, 3> scale{1, 1, 1};
};
std::string encode_uzskel(const std::vector<UzSkelBone>& bones);   // throws std::invalid_argument (0 or > 256 bones, bad parent, long name)
std::vector<UzSkelBone> decode_uzskel(std::string_view bytes);     // throws std::invalid_argument naming the rule

struct UzTextureMip {
    std::uint64_t offset{}, size{};
    std::uint32_t width{}, height{};
};
struct UzTextureInfo {
    std::uint32_t width{}, height{}, mip_count{}, format{}, flags{};
    bool srgb{};
    std::vector<UzTextureMip> mips;
    std::uint64_t bytes{};
};
const char* uztexture_format_name(std::uint32_t format);  // RGBA8, BC1, BC3, BC5, BC7, BC4; "unknown" otherwise
// Validates the header and mip table (uztexture_format.h rules: magic, version 1, flags with only the sRGB bit, zero
// reserved words, sizes, mip count bound, format 0..5, each mip's dimensions, byte size by format and block rounding,
// offsets inside the file and tightly packed in order; sRGB on BC4/BC5 is refused as the engine ignores it). The
// compressed blocks themselves are not decoded. Throws std::invalid_argument naming the rule.
UzTextureInfo inspect_uztexture(std::string_view bytes);

// Conversion of a delivery file (glTF Y-up metres, as write_skinned_delivery / write_glb publish it) to the engine's
// cook space, the rule of the engine's own glTF importer (runtime/tools/uzmesh.cpp): X = z, Y = -x, Z = y, metres to
// centimetres; UV kept (top-left); the improper axis map turns glTF's counter-clockwise front faces into the engine's
// clockwise ones, so index order is kept; TANGENT is regenerated by the pinned MikkTSpace on the converted stream (as
// the engine's importers do), not carried from the file. Influences beyond 4 are pruned to the 4 largest and
// renormalised to uint8 summing to 255 as the engine's FBX importer does (PackBoneWeights); each vertex is one
// distinct (position, normal, uv, tangent, bones, weights) record.
struct UzMeshConversion {
    std::uint64_t corners{}, vertices{}, triangles{};
    std::uint32_t submeshes{};
    std::uint32_t max_influences_seen{};
    std::uint64_t corners_pruned{};      // corners that had more than 4 nonzero influences
    double max_dropped_weight{};         // the largest single weight discarded by pruning
    double max_quantisation_error{};     // |uint8 / 255 - renormalised weight|, over every kept influence
};
UzMeshDocument uzmesh_from_skinned_glb(const SkinnedGlbFile& file, const std::string& skeleton_path, UzMeshConversion* stats = nullptr);
UzMeshDocument uzmesh_from_static_glb(const Mesh& soup, const std::vector<std::array<Vec3, 3>>& corner_normals, UzMeshConversion* stats = nullptr);
// The skin's joints as engine bones. The bind is the skin's own definition, the inverse of each joint's
// inverseBindMatrices entry, never the joints' current node pose: a GLB whose joint nodes are posed keeps its original
// bind (the engine's skeleton_io recomputes inverse binds from the stored bind, so writing the pose would rebind the
// skin). Each bind is conjugated into engine space with its translation in centimetres, the local bind is
// parent^-1 x bind, decomposed into translation and a unit quaternion (scale 1). A non-rigid inverse bind is refused.
// Preservation is proven before returning: the binds recomposed from the written float32 TRS chain must reproduce every
// engine-space bind within 1e-5 (rotation) and 1e-3 cm (translation), else std::invalid_argument. Joint order is kept
// (bone index == joint index).
struct UzSkelConversion {
    std::uint32_t joints{};
    std::uint32_t posed_joints{};            // joints whose node world differs from their bind by more than 1e-5
    double max_pose_vs_bind{};               // largest element difference node world vs bind (file basis)
    std::uint32_t joints_under_non_joint_parent{};  // e.g. an armature node; its transform is part of the bind
    double max_recomposition_rotation_error{};
    double max_recomposition_translation_error_cm{};
};
std::vector<UzSkelBone> uzskel_from_joints(const std::vector<SkinnedGlbJoint>& joints, UzSkelConversion* stats = nullptr);

// The UzPainter PNG cook (panel decision Q2 A): `UzPainter.exe cook-uzengine` run as a hidden, owned child
// (CREATE_NO_WINDOW, kill-on-close Job Object, both pipes captured) for one texture set, then verified: the receipt
// is canonical JSON whose inputs name the given PNGs by SHA-256, every listed output exists with the receipt's byte
// count and SHA-256, each `.uztexture` passes inspect_uztexture and agrees with the receipt's format/sRGB/size/mips,
// and the `.uzmat` is a version-1 material graph named after the set whose TextureSample paths are the cooked files.
struct CookTextures {
    std::filesystem::path albedo, normal, orm;  // PNGs; albedo RGB (opaque) or RGBA (masked); normal OpenGL +Y
    std::filesystem::path emissive;             // optional sRGB PNG; empty: UzPainter binds its black emissive
    std::filesystem::path height;               // optional PNG of the size of the others, white the surface; empty: no relief
    double height_cm{};                         // how deep its black lies; above 0 when there is a height
};
struct CookedFile {
    std::string path;    // relative to the output folder
    std::string format;  // uztexture | uzmat
    std::uint64_t bytes{};
    std::string sha256;
    nlohmann::json receipt_entry;
    bool verified{};
    std::vector<std::string> mismatches;
};
struct CookResult {
    int exit_code{-1};
    bool timed_out{};
    std::string stdout_text, stderr_text;
    nlohmann::json receipt;        // parsed stdout (null when not JSON)
    std::vector<CookedFile> files;
    bool verified{};
    std::vector<std::string> mismatches;
    double seconds{};
};
CookResult cook_uzengine_textures(const std::filesystem::path& uzpainter_exe, const std::string& set_name,
                                  const std::filesystem::path& out_dir, const CookTextures& textures,
                                  std::chrono::milliseconds timeout);

// The delivery material's semantics on UzPainter's verified `.uzmat` (panel decision 2026-11-02, option B, unanimous).
// UzPainter's cook has no two-sided or cutoff option (its decision 380), and UzEngine reads both from the graph
// (`twoSided`; `PBROutput.floatParams.alphaClipThreshold`, default 0.3333), so exactly two fields may change: `twoSided`
// becomes the delivery's double-sidedness and, for a MASK material, the PBROutput's alphaClipThreshold becomes its cutoff.
// Everything else must already agree and is never rewritten: the graph parses as an object, its blendMode is the
// delivery's (OPAQUE -> Opaque, MASK -> Masked; BLEND has no derivation), a MASK graph has one PBROutput. A material that
// needs no change keeps UzPainter's bytes; a changed one is the parsed graph with those fields set, serialised compactly
// as UzPainter writes it. `changed` lists the JSON Pointer of every field set (its JSON Patch against the original
// touches nothing else); `mismatches` non-empty means the graph is refused and `bytes` is empty.
struct UzmatDerivation {
    std::string bytes;
    std::vector<std::string> changed;
    std::vector<std::string> mismatches;
    nlohmann::json uzpainter;  // {blendMode, twoSided, alphaClipThreshold} as UzPainter wrote them (null when absent)
};
UzmatDerivation derive_uzmat(std::string_view uzpainter_uzmat, const std::string& alpha_mode, bool double_sided, double alpha_cutoff);

} // namespace uzasset::delivery
