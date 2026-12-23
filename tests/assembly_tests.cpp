#include "uzasset/assembly.hpp"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <vector>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace uzasset;
using namespace uzasset::assembly;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

bool near(double a, double b, double eps = 1e-12) { return std::abs(a - b) <= eps; }
bool near(Vec3 a, Vec3 b, double eps = 1e-12) { return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps); }

template <class E>
bool throws(const std::function<void()>& f, const std::string& needle = {}) {
    try {
        f();
    } catch (const E& e) {
        return needle.empty() || std::string(e.what()).find(needle) != std::string::npos;
    } catch (...) {
        return false;
    }
    return false;
}

const std::string kHashA(64, 'a');

// Axis-aligned box from min to max: 8 positions, 12 outward-wound triangles.
IndexedMesh box(Vec3 lo, Vec3 hi) {
    IndexedMesh m;
    for (int i = 0; i < 8; ++i)
        m.positions.push_back({(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z});
    m.triangles = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4},
                   {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
    m.material_domain.assign(m.triangles.size(), 0);
    for (std::uint32_t i = 0; i < m.triangles.size(); ++i) m.source_triangle.push_back(i);
    return m;
}

// Closed 8-sided cylinder of radius r about the Z axis through (cx, cy), from z0 to z1.
IndexedMesh cylinder(double cx, double cy, double r, double z0, double z1) {
    IndexedMesh m;
    constexpr int n = 8;
    for (double z : {z0, z1})
        for (int i = 0; i < n; ++i) {
            const double a = 2.0 * std::numbers::pi * i / n;
            m.positions.push_back({cx + r * std::cos(a), cy + r * std::sin(a), z});
        }
    m.positions.push_back({cx, cy, z0});
    m.positions.push_back({cx, cy, z1});
    const std::uint32_t bc = 2 * n, tc = 2 * n + 1;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t j = (i + 1) % n;
        m.triangles.push_back({i, j, n + j});
        m.triangles.push_back({i, n + j, n + i});
        m.triangles.push_back({bc, j, i});
        m.triangles.push_back({tc, n + i, n + j});
    }
    m.material_domain.assign(m.triangles.size(), 0);
    for (std::uint32_t i = 0; i < m.triangles.size(); ++i) m.source_triangle.push_back(i);
    return m;
}

PartRecord part(std::string id, Slot slot, Side side, std::string parent = {}) {
    PartRecord p;
    p.id = std::move(id);
    p.source_path = "Sources/" + p.id + ".glb";
    p.source_sha256 = kHashA;
    p.slot = slot;
    p.side = side;
    p.attachment.pivot = required_pivot(slot);
    p.attachment.parent_part = std::move(parent);
    return p;
}

RigidTransform at(Vec3 t, Quat q = {}, double s = 1.0) { return {t, q, s}; }
Vec3 sub3(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double len3(Vec3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

void test_rotation_and_scale() {
    const Vec3 p = apply(at({}, axis_angle({0, 0, 1}, std::numbers::pi / 2)), Vec3{1, 0, 0});
    check(near(p, {0, 1, 0}, 1e-15), "90 deg about Z moves (1,0,0) to (0,1,0)");

    // A 100 cm cube authored in centimetre units becomes 1 m at uniform scale 0.01.
    const IndexedMesh cube_cm = box({0, 0, 0}, {100, 100, 100});
    const IndexedMesh cube_m = apply(at({}, {}, cm_to_m(1.0)), cube_cm);
    const Bounds b = bounds(cube_m);
    check(near(dimensions_m(b), {1, 1, 1}) && near(height_m(b), 1.0), "uniform scale 0.01 turns a 100 cm cube into 1 m");
    check(near(bounds(cube_cm).max.x, 100.0), "the source mesh is not modified");
    check(cube_m.triangles == cube_cm.triangles && cube_m.source_triangle == cube_cm.source_triangle,
          "topology and source ids kept");
    check(near(cm_to_m(250.0), 2.5) && near(m_to_cm(1.83), 183.0, 1e-12), "cm <-> m helpers");

    // Compose and invert: t^-1 * t is the identity on a point.
    const RigidTransform t = at({0.3, -1.2, 0.5}, axis_angle({1, 2, 3}, 0.7), 2.5);
    const Vec3 q{0.25, -0.5, 4.0};
    check(near(apply(compose(inverse(t), t), q), q, 1e-12), "inverse(t) o t is the identity");
    const RigidTransform u = at({1, 0, 0}, axis_angle({0, 0, 1}, std::numbers::pi / 2), 0.5);
    check(near(apply(compose(t, u), q), apply(t, apply(u, q)), 1e-12), "compose applies the right operand first");

    // Matrix round trip.
    const RigidTransform back = from_matrix(to_matrix(t));
    check(near(back.translation_m, t.translation_m, 1e-12) && near(back.uniform_scale, 2.5, 1e-12) &&
              near(apply(back, q), apply(t, q), 1e-12),
          "to_matrix / from_matrix round trip");
}

void test_rejections() {
    Matrix4 m = to_matrix(at({1, 2, 3}));
    m[1][1] = 2.0;
    check(throws<std::invalid_argument>([&] { from_matrix(m); }, "nonuniform scale"), "nonuniform scale rejected");
    m = to_matrix(at({}));
    m[0][0] = -1.0;
    check(throws<std::invalid_argument>([&] { from_matrix(m); }, "mirror"), "mirror (negative determinant) rejected");
    m = to_matrix(at({}));
    m[0][1] = 0.3;
    check(throws<std::invalid_argument>([&] { from_matrix(m); }), "shear rejected");
    m = to_matrix(at({}));
    m[3][0] = 0.1;
    check(throws<std::invalid_argument>([&] { from_matrix(m); }, "projective"), "projective row rejected");

    check(throws<std::invalid_argument>([] { validate(at({}, {1, 0, 0, 0.01})); }, "unit length"),
          "non-unit quaternion rejected");
    check(throws<std::invalid_argument>([] { validate(at({}, {}, 0.0)); }), "zero scale rejected");
    check(throws<std::invalid_argument>([] { validate(at({}, {}, -1.0)); }), "negative scale rejected");
    check(throws<std::invalid_argument>([] { apply(at({}, {2, 0, 0, 0}), IndexedMesh{}); }),
          "apply refuses a non-unit quaternion");

    AssemblyDocument doc("rejections");
    check(throws<std::invalid_argument>([&] { doc.apply(OpAddPart{part("staff", Slot::hand_item, Side::right), at({}, {}, -2)}); }),
          "a mirrored add is refused");
    PartRecord wrong = part("staff", Slot::hand_item, Side::right);
    wrong.attachment.pivot = PivotRule::none;
    check(throws<std::invalid_argument>([&] { doc.apply(OpAddPart{wrong, at({})}); }, "requires pivot"),
          "a hand item without the grip pivot rule is refused");
    check(doc.revisions().empty() && doc.head() == 0, "failed operations record nothing");

    // A per-axis scale in a document is refused explicitly.
    doc.apply(OpAddPart{part("body", Slot::anatomy, Side::center), at({})});
    std::string text = doc.to_json();
    const std::string key = "\"uniform_scale\":1.0";
    const auto pos = text.find(key);
    check(pos != std::string::npos, "canonical JSON holds uniform_scale");
    if (pos != std::string::npos) {
        text.replace(pos, key.size(), "\"uniform_scale\":[1.0,2.0,1.0]");
        check(throws<std::invalid_argument>([&] { AssemblyDocument::from_json(text); }, "uniform_scale"),
              "per-axis scale in JSON rejected");
    }
}

void test_revisions_and_json() {
    AssemblyDocument doc("horse");
    const std::string empty_hash = doc.state_sha256();
    doc.apply(OpAddPart{part("body", Slot::anatomy, Side::center), at({})});
    PartRecord saddle = part("saddle", Slot::tack, Side::center, "body");
    saddle.landmarks["girth_left"] = {0.2, 0.0, 1.1};
    doc.apply(OpAddPart{saddle, at({0, 0.1, 1.4})});
    const std::string before = doc.state_sha256();
    doc.apply(OpSetTransform{"saddle", at({0, 0.12, 1.42}, axis_angle({0, 0, 1}, 0.05))});
    check(doc.state_sha256() != before, "set_transform changes the state hash");
    check(doc.revisions().back().state_sha256 == doc.state_sha256(), "revision records its state hash");
    doc.undo();
    check(doc.state_sha256() == before && doc.head() == 2, "undo returns the exact previous hash");
    check(doc.revisions().size() == 3, "undo keeps the undone revision in history");
    check(throws<std::invalid_argument>([&] { doc.apply(OpRemovePart{"body"}); }, "attached"),
          "a part others attach to cannot be removed");
    check(throws<std::invalid_argument>([&] { doc.apply(OpAddPart{part("body", Slot::anatomy, Side::center), at({})}); }, "already exists"),
          "duplicate id refused");
    check(throws<std::invalid_argument>([&] { doc.apply(OpSetTransform{"ghost", at({})}); }, "unknown part"),
          "unknown id refused");
    const std::size_t removed = doc.apply(OpRemovePart{"saddle"});
    check(doc.state().parts.size() == 1 && doc.revisions()[removed - 1].parent == 2, "remove branches from the head");
    doc.undo();
    check(doc.state_sha256() == before && doc.state().parts[1].record.id == "saddle", "undo of a removal restores the part in place");
    doc.undo();
    doc.undo();
    check(doc.state_sha256() == empty_hash && throws<std::logic_error>([&] { doc.undo(); }), "undo reaches the empty root");
    doc.checkout(3);

    // JSON round trip.
    const std::string text = doc.to_json();
    const AssemblyDocument copy = AssemblyDocument::from_json(text);
    check(copy.to_json() == text, "JSON round trip gives the identical document");
    check(copy.document_sha256() == doc.document_sha256() && copy.state_sha256() == doc.state_sha256() &&
              copy.head() == 3 && copy.revisions().size() == 4,
          "round trip keeps hashes, head and history");
    check(copy.state().parts[1].record.landmarks.at("girth_left").x == 0.2, "landmarks survive the round trip");

    // A tampered recorded hash is rejected on load.
    std::string tampered = text;
    const auto at_hash = tampered.find(doc.revisions()[0].state_sha256);
    tampered[at_hash] = tampered[at_hash] == '0' ? '1' : '0';
    check(throws<std::invalid_argument>([&] { AssemblyDocument::from_json(tampered); }, "differs"),
          "tampered state hash rejected");
}

void test_pivot() {
    // Staff: radius 2 cm, grip centred at the origin, head 1.2 m up +Z.
    PartRecord staff = part("staff", Slot::hand_item, Side::right);
    staff.landmarks = {{"grip_centre", {0, 0, 0}}, {"working_end", {0, 0, 1.2}}, {"front", {0, -0.05, 0}}};
    const IndexedMesh centred = cylinder(0, 0, 0.02, -0.6, 1.2);
    const PivotReport ok = validate_pivot(staff, centred);
    check(ok.passed && ok.failures.empty(), "grip-centred staff passes the pivot rule");
    check(ok.axis_error_deg && near(*ok.axis_error_deg, 0.0, 1e-9), "staff axis measured on +Z");

    const PivotReport offset = validate_pivot(staff, cylinder(0.05, 0, 0.02, -0.6, 1.2));
    check(!offset.passed && offset.failures.size() == 1 && offset.failures[0].find("off the item axis") != std::string::npos,
          "staff offset 5 cm from the axis fails");

    PartRecord moved = staff;
    moved.landmarks["grip_centre"] = {0, 0, 0.3};
    check(!validate_pivot(moved, cylinder(0, 0, 0.02, -0.9, 0.9)).passed, "grip centre off the origin fails");

    PartRecord tilted = staff;
    tilted.landmarks["working_end"] = {0.2, 0, 1.2};
    check(!validate_pivot(tilted, centred).passed, "item axis away from +Z fails");

    PartRecord backward = staff;
    backward.landmarks["front"] = {0, 0.05, 0};
    check(!validate_pivot(backward, centred).passed, "front toward +Y fails");

    PartRecord bare = staff;
    bare.landmarks.erase("working_end");
    bare.landmarks.erase("front");
    const PivotReport missing = validate_pivot(bare, centred);
    check(!missing.passed && missing.notes.size() == 1, "missing working_end fails; missing front is noted");

    // Helm: headband ring centred at the origin passes; a mesh above the headband plane has no section.
    PartRecord hood = part("hood", Slot::helm, Side::center);
    hood.landmarks["headband_centre"] = {0, 0, 0};
    check(validate_pivot(hood, cylinder(0, 0, 0.1, -0.05, 0.25)).passed, "headband-centred helm passes");
    check(!validate_pivot(hood, cylinder(0, 0, 0.1, 0.02, 0.25)).passed, "helm not crossing the headband plane fails");

    check(validate_pivot(part("body", Slot::anatomy, Side::center), centred).passed, "anatomy has no pivot rule");
}

void test_measure_and_side() {
    const IndexedMesh hand = box({-0.05, -0.05, -0.1}, {0.05, 0.05, 0.1});
    AssemblyDocument doc("lich");
    PartRecord left = part("hand_l", Slot::anatomy, Side::left);
    left.landmarks["wrist"] = {0, 0, 0.1};
    doc.apply(OpAddPart{left, at({0.3, 0, 1.0})});                // left = +X: correct
    doc.apply(OpAddPart{part("hand_r", Slot::anatomy, Side::left), at({-0.3, 0, 1.0})}); // declared left, lies right
    doc.apply(OpAddPart{part("boots", Slot::footwear, Side::pair), at({0.4, 0, 0.1})});  // pair only on one side
    const std::map<std::string, IndexedMesh> sources{{"hand_l", hand}, {"hand_r", hand}, {"boots", hand}};

    const AssemblyMeasurement m = measure_assembly(doc.state(), sources, doc.convention());
    check(m.parts.size() == 3 && near(m.parts[0].height_m, 0.2) && near(m.parts[0].surface_centroid_m, {0.3, 0, 1.0}, 1e-12),
          "part height and centroid after the transform");
    check(near(m.parts[0].landmarks_world.at("wrist"), {0.3, 0, 1.1}), "landmarks measured in the world frame");
    check(near(m.overall.min.x, -0.35) && near(m.overall.max.x, 0.45) && near(m.overall.min.z, 0.0),
          "overall assembly bounds");
    check(m.side_findings.size() == 2 && m.side_findings[0].part_id == "hand_r" &&
              m.side_findings[0].issue.find("opposite side") != std::string::npos &&
              m.side_findings[1].part_id == "boots",
          "left part on the right side and one-sided pair flagged");

    const AssemblyMeasurement mirrored = measure_assembly(doc.state(), sources, SideConvention::left_negative_x);
    check(mirrored.side_findings.size() == 2 && mirrored.side_findings[0].part_id == "hand_l",
          "the declared side convention decides which side is left");
    check(throws<std::invalid_argument>([&] { measure_assembly(doc.state(), {{"hand_l", hand}}, doc.convention()); }, "no source"),
          "a missing source mesh is an explicit error");
}

void test_hashing_and_source() {
    check(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of 'abc'");
    check(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of ''");

    const auto dir = std::filesystem::temp_directory_path() /
                     ("uzasset_assembly_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const auto file = dir / "staff source.glb";
    {
        std::ofstream(file, std::ios::binary) << "abc";
    }
    const PartRecord rec = record_from_file("staff", file, Side::right, Slot::hand_item, {"hand_r", "", PivotRule::hand_item_grip});
    check(rec.source_sha256 == sha256_hex("abc"), "record hashes the source file bytes");
    check(source_unchanged(rec, file), "unchanged source verifies");
    {
        std::ofstream(file, std::ios::binary | std::ios::app) << "d";
    }
    check(!source_unchanged(rec, file), "a changed source is detected");
    std::filesystem::remove_all(dir);
    check(throws<std::runtime_error>([&] { sha256_file(dir / "missing.glb"); }), "missing source file is an error");
}
// Pivot invariants under placement and scale conversions (phase19 1.5).
void test_pivot_invariants_and_scale() {
    PartRecord staff = part("staff", Slot::hand_item, Side::right);
    staff.landmarks = {{"grip_centre", {0, 0, 0}}, {"working_end", {0, 0, 1.2}}, {"front", {0, -0.05, 0}}};
    const IndexedMesh source = cylinder(0, 0, 0.02, -0.6, 1.2);
    const PivotReport before = validate_pivot(staff, source);
    const RigidTransform placements[] = {at({0.4, -0.1, 1.0}), at({-0.3, 0.2, 0.9}, axis_angle({1, 2, 3}, 0.7), 1.25),
                                         at({0, 0, 0}, axis_angle({0, 0, 1}, std::numbers::pi), 0.5)};
    for (const auto& t : placements) {
        const PartMeasurement m = measure({staff, t}, source);
        // The grip pivot is the attachment point: in the assembly it lands exactly on the placement translation.
        check(near(m.landmarks_world.at("grip_centre"), t.translation_m, 1e-12), "grip lands on the translation");
        const Vec3 axis = sub3(m.landmarks_world.at("working_end"), m.landmarks_world.at("grip_centre"));
        check(near(len3(axis), 1.2 * t.uniform_scale, 1e-12), "item length scales uniformly");
        // The pivot rule is judged in the source frame: placement never changes it.
        const PivotReport after = validate_pivot(staff, source);
        check(after.passed == before.passed && after.anchor_distance_m == before.anchor_distance_m &&
                  after.axis_error_deg == before.axis_error_deg,
              "pivot report is invariant under placement");
    }
    // A rigid move baked into the source breaks the pivot (it must be a new version made by a rigid move to the rule).
    check(!validate_pivot(staff, apply(at({0.03, 0, 0}), source)).passed, "a source moved off its pivot fails");

    // Scale conversions: centimetre-authored geometry enters the metre frame by one uniform scale.
    check(near(cm_to_m(180.0), 1.8, 1e-15) && near(m_to_cm(1.8), 180.0, 1e-12) && near(m_to_cm(cm_to_m(37.5)), 37.5, 1e-12),
          "cm <-> m");
    const IndexedMesh body_cm = box({-25, -15, 0}, {25, 15, 180});
    const PartMeasurement m = measure({part("body", Slot::anatomy, Side::center), at({0, 0, 0}, {}, cm_to_m(1.0))}, body_cm);
    check(near(m.height_m, 1.8, 1e-12) && near(m.dimensions_m, {0.5, 0.3, 1.8}, 1e-12), "cm source placed at 0.01 is 1.8 m");
    check(throws<std::invalid_argument>([] { validate(RigidTransform{{0, 0, 0}, {}, 0.0}); }), "zero scale refused");
    Matrix4 nonuniform = to_matrix(at({0, 0, 0}));
    nonuniform[2][2] = 0.01; // a per-axis unit fix is a deformation, not a conversion
    check(throws<std::invalid_argument>([&] { (void)from_matrix(nonuniform); }), "per-axis scale refused");
}

// Covered-anatomy cuts: deletion-only derivative, recorded in the revision log (phase19 1.4).
void test_covered_cuts() {
    const IndexedMesh body = box({-0.2, -0.1, 0}, {0.2, 0.1, 1.8});
    IndexedMesh cut = body;
    cut.triangles.erase(cut.triangles.begin(), cut.triangles.begin() + 2); // bottom face hidden under the boots
    CutCheck c = check_cut(body, cut);
    check(c.passed && c.removed_triangles == 2 && c.foreign_triangles == 0 && c.derivative_triangles == 10,
          "deleting faces is a valid cut");
    IndexedMesh rotated = cut; // same triangles, corners rotated and positions reindexed
    for (auto& t : rotated.triangles) t = {t[1], t[2], t[0]};
    check(check_cut(body, rotated).passed, "corner rotation keeps a triangle");
    IndexedMesh flipped = cut;
    std::swap(flipped.triangles[0][1], flipped.triangles[0][2]);
    check(!check_cut(body, flipped).passed && check_cut(body, flipped).foreign_triangles == 1, "a flipped face is foreign");
    IndexedMesh moved = cut;
    moved.positions[7].z += 1e-6;
    check(!check_cut(body, moved).passed, "a moved vertex is foreign");
    check(!check_cut(body, body).passed, "nothing removed is not a cut");

    AssemblyDocument doc("cuts");
    doc.apply(OpAddPart{part("body", Slot::anatomy, Side::center), at({0, 0, 0})});
    doc.apply(OpAddPart{part("boots", Slot::footwear, Side::pair), at({0, 0, 0})});
    const std::string before = doc.state_sha256();
    const CoveredCut covered{"Derived/body-cut.glb", std::string(64, 'b'), "faces under the boots removed", {"boots"}};
    const auto refused = [&](OpRecordCut op, const std::string& needle) {
        return throws<std::invalid_argument>([&] { doc.apply(op); }, needle);
    };
    CoveredCut same_file = covered;
    same_file.derivative_path = "Sources/body.glb";
    CoveredCut same_hash = covered;
    same_hash.derivative_sha256 = kHashA;
    CoveredCut no_rule = covered;
    no_rule.rule = " ";
    CoveredCut self = covered;
    self.covered_by = {"body"};
    CoveredCut unknown = covered;
    unknown.covered_by = {"robe"};
    CoveredCut none = covered;
    none.covered_by.clear();
    check(refused({"body", same_file}, "separate file") && refused({"body", same_hash}, "nothing was cut") &&
              refused({"body", no_rule}, "rule") && refused({"body", self}, "cover itself") &&
              refused({"body", unknown}, "not in the assembly") && refused({"body", none}, "covered_by") &&
              refused({"ghost", covered}, "unknown part") && refused({"body", std::nullopt}, "no cut to clear"),
          "invalid cuts refused");
    check(doc.revisions().size() == 2 && doc.state_sha256() == before, "refusals record nothing");

    const std::size_t r = doc.apply(OpRecordCut{"body", covered});
    check(doc.state().parts[0].cut && doc.state().parts[0].record.source_sha256 == kHashA,
          "the cut is recorded beside the unchanged source record");
    check(doc.state_sha256() != before, "a cut changes the state hash");
    check(throws<std::invalid_argument>([&] { doc.apply(OpRemovePart{"boots"}); }, "covered by"),
          "a covering part cannot be removed under a cut");
    doc.apply(OpSetTransform{"body", at({0, 0, 0.01})});
    check(doc.state().parts[0].cut.has_value(), "the cut follows its part's transform");

    const AssemblyDocument replayed = AssemblyDocument::from_json(doc.to_json());
    check(replayed.state_sha256() == doc.state_sha256() && replayed.state().parts[0].cut->covered_by == covered.covered_by,
          "cuts survive the JSON round trip");
    doc.checkout(r - 1);
    check(doc.state_sha256() == before && !doc.state().parts[0].cut, "checkout before the cut restores the source state");
    doc.checkout(r);
    doc.apply(OpRecordCut{"body", std::nullopt});
    check(!doc.state().parts[0].cut && doc.state_sha256() == before, "clearing the cut returns to the uncut state hash");
}

// Multiview raster: framing, sides, depth order and determinism (phase19 1.4).
void test_multiview_raster() {
    // Body 0.4 m wide (X), 0.2 m deep (Y), 1.8 m tall; a left arm block at +X (left_positive_x) and a shield in front.
    const IndexedMesh body = box({-0.2, -0.1, 0}, {0.2, 0.1, 1.8});
    const IndexedMesh arm = box({0.2, -0.05, 1.0}, {0.3, 0.05, 1.4});
    const IndexedMesh shield = box({-0.1, -0.3, 0.8}, {0.1, -0.25, 1.2});
    const std::vector<IndexedMesh> parts{body, arm, shield};
    Bounds frame{{-0.2, -0.3, 0}, {0.3, 0.1, 1.8}};
    RasterOptions o;
    o.size_px = 128;
    o.margin = 0.05;

    std::map<EvidenceView, ViewRaster> r;
    for (EvidenceView v : kEvidenceViews) r[v] = rasterize_view(parts, v, SideConvention::left_positive_x, frame, o);
    const double radius = 0.5 * std::sqrt(0.5 * 0.5 + 0.4 * 0.4 + 1.8 * 1.8);
    check(near(r[EvidenceView::front].pixel_size_m, 2 * radius * 1.1 / 128, 1e-15), "pixel size from the shared sphere");
    for (EvidenceView v : kEvidenceViews)
        check(r[v].pixel_size_m == r[EvidenceView::front].pixel_size_m, "every view shares one scale");

    // Front: the arm is on the viewer's right (creature's left); the shield occludes the body centre.
    const ViewRaster& f = r[EvidenceView::front];
    const auto at_px = [&](const ViewRaster& v, Vec3 p) {
        const ViewBasis b = view_basis(v.view, SideConvention::left_positive_x);
        const Vec3 q{p.x - v.centre_m.x, p.y - v.centre_m.y, p.z - v.centre_m.z};
        const auto x = static_cast<std::size_t>((q.x * b.right.x + q.y * b.right.y + q.z * b.right.z) / v.pixel_size_m + 64);
        const auto y = static_cast<std::size_t>(64 - (q.z) / v.pixel_size_m);
        return y * 128 + x;
    };
    check(f.part[at_px(f, {0.25, 0, 1.2})] == 1 && f.part[at_px(f, {0, 0, 1.0})] == 2 && f.part[at_px(f, {0, 0, 0.4})] == 0,
          "front view: arm on the viewer's right, shield over the body");
    const ViewRaster& back = r[EvidenceView::back];
    check(back.part[at_px(back, {0.25, 0, 1.2})] == 1 && back.part[at_px(back, {0, 0, 1.0})] == 0,
          "back view: the body hides the shield");
    check(r[EvidenceView::left].part_pixels[1] > 0 && r[EvidenceView::right].part_pixels[1] == 0,
          "the left arm is seen from the left, hidden from the right");
    check(f.part_pixels[2] > 0 && back.part_pixels[2] == 0, "the shield is seen from the front only");
    check(r[EvidenceView::front_three_quarter].part_pixels[1] > 0, "front three-quarter sees the left arm");
    // Depth: the shield (nearer the front camera) encodes brighter than the body behind it.
    check(f.depth[at_px(f, {0, 0, 1.0})] > f.depth[at_px(f, {0, 0, 0.4})] && f.depth[0] == 0,
          "nearer is brighter; background is 0");
    // Silhouette area: the front body silhouette is 0.4 m x 1.8 m.
    std::size_t body_or_covered = 0;
    for (std::size_t i = 0; i < f.part.size(); ++i) body_or_covered += f.part[i] >= 0;
    const double area = 0.4 * 1.8 + 0.1 * 0.4; // body plus the arm beside it; the shield lies inside the body outline
    check(std::abs(body_or_covered * f.pixel_size_m * f.pixel_size_m - area) < 0.06 * area,
          "front silhouette area within 6% of 0.76 m2");

    // Mirrored convention: the left arm at -X appears on the viewer's right again.
    std::vector<IndexedMesh> mirrored{body, box({-0.3, -0.05, 1.0}, {-0.2, 0.05, 1.4})};
    const ViewRaster fm = rasterize_view(mirrored, EvidenceView::left, SideConvention::left_negative_x,
                                         Bounds{{-0.3, -0.1, 0}, {0.2, 0.1, 1.8}}, o);
    check(fm.part_pixels[1] > 0, "left_negative_x: the left view sees the -X arm");

    // Determinism: same raster bytes, valid PNG, hash stable.
    const std::string a = encode_depth_png(f);
    const std::string b = encode_depth_png(rasterize_view(parts, EvidenceView::front, SideConvention::left_positive_x, frame, o));
    check(a == b && a.size() > 8 && a.compare(1, 3, "PNG") == 0, "deterministic PNG bytes");
    check(throws<std::invalid_argument>([&] { (void)rasterize_view(parts, EvidenceView::front, SideConvention::left_positive_x,
                                                                   Bounds{{0, 0, 0}, {0, 0, 0}}, o); }),
          "a frame without extent is refused");
    const std::vector<IndexedMesh> far_away{body, box({1e30, 1e30, 1e30}, {2e30, 2e30, 2e30})};
    const ViewRaster clipped = rasterize_view(far_away, EvidenceView::front, SideConvention::left_positive_x, frame, o);
    check(clipped.part_pixels[1] == 0 && clipped.part_pixels[0] > 0, "geometry far outside the frame is clipped");
    RasterOptions tiny = o;
    tiny.size_px = 8;
    check(throws<std::invalid_argument>([&] { (void)rasterize_view(parts, EvidenceView::front, SideConvention::left_positive_x, frame, tiny); }),
          "size below 16 px refused");
}

} // namespace

int main() {
    const std::pair<const char*, void (*)()> tests[] = {{"rotation_and_scale", test_rotation_and_scale},
                                                        {"rejections", test_rejections},
                                                        {"revisions_and_json", test_revisions_and_json},
                                                        {"pivot", test_pivot},
                                                        {"measure_and_side", test_measure_and_side},
                                                        {"hashing_and_source", test_hashing_and_source},
                                                        {"pivot_invariants_and_scale", test_pivot_invariants_and_scale},
                                                        {"covered_cuts", test_covered_cuts},
                                                        {"multiview_raster", test_multiview_raster}};
    for (const auto& [name, fn] : tests) {
        try {
            fn();
        } catch (const std::exception& e) {
            ++failures;
            std::cerr << "FAIL: " << name << " threw: " << e.what() << '\n';
        }
    }
    if (failures) {
        std::cerr << failures << " assembly check(s) failed\n";
        return 1;
    }
    std::cout << "assembly_tests: all checks passed\n";
    return 0;
}
