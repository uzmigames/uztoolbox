#pragma once
// Hair curves to hair cards, with attachment, crossing, coverage, tangent and motion diagnostics (phase24 items 1.1 to 1.5).
// Realistic hair is never generated as a fused high: it is authored as strand curves and delivered as cards
// (camera-independent ribbons with a strand atlas) or as a groom from the same curves. All lengths are metres.
#include "uzasset/indexed_mesh.hpp"
#include "uzasset/rom.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset {

// One rectangle of the strand atlas. U spans the card width (left edge u_min, right edge u_max); V runs from
// root_v at the root to tip_v at the tip, so either atlas convention (root at the bottom or at the top) is expressible.
struct AtlasSlot {
    double u_min{0.0}, u_max{1.0};
    double root_v{0.0}, tip_v{1.0};
};

// A guide strand: a polyline from root (points[0]) to tip, in metres.
struct HairStrand {
    std::string group;                 // mane, forelock, tail, feathering, ...
    std::vector<Vec3> points;          // at least two, root first
    double root_width_m{0.02};
    double tip_width_m{0.01};          // width varies linearly from root to tip along the full strand length
    double root_taper_fraction{0.0};   // over this fraction of the length the width ramps up from root_taper_start
    double root_taper_start{0.35};     // width factor at the very root when root_taper_fraction > 0
    double cut_fraction{1.0};          // in (0, 1]: the card stops at this fraction of the strand length
    std::int32_t slot{-1};             // atlas slot index, or -1 to choose one with the seeded jitter
    std::optional<Vec3> facing;        // card front direction at the root; absent: the body normal at the root
};

struct HairCurveSet {
    std::vector<AtlasSlot> atlas_slots; // at least one
    std::vector<HairStrand> strands;
};

struct HairCardOptions {
    std::uint64_t seed{0};
    std::uint32_t segments{8};         // card segments per strand (resampled by arc length)
    double width_jitter{0.0};          // in [0, 1): width scale drawn in [1 - width_jitter, 1]
    std::uint32_t material_domain{0};  // material domain of every card triangle (the hair texture set)
};

struct HairCardRecord {
    std::string group;
    Vec3 root{};
    double length_m{};                 // arc length of the card (the kept part of the strand)
    double strand_length_m{};          // arc length of the whole strand
    std::uint32_t slot{};
    double width_scale{1.0};           // the drawn jitter factor
    std::uint32_t first_vertex{};      // card vertices: 2 * (segments + 1), left/right pairs from root to tip
    std::uint32_t first_triangle{};    // card triangles: 2 * segments, two per segment from root to tip
    std::uint32_t triangle_count{};
};

struct HairCards {
    IndexedMesh mesh;                  // every card; corner UVs inside the atlas slots; source_triangle = own index
    std::vector<HairCardRecord> cards; // one per strand, same order
};

// Builds one ribbon per strand. The width direction starts perpendicular to the root tangent and the facing (the
// strand's own, else the normal of the body triangle nearest to the root) and is carried along the curve by
// rotation-minimising (double reflection) parallel transport, so cards do not twist. Card front = across x tangent.
// A cut card keeps the atlas tip: V is renormalised over the kept length (root_v at the root, tip_v at its end).
// Deterministic: per-strand draws come from splitmix64(seed, strand index). Throws std::invalid_argument on invalid
// input or when a strand without facing has no body to read its root normal from.
HairCards build_hair_cards(const HairCurveSet& curves, const HairCardOptions& options, const IndexedMesh* body = nullptr);

struct HairDiagnosticOptions {
    double root_tolerance_m{0.002};    // roots farther than this from the support surface are reported as detached
    std::uint32_t root_segments_exempt{1}; // the first segments of a card sit at the attachment and are not crossings
    // The declared support surface (scalp, mane crest, tail dock): one flag per body triangle, nonzero = support. Empty:
    // the whole body. Root distances, the reversed test and coverage are measured against the support triangles only;
    // crossings are tested against every body triangle.
    std::vector<std::uint8_t> support_region;
    double coverage_radius_m{0.02};    // > 0: a support triangle is covered when its centroid lies within this of a root
    double max_turn_deg{45.0};         // largest turn between consecutive card segments (centre line or UV tangent)
};

struct HairCardDiagnostic {
    std::size_t card{};
    std::string group;
    double root_distance_m{};          // exact distance from the root to the nearest body triangle
    Vec3 nearest_body_point{};
    double root_facing_cos{};          // cosine between the card front at the root and the body normal there
    bool reversed{};                   // root_facing_cos < 0: the card front faces into the body
    bool detached{};                   // root_distance_m > root_tolerance_m
    std::uint64_t crossings{};         // card triangle / body triangle pairs that intersect (exact test)
    std::optional<std::uint32_t> first_crossing_segment;
    std::uint32_t support_triangle{};  // body triangle index of nearest_body_point
    Vec3 bounds_min{}, bounds_max{};   // axis-aligned bounds of the card vertices
    // Tangent continuity along the card, from root to tip. The centre line runs through the midpoints of the vertex
    // pairs; the UV tangent of a triangle is dP/du (the direction of increasing U, across the card).
    double max_centre_turn_deg{};      // largest angle between consecutive centre-line segments
    double max_tangent_turn_deg{};     // largest angle between the UV tangents of consecutive triangles
    std::uint32_t tangent_flips{};     // consecutive triangles whose UV tangents oppose or whose UV winding differs
    std::uint32_t uv_degenerate{};     // triangles with zero UV area (no tangent), or no corner UVs at all
    bool tangent_continuous{};         // no flip, no degenerate UV, both turns within max_turn_deg
};

struct HairGroupCounts {
    std::size_t cards{}, detached{}, reversed{}, crossing_cards{}, tangent_discontinuous{};
    std::uint64_t crossings{};
    Vec3 bounds_min{}, bounds_max{};
};

struct HairDiagnostics {
    std::vector<HairCardDiagnostic> cards;
    std::map<std::string, HairGroupCounts> groups;
    std::vector<std::size_t> detached_cards; // card indices with roots beyond the tolerance
    std::vector<std::size_t> reversed_cards;
    std::vector<std::size_t> tangent_discontinuous_cards;
    std::uint64_t total_crossings{};
    double max_root_distance_m{};
    double root_tolerance_m{};
    Vec3 bounds_min{}, bounds_max{};       // every card vertex (zero when there are no cards)
    // Coverage of the declared support surface by the roots.
    std::size_t support_triangles{};
    double support_area_m2{}, covered_area_m2{}, coverage{}; // coverage = covered / support area
    double coverage_radius_m{};
    double max_turn_deg{};
    // Rig-ready is decided by these measurements only, never by appearance: at least one card, every root within the
    // tolerance of the support, no reversed card, no crossing and tangent-continuous cards. Each failed condition is
    // named in rig_ready_blockers.
    bool rig_ready{};
    std::vector<std::string> rig_ready_blockers;
};

// Measures the cards against the body (outward winding assumed). Throws std::invalid_argument on an empty body,
// nonfinite input, a support region of the wrong size or without triangles, a nonpositive coverage radius, a turn
// limit outside [0, 180] or a card bundle that does not match its mesh. Deterministic.
HairDiagnostics diagnose_hair_cards(const HairCards& cards, const IndexedMesh& body, const HairDiagnosticOptions& options = {});

// ---- cards in motion ----

struct HairMotionOptions {
    std::vector<std::uint8_t> support_region; // as HairDiagnosticOptions::support_region
    double root_tolerance_m{0.002};           // roots farther than this from the (posed) support are detached
    double stick_tolerance_m{0.001};          // a posed root may sit this much farther from its attachment point than at rest
};

struct HairCardMotion {
    std::size_t card{};
    std::string group;
    double rest_offset_m{};            // |root - attachment point| at rest
    double posed_offset_m{};           // |posed root - posed attachment point|
    double posed_root_distance_m{};    // posed root to the nearest posed support triangle
    double length_ratio{1.0};          // posed over rest centre-line length of the card
    bool slipped{};                    // posed_offset_m > rest_offset_m + stick_tolerance_m
    bool detached{};                   // posed_root_distance_m > root_tolerance_m
};

struct HairPoseMotion {
    std::string pose;
    std::vector<HairCardMotion> cards;
    std::vector<std::size_t> slipped_cards, detached_cards;
    double max_posed_offset_m{}, max_posed_root_distance_m{};
};

struct HairMotion {
    // Each root is attached at rest to the closest point of its nearest support triangle (barycentric coordinates);
    // the attachment point is posed as the same barycentric point of the posed triangle.
    std::vector<std::uint32_t> attachment_triangle;  // per card
    std::vector<std::array<double, 3>> attachment_barycentric;
    std::vector<double> rest_root_distance_m;        // per card
    std::vector<std::size_t> detached_at_rest;
    rig::VertexWeights card_weights;                 // per card vertex, as used for skinning
    bool derived_weights{};                          // true: every card vertex took its root attachment's blended weights
    std::vector<HairPoseMotion> poses;
    // Rig-ready in motion: at least one card and one pose, every root attached at rest and in every pose, and no root
    // slipping in any pose. Each failed condition is named in rig_ready_blockers.
    bool rig_ready{};
    std::vector<std::string> rig_ready_blockers;
};

// Poses the body and the cards with linear blend skinning (rom.hpp) and measures root stickiness; no physics.
// card_weights null: each card vertex takes the weights of its root attachment point, blended from the three corner
// weights by the barycentric coordinates (largest four kept, ties by bone index, renormalised), so the card follows
// its root. Throws std::invalid_argument on an invalid skeleton, weights or poses (see rig::skin_positions and
// rig::validate_pose_set), on an empty or invalid body, a support region of the wrong size or without triangles, or a
// card bundle that does not match its mesh. Deterministic.
HairMotion hair_cards_in_motion(const HairCards& cards, const IndexedMesh& body, const rig::Skeleton& skeleton,
                                const rig::VertexWeights& body_weights, const std::vector<rig::Pose>& poses,
                                const HairMotionOptions& options = {}, const rig::VertexWeights* card_weights = nullptr);
std::string hair_motion_to_json(const HairMotion& motion);

// Exact geometric predicates used by the diagnostics (adaptive floating-point expansions, no rounding error).
// orient3d: sign of det[a - d; b - d; c - d]; 0 when the four points are coplanar.
int orient3d_sign(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d);
// Closed triangles: touching counts as intersecting. Degenerate (zero-area) triangles never intersect.
bool triangles_intersect(const Vec3& a0, const Vec3& a1, const Vec3& a2, const Vec3& b0, const Vec3& b1, const Vec3& b2);
// Closest point on a closed triangle (Ericson, Real-Time Collision Detection 5.1.5).
Vec3 closest_point_on_triangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c);

// JSON schema "uzasset.hair_curves/1", units metres. Writing then reading gives an identical set; writing it again
// gives an identical string. Reading throws std::invalid_argument on a malformed or invalid document.
std::string hair_curves_to_json(const HairCurveSet& curves);
HairCurveSet hair_curves_from_json(std::string_view text);
std::string hair_diagnostics_to_json(const HairDiagnostics& diagnostics);

} // namespace uzasset
