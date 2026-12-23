#pragma once
// Range-of-motion (ROM) execution: pose schema "uzasset.rom/1" with JSON round trip, linear blend skinning on the
// rig kernel's skeleton and weights, the quadruped pose inventory ported from Pipeline/rig/quadruped_rom_blender.py,
// and per-pose evidence (new contacts, self-intersections, triangle inversions, displacement, per-bone edge stretch).
// A run with a required pose missing or not executable is incomplete and names every such pose; it never passes.
// Units are metres; matrices follow rig.hpp (row-major, column vectors).
#include "uzasset/rig.hpp"

#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::rig {

struct Quat {
    double w{1}, x{}, y{}, z{};
};

// Euler XYZ in degrees, Blender's "XYZ" order: rotate about X first, then Y, then Z, all about fixed axes
// (R = Rz * Ry * Rx). Exact identity for (0, 0, 0).
Quat quat_from_euler_xyz_deg(double x_deg, double y_deg, double z_deg);
Quat quat_multiply(const Quat& a, const Quat& b);  // a * b: b applied first

enum class RotationSpace {
    local,     // axes of the bone's bind frame, about its head; composes under the parent's pose
    armature,  // armature axes, about the bone's posed head, applied after the parent's pose (Blender pb.matrix = T R T^-1 pb.matrix)
};

struct BoneRotation {
    std::string bone;
    RotationSpace space{RotationSpace::local};
    Quat rotation{};                                   // used for skinning; derived from euler when that is given
    std::optional<std::array<double, 3>> euler_xyz_deg; // the authored Euler angles, kept for the round trip
};

struct Pose {
    std::string name;
    std::vector<BoneRotation> rotations;  // at most one entry per bone; bones not named keep the bind pose
};

struct PoseSet {
    std::string archetype;
    std::vector<std::string> required;  // the inventory a run must execute in full
    std::vector<Pose> poses;
};

bool operator==(const Quat& a, const Quat& b);
bool operator==(const BoneRotation& a, const BoneRotation& b);
bool operator==(const Pose& a, const Pose& b);
bool operator==(const PoseSet& a, const PoseSet& b);

// Schema "uzasset.rom/1". A rotation is written as "euler_xyz_deg" when authored that way, else as "quaternion"
// [w, x, y, z]. Throws std::invalid_argument on nonfinite values (serialise) or a malformed document (parse); parsing
// does not validate names or units. from_json(to_json(s)) == s and to_json(from_json(to_json(s))) == to_json(s).
std::string pose_set_to_json(const PoseSet& set);
PoseSet pose_set_from_json(std::string_view text);

// The pose inventory of an archetype: "quadruped" is the port of POSES in quadruped_rom_blender.py (its world-axis
// rotations become armature-space rotations; its 'X' axis is -X). Throws std::invalid_argument on an unknown archetype.
PoseSet archetype_pose_set(std::string_view archetype);

struct PoseIssue {
    std::string pose;
    std::string code;  // empty_pose_name, duplicate_pose, unknown_bone, duplicate_bone, nonfinite, nonunit_quaternion
    std::string detail;
};

// Defects of every pose against the skeleton; a pose with an issue is not executed by run_rom.
std::vector<PoseIssue> validate_pose_set(const PoseSet& set, const Skeleton& skeleton, double unit_tolerance = 1e-6);

// Skinning matrix (rest to pose) of every bone: identity for bones the pose leaves at bind, exactly.
// Throws std::invalid_argument on an invalid skeleton or a pose with issues.
std::vector<Mat4> pose_skinning_matrices(const Skeleton& skeleton, const Pose& pose);

// Linear blend skinning: v' = v + sum_i w_i * (S_i v - v), equal to sum_i w_i * S_i v for weights summing to 1, and
// bitwise v when every influence is at bind. Throws std::invalid_argument when weights and positions differ in size,
// an influence names a missing bone or a negative/nonfinite weight, or a vertex's weights do not sum to 1 within 1e-6.
std::vector<Vec3> skin_positions(const std::vector<Vec3>& rest, const VertexWeights& weights,
                                 const std::vector<Mat4>& skinning);

struct RomOptions {
    double contact_tol_m{0.002};          // find_new_contacts tolerance
    double joint_reach_m{0.04};           // a pair of parent/child (or same-bone) triangles both this close to their label border is articulation
    double self_min_rest_gap_m{0.01};     // a crossing counts only between triangles at least this far apart at rest
    std::size_t max_self_pair_tests{20'000'000};  // narrow-phase bound per pose; reaching it marks the pose incomplete
    double inversion_angle_deg{120.0};    // a triangle normal turned beyond this from its bone's rigid turn is inverted
    double stretch_limit{0.25};           // |deformed / rest edge length - 1| above this is a stretched edge
    // Per-pose pass limits.
    std::size_t max_inverted_triangles{0};
    std::size_t max_self_intersections{0};
    double max_stretched_edge_fraction{0.0};
    std::size_t max_listed{64};           // triangle pairs / indices listed per pose (counts stay exact)
};

struct BoneStretch {
    int bone{-1};
    std::string name;
    std::size_t edges{};      // edges whose combined endpoint weight is largest on this bone
    double min_ratio{1}, p01{1}, p50{1}, p99{1}, max_ratio{1};  // deformed / rest length, nearest-rank percentiles
    double stretched_fraction{};  // |ratio - 1| > stretch_limit
};

struct TrianglePair {
    std::uint32_t a{}, b{};  // mesh triangle indices, a < b
    int bone_a{-1}, bone_b{-1};
    double posed_distance_m{};
    double rest_distance_m{};
};

struct PoseEvidence {
    std::string name;
    std::string status;  // pass, fail, incomplete (self-intersection test bounded out)
    double max_displacement_m{};
    std::uint32_t max_displacement_vertex{};
    std::size_t new_contacts{};            // under contact_tol_m, different dominant bones, not rest, not articulation
    std::size_t joint_contacts{};          // new contacts inside a joint
    std::size_t repeated_rest_contacts{};
    std::vector<TrianglePair> contact_pairs;          // first max_listed new contacts
    std::size_t self_intersections{};      // crossing pairs at least self_min_rest_gap_m apart at rest, outside joints
    std::size_t joint_intersections{};
    std::size_t self_pair_tests{};
    bool self_incomplete{};
    std::vector<TrianglePair> intersection_pairs;     // first max_listed self-intersections
    std::size_t inverted_triangles{};
    std::vector<std::uint32_t> inverted;               // first max_listed triangle indices
    std::size_t stretched_edges{};
    double stretched_edge_fraction{};
    std::vector<BoneStretch> stretch;                   // every deform bone, skeleton order
    std::vector<std::string> failed_checks;
};

struct RomReport {
    std::string archetype;
    std::vector<std::string> required;
    std::vector<std::string> executed;  // poses run, set order
    std::vector<std::string> missing;   // required but absent from the pose set
    std::vector<std::string> invalid;   // present but not executable (see issues)
    std::vector<std::string> extra;     // executed but not required
    std::vector<PoseIssue> issues;
    std::vector<PoseEvidence> poses;
    std::string status;                 // pass only when every required pose ran and passed; incomplete wins over fail
};

// Runs every valid pose of `set` on the mesh and judges it against `required` (the archetype inventory, passed by the
// caller as the authority). Rest-pose contacts are excluded by construction. Throws std::invalid_argument on an invalid
// skeleton, weights (see skin_positions) or options. Deterministic.
RomReport run_rom(const IndexedMesh& mesh, const Skeleton& skeleton, const VertexWeights& weights,
                  const std::vector<std::string>& required, const PoseSet& set, const RomOptions& options = {});

// Evidence document "uzasset.rom-report/1".
std::string rom_report_to_json(const RomReport& report);

// ---- Layer coverage and attachment follow in motion ----

// An outer layer (garment) declared to cover an inner one (body). An inner vertex is covered at rest when the closest
// point of the outer layer lies within reach_m and the vertex is on its back side: (v - q) . n <= 0, n being the face
// normal of the closest outer triangle (the lowest index among exact ties). Outer normals must face outward.
struct CoverPair {
    int outer{-1}, inner{-1};  // layer indices
    double reach_m{0.05};
};

// Vertices that must follow one bone rigidly: equipment (every vertex of the layer) or hair, measured at its roots only
// (the listed vertices). Deviation = |skinned position - bone rest-to-pose matrix * rest position|.
struct FollowDeclaration {
    int layer{-1};
    int bone{-1};
    std::string kind;                     // "equipment" or "hair"
    std::vector<std::uint32_t> vertices;  // empty: every vertex of the layer's triangles (hair needs its roots listed)
};

struct LayerDeclaration {
    std::vector<std::string> names;  // layer index -> name
    std::vector<int> triangle_layer; // per mesh triangle: layer index or -1 (undeclared)
    std::vector<CoverPair> cover;
    std::vector<FollowDeclaration> follow;
};

struct CoverageOptions {
    std::size_t max_poke_through{0};     // covered-at-rest inner vertices allowed in front of the outer layer per pose
    double follow_tolerance_m{1e-4};     // largest rigid-follow deviation allowed per pose
    std::size_t max_listed{64};
};

struct CoverEvidence {
    std::string outer, inner;
    std::size_t covered_rest{};    // inner vertices covered at rest
    std::size_t still_covered{};   // of those: back side and within reach in the pose
    std::size_t poke_through{};    // of those: front side within reach (penetration through the outer layer)
    std::size_t uncovered{};       // of those: farther than reach from the outer layer (an opening or the garment left)
    double max_penetration_m{};    // largest front-side distance among poke-through vertices
    double min_clearance_m{std::numeric_limits<double>::infinity()};  // smallest back-side distance (contact distance)
    std::vector<std::uint32_t> poke_through_vertices;                 // first max_listed, ascending
};

struct FollowEvidence {
    std::string layer, bone, kind;
    std::size_t vertices{};
    double max_deviation_m{};
    std::uint32_t worst_vertex{};
};

struct PoseCoverage {
    std::string name;
    std::string status;  // pass or fail
    std::vector<CoverEvidence> cover;
    std::vector<FollowEvidence> follow;
    std::vector<std::string> failed_checks;  // coverage_poke_through, follow_deviation
};

// Validates the declaration against the mesh and skeleton. Throws std::invalid_argument on a triangle_layer of the
// wrong size, a layer index out of range, an outer equal to its inner, a nonpositive or nonfinite reach, a cover pair
// whose layer has no triangle, an invalid follow bone or vertex, a vertex outside its layer, an unknown kind, or hair
// without listed roots.
void validate_layers(const LayerDeclaration& layers, const IndexedMesh& mesh, const Skeleton& skeleton);

// Coverage and follow evidence for one pose from the rest mesh, its skinned positions and the skinning matrices
// (pose_skinning_matrices). Deterministic. Throws std::invalid_argument as validate_layers, or on posed or skinning
// arrays of the wrong size.
PoseCoverage measure_pose_coverage(const IndexedMesh& mesh, const std::vector<Vec3>& posed, const std::vector<Mat4>& skinning,
                                   const Skeleton& skeleton, const LayerDeclaration& layers, const std::string& pose_name,
                                   const CoverageOptions& options = {});

// Evidence object (JSON text) of one pose's coverage and follow measurements.
std::string pose_coverage_to_json(const PoseCoverage& coverage);

// ---- Headless pose evidence images ----

// Orthographic view: image right and up axes in the mesh frame (orthonormal); the camera looks along -(right x up),
// so the surface nearest along right x up is visible.
struct OrthoView {
    std::string name;
    Vec3 right{1, 0, 0}, up{0, 0, 1};
};

struct GreyImage {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> pixels;  // row-major, top row first
};

struct OrthoFrame {
    double min_right{}, min_up{}, pixel_m{};  // world size of one pixel
    std::uint32_t width{}, height{};
};

// One frame that holds every given point set in the view with a margin of 4 pixels; the longer side has `resolution`
// pixels (16 to 8192). Throws std::invalid_argument on an empty input, nonfinite points or a bad resolution.
OrthoFrame ortho_frame(const OrthoView& view, const std::vector<const std::vector<Vec3>*>& point_sets, std::uint32_t resolution);

// Deterministic CPU rasterisation at pixel centres (inclusive edges, both windings) with a depth buffer: background
// 0; a covered pixel takes the grey of its nearest triangle's layer, 255 for one layer or an undeclared triangle
// (triangle_layer empty or -1), else 255 - 128 * layer / (layers - 1). Degenerate projected triangles are skipped.
GreyImage render_silhouette(const IndexedMesh& mesh, const std::vector<Vec3>& positions, const OrthoView& view,
                            const OrthoFrame& frame, const std::vector<int>& triangle_layer = {}, std::size_t layers = 1);

// 8-bit greyscale PNG through the pinned spng encoder, no colour-space chunks.
std::string encode_grey_png(const GreyImage& image);

} // namespace uzasset::rig
