#include "uzasset/rom.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace uzasset;
using namespace uzasset::rig;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

constexpr double kRadius = 0.1;
constexpr int kSegments = 16;
constexpr int kRings = 33;  // z = 0, 1/16, ..., 2

Bone bone(std::string name, int parent, Vec3 head, Vec3 tail) {
    Bone b;
    b.name = std::move(name);
    b.parent = parent;
    b.head = head;
    b.tail = tail;
    b.bind = kIdentity;
    b.bind[3] = head.x;
    b.bind[7] = head.y;
    b.bind[11] = head.z;
    return b;
}

// Two bones along +Z: upper (0,0,0)-(0,0,1), lower (0,0,1)-(0,0,2), child of upper.
Skeleton arm() { return Skeleton{{bone("upper", -1, {0, 0, 0}, {0, 0, 1}), bone("lower", 0, {0, 0, 1}, {0, 0, 2})}}; }

// Open tube (radius 0.1 by default) around the Z axis from z = 0 to 2, outward winding.
IndexedMesh cylinder(double radius = kRadius) {
    IndexedMesh m;
    for (int k = 0; k < kRings; ++k) {
        const double z = 2.0 * k / (kRings - 1);
        for (int j = 0; j < kSegments; ++j) {
            const double a = 2.0 * std::numbers::pi * j / kSegments;
            m.positions.push_back({radius * std::cos(a), radius * std::sin(a), z});
        }
    }
    for (int k = 0; k + 1 < kRings; ++k)
        for (int j = 0; j < kSegments; ++j) {
            const auto a = static_cast<std::uint32_t>(k * kSegments + j);
            const auto b = static_cast<std::uint32_t>(k * kSegments + (j + 1) % kSegments);
            const auto c = static_cast<std::uint32_t>((k + 1) * kSegments + j);
            const auto d = static_cast<std::uint32_t>((k + 1) * kSegments + (j + 1) % kSegments);
            m.triangles.push_back({a, b, d});
            m.triangles.push_back({a, d, c});
        }
    return m;
}

VertexWeights rigid_weights(const IndexedMesh& m) {
    VertexWeights w;
    for (const Vec3& p : m.positions) w.push_back({{p.z >= 1.0 ? 1 : 0, 1.0}});
    return w;
}

// Linear blend from upper to lower over z in [0.75, 1.25]; 0.5 / 0.5 on the elbow ring.
VertexWeights blended_weights(const IndexedMesh& m) {
    VertexWeights w;
    for (const Vec3& p : m.positions) {
        const double t = std::clamp((p.z - 0.75) / 0.5, 0.0, 1.0);
        if (t == 0.0) w.push_back({{0, 1.0}});
        else if (t == 1.0) w.push_back({{1, 1.0}});
        else w.push_back({{0, 1.0 - t}, {1, t}});
    }
    return w;
}

BoneRotation euler(std::string b, RotationSpace space, double x, double y, double z) {
    BoneRotation r;
    r.bone = std::move(b);
    r.space = space;
    r.euler_xyz_deg = std::array<double, 3>{x, y, z};
    r.rotation = quat_from_euler_xyz_deg(x, y, z);
    return r;
}

double dist(Vec3 a, Vec3 b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

bool bitwise_equal(const std::vector<Vec3>& a, const std::vector<Vec3>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::memcmp(&a[i], &b[i], sizeof(Vec3)) != 0) return false;
    return true;
}

const PoseEvidence* find_pose(const RomReport& r, const std::string& name) {
    for (const auto& p : r.poses)
        if (p.name == name) return &p;
    return nullptr;
}

void test_identity() {
    const IndexedMesh m = cylinder();
    const Skeleton s = arm();
    const VertexWeights w = blended_weights(m);
    const Pose rest{"rest", {}};
    const Pose zeros{"zeros", {euler("upper", RotationSpace::local, 0, 0, 0), euler("lower", RotationSpace::armature, 0, 0, 0)}};
    check(bitwise_equal(skin_positions(m.positions, w, pose_skinning_matrices(s, rest)), m.positions), "rest pose is bitwise the rest mesh");
    check(bitwise_equal(skin_positions(m.positions, w, pose_skinning_matrices(s, zeros)), m.positions), "zero Euler pose is bitwise the rest mesh");
    const RomReport r = run_rom(m, s, w, {"rest", "zeros"}, PoseSet{"test", {"rest", "zeros"}, {rest, zeros}});
    check(r.status == "pass", "identity poses pass");
    for (const auto& p : r.poses) {
        check(p.max_displacement_m == 0.0 && p.new_contacts == 0 && p.self_intersections == 0 && p.inverted_triangles == 0 &&
                  p.stretched_edges == 0 && p.joint_contacts == 0,
              "identity pose " + p.name + " has no evidence");
    }
    VertexWeights bad = w;
    bad[0] = {{0, 0.5}};
    bool threw = false;
    try {
        (void)skin_positions(m.positions, bad, pose_skinning_matrices(s, rest));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "weights not summing to 1 are rejected");
}

void test_elbow() {
    const IndexedMesh m = cylinder();
    const VertexWeights w = rigid_weights(m);
    const auto tip = [&](int j) { return static_cast<std::size_t>((kRings - 1) * kSegments + j); };
    const auto worst = [&](const std::vector<Vec3>& p, auto expected) {
        double e = 0.0;
        for (int j = 0; j < kSegments; ++j) {
            const double a = 2.0 * std::numbers::pi * j / kSegments;
            e = std::max(e, dist(p[tip(j)], expected(kRadius * std::cos(a), kRadius * std::sin(a))));
        }
        return e;
    };
    Skeleton s = arm();
    // 90 degrees about the elbow's local X: (rc, rs, 2) -> (rc, -1, 1 + rs)
    const auto local = skin_positions(m.positions, w, pose_skinning_matrices(s, {"bend", {euler("lower", RotationSpace::local, 90, 0, 0)}}));
    const double e1 = worst(local, [](double c, double sn) { return Vec3{c, -1.0, 1.0 + sn}; });
    std::cout << "elbow local 90: tip error " << e1 << " m\n";
    check(e1 < 1e-12, "local 90 degree elbow puts the tip at the analytic position");
    const auto armature = skin_positions(m.positions, w, pose_skinning_matrices(s, {"bend", {euler("lower", RotationSpace::armature, 90, 0, 0)}}));
    check(worst(armature, [](double c, double sn) { return Vec3{c, -1.0, 1.0 + sn}; }) < 1e-12, "armature 90 degree elbow matches");
    // shoulder 90 + elbow 90 (armature axes, about the posed elbow): (rc, rs, 2) -> (rc, -1 - rs, -1)
    const auto both = skin_positions(m.positions, w, pose_skinning_matrices(s, {"both", {euler("upper", RotationSpace::local, 90, 0, 0),
                                                                                        euler("lower", RotationSpace::armature, 90, 0, 0)}}));
    check(worst(both, [](double c, double sn) { return Vec3{c, -1.0 - sn, -1.0}; }) < 1e-12, "parent chain composes about the posed elbow");
    // the elbow's bind frame turned 90 degrees about Z: local X is armature Y, so (rc, rs, 2) -> (1, rs, 1 - rc)
    s.bones[1].bind = {0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1};
    const auto turned = skin_positions(m.positions, w, pose_skinning_matrices(s, {"bend", {euler("lower", RotationSpace::local, 90, 0, 0)}}));
    check(worst(turned, [](double c, double sn) { return Vec3{1.0, sn, 1.0 - c}; }) < 1e-12, "local axes follow the bind frame");
}

void test_fold() {
    // a thin tube (ring spacing 0.0625 m > 1.15 radius) folded 170 degrees at a rigid elbow: the joint band turns inside
    // out (normals beyond 120 degrees from the bone's turn) and the lower half crosses the upper half
    const IndexedMesh m = cylinder(0.03);
    const RomReport r = run_rom(m, arm(), rigid_weights(m), {"fold"},
                                PoseSet{"test", {"fold"}, {{"fold", {euler("lower", RotationSpace::local, 170, 0, 0)}}}});
    const PoseEvidence* p = find_pose(r, "fold");
    check(p != nullptr, "fold executed");
    if (!p) return;
    std::cout << "fold 170: " << p->new_contacts << " new contacts, " << p->joint_contacts << " joint contacts, "
              << p->self_intersections << " self-intersections, " << p->joint_intersections << " joint intersections, "
              << p->inverted_triangles << " inverted, " << p->self_pair_tests << " pair tests\n";
    check(p->new_contacts > 0, "fold reports new contacts");
    check(p->self_intersections > 0, "fold reports self-intersections");
    check(p->inverted_triangles > 0, "fold reports inverted triangles");
    bool cross_bone = !p->contact_pairs.empty();
    for (const auto& c : p->contact_pairs) cross_bone &= c.bone_a != c.bone_b && c.rest_distance_m >= 0.002;
    check(cross_bone, "listed contacts are between the two bones and were apart at rest");
    check(p->status == "fail" && r.status == "fail", "fold fails");
    check(std::find(p->failed_checks.begin(), p->failed_checks.end(), "inverted_triangles") != p->failed_checks.end() &&
              std::find(p->failed_checks.begin(), p->failed_checks.end(), "self_intersections") != p->failed_checks.end(),
          "fold names the failed checks");
    // the narrow-phase bound marks the pose incomplete instead of passing it
    RomOptions tight;
    tight.max_self_pair_tests = 10;
    const RomReport b = run_rom(m, arm(), rigid_weights(m), {"fold"},
                                PoseSet{"test", {"fold"}, {{"fold", {euler("lower", RotationSpace::local, 170, 0, 0)}}}}, tight);
    check(b.poses.size() == 1 && b.poses[0].self_incomplete && b.poses[0].self_pair_tests == 10 && b.status == "incomplete",
          "bounded pair tests flag the pose incomplete");
}

void test_twist() {
    // 180 degrees about the bone axis with a 50/50 elbow ring: the ring collapses onto the axis (candy wrapper)
    const IndexedMesh m = cylinder();
    const RomReport r = run_rom(m, arm(), blended_weights(m), {"twist"},
                                PoseSet{"test", {"twist"}, {{"twist", {euler("lower", RotationSpace::local, 0, 0, 180)}}}});
    const PoseEvidence& p = r.poses.at(0);
    const BoneStretch& upper = p.stretch.at(0);
    std::cout << "twist 180: upper min ratio " << upper.min_ratio << ", p01 " << upper.p01 << ", stretched " << p.stretched_edges
              << ", max displacement " << p.max_displacement_m << " m\n";
    check(upper.min_ratio < 1e-9, "the 50/50 ring collapses to zero length");
    check(p.stretched_edges > 0 && p.status == "fail" &&
              std::find(p.failed_checks.begin(), p.failed_checks.end(), "stretched_edges") != p.failed_checks.end(),
          "twist fails on stretched edges");
    check(std::abs(p.max_displacement_m - 2 * kRadius) < 1e-12, "tip ring moves by the diameter");
}

void test_inventory() {
    const IndexedMesh m = cylinder();
    const VertexWeights w = rigid_weights(m);
    const PoseSet quad = archetype_pose_set("quadruped");
    check(quad.required.size() == 10 && quad.required.front() == "rest" && quad.required.back() == "gallop_reach",
          "quadruped inventory has the 10 poses of quadruped_rom_blender.py");
    // only the rest pose given: every other required pose is named missing
    const RomReport only_rest = run_rom(m, arm(), w, quad.required, PoseSet{"quadruped", quad.required, {{"rest", {}}}});
    std::vector<std::string> expected(quad.required.begin() + 1, quad.required.end());
    check(only_rest.missing == expected, "every missing required pose is named");
    check(only_rest.status == "incomplete" && only_rest.executed == std::vector<std::string>{"rest"}, "partial ROM is incomplete, never pass");
    // the full quadruped set on a two-bone arm: the poses naming absent bones are invalid, named, and not run
    const RomReport full = run_rom(m, arm(), w, quad.required, quad);
    check(full.missing.empty() && full.invalid.size() == 9 && full.status == "incomplete", "unexecutable required poses are named invalid");
    check(std::any_of(full.issues.begin(), full.issues.end(), [](const PoseIssue& i) { return i.code == "unknown_bone" && i.detail == "neck_02"; }),
          "issues name the unknown bone");
    // an extra pose outside the inventory runs and is listed as extra; a duplicate bone is rejected
    PoseSet extra{"test", {"rest"}, {{"rest", {}}, {"wave", {euler("lower", RotationSpace::local, 10, 0, 0)}}}};
    const RomReport e = run_rom(m, arm(), blended_weights(m), {"rest"}, extra);
    check(e.status == "pass" && e.extra == std::vector<std::string>{"wave"}, "extra pose is reported and judged");
    const PoseSet dup{"test", {}, {{"dup", {euler("lower", RotationSpace::local, 10, 0, 0), euler("lower", RotationSpace::local, 5, 0, 0)}}}};
    const auto issues = validate_pose_set(dup, arm());
    check(issues.size() == 1 && issues[0].code == "duplicate_bone", "duplicate bone in a pose is an issue");
    BoneRotation big;
    big.bone = "lower";
    big.rotation = {2, 0, 0, 0};
    check(validate_pose_set(PoseSet{"t", {}, {{"big", {big}}}}, arm()).at(0).code == "nonunit_quaternion", "nonunit quaternion is an issue");
}

void test_json() {
    PoseSet set = archetype_pose_set("quadruped");
    BoneRotation q;
    q.bone = "spine";
    q.space = RotationSpace::local;
    q.rotation = quat_from_euler_xyz_deg(12.5, -7.25, 33.0);
    set.poses.push_back({"custom", {q}});
    const std::string a = pose_set_to_json(set);
    const PoseSet back = pose_set_from_json(a);
    check(back == set, "pose set survives the JSON round trip");
    check(pose_set_to_json(back) == a, "JSON round trip is textually identical");
    bool threw = false;
    try {
        (void)pose_set_from_json(R"({"schema":"uzasset.rom/2","archetype":"x","required":[],"poses":[]})");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "wrong schema rejected");
    threw = false;
    try {
        (void)pose_set_from_json(
            R"({"schema":"uzasset.rom/1","archetype":"x","required":[],"poses":[{"name":"p","rotations":[{"bone":"b","space":"local"}]}]})");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "rotation without angles rejected");
    // the report serialises
    const IndexedMesh m = cylinder();
    const std::string report = rom_report_to_json(run_rom(m, arm(), rigid_weights(m), {"rest", "bend"}, PoseSet{"t", {}, {{"rest", {}}}}));
    check(report.find("\"uzasset.rom-report/1\"") != std::string::npos && report.find("\"missing\": [\n    \"bend\"") != std::string::npos,
          "report JSON names the missing pose");
}

// ---- coverage, follow, renders (phase25 1.3-1.5) ----

// Appends b to a; returns the first triangle index of b.
std::size_t append(IndexedMesh& a, const IndexedMesh& b) {
    const auto offset = static_cast<std::uint32_t>(a.positions.size());
    const std::size_t first = a.triangles.size();
    a.positions.insert(a.positions.end(), b.positions.begin(), b.positions.end());
    for (const auto& t : b.triangles) a.triangles.push_back({t[0] + offset, t[1] + offset, t[2] + offset});
    return first;
}

// Sleeve: an open tube of radius 0.12 from z = 0 to 1.5 (rings 0..24), outward winding; the body continues above it.
IndexedMesh sleeve() {
    IndexedMesh m = cylinder(0.12);
    const std::size_t keep_vertices = 25 * kSegments, keep_triangles = 24 * kSegments * 2;
    m.positions.resize(keep_vertices);
    m.triangles.resize(keep_triangles);
    return m;
}

struct Dressed {
    IndexedMesh mesh;
    LayerDeclaration layers;
};

// Body tube (layer 0) under a sleeve (layer 1) with an opening at z = 1.5.
Dressed dressed() {
    Dressed d;
    d.mesh = cylinder();
    const std::size_t body_triangles = d.mesh.triangles.size();
    append(d.mesh, sleeve());
    d.layers.names = {"body", "sleeve"};
    d.layers.triangle_layer.assign(d.mesh.triangles.size(), 1);
    std::fill(d.layers.triangle_layer.begin(), d.layers.triangle_layer.begin() + static_cast<std::ptrdiff_t>(body_triangles), 0);
    d.layers.cover.push_back({1, 0, 0.05});
    return d;
}

Pose bend_pose() { return Pose{"bend", {euler("lower", RotationSpace::local, 90, 0, 0)}}; }

void test_coverage_and_opening() {
    const Skeleton s = arm();
    const Dressed d = dressed();
    validate_layers(d.layers, d.mesh, s);
    const VertexWeights follow = blended_weights(d.mesh);
    const auto rest_m = pose_skinning_matrices(s, Pose{"rest", {}});
    const PoseCoverage rest = measure_pose_coverage(d.mesh, d.mesh.positions, rest_m, s, d.layers, "rest");
    // Body rings 0..24 (z <= 1.5) lie 2 cm behind the sleeve; ring 25 (z = 1.5625) is 6.6 cm from the rim: the opening.
    check(rest.status == "pass" && rest.cover.size() == 1 && rest.cover[0].covered_rest == 25 * kSegments &&
              rest.cover[0].still_covered == 25 * kSegments && rest.cover[0].poke_through == 0,
          "rest: the 400 body vertices under the sleeve are covered; those past the opening are not counted");
    check(std::abs(rest.cover[0].min_clearance_m - 0.02 * std::cos(std::numbers::pi / kSegments)) < 1e-3 ||
              std::abs(rest.cover[0].min_clearance_m - 0.02) < 1e-3,
          "rest clearance is the 2 cm radial gap (" + std::to_string(rest.cover[0].min_clearance_m) + ")");

    const Pose bend = bend_pose();
    const auto m = pose_skinning_matrices(s, bend);
    const PoseCoverage moved = measure_pose_coverage(d.mesh, skin_positions(d.mesh.positions, follow, m), m, s, d.layers, "bend");
    check(moved.cover[0].covered_rest == 400 && moved.cover[0].poke_through == 0 && moved.status == "pass",
          "a sleeve skinned with the body's weights keeps it covered through a 90 degree bend (still " +
              std::to_string(moved.cover[0].still_covered) + ", uncovered " + std::to_string(moved.cover[0].uncovered) + ")");

    // The sleeve left rigid on the upper bone: the bent forearm leaves through the sleeve wall.
    VertexWeights rigid_sleeve = follow;
    for (std::size_t v = cylinder().positions.size(); v < rigid_sleeve.size(); ++v) rigid_sleeve[v] = {{0, 1.0}};
    const PoseCoverage poke = measure_pose_coverage(d.mesh, skin_positions(d.mesh.positions, rigid_sleeve, m), m, s, d.layers, "bend");
    check(poke.cover[0].poke_through > 0 && poke.cover[0].max_penetration_m > 0.0 && poke.status == "fail" &&
              poke.failed_checks == std::vector<std::string>{"coverage_poke_through"},
          "a sleeve that does not follow the forearm reports poke-through (" + std::to_string(poke.cover[0].poke_through) +
              " vertices, " + std::to_string(poke.cover[0].max_penetration_m) + " m) and fails");
    check(poke.cover[0].poke_through_vertices.size() == std::min<std::size_t>(64, poke.cover[0].poke_through) &&
              std::is_sorted(poke.cover[0].poke_through_vertices.begin(), poke.cover[0].poke_through_vertices.end()),
          "poke-through vertices listed ascending");
    std::cout << "coverage bend: still " << moved.cover[0].still_covered << ", uncovered " << moved.cover[0].uncovered
              << ", clearance " << moved.cover[0].min_clearance_m << " m; rigid sleeve poke-through " << poke.cover[0].poke_through
              << " (max " << poke.cover[0].max_penetration_m << " m), uncovered " << poke.cover[0].uncovered << '\n';
    CoverageOptions loose;
    loose.max_poke_through = poke.cover[0].poke_through;
    check(measure_pose_coverage(d.mesh, skin_positions(d.mesh.positions, rigid_sleeve, m), m, s, d.layers, "bend", loose).status == "pass",
          "the poke-through limit is an explicit option");
    const std::string json = pose_coverage_to_json(poke);
    check(json.find("\"coverage_poke_through\"") != std::string::npos && json.find("\"poke_through_vertices\"") != std::string::npos,
          "coverage JSON names the failed check and the vertices");
}

void test_equipment_and_hair_follow() {
    const Skeleton s = arm();
    Dressed d = dressed();
    // A bracelet quad on the forearm (layer 2) and a hair strip rooted on it (layer 3, roots = its two lower corners).
    IndexedMesh bracelet;
    bracelet.positions = {{0.13, -0.02, 1.5}, {0.13, 0.02, 1.5}, {0.13, 0.02, 1.55}, {0.13, -0.02, 1.55}};
    bracelet.triangles = {{0, 1, 2}, {0, 2, 3}};
    const std::size_t bracelet_first = append(d.mesh, bracelet);
    IndexedMesh hair;
    hair.positions = {{-0.1, -0.01, 1.8}, {-0.1, 0.01, 1.8}, {-0.2, 0.01, 1.7}, {-0.2, -0.01, 1.7}};
    hair.triangles = {{0, 1, 2}, {0, 2, 3}};
    const std::size_t hair_first = append(d.mesh, hair);
    d.layers.names = {"body", "sleeve", "bracelet", "hair"};
    d.layers.triangle_layer.resize(d.mesh.triangles.size(), 2);
    for (std::size_t t = hair_first; t < d.mesh.triangles.size(); ++t) d.layers.triangle_layer[t] = 3;
    const auto bv = static_cast<std::uint32_t>(d.mesh.positions.size() - 8), hv = bv + 4;
    d.layers.follow.push_back({2, 1, "equipment", {}});
    d.layers.follow.push_back({3, 1, "hair", {hv, hv + 1}});
    VertexWeights w = blended_weights(d.mesh);
    for (std::uint32_t v = bv; v < bv + 8; ++v) w[v] = {{1, 1.0}};
    w[hv + 2] = {{0, 0.5}, {1, 0.5}};  // a tip may swing; only the roots are measured
    const Pose bend = bend_pose();
    const auto m = pose_skinning_matrices(s, bend);
    const PoseCoverage ok = measure_pose_coverage(d.mesh, skin_positions(d.mesh.positions, w, m), m, s, d.layers, "bend");
    check(ok.status == "pass" && ok.follow.size() == 2 && ok.follow[0].vertices == 4 && ok.follow[0].max_deviation_m < 1e-12 &&
              ok.follow[1].kind == "hair" && ok.follow[1].vertices == 2 && ok.follow[1].max_deviation_m < 1e-12,
          "equipment rigid on the forearm and hair roots follow their bone exactly");
    (void)bracelet_first;
    VertexWeights loose = w;
    loose[bv] = {{0, 0.5}, {1, 0.5}};  // one bracelet corner half on the upper arm
    const PoseCoverage bad = measure_pose_coverage(d.mesh, skin_positions(d.mesh.positions, loose, m), m, s, d.layers, "bend");
    check(bad.status == "fail" && bad.failed_checks == std::vector<std::string>{"follow_deviation"} &&
              bad.follow[0].worst_vertex == bv && bad.follow[0].max_deviation_m > 0.01,
          "equipment not rigid on its bone is named with its worst vertex (" + std::to_string(bad.follow[0].max_deviation_m) + " m)");

    const auto throws = [&](LayerDeclaration l) {
        try {
            validate_layers(l, d.mesh, s);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    LayerDeclaration l = d.layers;
    l.follow[1].vertices.clear();
    check(throws(l), "hair without listed roots refused");
    l = d.layers;
    l.follow[0].vertices = {0};
    check(throws(l), "a follow vertex outside its layer refused");
    l = d.layers;
    l.follow[0].bone = 7;
    check(throws(l), "a follow bone index out of range refused");
    l = d.layers;
    l.cover[0].inner = 1;
    check(throws(l), "a cover pair on one layer refused");
    l = d.layers;
    l.triangle_layer.pop_back();
    check(throws(l), "a triangle layer list of the wrong size refused");
    l = d.layers;
    l.triangle_layer[0] = 9;
    check(throws(l), "a layer index out of range refused");
}

void test_invalid_weights_refused() {
    const Skeleton s = arm();
    const IndexedMesh m = cylinder();
    const auto refuses = [&](VertexWeights w) {
        try {
            (void)run_rom(m, s, w, {"rest"}, PoseSet{"t", {"rest"}, {{"rest", {}}}});
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    VertexWeights w = rigid_weights(m);
    w[5] = {{2, 1.0}};
    check(refuses(w), "an influence naming bone index 2 of a two-bone skeleton is refused");
    w = rigid_weights(m);
    w[5] = {{-1, 1.0}};
    check(refuses(w), "a negative bone index is refused");
    w = rigid_weights(m);
    w[5] = {};
    check(refuses(w), "a vertex with no influence (zero weight) is refused");
    w = rigid_weights(m);
    w[5] = {{0, 0.0}};
    check(refuses(w), "a vertex whose weights sum to zero is refused");
    const WeightDiagnostics d = diagnose_weights(s, VertexWeights{{{0, 1.0}}, {}, {{5, 1.0}}});
    check(d.zero_weight == std::vector<std::uint32_t>{1} && d.invalid_bone == std::vector<std::uint32_t>{2},
          "diagnose_weights names the zero-weight and invalid-bone vertices");
}

void test_mirrored_binds() {
    // Arms along +X and -X: the right bind is the left one mirrored about X = 0 as a proper rotation (R' = M R M, det +1).
    Skeleton s{{bone("root", -1, {0, 0, 0}, {0, 0, 0.1}), bone("arm.L", 0, {0.1, 0, 0}, {1, 0, 0}),
                bone("arm.R", 0, {-0.1, 0, 0}, {-1, 0, 0})}};
    // Left bind: Y along +X (x axis = -Y... ) keep a proper frame: columns x=(0,-1,0), y=(1,0,0), z=(0,0,1).
    s.bones[1].bind = {0, 1, 0, 0.1, -1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Mirror conjugate M R M with M = diag(-1, 1, 1): columns x=(0,-1,0) -> (0,-1,0)... computed elementwise.
    s.bones[2].bind = {0, -1, 0, -0.1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    check(validate_skeleton(s).empty(), "a left/right pair with mirrored proper binds validates, mirror check included");
    IndexedMesh m;
    m.positions = {{0.5, 0, 0}, {0.6, 0, 0.05}, {0.6, 0, -0.05}, {-0.5, 0, 0}, {-0.6, 0, 0.05}, {-0.6, 0, -0.05}};
    m.triangles = {{0, 1, 2}, {3, 5, 4}};
    const VertexWeights w{{{1, 1.0}}, {{1, 1.0}}, {{1, 1.0}}, {{2, 1.0}}, {{2, 1.0}}, {{2, 1.0}}};
    // Mirrored poses: armature rotations about Z of +30 and -30 degrees.
    const Pose p{"raise", {{"arm.L", RotationSpace::armature, quat_from_euler_xyz_deg(0, 0, 30), std::nullopt},
                           {"arm.R", RotationSpace::armature, quat_from_euler_xyz_deg(0, 0, -30), std::nullopt}}};
    const auto posed = skin_positions(m.positions, w, pose_skinning_matrices(s, p));
    double worst = 0.0;
    for (int v = 0; v < 3; ++v) {
        const Vec3 a = posed[static_cast<std::size_t>(v)], b = posed[static_cast<std::size_t>(v + 3)];
        worst = std::max(worst, dist({-a.x, a.y, a.z}, b));
    }
    check(worst < 1e-12, "mirrored poses on mirrored binds give mirrored positions (" + std::to_string(worst) + ")");
    Skeleton reflected = s;
    reflected.bones[2].bind = {-1, 0, 0, -0.1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};  // det -1: a reflection, not a bind
    const auto issues = validate_skeleton(reflected);
    check(std::any_of(issues.begin(), issues.end(), [](const SkeletonIssue& i) { return i.code == "bind_not_rigid" && i.bone == 2; }),
          "a reflected (det -1) bind is refused as bind_not_rigid");
    bool threw = false;
    try {
        (void)run_rom(m, reflected, w, {"raise"}, PoseSet{"t", {"raise"}, {p}});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "ROM refuses a skeleton with a reflected bind");
}

void test_silhouette_render() {
    const Dressed d = dressed();
    const OrthoView front{"front", {1, 0, 0}, {0, 0, 1}};
    const std::vector<Vec3>& rest = d.mesh.positions;
    const OrthoFrame f = ortho_frame(front, {&rest}, 256);
    check(f.height == 256 && f.width < 256 && std::abs(f.pixel_m - 2.0 / 248.0) < 1e-12, "frame: longer side 256 px, 4 px margins");
    const GreyImage a = render_silhouette(d.mesh, rest, front, f, d.layers.triangle_layer, 2);
    const GreyImage b = render_silhouette(d.mesh, rest, front, f, d.layers.triangle_layer, 2);
    check(a.pixels == b.pixels, "rendering is deterministic");
    std::size_t sleeve = 0, body = 0, empty = 0;
    for (std::uint8_t p : a.pixels) (p == 127 ? sleeve : p == 255 ? body : empty) += 1;
    // Sleeve 0.24 x 1.5 m in front; the body 0.2 x 0.5 m shows above the opening.
    const double px2 = f.pixel_m * f.pixel_m;
    check(std::abs(sleeve * px2 - 0.24 * 1.5) / (0.24 * 1.5) < 0.08 && std::abs(body * px2 - 0.2 * 0.5) / (0.2 * 0.5) < 0.12,
          "the sleeve hides the body below the opening (sleeve " + std::to_string(sleeve * px2) + " m2, body " +
              std::to_string(body * px2) + " m2)");
    std::cout << "silhouette " << a.width << "x" << a.height << ": sleeve " << sleeve * px2 << " m2, body " << body * px2 << " m2\n";
    const std::string png = encode_grey_png(a);
    check(png.size() > 8 && png.compare(1, 3, "PNG") == 0, "an 8-bit grey PNG is encoded");
    check(encode_grey_png(b) == png, "PNG bytes are deterministic");
    bool threw = false;
    try {
        (void)ortho_frame(front, {&rest}, 8);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "a resolution under 16 is refused");
}

} // namespace

int main() {
    test_identity();
    test_elbow();
    test_fold();
    test_twist();
    test_inventory();
    test_json();
    test_coverage_and_opening();
    test_equipment_and_hair_follow();
    test_invalid_weights_refused();
    test_mirrored_binds();
    test_silhouette_render();
    if (failures) {
        std::cerr << failures << " rom test(s) failed\n";
        return 1;
    }
    std::cout << "rom tests passed\n";
    return 0;
}
