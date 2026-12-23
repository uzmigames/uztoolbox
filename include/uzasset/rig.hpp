#pragma once
// Rig kernel: skeleton/bind-pose schema with validation and JSON round trip, geodesic skin weights (native port of
// Pipeline/rig/geodesic_labels.py and the labelling of quadruped_rig_blender.py, plus a declared blend width), weight
// diagnostics, and the range-of-motion contact rule of Pipeline/rig/rom_contacts.py.
// Units are metres. Matrices are row-major 4x4 and act on column vectors: p' = M * [p, 1].
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::rig {

using Mat4 = std::array<double, 16>;

inline constexpr Mat4 kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

struct Bone {
    std::string name;
    int parent{-1};      // index into Skeleton::bones, -1 for a root
    Vec3 head{};         // rest position of the joint, armature space
    Vec3 tail{};
    Mat4 bind{kIdentity}; // rest bone-to-armature matrix; rigid, translation == head
    bool deform{true};    // false: the bone never receives skin weights (root, IK and control bones)
};

struct Skeleton {
    std::vector<Bone> bones;
};

bool operator==(const Bone& a, const Bone& b);
bool operator==(const Skeleton& a, const Skeleton& b);

struct SkeletonIssue {
    std::string code;  // empty_name, duplicate_name, bad_parent, cycle, no_root, multiple_roots, nonfinite,
                       // zero_length, bind_not_affine, bind_not_rigid, bind_translation_mismatch,
                       // mirror_partner_missing, mirror_asymmetric, mirror_parent_mismatch
    int bone{-1};
    std::string detail;
};

struct SkeletonValidationOptions {
    double min_bone_length_m{1e-5};
    double bind_tolerance{1e-6};      // orthonormality, affine row and bind translation vs head
    bool check_mirror{true};          // sided names (.L/.R, _l/_r, _L/_R, .l/.r) mirrored about X = 0
    double mirror_tolerance_m{1e-4};
};

// Every structural, bind and mirror defect found; an empty result is a valid skeleton.
std::vector<SkeletonIssue> validate_skeleton(const Skeleton& skeleton, const SkeletonValidationOptions& options = {});

// Schema "uzasset.skeleton/1". Throws std::invalid_argument on nonfinite values (serialise) or a malformed document
// (parse). Parsing does not validate; call validate_skeleton. to_json(from_json(to_json(s))) == to_json(s) exactly.
std::string skeleton_to_json(const Skeleton& skeleton);
Skeleton skeleton_from_json(std::string_view text);

struct Influence {
    int bone{-1};
    double weight{};
};

using VertexWeights = std::vector<std::vector<Influence>>; // per vertex, sorted by decreasing weight

struct WeightOptions {
    double seed_radius_m{0.03};  // a vertex seeds its nearest deform bone when within this distance of its segment
    double blend_width_m{0.02};  // total width of the linear blend centred on each label interface (0: rigid labels)
    int max_influences{4};
    double min_weight{1e-4};     // smaller influences are pruned before renormalising
    // Optional region per bone: empty = every bone unrestricted; else one entry per bone, each empty (unrestricted)
    // or one flag per vertex (nonzero = the bone may take that vertex). A bone walks, seeds and blends only inside it.
    std::vector<std::vector<std::uint8_t>> region;
};

struct WeightDiagnostics {
    std::vector<std::uint32_t> zero_weight;          // no influence or a zero sum
    std::vector<std::uint32_t> invalid_bone;         // an influence names a missing or non-deform bone
    std::vector<std::uint32_t> invalid_weight;       // negative or nonfinite influence
    std::vector<std::uint32_t> not_normalized;       // |sum - 1| > 1e-9
    std::vector<std::uint32_t> too_many_influences;  // more than max_influences
    std::vector<std::uint32_t> outside_region;       // weighted to a bone outside that bone's region
    std::vector<std::uint32_t> unreachable;          // reached by no bone's geodesic walk (filled by compute_skin_weights)
    std::vector<std::uint32_t> fallback;             // weighted by the Euclidean fallback (subset of unreachable)
    bool ok() const;                                 // nothing but flagged fallback vertices
};

struct SkinResult {
    VertexWeights weights;
    std::vector<int> label;                 // geodesic label per vertex, -1 when unreached
    std::vector<double> label_distance_m;   // geodesic distance to the label's nearest seed, +inf when unreached
    std::vector<std::uint8_t> fallback;     // 1 when weighted by the nearest bone in Euclidean distance
    std::size_t pruned_vertices{};          // vertices that had more than max_influences candidates
    WeightDiagnostics diagnostics;
};

// Throws std::invalid_argument on an invalid skeleton (structural or bind issue; mirror symmetry is not required here),
// a skeleton without deform bones, invalid options or a region of the wrong size.
//  1. Seeds: a vertex seeds its nearest deform bone (segment distance) when within seed_radius_m and inside its region.
//  2. Labels: one multi-source Dijkstra per bone over mesh edges (length in metres) inside the bone's region; each
//     vertex takes the bone with the smallest distance (ties to the lower index).
//  3. Blend: the interface between two labels is placed on each crossing edge where the two seed distances are equal;
//     a vertex at geodesic distance x from bone b's interface gets b with weight 0.5 - x / blend_width (x < width/2),
//     its own label keeping max(0.5, 1 - sum of the others), then normalised.
//  4. Fallback: an unreached vertex (another component without seeds) takes its nearest allowed deform bone in
//     Euclidean distance with weight 1 and is flagged; with no allowed bone it stays unweighted and is reported.
//  5. Prune to max_influences and min_weight, renormalise to sum 1.
SkinResult compute_skin_weights(const IndexedMesh& mesh, const Skeleton& skeleton, const WeightOptions& options = {});

// Diagnoses externally produced weights (transfer, import) against the skeleton and options. The unreachable and
// fallback lists stay empty here; they are produced by compute_skin_weights.
WeightDiagnostics diagnose_weights(const Skeleton& skeleton, const VertexWeights& weights, const WeightOptions& options = {});

// ---- Closest-surface weight transfer ----

// Coordinate contract: source and target positions are both in the skeleton's armature space, in metres; no transform
// is applied between them. Vertex order is the order of each mesh's positions (the welded order of the mesh source).
struct TransferOptions {
    double max_distance_m{0.01};   // applied after the tie selection: a vertex whose selected triangle is farther is
                                   // too_distant, even when another allowed triangle lies within this radius
    double tie_tolerance_m{1e-9};  // triangles within this of the closest distance tie; the lowest source index wins
    int max_influences{4};
    double min_weight{1e-4};       // smaller blended influences are pruned before renormalising
    // Degenerate source triangle policy (zero area: |cross| <= 1e-12 * longest squared edge, the sliver test). false:
    // the whole input is refused naming the first one. true: each one is excluded from the search and listed in
    // TransferResult::skipped_degenerate_source; its corners still take weights through the adjacent triangles.
    bool skip_degenerate_source{false};
    // Allowed source regions: both empty (unrestricted) or both sized. A target vertex takes only source triangles
    // whose label equals its own; label -1 excludes a source triangle and leaves a target vertex unmapped.
    std::vector<int> source_triangle_region;  // one label per source triangle
    std::vector<int> target_vertex_region;    // one label per target vertex
};

struct TransferResult {
    VertexWeights weights;                 // per target vertex; empty for unmapped, too-distant and invalid vertices
    std::vector<std::int64_t> source_triangle;  // selected allowed source triangle per vertex (tie policy), -1 when none
    std::vector<double> distance_m;        // distance to that selected triangle, +inf when none
    std::vector<std::uint32_t> unmapped;   // no allowed source triangle (label -1 or a region without source triangles)
    std::vector<std::uint32_t> too_distant; // selected triangle beyond max_distance_m
    std::vector<std::uint32_t> invalid;    // blended weights pruned to nothing or failing diagnose_weights
    std::size_t pruned_vertices{};         // vertices that had more than max_influences blended influences
    std::vector<std::uint32_t> skipped_degenerate_source;  // source triangles excluded by skip_degenerate_source, ascending
    WeightDiagnostics diagnostics;         // diagnose_weights of the candidate (unweighted vertices show as zero_weight)
    bool ok() const { return unmapped.empty() && too_distant.empty() && invalid.empty(); }
};

// Closest-triangle search over a subset of a mesh's triangles: the median-split box hierarchy transfer_weights uses,
// also used by the ROM coverage check. The mesh is referenced, not copied, and must outlive the search; its triangle
// indices must be valid.
class TriangleSearch {
public:
    TriangleSearch(const IndexedMesh& mesh, std::vector<std::uint32_t> triangles);
    struct Hit {
        std::int64_t triangle{-1};                                  // -1 for a search without triangles
        double distance_m{std::numeric_limits<double>::infinity()};
        Vec3 point{};                                               // closest point on that triangle
    };
    // Among triangles within tie_m of the closest distance, the lowest triangle index, whatever the traversal order.
    // distance_m is that triangle's own distance (up to tie_m above the closest).
    Hit closest(Vec3 p, double tie_m = 0.0) const;
    bool empty() const { return order_.empty(); }

private:
    struct Node {
        Vec3 lo{}, hi{};
        std::uint32_t left{}, right{}, start{}, count{};  // a leaf when count > 0
    };
    std::uint32_t build(std::uint32_t start, std::uint32_t count);
    const IndexedMesh* mesh_{};
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
};

// Each target vertex takes the closest point of the closest allowed source triangle (a bounding-volume hierarchy per
// region; no all-pairs search) and blends the three corner weight lists by that point's barycentric coordinates,
// then prunes to max_influences and min_weight (ties by lower bone index) and renormalises to sum 1.
// Tie policy: among triangles whose distance is within tie_tolerance_m of the closest, the lowest source triangle
// index wins, independently of the traversal order. distance_m and max_distance_m apply to that selected triangle,
// which may lie up to tie_tolerance_m farther than the closest one. Source and target meshes, skeleton and source
// weights are only read; the result is a new weights candidate.
// Throws std::invalid_argument on an invalid skeleton, invalid options or regions of the wrong size, nonfinite
// positions, a bad triangle index, a degenerate source triangle (zero area) unless skip_degenerate_source, no
// nondegenerate source triangle left, source weights of the wrong size, or
// source weights that fail diagnose_weights (missing or non-deform bone, negative/nonfinite weight, zero or
// unnormalised sum; up to 8 influences accepted).
TransferResult transfer_weights(const IndexedMesh& source, const VertexWeights& source_weights, const IndexedMesh& target,
                                const Skeleton& skeleton, const TransferOptions& options = {});

// ---- Range-of-motion contacts ----

// Port of rom_contacts.repeats_rest_contact: a pose contact only repeats a rest contact when the two triangles were
// under tol apart at rest AND moved together: the second triangle, carried by the first triangle's bone matrix
// (rest to pose), lands within tol of its posed position.
bool repeats_rest_contact(double rest_gap_m, const std::array<Vec3, 3>& rest_b, const std::array<Vec3, 3>& posed_b,
                          const Mat4& bone_a, double tol_m = 0.002);

// Exact distance between two triangles (0 when they touch or cross).
double triangle_distance(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b);

struct ContactPart {
    std::string name;
    std::vector<Vec3> rest;                              // rest vertex positions
    std::vector<Vec3> posed;                             // same vertices in the pose
    std::vector<std::array<std::uint32_t, 3>> triangles;
    Mat4 rest_to_pose{kIdentity};                        // the part's bone matrix (rest to pose)
};

struct Contact {
    std::size_t part_a{}, triangle_a{}, part_b{}, triangle_b{};
    double posed_distance_m{};
    double rest_distance_m{};
};

struct ContactReport {
    std::vector<Contact> new_contacts;   // under tol in the pose and not a repeated rest contact
    std::size_t repeated_rest_contacts{}; // under tol in the pose, but a rest contact carried rigidly
};

// Triangle pairs of different parts under tol in the pose; those repeating a rest contact are counted, not reported.
// Throws std::invalid_argument on mismatched rest/posed sizes, bad indices, nonfinite input or a nonpositive tol.
ContactReport find_new_contacts(const std::vector<ContactPart>& parts, double tol_m = 0.002);

// ---- weights document ----

// "uzasset.skin-weights/1", written by rig.weights and read by every operation that consumes weights: bones by name,
// influences per welded vertex of the mesh source, bound to that file's SHA-256 and to the frame it was computed in.
inline constexpr const char* kWeightsSchema = "uzasset.skin-weights/1";

struct WeightsDocument {
    std::string mesh_sha256, mesh_frame;
    VertexWeights weights;  // bone indices into the skeleton passed to parse_weights_document
};

// Bones are matched to the skeleton by name, so the document may list them in any order. Throws
// std::invalid_argument ("Weights JSON ...") on a malformed document, an unknown bone or a vertex_count that does not
// match the influences.
WeightsDocument parse_weights_document(std::string_view text, const Skeleton& skeleton);
std::string weights_document_json(const Skeleton& skeleton, const VertexWeights& weights, const std::string& mesh_sha256,
                                  const std::string& mesh_frame);
// Refuses (std::invalid_argument) a document of another mesh file, frame or vertex count. subject names the document
// and mesh the mesh source in the messages ("Weights", "the mesh source"; "Source weights", "source_mesh").
void require_weights_for(const WeightsDocument& document, const std::string& mesh_sha256, const std::string& mesh_frame,
                         std::size_t vertices, const std::string& subject = "Weights",
                         const std::string& mesh = "the mesh source");

} // namespace uzasset::rig
