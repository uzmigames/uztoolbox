#pragma once
// Native rigid assembly: rigid transforms with uniform scale only, part records (source hash, anatomical side,
// game slot, attachment and pivot rule), measurements, pivot and side checks, and an append-only revision log
// with undo. Assembly never deforms a part: transforms are applied to copies and sources are never modified.
//
// Frame convention (Blender authoring frame): metres, +Z up, the creature faces -Y. With the default
// SideConvention::left_positive_x the creature's anatomical left is +X. Hand items: origin at the grip centre,
// item axis +Z toward the working end, front -Y. Head items: origin at the headband centre.
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace uzasset::assembly {

// ---- Units (explicit; the assembly frame is metres) ----
constexpr double cm_to_m(double cm) { return cm * 0.01; }
constexpr double m_to_cm(double m) { return m * 100.0; }

// ---- Rigid transform ----
struct Quat { double w{1.0}, x{}, y{}, z{}; };

// p' = translation_m + uniform_scale * R(rotation) * p
struct RigidTransform {
    Vec3 translation_m{};
    Quat rotation{};          // must be unit length within kUnitQuatTolerance
    double uniform_scale{1.0}; // must be finite and > 0
};

inline constexpr double kUnitQuatTolerance = 1e-9;

// Throws std::invalid_argument for nonfinite values, a non-unit quaternion or a scale <= 0.
void validate(const RigidTransform& t);

// Unit quaternion for a rotation of `radians` about `axis` (normalised here; a zero axis throws).
Quat axis_angle(Vec3 axis, double radians);
// Explicit normalisation for callers holding an approximate quaternion. A zero quaternion throws.
Quat normalized(Quat q);

// compose(a, b) applies b first, then a. The result's quaternion is renormalised.
RigidTransform compose(const RigidTransform& a, const RigidTransform& b);
RigidTransform inverse(const RigidTransform& t);
Vec3 apply(const RigidTransform& t, Vec3 p);
// Returns a transformed copy; the source mesh is never modified. Topology, winding, UVs and ids are kept.
IndexedMesh apply(const RigidTransform& t, const IndexedMesh& source);

using Matrix4 = std::array<std::array<double, 4>, 4>; // row-major, p' = M * [p, 1]
Matrix4 to_matrix(const RigidTransform& t);
// Decomposes an affine matrix into a rigid transform with uniform scale. Rejects (std::invalid_argument) a
// projective last row, singular or mirrored linear part (determinant <= 0), nonuniform scale and shear.
// `tolerance` is relative to the mean axis scale.
RigidTransform from_matrix(const Matrix4& m, double tolerance = 1e-9);

// ---- Part records ----
enum class Side { left, right, center, pair }; // pair: both sides generated together in one source (hands, boots)
enum class Slot { anatomy, helm, body_garment, pants, chest, footwear, hand_item, tack };
enum class PivotRule { none, hand_item_grip, head_item_headband };
enum class SideConvention { left_positive_x, left_negative_x };

std::string_view to_string(Side v);
std::string_view to_string(Slot v);
std::string_view to_string(PivotRule v);
std::string_view to_string(SideConvention v);
// Parsers throw std::invalid_argument for an unknown name.
Side parse_side(std::string_view s);
Slot parse_slot(std::string_view s);
PivotRule parse_pivot_rule(std::string_view s);
SideConvention parse_side_convention(std::string_view s);

// The pivot rule a slot requires: hand_item -> hand_item_grip, helm -> head_item_headband, others -> none.
PivotRule required_pivot(Slot slot);

struct Attachment {
    std::string socket;      // e.g. "hand_r", "head"; may be empty
    std::string parent_part; // id of the part it is attached to; empty for none
    PivotRule pivot{PivotRule::none};
};

// Landmark names used by the pivot rules (positions in the part's source frame, metres).
inline constexpr std::string_view kGripCentre = "grip_centre";
inline constexpr std::string_view kWorkingEnd = "working_end";
inline constexpr std::string_view kFront = "front";
inline constexpr std::string_view kHeadbandCentre = "headband_centre";

struct PartRecord {
    std::string id;            // [A-Za-z0-9_.-], 1..128 characters, unique in an assembly
    std::string source_path;   // UTF-8, as registered
    std::string source_sha256; // 64 lowercase hex characters of the source file bytes
    Side side{Side::center};
    Slot slot{Slot::anatomy};
    Attachment attachment;
    std::map<std::string, Vec3> landmarks; // named points in the source frame, metres
};

// Throws std::invalid_argument for an invalid id, path or hash, nonfinite landmarks, or a pivot rule that does
// not match the slot (required_pivot).
void validate(const PartRecord& part);

// SHA-256 as 64 lowercase hex characters (Windows BCrypt).
std::string sha256_hex(std::string_view bytes);
// Streams the file; throws std::runtime_error when it cannot be read.
std::string sha256_file(const std::filesystem::path& path);
// Builds a record whose source_sha256 is computed from the file bytes now.
PartRecord record_from_file(std::string id, const std::filesystem::path& source, Side side, Slot slot,
                            Attachment attachment, std::map<std::string, Vec3> landmarks = {});
// Source preservation: true when the file still hashes to the recorded source_sha256.
bool source_unchanged(const PartRecord& part, const std::filesystem::path& source);

// ---- Measurements ----
struct Bounds { Vec3 min{}, max{}; };

Bounds bounds(const IndexedMesh& mesh);   // throws std::invalid_argument when the mesh has no positions
inline double height_m(const Bounds& b) { return b.max.z - b.min.z; } // +Z up
inline Vec3 dimensions_m(const Bounds& b) { return {b.max.x - b.min.x, b.max.y - b.min.y, b.max.z - b.min.z}; }
// Area-weighted surface centroid; throws std::invalid_argument when the total area is zero.
Vec3 surface_centroid(const IndexedMesh& mesh);

// A covered-anatomy cut: a derived copy of the part with the faces hidden under other parts removed. The source
// stays the part's source_path and is never modified; the derivative is a separate file recorded with its hash,
// the rule that produced it and the parts that cover it. Placement uses the part's transform.
struct CoveredCut {
    std::string derivative_path;   // UTF-8, as registered; differs from the part's source_path
    std::string derivative_sha256; // 64 lowercase hex characters; differs from the source hash
    std::string rule;              // how the hidden faces were chosen, e.g. "faces inside the Robe hull removed"
    std::vector<std::string> covered_by; // ids of the covering parts, nonempty, each another part of the assembly
};

struct PlacedPart {
    PartRecord record;
    RigidTransform transform;
    std::optional<CoveredCut> cut; // set by OpRecordCut; the assembly uses the derivative instead of the source
};

// A cut only deletes geometry: every derivative triangle is a source triangle (same positions, bitwise, and the
// same winding up to rotation), and at least one source triangle is gone.
struct CutCheck {
    bool passed{false};
    std::size_t source_triangles{};
    std::size_t derivative_triangles{};
    std::size_t removed_triangles{};  // source_triangles - matched derivative triangles
    std::size_t foreign_triangles{};  // derivative triangles that are not source triangles
    std::vector<std::string> failures;
};
CutCheck check_cut(const IndexedMesh& source, const IndexedMesh& derivative);

// ---- Multiview evidence: deterministic CPU orthographic silhouette/depth raster of the assembly ----
// Six fixed views in the assembly frame (+Z up, the creature faces -Y, anatomical left per SideConvention):
// front (camera ahead of the creature), back, left and right (camera on that anatomical side), front_three_quarter
// (camera at front-left, 45 degrees) and rear_three_quarter (camera at rear-right, 45 degrees). Every view frames
// the same bounding sphere (the overall bounds' centre and half diagonal), so one pixel is the same size in metres
// in all six images and proportions compare directly.
enum class EvidenceView { front, back, left, right, front_three_quarter, rear_three_quarter };
inline constexpr std::array<EvidenceView, 6> kEvidenceViews{EvidenceView::front, EvidenceView::back,
                                                            EvidenceView::left, EvidenceView::right,
                                                            EvidenceView::front_three_quarter,
                                                            EvidenceView::rear_three_quarter};
std::string_view to_string(EvidenceView v);

struct ViewBasis { Vec3 forward, right, up; }; // forward: from the camera into the scene; unit vectors
ViewBasis view_basis(EvidenceView view, SideConvention convention);

struct RasterOptions {
    std::uint32_t size_px{512}; // square image side, 16..8192
    double margin{0.05};        // fraction of the sphere diameter added on each side, 0..1
};

struct ViewRaster {
    EvidenceView view{};
    std::uint32_t size_px{};
    double pixel_size_m{};
    Vec3 centre_m{};
    double radius_m{};
    // Row-major, top row first. 0 = background; otherwise 1 (farthest, depth +radius) .. 65535 (nearest, -radius).
    std::vector<std::uint16_t> depth;
    std::vector<std::int32_t> part;          // index into the meshes, -1 = background
    std::vector<std::size_t> part_pixels;    // visible pixels per mesh
    std::size_t covered_pixels{};
};

// Pixel centres are sampled; both windings are filled; ties keep the earlier triangle. Throws
// std::invalid_argument for bad options, a degenerate frame or more than 2^31 meshes.
ViewRaster rasterize_view(const std::vector<IndexedMesh>& placed, EvidenceView view, SideConvention convention,
                          const Bounds& frame, const RasterOptions& options = {});
// The depth image as a 16-bit greyscale PNG (pinned spng), deterministic bytes for the same raster.
std::string encode_depth_png(const ViewRaster& raster);

struct PartMeasurement {
    std::string part_id;
    Bounds world_bounds;
    double height_m{};
    Vec3 dimensions_m{};
    Vec3 surface_centroid_m{};
    std::map<std::string, Vec3> landmarks_world;
};

// `source` is the part's source mesh in its own frame; it is transformed by the placement, never modified.
PartMeasurement measure(const PlacedPart& part, const IndexedMesh& source);

struct SideFinding {
    std::string part_id;
    Side declared{};
    double centroid_x_m{};
    std::string issue;
};

// Left/right parts are flagged unless their centroid lies on their own side beyond `tolerance_m`; a pair is
// flagged unless its bounds reach beyond `tolerance_m` on both sides. Center parts are not side-checked.
std::optional<SideFinding> check_side(const PartRecord& part, const PartMeasurement& m, SideConvention convention,
                                      double tolerance_m = 0.005);

// ---- Pivot validation (part geometry in its own export frame) ----
struct PivotTolerances {
    double origin_m{0.002};          // anchor landmark distance from the origin
    double axis_deg{2.0};            // hand item: grip -> working end against +Z
    double front_deg{5.0};           // hand item: declared front direction against -Y (XY plane)
    double section_centre_m{0.002};  // XY centre of the z = 0 section against the origin
};

struct PivotReport {
    PivotRule rule{PivotRule::none};
    bool passed{true};
    std::vector<std::string> failures;
    std::vector<std::string> notes;
    std::optional<double> anchor_distance_m;
    std::optional<double> axis_error_deg;
    std::optional<Vec2> section_centre_m; // centre of the XY bounds of the mesh section by the plane z = 0
};

// hand_item_grip: grip_centre at the origin, grip_centre -> working_end along +Z, the z = 0 section centred on
// the axis, and the optional front landmark toward -Y. head_item_headband: headband_centre at the origin and the
// z = 0 section centred. Missing landmarks or an empty section fail explicitly.
PivotReport validate_pivot(const PartRecord& part, const IndexedMesh& source, const PivotTolerances& tol = {});

// ---- Assembly document ----
struct AssemblyState {
    std::vector<PlacedPart> parts; // ordered
};

struct OpAddPart { PartRecord part; RigidTransform transform; };
struct OpSetTransform { std::string part_id; RigidTransform transform; };
struct OpRemovePart { std::string part_id; };
// Records (cut set) or clears (cut empty) the part's covered-anatomy derivative. A covering part cannot be removed
// while a cut names it.
struct OpRecordCut { std::string part_id; std::optional<CoveredCut> cut; };
using Operation = std::variant<OpAddPart, OpSetTransform, OpRemovePart, OpRecordCut>;

struct Revision {
    std::size_t number{};   // 1..N; 0 is the empty root state
    std::size_t parent{};   // the revision this operation was applied to
    Operation op;
    std::string state_sha256; // SHA-256 of the canonical JSON of the state after the operation
};

// Canonical JSON (sorted keys, shortest round-trip numbers) of a state, and its SHA-256.
std::string canonical_json(const AssemblyState& state);
std::string state_sha256(const AssemblyState& state);

struct AssemblyMeasurement {
    std::vector<PartMeasurement> parts; // assembly order
    Bounds overall;
    std::vector<SideFinding> side_findings;
};

// Every part needs its source mesh in `sources` (by part id); a missing one throws std::invalid_argument.
AssemblyMeasurement measure_assembly(const AssemblyState& state, const std::map<std::string, IndexedMesh>& sources,
                                     SideConvention convention, double side_tolerance_m = 0.005);

// Append-only revision tree. apply() appends a revision on top of the head and moves the head to it; undo()
// moves the head back to its parent; checkout() moves it to any recorded revision. Recorded revisions are never
// rewritten or removed, so undone work stays in history.
class AssemblyDocument {
public:
    explicit AssemblyDocument(std::string name, SideConvention convention = SideConvention::left_positive_x);

    // Validates the operation against the head state (unique ids, known ids, rigid transform, attachments to
    // existing parts, no removal of a part others attach to). Throws std::invalid_argument; nothing is recorded
    // on failure. Returns the new revision number.
    std::size_t apply(const Operation& op);
    void undo();                          // throws std::logic_error at the root
    void checkout(std::size_t revision);  // throws std::out_of_range for an unknown revision

    const std::string& name() const { return name_; }
    SideConvention convention() const { return convention_; }
    std::size_t head() const { return head_; }
    const AssemblyState& state() const { return states_[head_]; }
    const AssemblyState& state_at(std::size_t revision) const;
    const std::vector<Revision>& revisions() const { return revisions_; }
    std::string state_sha256() const;

    // Canonical document JSON; from_json replays every revision and rejects a recorded hash that differs from
    // the replayed state (std::invalid_argument).
    std::string to_json() const;
    static AssemblyDocument from_json(std::string_view json);
    std::string document_sha256() const;

private:
    std::string name_;
    SideConvention convention_;
    std::vector<Revision> revisions_;
    std::vector<AssemblyState> states_; // states_[0] is the empty root; states_[n] after revision n
    std::size_t head_{0};
};

} // namespace uzasset::assembly
