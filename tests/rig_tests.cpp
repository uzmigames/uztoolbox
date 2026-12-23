#include "uzasset/rig.hpp"
#include "uzasset/rom.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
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

Bone bone(std::string name, int parent, Vec3 head, Vec3 tail, bool deform = true) {
    Bone b;
    b.name = std::move(name);
    b.parent = parent;
    b.head = head;
    b.tail = tail;
    b.bind = kIdentity;
    b.bind[3] = head.x;
    b.bind[7] = head.y;
    b.bind[11] = head.z;
    b.deform = deform;
    return b;
}

bool has(const std::vector<SkeletonIssue>& issues, const std::string& code) {
    return std::any_of(issues.begin(), issues.end(), [&](const SkeletonIssue& i) { return i.code == code; });
}

double weight_of(const std::vector<Influence>& w, int b) {
    for (const auto& in : w)
        if (in.bone == b) return in.weight;
    return 0.0;
}

void check_partition(const SkinResult& r, const std::string& what) {
    std::size_t worst_count = 0;
    double worst_sum = 0.0;
    for (const auto& w : r.weights) {
        worst_count = std::max(worst_count, w.size());
        double s = 0.0;
        for (const auto& in : w) s += in.weight;
        if (!w.empty()) worst_sum = std::max(worst_sum, std::abs(s - 1.0));
    }
    check(worst_count <= 4, what + ": at most 4 influences");
    check(worst_sum <= 1e-9, what + ": sums are 1 within 1e-9");
}

// Open cylinder along Z, radius 0.05 m, rings at z = (k + 0.5) * 0.01 (k = 0..99), 16 segments offset half a step so no
// vertex sits on x = 0.
IndexedMesh cylinder() {
    IndexedMesh m;
    constexpr int rings = 100, seg = 16;
    for (int k = 0; k < rings; ++k)
        for (int j = 0; j < seg; ++j) {
            const double a = (j + 0.5) * 2.0 * std::numbers::pi / seg;
            m.positions.push_back({0.05 * std::cos(a), 0.05 * std::sin(a), (k + 0.5) * 0.01});
        }
    const auto id = [](int k, int j) { return static_cast<std::uint32_t>(k * seg + (j % seg)); };
    for (int k = 0; k + 1 < rings; ++k)
        for (int j = 0; j < seg; ++j) {
            m.triangles.push_back({id(k, j), id(k, j + 1), id(k + 1, j + 1)});
            m.triangles.push_back({id(k, j), id(k + 1, j + 1), id(k + 1, j)});
        }
    m.material_domain.assign(m.triangles.size(), 0);
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t) m.source_triangle.push_back(t);
    return m;
}

Skeleton two_bones() { return {{bone("upper", -1, {0, 0, 0}, {0, 0, 0.5}), bone("lower", 0, {0, 0, 0.5}, {0, 0, 1})}}; }

void add_box(IndexedMesh& m, Vec3 c, double h) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    for (int i = 0; i < 8; ++i)
        m.positions.push_back({c.x + ((i & 1) ? h : -h), c.y + ((i & 2) ? h : -h), c.z + ((i & 4) ? h : -h)});
    const std::uint32_t f[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4},
                                    {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
    for (const auto& t : f) m.triangles.push_back({base + t[0], base + t[1], base + t[2]});
    m.material_domain.assign(m.triangles.size(), 0);
    m.source_triangle.resize(m.triangles.size());
}

void test_cylinder_blend() {
    const IndexedMesh m = cylinder();
    WeightOptions o;
    o.seed_radius_m = 0.06;
    o.blend_width_m = 0.1;
    const SkinResult r = compute_skin_weights(m, two_bones(), o);
    double worst = 0.0;
    double lo = 1.0, hi = 0.0;  // extent of the blend zone (vertices carrying both bones)
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        const double z = m.positions[v].z;
        const double x = std::abs(z - 0.5);
        const double other = std::max(0.0, 0.5 - x / o.blend_width_m);
        const double expect_lower = z < 0.5 ? other : 1.0 - other;
        worst = std::max(worst, std::abs(weight_of(r.weights[v], 1) - expect_lower));
        worst = std::max(worst, std::abs(weight_of(r.weights[v], 0) - (1.0 - expect_lower)));
        if (r.weights[v].size() == 2) lo = std::min(lo, z), hi = std::max(hi, z);
    }
    std::cout << "cylinder: max |w - linear ramp| " << worst << ", blend zone z " << lo << " .. " << hi << '\n';
    check(worst <= 1e-9, "cylinder weights follow the linear ramp of the declared width");
    const std::size_t ring49 = 49 * 16;  // z = 0.495, 5 mm before the joint
    check(std::abs(weight_of(r.weights[ring49], 1) - 0.45) < 1e-12 && std::abs(weight_of(r.weights[ring49], 0) - 0.55) < 1e-12,
          "5 mm before the joint: 0.55 upper / 0.45 lower");
    check(std::abs(lo - 0.455) < 1e-9 && std::abs(hi - 0.545) < 1e-9, "blend zone spans the declared 0.1 m around the joint");
    check(r.diagnostics.ok() && r.diagnostics.unreachable.empty() && r.pruned_vertices == 0, "cylinder diagnostics clean");
    check_partition(r, "cylinder");

    WeightOptions rigid = o;
    rigid.blend_width_m = 0.0;
    const SkinResult rr = compute_skin_weights(m, two_bones(), rigid);
    bool all_rigid = true;
    for (std::size_t v = 0; v < m.positions.size(); ++v)
        all_rigid &= rr.weights[v].size() == 1 && rr.weights[v][0].bone == (m.positions[v].z < 0.5 ? 0 : 1);
    check(all_rigid, "zero blend width gives rigid labels split at the joint");
}

void test_region_mask() {
    const IndexedMesh m = cylinder();
    WeightOptions o;
    o.seed_radius_m = 0.06;
    o.blend_width_m = 0.1;
    o.region.resize(2);
    o.region[1].resize(m.positions.size());
    for (std::size_t v = 0; v < m.positions.size(); ++v) o.region[1][v] = m.positions[v].x > 0.0 ? 1 : 0;
    const SkinResult r = compute_skin_weights(m, two_bones(), o);
    bool masked_clean = true, far_lower = true, far_upper = true;
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        const Vec3 p = m.positions[v];
        if (p.x < 0.0) masked_clean &= weight_of(r.weights[v], 1) == 0.0;
        if (p.z > 0.7 && p.x > 0.045) far_lower &= weight_of(r.weights[v], 1) == 1.0;
        if (p.z > 0.7 && p.x < 0.0) far_upper &= weight_of(r.weights[v], 0) == 1.0;
    }
    check(masked_clean, "region mask: the lower bone never weights the masked half");
    check(far_lower, "region mask: the lower bone keeps its own half");
    check(far_upper, "region mask: the masked half of the lower part goes to the upper bone");
    check(r.diagnostics.ok() && r.diagnostics.outside_region.empty() && r.diagnostics.unreachable.empty(), "region diagnostics clean");
    check_partition(r, "region");

    // a vertex outside every bone's region stays unweighted and is reported
    WeightOptions none = o;
    none.region[0].assign(m.positions.size(), 1);
    none.region[0][0] = 0;
    none.region[1][0] = 0;
    const SkinResult rn = compute_skin_weights(m, two_bones(), none);
    check(rn.weights[0].empty() && rn.diagnostics.zero_weight == std::vector<std::uint32_t>{0} &&
              rn.diagnostics.unreachable == std::vector<std::uint32_t>{0} && rn.diagnostics.fallback.empty() && !rn.diagnostics.ok(),
          "vertex outside every region: unweighted, unreachable, reported");
}

void test_disconnected_fallback() {
    IndexedMesh m;
    add_box(m, {-1, 0, 0}, 0.05);
    add_box(m, {1, 0, 0}, 0.05);
    const Skeleton s{{bone("spine", -1, {-1, 0, -0.2}, {-1, 0, 0.2}), bone("floating", 0, {1, 0, 0.3}, {1, 0, 0.5})}};
    WeightOptions o;
    o.seed_radius_m = 0.08;
    const SkinResult r = compute_skin_weights(m, s, o);
    bool a_ok = true, b_ok = true;
    for (std::size_t v = 0; v < 8; ++v) a_ok &= r.weights[v].size() == 1 && r.weights[v][0].bone == 0 && !r.fallback[v];
    for (std::size_t v = 8; v < 16; ++v) b_ok &= r.weights[v].size() == 1 && r.weights[v][0].bone == 1 && r.fallback[v];
    check(a_ok, "seeded box takes its bone geodesically, unflagged");
    check(b_ok, "unseeded box takes its nearest bone by the Euclidean fallback, flagged");
    check(r.diagnostics.fallback.size() == 8 && r.diagnostics.unreachable.size() == 8 && r.diagnostics.ok(),
          "fallback reported per vertex, weights still valid");
    check_partition(r, "boxes");
}

void test_max_influences() {
    IndexedMesh m;
    constexpr int n = 41;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) m.positions.push_back({-1.0 + 0.05 * i, -1.0 + 0.05 * j, 0.0});
    for (int i = 0; i + 1 < n; ++i)
        for (int j = 0; j + 1 < n; ++j) {
            const auto a = static_cast<std::uint32_t>(i * n + j);
            m.triangles.push_back({a, a + n, a + n + 1});
            m.triangles.push_back({a, a + n + 1, a + 1});
        }
    m.material_domain.assign(m.triangles.size(), 0);
    m.source_triangle.resize(m.triangles.size());
    Skeleton s;
    for (int k = 0; k < 6; ++k) {
        const double a = k * std::numbers::pi / 3.0 + 0.1;
        s.bones.push_back(bone("ray" + std::to_string(k), k == 0 ? -1 : 0, {0, 0, 0}, {0.9 * std::cos(a), 0.9 * std::sin(a), 0}));
    }
    WeightOptions o;
    o.seed_radius_m = 1.0;
    o.blend_width_m = 0.6;
    const SkinResult r = compute_skin_weights(m, s, o);
    std::cout << "junction: " << r.pruned_vertices << " vertices pruned to 4 influences\n";
    check(r.pruned_vertices > 0, "junction had vertices with more than 4 candidates");
    check(r.diagnostics.ok(), "junction diagnostics clean");
    check_partition(r, "junction");
}

void test_diagnose() {
    const Skeleton s{{bone("root", -1, {0, 0, 0}, {0, 0, 0.1}, false), bone("a", 0, {0, 0, 0.1}, {0, 0, 0.2}),
                      bone("b", 1, {0, 0, 0.2}, {0, 0, 0.3})}};
    WeightOptions o;
    o.region.resize(3);
    o.region[2] = {1, 1, 0, 1, 1, 1, 1};
    const VertexWeights w{
        {{7, 1.0}},                                            // 0 missing bone
        {},                                                    // 1 zero
        {{2, 1.0}},                                            // 2 outside b's region
        {{1, 0.8}},                                            // 3 sum 0.8
        {{1, 0.2}, {2, 0.2}, {1, 0.2}, {2, 0.2}, {1, 0.2}},    // 4 five influences
        {{1, 1.0}, {2, std::nan("")}},                          // 5 nonfinite
        {{0, 1.0}},                                            // 6 non-deform bone
    };
    const auto d = diagnose_weights(s, w, o);
    check(d.invalid_bone == std::vector<std::uint32_t>{0, 6}, "diagnose: invalid and non-deform bones");
    check(d.zero_weight == std::vector<std::uint32_t>{1}, "diagnose: zero weight");
    check(d.outside_region == std::vector<std::uint32_t>{2}, "diagnose: outside region");
    check(d.not_normalized == std::vector<std::uint32_t>{3}, "diagnose: not normalised");
    check(d.too_many_influences == std::vector<std::uint32_t>{4}, "diagnose: too many influences");
    check(d.invalid_weight == std::vector<std::uint32_t>{5}, "diagnose: nonfinite weight");
    check(!d.ok(), "diagnose: not ok");
}

Skeleton legs() {
    return {{bone("pelvis", -1, {0, 0, 1}, {0, 0, 1.1}), bone("thigh_l", 0, {0.1, 0, 1}, {0.1, 0.02, 0.5}),
             bone("thigh_r", 0, {-0.1, 0, 1}, {-0.1, 0.02, 0.5}), bone("calf.L", 1, {0.1, 0.02, 0.5}, {0.1, 0, 0.1}),
             bone("calf.R", 2, {-0.1, 0.02, 0.5}, {-0.1, 0, 0.1})}};
}

void test_skeleton_validation() {
    check(validate_skeleton(legs()).empty(), "mirrored skeleton validates");
    Skeleton s = legs();
    s.bones[2].tail.x = -0.1002;
    check(has(validate_skeleton(s), "mirror_asymmetric"), "asymmetric pair rejected");
    SkeletonValidationOptions loose;
    loose.mirror_tolerance_m = 5e-4;
    check(validate_skeleton(s, loose).empty(), "asymmetry within tolerance accepted");
    s = legs();
    s.bones[4].parent = 0;
    check(has(validate_skeleton(s), "mirror_parent_mismatch"), "mirror parent mismatch rejected");
    s = legs();
    s.bones.pop_back();
    check(has(validate_skeleton(s), "mirror_partner_missing"), "missing partner rejected");
    s = legs();
    s.bones[3].name = "thigh_l";
    check(has(validate_skeleton(s), "duplicate_name"), "duplicate name rejected");
    s = legs();
    s.bones[1].parent = 9;
    check(has(validate_skeleton(s), "bad_parent"), "parent out of range rejected");
    s = legs();
    s.bones[1].parent = 1;
    check(has(validate_skeleton(s), "bad_parent"), "self parent rejected");
    s = legs();
    s.bones[1].parent = 3;  // thigh_l <-> calf.L
    check(has(validate_skeleton(s), "cycle"), "cycle rejected");
    s = legs();
    s.bones[0].parent = 1;
    s.bones[1].parent = 0;
    const auto no_root = validate_skeleton(s);
    check(has(no_root, "cycle") && has(no_root, "no_root"), "rootless cycle rejected");
    s = legs();
    s.bones[4].parent = -1;
    check(has(validate_skeleton(s), "multiple_roots"), "second root rejected");
    s = legs();
    s.bones[0].tail = s.bones[0].head;
    check(has(validate_skeleton(s), "zero_length"), "zero-length bone rejected");
    s = legs();
    s.bones[0].bind[3] = 0.5;
    check(has(validate_skeleton(s), "bind_translation_mismatch"), "bind translation off the head rejected");
    s = legs();
    s.bones[0].bind[0] = 2.0;
    check(has(validate_skeleton(s), "bind_not_rigid"), "scaled bind rejected");
    s = legs();
    s.bones[0].bind[13] = 1.0;
    check(has(validate_skeleton(s), "bind_not_affine"), "projective bind rejected");
    s = legs();
    s.bones[0].head.x = std::nan("");
    check(has(validate_skeleton(s), "nonfinite"), "nonfinite bone rejected");

    s = legs();
    s.bones[1].parent = 9;
    bool threw = false;
    try {
        (void)compute_skin_weights(cylinder(), s);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "weighting refuses an invalid skeleton");
}

void test_json_round_trip() {
    Skeleton s = legs();
    s.bones[0].deform = false;
    s.bones[1].head = {0.1 + 0.2, 1.0 / 3.0, 1e-300};
    s.bones[1].bind[3] = s.bones[1].head.x;
    s.bones[1].bind[7] = s.bones[1].head.y;
    s.bones[1].bind[11] = s.bones[1].head.z;
    const std::string text = skeleton_to_json(s);
    const Skeleton back = skeleton_from_json(text);
    check(back == s, "JSON round trip restores every bone bit for bit");
    check(skeleton_to_json(back) == text, "JSON round trip text is identical");
    const auto rejects = [](const std::string& doc) {
        try {
            (void)skeleton_from_json(doc);
        } catch (const std::invalid_argument&) {
            return true;
        }
        return false;
    };
    check(rejects("{"), "malformed JSON rejected");
    check(rejects(R"({"schema":"other","bones":[]})"), "wrong schema rejected");
    check(rejects(R"({"schema":"uzasset.skeleton/1","bones":[{"name":"a","parent":-1,"head":[0,0,0],"tail":[0,0,1],"bind":[1,0,0]}]})"),
          "short bind rejected");
    check(rejects(R"({"schema":"uzasset.skeleton/1","bones":[{"name":"a","parent":0.5,"head":[0,0,0],"tail":[0,0,1],"bind":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}]})"),
          "fractional parent rejected");
    s.bones[1].tail.y = std::numeric_limits<double>::infinity();
    bool threw = false;
    try {
        (void)skeleton_to_json(s);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "nonfinite skeleton is not serialised");
}

Mat4 translation(Vec3 t) {
    Mat4 m = kIdentity;
    m[3] = t.x;
    m[7] = t.y;
    m[11] = t.z;
    return m;
}

ContactPart square(std::string name, double z, Vec3 move, Mat4 bone_matrix) {
    ContactPart p;
    p.name = std::move(name);
    p.rest = {{0, 0, z}, {1, 0, z}, {1, 1, z}, {0, 1, z}};
    for (const Vec3& v : p.rest) p.posed.push_back({v.x + move.x, v.y + move.y, v.z + move.z});
    p.triangles = {{0, 1, 2}, {0, 2, 3}};
    p.rest_to_pose = bone_matrix;
    return p;
}

void test_contacts() {
    const std::array<Vec3, 3> tri{Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{0, 1, 0}};
    std::array<Vec3, 3> shifted = tri;
    for (auto& v : shifted) v.z += 0.01;
    check(repeats_rest_contact(0.001, tri, tri, kIdentity), "rest contact carried rigidly repeats");
    check(!repeats_rest_contact(0.003, tri, tri, kIdentity), "pair apart at rest is not a rest contact");
    check(!repeats_rest_contact(0.001, tri, shifted, kIdentity), "pair touching at rest that moved apart is new");
    check(repeats_rest_contact(0.001, tri, shifted, translation({0, 0, 0.01})), "pair carried by the bone repeats");

    const std::array<Vec3, 3> above{Vec3{0, 0, 0.25}, Vec3{1, 0, 0.25}, Vec3{0, 1, 0.25}};
    const std::array<Vec3, 3> pierce{Vec3{0.2, 0.2, -1}, Vec3{0.2, 0.2, 1}, Vec3{0.3, 0.25, 1}};
    const std::array<Vec3, 3> ea{Vec3{-1, 0, 0}, Vec3{1, 0, 0}, Vec3{0, -1, 0}};
    const std::array<Vec3, 3> eb{Vec3{0, 0.5, 1}, Vec3{0, 0.5, -1}, Vec3{0, 2, 0}};
    check(std::abs(triangle_distance(tri, above) - 0.25) < 1e-12, "parallel triangles 0.25 m apart");
    check(triangle_distance(tri, pierce) == 0.0, "piercing triangles touch");
    check(std::abs(triangle_distance(ea, eb) - 0.5) < 1e-12, "edge-edge distance 0.5 m");

    // A and B touch at rest (1 mm) and move together; C comes from 1 m away to touch them in the pose
    const Vec3 up{0, 0, 0.5};
    const std::vector<ContactPart> parts{square("A", 0.0, up, translation(up)), square("B", 0.001, up, translation(up)),
                                         square("C", 1.0, {0, 0, -0.4995}, translation({0, 0, -0.4995}))};
    const ContactReport rep = find_new_contacts(parts);
    bool only_c = !rep.new_contacts.empty();
    for (const auto& c : rep.new_contacts) only_c &= c.part_b == 2 && c.rest_distance_m > 0.9;
    std::cout << "contacts: " << rep.new_contacts.size() << " new, " << rep.repeated_rest_contacts << " repeated rest\n";
    check(rep.repeated_rest_contacts == 4, "A-B rest contact carried together is ignored (4 triangle pairs)");
    check(only_c && rep.new_contacts.size() == 8, "C's new contacts with A and B are reported (8 triangle pairs)");

    // A and B touch at rest, then B slides 0.3 m against A: the same contact is now new
    const std::vector<ContactPart> slide{square("A", 0.0, {0, 0, 0}, kIdentity), square("B", 0.001, {0.3, 0, 0}, translation({0.3, 0, 0}))};
    const ContactReport rs = find_new_contacts(slide);
    check(rs.repeated_rest_contacts == 0 && !rs.new_contacts.empty(), "rest contact moving against each other is new");
    bool threw = false;
    try {
        ContactPart bad = square("bad", 0, {}, kIdentity);
        bad.posed.pop_back();
        (void)find_new_contacts({bad});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "mismatched rest/posed sizes rejected");
}

// ---- closest-surface weight transfer ----

IndexedMesh triangles_mesh(std::vector<Vec3> positions, std::vector<std::array<std::uint32_t, 3>> triangles) {
    IndexedMesh m;
    m.positions = std::move(positions);
    m.triangles = std::move(triangles);
    m.material_domain.assign(m.triangles.size(), 0);
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t) m.source_triangle.push_back(t);
    return m;
}

IndexedMesh points(std::vector<Vec3> positions) { return triangles_mesh(std::move(positions), {}); }

bool same_mesh(const IndexedMesh& a, const IndexedMesh& b) {
    if (a.positions.size() != b.positions.size() || a.triangles != b.triangles || a.corner_uv.has_value() != b.corner_uv.has_value())
        return false;
    for (std::size_t i = 0; i < a.positions.size(); ++i)
        if (!(a.positions[i].x == b.positions[i].x && a.positions[i].y == b.positions[i].y && a.positions[i].z == b.positions[i].z))
            return false;
    if (a.corner_uv)
        for (std::size_t t = 0; t < a.corner_uv->size(); ++t)
            for (int k = 0; k < 3; ++k)
                if (!((*a.corner_uv)[t][k].x == (*b.corner_uv)[t][k].x && (*a.corner_uv)[t][k].y == (*b.corner_uv)[t][k].y))
                    return false;
    return true;
}

bool same_weights(const VertexWeights& a, const VertexWeights& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t v = 0; v < a.size(); ++v) {
        if (a[v].size() != b[v].size()) return false;
        for (std::size_t i = 0; i < a[v].size(); ++i)
            if (a[v][i].bone != b[v][i].bone || a[v][i].weight != b[v][i].weight) return false;
    }
    return true;
}

bool transfer_throws(const IndexedMesh& s, const VertexWeights& w, const IndexedMesh& t, const Skeleton& k,
                     const TransferOptions& o = {}) {
    try {
        (void)transfer_weights(s, w, t, k, o);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

// Bones a -> b -> c along +Y; a 1 m right triangle in z = 0 whose corners are weighted to a, b and c.
Skeleton chain_abc() {
    return {{bone("a", -1, {0, 0, 0}, {0, 0.1, 0}), bone("b", 0, {0, 0.1, 0}, {0, 0.2, 0}),
             bone("c", 1, {0, 0.2, 0}, {0, 0.3, 0})}};
}

void test_transfer_barycentric() {
    const Skeleton k = chain_abc();
    IndexedMesh s = triangles_mesh({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
    s.corner_uv = std::vector<std::array<Vec2, 3>>(1, std::array<Vec2, 3>{Vec2{0, 0}, Vec2{1, 0}, Vec2{0, 1}});
    const VertexWeights w{{{0, 1.0}}, {{1, 1.0}}, {{2, 1.0}}};
    const IndexedMesh t = points({{0.2, 0.5, 0.01}});
    const IndexedMesh s0 = s, t0 = t;
    const Skeleton k0 = k;
    const VertexWeights w0 = w;
    TransferOptions o;
    o.max_distance_m = 0.05;
    const TransferResult r = transfer_weights(s, w, t, k, o);
    // closest point (0.2, 0.5, 0): barycentric (0.3, 0.2, 0.5) on corners (a, b, c)
    check(r.ok() && r.diagnostics.ok(), "barycentric transfer passes");
    check(r.source_triangle[0] == 0 && std::abs(r.distance_m[0] - 0.01) <= 1e-15, "closest triangle and distance");
    check(r.weights[0].size() == 3 && r.weights[0][0].bone == 2, "three influences, c strongest");
    check(std::abs(weight_of(r.weights[0], 0) - 0.3) <= 1e-12 && std::abs(weight_of(r.weights[0], 1) - 0.2) <= 1e-12 &&
              std::abs(weight_of(r.weights[0], 2) - 0.5) <= 1e-12,
          "exact barycentric weights 0.3 / 0.2 / 0.5");
    check(same_mesh(s, s0) && same_mesh(t, t0) && k == k0 && same_weights(w, w0),
          "source, target (positions, triangles, UVs), skeleton and source weights unchanged");

    // The same skeleton listed as [c, a, b]: the weights map to the same names.
    const Skeleton k2{{bone("c", 2, {0, 0.2, 0}, {0, 0.3, 0}), bone("a", -1, {0, 0, 0}, {0, 0.1, 0}),
                       bone("b", 1, {0, 0.1, 0}, {0, 0.2, 0})}};
    check(validate_skeleton(k2, SkeletonValidationOptions{1e-5, 1e-6, false, 1e-4}).empty(), "reordered skeleton is valid");
    const VertexWeights w2{{{1, 1.0}}, {{2, 1.0}}, {{0, 1.0}}};
    const TransferResult r2 = transfer_weights(s, w2, t, k2, o);
    bool same = r2.ok() && r2.weights[0].size() == r.weights[0].size();
    for (const Influence& in : r.weights[0]) {
        const std::string& name = k.bones[static_cast<std::size_t>(in.bone)].name;
        const auto j = std::find_if(k2.bones.begin(), k2.bones.end(), [&](const Bone& b) { return b.name == name; });
        same = same && weight_of(r2.weights[0], static_cast<int>(j - k2.bones.begin())) == in.weight;
    }
    check(same, "reindexed bone names give bitwise the same weights per name");

    // A remote target is reported, not weighted.
    const IndexedMesh far = points({{0.2, 0.5, 0.01}, {0.2, 0.5, 0.5}});
    const TransferResult rf = transfer_weights(s, w, far, k, o);
    check(rf.too_distant == std::vector<std::uint32_t>{1} && rf.weights[1].empty() && rf.weights[0].size() == 3,
          "the distance threshold rejects the remote vertex only");
    check(std::abs(rf.distance_m[1] - 0.5) <= 1e-15 && !rf.ok() && rf.diagnostics.zero_weight == std::vector<std::uint32_t>{1},
          "too-distant vertex reported with its distance and as unweighted");
}

void test_transfer_regions() {
    // Two limbs touching across x = 0 (1 mm apart), weighted to l and r.
    const Skeleton k{{bone("root", -1, {0, 0, 0}, {0, 0.1, 0}, false), bone("l", 0, {0, 0.1, 0}, {-0.1, 0.1, 0}),
                      bone("r", 0, {0, 0.1, 0}, {0.1, 0.1, 0})}};
    const IndexedMesh s = triangles_mesh({{-0.5, 0, 0}, {-0.0005, 0, 0}, {-0.0005, 0.5, 0}, {0.0005, 0, 0}, {0.5, 0, 0},
                                          {0.0005, 0.5, 0}},
                                         {{0, 1, 2}, {3, 4, 5}});
    const VertexWeights w{{{1, 1.0}}, {{1, 1.0}}, {{1, 1.0}}, {{2, 1.0}}, {{2, 1.0}}, {{2, 1.0}}};
    // A left-garment vertex that sits nearer the right limb.
    const IndexedMesh t = points({{0.0002, 0.1, 0}, {0.0002, 0.1, 0}, {-0.2, 0.1, 0}, {-0.2, 0.1, 0}});
    TransferOptions o;
    const TransferResult open = transfer_weights(s, w, t, k, o);
    check(open.weights[0].size() == 1 && open.weights[0][0].bone == 2, "unrestricted: the nearest limb (r) wins");
    o.source_triangle_region = {0, 1};
    o.target_vertex_region = {0, 2, -1, 0};
    const TransferResult r = transfer_weights(s, w, t, k, o);
    check(r.weights[0].size() == 1 && r.weights[0][0].bone == 1 && r.source_triangle[0] == 0 &&
              std::abs(r.distance_m[0] - 0.0007) <= 1e-12,
          "declared region: the left vertex takes the left limb, never the touching right limb");
    check(r.unmapped == std::vector<std::uint32_t>{1, 2} && r.weights[1].empty() && r.weights[2].empty(),
          "a region without source triangles and label -1 are reported unmapped");
    check(r.weights[3].size() == 1 && r.weights[3][0].bone == 1 && !r.ok(), "the remaining vertex is weighted; result not ok");
    o.target_vertex_region = {0, 0};
    check(transfer_throws(s, w, t, k, o), "regions of the wrong size refused");
}

void test_transfer_ties() {
    // Ten far filler triangles, then a pair mirrored about x = 0 at exactly 0.1 m from the target.
    std::vector<Vec3> p;
    std::vector<std::array<std::uint32_t, 3>> tris;
    const auto add_tri = [&](Vec3 a, Vec3 b, Vec3 c) {
        const auto base = static_cast<std::uint32_t>(p.size());
        p.insert(p.end(), {a, b, c});
        tris.push_back({base, base + 1, base + 2});
    };
    for (int i = 0; i < 10; ++i) add_tri({5.0 + i, 0, 0}, {5.5 + i, 0, 0}, {5.0 + i, 0.5, 0});
    add_tri({0.1, 0, 0}, {0.6, 0, 0}, {0.1, 0.5, 0});    // 10: right
    add_tri({-0.1, 0, 0}, {-0.1, 0.5, 0}, {-0.6, 0, 0}); // 11: left
    const Skeleton k{{bone("root", -1, {0, 0, 0}, {0, 0.1, 0}), bone("l", 0, {0, 0.1, 0}, {-0.1, 0.1, 0}),
                      bone("r", 0, {0, 0.1, 0}, {0.1, 0.1, 0})}};
    VertexWeights w(p.size(), {{0, 1.0}});
    for (int i = 0; i < 3; ++i) {
        w[30 + i] = {{2, 1.0}};
        w[33 + i] = {{1, 1.0}};
    }
    const IndexedMesh t = points({{0, 0.1, 0}});
    TransferOptions o;
    o.max_distance_m = 0.2;
    const TransferResult r = transfer_weights(triangles_mesh(p, tris), w, t, k, o);
    check(r.source_triangle[0] == 10 && r.weights[0][0].bone == 2, "equal distances: the lowest source triangle (right) wins");
    // Swap the pair's order in the triangle list: the lower index is now the left triangle.
    std::swap(tris[10], tris[11]);
    const TransferResult s = transfer_weights(triangles_mesh(p, tris), w, t, k, o);
    check(s.source_triangle[0] == 10 && s.weights[0][0].bone == 1, "the tie follows the index, not the side");
    const TransferResult again = transfer_weights(triangles_mesh(p, tris), w, t, k, o);
    check(again.source_triangle == s.source_triangle && same_weights(again.weights, s.weights), "repeat runs agree");
}

void test_transfer_unequal_tie() {
    // Two identical triangles over the target: index 0 (bone a) 30 mm above it, index 1 (bone b) 10 mm above it.
    const IndexedMesh s = triangles_mesh({{0, 0, 0.03}, {1, 0, 0.03}, {0, 1, 0.03}, {0, 0, 0.01}, {1, 0, 0.01}, {0, 1, 0.01}},
                                         {{0, 1, 2}, {3, 4, 5}});
    const VertexWeights w{{{0, 1.0}}, {{0, 1.0}}, {{0, 1.0}}, {{1, 1.0}}, {{1, 1.0}}, {{1, 1.0}}};
    const IndexedMesh t = points({{0.2, 0.2, 0}});
    const Skeleton k = chain_abc();
    TransferOptions o;
    o.tie_tolerance_m = 0.03;  // index 0 lies within the tie window of the nearest (index 1) and wins by index
    o.max_distance_m = 0.02;   // the nearest is within the limit; the selected triangle is not
    const TransferResult r = transfer_weights(s, w, t, k, o);
    check(r.source_triangle[0] == 0 && std::abs(r.distance_m[0] - 0.03) <= 1e-12,
          "the reported distance is the selected triangle's (" + std::to_string(r.distance_m[0]) + " m)");
    check(r.too_distant.size() == 1 && r.too_distant[0] == 0 && r.weights[0].empty() && !r.ok(),
          "the limit applies to the selected triangle: beyond it the vertex is too distant, never weighted");
    o.max_distance_m = 0.05;
    const TransferResult in = transfer_weights(s, w, t, k, o);
    check(in.ok() && in.source_triangle[0] == 0 && std::abs(in.distance_m[0] - 0.03) <= 1e-12 &&
              weight_of(in.weights[0], 0) == 1.0,
          "within the limit the selected triangle supplies its weights at its own distance");
    o.tie_tolerance_m = 0.01;  // index 0 now falls outside the window: the nearest triangle is selected
    o.max_distance_m = 0.02;
    const TransferResult near = transfer_weights(s, w, t, k, o);
    check(near.ok() && near.source_triangle[0] == 1 && std::abs(near.distance_m[0] - 0.01) <= 1e-12 &&
              weight_of(near.weights[0], 1) == 1.0,
          "outside the tie window the nearest triangle and its distance are used");
}

void test_transfer_matches_brute_force() {
    // The hierarchy finds exactly the brute-force closest triangle (lowest index within the tie) on 3168 triangles.
    const IndexedMesh s = cylinder();
    const Skeleton k = two_bones();
    const VertexWeights w(s.positions.size(), {{0, 1.0}});
    std::vector<Vec3> q;
    for (int i = 0; i < 300; ++i) {
        const double a = i * 0.731, r = 0.02 + 0.06 * ((i * 37) % 100) / 100.0;
        q.push_back({r * std::cos(a), r * std::sin(a), -0.05 + 1.1 * ((i * 53) % 300) / 300.0});
    }
    TransferOptions o;
    o.max_distance_m = 1.0;
    const TransferResult r = transfer_weights(s, w, points(q), k, o);
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < q.size(); ++i) {
        double best = std::numeric_limits<double>::infinity();
        std::vector<double> d(s.triangles.size());
        for (std::size_t t = 0; t < s.triangles.size(); ++t) {
            const auto& tri = s.triangles[t];
            std::array<Vec3, 3> pt{q[i], q[i], q[i]};
            d[t] = triangle_distance({s.positions[tri[0]], s.positions[tri[1]], s.positions[tri[2]]}, pt);
            best = std::min(best, d[t]);
        }
        std::int64_t pick = -1;
        for (std::size_t t = 0; t < d.size() && pick < 0; ++t)
            if (d[t] <= best + o.tie_tolerance_m) pick = static_cast<std::int64_t>(t);
        if (pick != r.source_triangle[i] || std::abs(d[static_cast<std::size_t>(pick)] - r.distance_m[i]) > 1e-12)
            ++mismatches;
    }
    check(mismatches == 0, "hierarchy equals brute force on 300 queries (" + std::to_string(mismatches) + " mismatches)");
}

void test_transfer_refusals_and_pruning() {
    const Skeleton k = chain_abc();
    const IndexedMesh s = triangles_mesh({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
    const VertexWeights w{{{0, 1.0}}, {{1, 1.0}}, {{2, 1.0}}};
    const IndexedMesh t = points({{0.2, 0.2, 0}});
    const double nan = std::numeric_limits<double>::quiet_NaN();
    check(transfer_throws(triangles_mesh({{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}, {{0, 1, 2}}), w, t, k),
          "collinear source triangle refused");
    check(transfer_throws(triangles_mesh({{0, 0, 0}, {0, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), w, t, k),
          "zero-length-edge source triangle refused");
    check(transfer_throws(triangles_mesh({{0, 0, 0}, {nan, 0, 0}, {0, 1, 0}}, {{0, 1, 2}}), w, t, k),
          "nonfinite source position refused");
    check(transfer_throws(s, w, points({{0.2, nan, 0}}), k), "nonfinite target position refused");
    check(transfer_throws(s, {{{0, 1.0}}, {{1, 1.0}}, {{2, nan}}}, t, k), "nonfinite source weight refused");
    check(transfer_throws(s, {{{0, 1.0}}, {{1, 1.0}}, {{7, 1.0}}}, t, k), "a missing bone refused");
    Skeleton nd = k;
    nd.bones[2].deform = false;
    check(transfer_throws(s, w, t, nd), "weights on a non-deform bone refused");
    check(transfer_throws(s, {{{0, 1.0}}, {{1, 0.5}}, {{2, 1.0}}}, t, k), "unnormalised source weights refused");
    check(transfer_throws(s, {{{0, 1.0}}, {{1, 1.0}}}, t, k), "source weights of the wrong size refused");
    TransferOptions bad;
    bad.max_distance_m = 0.0;
    check(transfer_throws(s, w, t, k, bad), "a nonpositive max distance refused");

    // Six bones over the three corners; the centroid blends six influences, pruned to four and renormalised.
    const Skeleton six{{bone("r", -1, {0, 0, 0}, {0, 0.1, 0}), bone("b1", 0, {0, 0.1, 0}, {0, 0.2, 0}),
                        bone("b2", 1, {0, 0.2, 0}, {0, 0.3, 0}), bone("b3", 2, {0, 0.3, 0}, {0, 0.4, 0}),
                        bone("b4", 3, {0, 0.4, 0}, {0, 0.5, 0}), bone("b5", 4, {0, 0.5, 0}, {0, 0.6, 0})}};
    const VertexWeights w6{{{0, 0.6}, {1, 0.4}}, {{2, 0.7}, {3, 0.3}}, {{4, 0.95}, {5, 0.05}}};
    TransferOptions o;
    o.max_distance_m = 0.1;
    o.min_weight = 0.02;
    const TransferResult r = transfer_weights(s, w6, points({{1.0 / 3.0, 1.0 / 3.0, 0}}), six, o);
    double sum = 0.0;
    for (const Influence& in : r.weights[0]) sum += in.weight;
    check(r.ok() && r.diagnostics.ok() && r.pruned_vertices == 1 && r.weights[0].size() == 4, "six influences pruned to four");
    check(std::abs(sum - 1.0) <= 1e-12 && weight_of(r.weights[0], 5) == 0.0 && weight_of(r.weights[0], 3) == 0.0,
          "the two smallest dropped, the rest renormalised to 1");
    check(std::abs(weight_of(r.weights[0], 4) - 0.95 / (0.95 + 0.7 + 0.6 + 0.4)) <= 1e-12, "kept ratios preserved");
    o.max_influences = 8;
    o.min_weight = 0.03;  // 0.05 / 3 = 0.0167 falls under it
    const TransferResult m = transfer_weights(s, w6, points({{1.0 / 3.0, 1.0 / 3.0, 0}}), six, o);
    double msum = 0.0;
    for (const Influence& in : m.weights[0]) msum += in.weight;
    check(m.ok() && m.pruned_vertices == 0 && m.weights[0].size() == 5 && weight_of(m.weights[0], 5) == 0.0 &&
              std::abs(msum - 1.0) <= 1e-12,
          "min_weight pruning keeps normalisation");
}

void test_transfer_moves_with_pose() {
    // Two bones along +Y; the source has one triangle on each bone; the attachment floats 5 mm above both.
    const Skeleton k{{bone("lower", -1, {0, 0, 0}, {0, 0.5, 0}), bone("upper", 0, {0, 0.5, 0}, {0, 1, 0})}};
    const IndexedMesh s = triangles_mesh({{0, 0.1, 0}, {0.1, 0.1, 0}, {0, 0.4, 0}, {0, 0.6, 0}, {0.1, 0.6, 0}, {0, 0.9, 0}},
                                         {{0, 1, 2}, {3, 4, 5}});
    const VertexWeights w{{{0, 1.0}}, {{0, 1.0}}, {{0, 1.0}}, {{1, 1.0}}, {{1, 1.0}}, {{1, 1.0}}};
    const IndexedMesh t = points({{0.02, 0.2, 0.005}, {0.02, 0.7, 0.005}, {0.03, 0.75, 0.005}});
    TransferOptions o;
    o.max_distance_m = 0.01;
    const TransferResult r = transfer_weights(s, w, t, k, o);
    check(r.ok(), "attachment transfer passes");
    Pose pose;
    pose.name = "bend";
    pose.rotations.push_back({"upper", RotationSpace::local, quat_from_euler_xyz_deg(90, 0, 0), std::nullopt});
    const std::vector<Mat4> m = pose_skinning_matrices(k, pose);
    const std::vector<Vec3> ps = skin_positions(s.positions, w, m);
    const std::vector<Vec3> pt = skin_positions(t.positions, r.weights, m);
    double worst = 0.0;
    for (std::size_t v = 0; v < pt.size(); ++v) {
        const auto& tri = s.triangles[static_cast<std::size_t>(r.source_triangle[v])];
        const double d = triangle_distance({ps[tri[0]], ps[tri[1]], ps[tri[2]]}, {pt[v], pt[v], pt[v]});
        worst = std::max(worst, std::abs(d - r.distance_m[v]));
    }
    const double moved = std::hypot(pt[1].x - t.positions[1].x, pt[1].y - t.positions[1].y, pt[1].z - t.positions[1].z);
    check(worst <= 1e-12 && moved > 0.1, "posed attachment keeps its 5 mm offset from its source triangle while the upper "
                                         "bone turns 90 degrees (moved " + std::to_string(moved) + " m)");
    check(pt[0].x == t.positions[0].x && pt[0].y == t.positions[0].y && pt[0].z == t.positions[0].z,
          "the attachment on the lower bone stays at rest");
}

void test_transfer_skip_degenerate() {
    // A good triangle plus a sliver (collinear) and a zero-length-edge triangle sharing its corners.
    const Skeleton k = chain_abc();
    const IndexedMesh s = triangles_mesh({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {2, 0, 0}},
                                         {{0, 1, 2}, {0, 1, 3}, {1, 1, 2}});
    const VertexWeights w{{{0, 1.0}}, {{1, 1.0}}, {{2, 1.0}}, {{2, 1.0}}};
    const IndexedMesh t = points({{0.2, 0.5, 0.01}, {1.5, 0.0, 0.0}});
    TransferOptions o;
    o.max_distance_m = 0.05;
    check(transfer_throws(s, w, t, k, o), "default policy refuses the whole input on a degenerate source triangle");
    o.skip_degenerate_source = true;
    const IndexedMesh s0 = s, t0 = t;
    const TransferResult r = transfer_weights(s, w, t, k, o);
    check(r.skipped_degenerate_source == std::vector<std::uint32_t>{1, 2}, "both degenerate triangles listed, ascending");
    check(r.source_triangle[0] == 0 && std::abs(weight_of(r.weights[0], 2) - 0.5) <= 1e-12,
          "the good triangle still transfers its exact barycentric weights");
    check(r.too_distant == std::vector<std::uint32_t>{1} && r.weights[1].empty() && r.source_triangle[1] == 0,
          "a vertex near only the skipped sliver is not weighted from it: it falls back to the good triangle, too distant");
    check(same_mesh(s, s0) && same_mesh(t, t0), "sources unchanged under the skip policy");
    check(transfer_throws(triangles_mesh({{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}, {{0, 1, 2}}), w, t, k, o),
          "a source with only degenerate triangles is refused even when skipping");
}

} // namespace

int main() {
    test_cylinder_blend();
    test_region_mask();
    test_disconnected_fallback();
    test_max_influences();
    test_diagnose();
    test_skeleton_validation();
    test_json_round_trip();
    test_contacts();
    test_transfer_barycentric();
    test_transfer_regions();
    test_transfer_ties();
    test_transfer_unequal_tie();
    test_transfer_matches_brute_force();
    test_transfer_refusals_and_pruning();
    test_transfer_moves_with_pose();
    test_transfer_skip_degenerate();
    if (failures) {
        std::cerr << failures << " rig test(s) failed\n";
        return 1;
    }
    std::cout << "rig tests passed\n";
    return 0;
}
