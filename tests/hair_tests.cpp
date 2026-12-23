#include "uzasset/hair.hpp"
#include "uzasset/hair_atlas.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

using namespace uzasset;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

bool near(double a, double b, double tol = 1e-12) { return std::abs(a - b) <= tol; }

// Closed box with outward winding (each triangle flipped if its normal points to the centre).
IndexedMesh box_mesh(Vec3 lo, Vec3 hi) {
    IndexedMesh m;
    for (int i = 0; i < 8; ++i) m.positions.push_back({i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    const std::array<std::array<std::uint32_t, 4>, 6> quads{{{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}}};
    const Vec3 centre{(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
    for (const auto& q : quads) {
        for (std::array<std::uint32_t, 3> t : {std::array<std::uint32_t, 3>{q[0], q[1], q[2]}, std::array<std::uint32_t, 3>{q[0], q[2], q[3]}}) {
            const Vec3 a = m.positions[t[0]], b = m.positions[t[1]], c = m.positions[t[2]];
            const Vec3 e1{b.x - a.x, b.y - a.y, b.z - a.z}, e2{c.x - a.x, c.y - a.y, c.z - a.z};
            const Vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
            const Vec3 out{a.x - centre.x, a.y - centre.y, a.z - centre.z};
            if (n.x * out.x + n.y * out.y + n.z * out.z < 0) std::swap(t[1], t[2]);
            m.triangles.push_back(t);
            m.material_domain.push_back(0);
            m.source_triangle.push_back(static_cast<std::uint32_t>(m.source_triangle.size()));
        }
    }
    return m;
}

// The plane z = 0 over [-1, 1]^2, facing +z.
IndexedMesh plane_mesh() {
    IndexedMesh m;
    m.positions = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
    m.triangles = {{0, 1, 2}, {0, 2, 3}};
    m.material_domain = {0, 0};
    m.source_triangle = {0, 1};
    return m;
}

HairStrand vertical(double cut = 1.0) {
    HairStrand s;
    s.group = "mane";
    s.points = {{0, 0, 0}, {0, 0, 0.5}, {0, 0, 1}};
    s.root_width_m = 0.02;
    s.tip_width_m = 0.02;
    s.cut_fraction = cut;
    s.slot = 0;
    s.facing = Vec3{0, -1, 0};
    return s;
}

void test_straight_card() {
    HairCurveSet set{{AtlasSlot{}}, {vertical()}};
    HairCardOptions opt;
    opt.segments = 4;
    opt.material_domain = 7;
    const HairCards cards = build_hair_cards(set, opt);
    check(cards.mesh.positions.size() == 10 && cards.mesh.triangles.size() == 8, "4 segments give 10 vertices and 8 triangles");
    bool planar = true, width = true;
    for (std::size_t i = 0; i < cards.mesh.positions.size(); ++i) {
        const Vec3& p = cards.mesh.positions[i];
        planar = planar && p.y == 0.0;
        width = width && p.x == (i % 2 == 0 ? -0.01 : 0.01);
    }
    check(planar, "straight card lies in the plane y = 0");
    check(width, "straight card has exactly 0.02 m width at every station");
    const auto& uv = *cards.mesh.corner_uv;
    check(uv[0][0].y == 0.0 && uv[0][1].y == 0.0 && uv[0][0].x == 0.0 && uv[0][1].x == 1.0, "root corners at V = 0, U across 0..1");
    check(uv[7][1].y == 1.0 && uv[7][2].y == 1.0 && cards.mesh.positions[cards.mesh.triangles[7][1]].z == 1.0, "tip corners at V = 1");
    bool material = true;
    for (auto d : cards.mesh.material_domain) material = material && d == 7;
    check(material, "every card triangle is in the hair material domain");
    const auto& t = cards.mesh.triangles[0];
    const Vec3 a = cards.mesh.positions[t[0]], b = cards.mesh.positions[t[1]], c = cards.mesh.positions[t[2]];
    const double ny = (b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z);
    check(ny < 0.0, "card front faces the given facing (-y)");
    check(cards.cards.size() == 1 && cards.cards[0].length_m == 1.0 && cards.cards[0].group == "mane" && cards.cards[0].root.z == 0.0,
          "card record holds group, root and length");
}

void test_cut_card_keeps_tip() {
    HairStrand s = vertical(0.7);
    s.root_width_m = 0.02;
    s.tip_width_m = 0.01;
    HairCurveSet set{{AtlasSlot{0.25, 0.5, 0.2, 0.9}}, {s}};
    HairCardOptions opt;
    opt.segments = 7;
    const HairCards cards = build_hair_cards(set, opt);
    const auto& uv = *cards.mesh.corner_uv;
    const auto last = cards.mesh.triangles.size() - 1;
    check(uv[last][1].y == 0.9 && uv[last][2].y == 0.9, "cut card maps its last vertices to the atlas tip");
    check(uv[0][0].y == 0.2 && uv[0][0].x == 0.25 && uv[0][1].x == 0.5, "cut card root inside the slot rectangle");
    const Vec3 tip_l = cards.mesh.positions[cards.mesh.positions.size() - 2], tip_r = cards.mesh.positions.back();
    check(near(tip_l.z, 0.7) && near(tip_r.x - tip_l.x, 0.013), "cut card ends at 70 % with the width of the strand there");
    check(near(cards.cards[0].length_m, 0.7) && cards.cards[0].strand_length_m == 1.0, "cut card length recorded");
}

HairCurveSet many_strands() {
    HairCurveSet set;
    for (int i = 0; i < 8; ++i) set.atlas_slots.push_back({i / 8.0, (i + 1) / 8.0, 0.0, 1.0});
    for (int i = 0; i < 20; ++i) {
        HairStrand s = vertical();
        s.slot = -1;
        s.points = {{0.05 * i, 0, 0}, {0.05 * i, 0.1, 0.3}, {0.05 * i, 0.3, 0.5}};
        s.facing = Vec3{0, -1, 1};
        set.strands.push_back(s);
    }
    return set;
}

void test_seed_determinism() {
    const HairCurveSet set = many_strands();
    HairCardOptions opt;
    opt.width_jitter = 0.5;
    opt.seed = 42;
    const HairCards a = build_hair_cards(set, opt), b = build_hair_cards(set, opt);
    bool same = a.mesh.positions.size() == b.mesh.positions.size();
    for (std::size_t i = 0; same && i < a.mesh.positions.size(); ++i)
        same = a.mesh.positions[i].x == b.mesh.positions[i].x && a.mesh.positions[i].y == b.mesh.positions[i].y &&
               a.mesh.positions[i].z == b.mesh.positions[i].z;
    for (std::size_t i = 0; same && i < a.mesh.corner_uv->size(); ++i)
        same = (*a.mesh.corner_uv)[i][0].x == (*b.mesh.corner_uv)[i][0].x;
    check(same, "same seed gives identical cards");
    opt.seed = 43;
    const HairCards c = build_hair_cards(set, opt);
    bool differs = false;
    for (std::size_t i = 0; i < a.cards.size(); ++i)
        differs = differs || a.cards[i].slot != c.cards[i].slot || a.cards[i].width_scale != c.cards[i].width_scale;
    check(differs, "different seed changes slot choice or width");
    bool spread = false;
    for (const auto& r : a.cards) spread = spread || r.slot != a.cards[0].slot;
    check(spread, "random slots spread over the atlas");
}

void test_parallel_transport_no_twist() {
    // A planar arc in the x-z plane: the width must stay along +-y (no twist) and every card front stays in x-z.
    HairStrand s = vertical();
    s.points.clear();
    for (int i = 0; i <= 16; ++i) {
        const double a = 1.5707963267948966 * i / 16;
        s.points.push_back({1 - std::cos(a), 0, std::sin(a)});
    }
    s.facing = Vec3{-1, 0, 0};
    HairCurveSet set{{AtlasSlot{}}, {s}};
    HairCardOptions opt;
    opt.segments = 16;
    const HairCards cards = build_hair_cards(set, opt);
    bool ok = true;
    for (std::size_t i = 0; i + 1 < cards.mesh.positions.size(); i += 2) {
        const Vec3 l = cards.mesh.positions[i], r = cards.mesh.positions[i + 1];
        ok = ok && near(l.x, r.x, 1e-12) && near(l.z, r.z, 1e-12) && near(std::abs(r.y - l.y), 0.02, 1e-12);
    }
    check(ok, "planar arc keeps its width across the plane at every station (no twist)");
}

void test_crossings() {
    const IndexedMesh body = box_mesh({-0.5, -0.5, -1.0}, {0.5, 0.5, 0.0});
    HairStrand through = vertical();
    through.points = {{0.2, 0, 0}, {0.2, 0, 0.2}, {0.4, 0, 0.2}, {0.4, 0, -0.5}};
    HairStrand beside = through;
    beside.group = "tail";
    beside.points = {{0.2, 0, 0}, {0.2, 0, 0.2}, {0.8, 0, 0.2}, {0.8, 0, -0.5}};
    HairCurveSet set{{AtlasSlot{}}, {through, beside}};
    HairCardOptions opt;
    opt.segments = 12;
    const HairCards cards = build_hair_cards(set, opt, &body);
    const HairDiagnostics d = diagnose_hair_cards(cards, body);
    check(d.cards[0].crossings > 0 && d.cards[0].first_crossing_segment && *d.cards[0].first_crossing_segment > 0,
          "card entering the box counts crossings after its root segment");
    check(d.cards[1].crossings == 0 && !d.cards[1].first_crossing_segment, "card beside the box has no crossing");
    check(d.groups.at("mane").crossing_cards == 1 && d.groups.at("tail").crossing_cards == 0 && d.total_crossings == d.cards[0].crossings,
          "per-group crossing counts");
    check(d.cards[0].root_distance_m == 0.0 && !d.cards[0].detached, "root on the top face is attached");
    HairDiagnosticOptions none;
    none.root_segments_exempt = 0;
    check(diagnose_hair_cards(cards, body, none).cards[1].crossings > 0, "without the root exemption the root contact is a crossing");
}

void test_root_distance_and_reversed() {
    const IndexedMesh body = plane_mesh();
    HairStrand up;
    up.group = "forelock";
    up.points = {{0.3, 0.2, 0.25}, {0.8, 0.2, 0.75}};
    up.facing = Vec3{0, 0, 1};
    up.slot = 0;
    HairStrand down = up;
    down.points = {{0, 0, 0.001}, {0.5, 0, 0.501}};
    down.facing = Vec3{0, 0, -1};
    HairCurveSet set{{AtlasSlot{}}, {up, down}};
    const HairCards cards = build_hair_cards(set, HairCardOptions{});
    const HairDiagnostics d = diagnose_hair_cards(cards, body);
    check(d.cards[0].root_distance_m == 0.25 && d.cards[0].nearest_body_point.x == 0.3 && d.cards[0].nearest_body_point.y == 0.2 &&
              d.cards[0].nearest_body_point.z == 0.0,
          "root 0.25 m above the plane is exactly 0.25 m away");
    check(d.cards[0].detached && !d.cards[1].detached && d.detached_cards.size() == 1 && d.detached_cards[0] == 0,
          "roots beyond the 2 mm tolerance are reported");
    check(!d.cards[0].reversed && d.cards[0].root_facing_cos > 0.5, "card facing out of the body is not reversed");
    check(d.cards[1].reversed && d.cards[1].root_facing_cos < -0.5, "card facing into the body is reversed");
    check(d.groups.at("forelock").cards == 2 && d.groups.at("forelock").reversed == 1 && d.groups.at("forelock").detached == 1,
          "per-group counts");
    check(d.max_root_distance_m == 0.25, "maximum root distance");

    // Facing from the body normal at the root when the strand has none.
    HairStrand bodyfacing = up;
    bodyfacing.facing.reset();
    HairCurveSet bset{{AtlasSlot{}}, {bodyfacing}};
    const HairDiagnostics bd = diagnose_hair_cards(build_hair_cards(bset, HairCardOptions{}, &body), body);
    check(bd.cards[0].root_facing_cos > 0.5, "card without facing faces along the body normal");
    bool threw = false;
    try { build_hair_cards(bset, HairCardOptions{}); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "no facing and no body is rejected");
    check(hair_diagnostics_to_json(d).find("\"detached_cards\"") != std::string::npos, "diagnostics serialise");
}

void test_exact_predicates() {
    const Vec3 a{0.3, 0, 0}, b{0.3, 1, 0}, c{0.3, 0, 1};
    check(orient3d_sign(a, b, c, {0.3, 0.1, 0.7}) == 0, "coplanar point gives 0");
    const int above = orient3d_sign(a, b, c, {std::nextafter(0.3, 1.0), 0.1, 0.7});
    const int below = orient3d_sign(a, b, c, {std::nextafter(0.3, 0.0), 0.1, 0.7});
    check(above != 0 && below == -above, "one ulp off the plane is resolved exactly");
    // Nearly collinear base (Kettner et al., "Classroom examples of robustness problems"): the rounded determinant
    // is unreliable here, the exact one separates the two sides of the line y = x and gives 0 on it.
    const Vec3 apex{0, 0, 1}, p12{12, 12, 0}, p24{24, 24, 0};
    const double h = std::nextafter(0.5, 1.0);
    const int right = orient3d_sign({h, 0.5, 0}, p12, p24, apex), left = orient3d_sign({0.5, h, 0}, p12, p24, apex);
    check(orient3d_sign({0.5, 0.5, 0}, p12, p24, apex) == 0 && right != 0 && left == -right, "near-collinear base resolved exactly");
    const Vec3 t0{0, 0, 0}, t1{1, 0, 0}, t2{0, 1, 0};
    check(triangles_intersect(t0, t1, t2, {0.2, 0.2, -1}, {0.2, 0.2, 1}, {0.3, 0.25, 0}), "piercing triangles intersect");
    check(!triangles_intersect(t0, t1, t2, {5.2, 0.2, -1}, {5.2, 0.2, 1}, {5.3, 0.25, 0}), "distant triangles do not");
    check(triangles_intersect(t0, t1, t2, {0.2, 0.2, 0}, {0.2, 0.3, 1}, {0.4, 0.2, 1}), "vertex touching the face counts (closed)");
    const double tiny = std::nextafter(0.0, 1.0);
    check(!triangles_intersect(t0, t1, t2, {0.2, 0.2, tiny}, {0.2, 0.3, 1}, {0.4, 0.2, 1}), "vertex one subnormal above does not");
    check(triangles_intersect(t0, t1, t2, {0.5, 0.5, 0}, {1.5, 0.5, 0}, {0.5, 1.5, 0}), "coplanar triangles sharing a point intersect");
    check(!triangles_intersect(t0, t1, t2, {0.6, 0.6, 0}, {1.5, 0.6, 0}, {0.6, 1.5, 0}), "coplanar disjoint triangles do not");
    check(triangles_intersect(t0, t1, t2, {0.1, 0.1, 0}, {0.2, 0.1, 0}, {0.1, 0.2, 0}), "coplanar contained triangle intersects");
    const Vec3 q = closest_point_on_triangle({2, 2, 3}, t0, t1, t2);
    check(near(q.x, 0.5) && near(q.y, 0.5) && q.z == 0.0, "closest point on the hypotenuse");
}

void test_json_round_trip() {
    HairCurveSet set = many_strands();
    set.atlas_slots.push_back({0.1, 1.0 / 3.0, -0.0, 1e-300});
    set.strands[3].facing.reset();
    set.strands[4].slot = 8;
    set.strands[5].group = "feathering";
    set.strands[5].cut_fraction = 0.7;
    set.strands[5].root_taper_fraction = 0.15;
    const std::string text = hair_curves_to_json(set);
    const HairCurveSet back = hair_curves_from_json(text);
    check(hair_curves_to_json(back) == text, "JSON round trip gives the identical document");
    bool same = back.strands.size() == set.strands.size() && back.atlas_slots.size() == set.atlas_slots.size();
    for (std::size_t i = 0; same && i < set.strands.size(); ++i) {
        const auto &x = set.strands[i], &y = back.strands[i];
        same = x.group == y.group && x.points.size() == y.points.size() && x.slot == y.slot && x.cut_fraction == y.cut_fraction &&
               x.root_taper_fraction == y.root_taper_fraction && x.facing.has_value() == y.facing.has_value();
        for (std::size_t k = 0; same && k < x.points.size(); ++k)
            same = x.points[k].x == y.points[k].x && x.points[k].y == y.points[k].y && x.points[k].z == y.points[k].z;
    }
    same = same && back.atlas_slots.back().u_max == 1.0 / 3.0 && back.atlas_slots.back().tip_v == 1e-300 &&
           std::signbit(back.atlas_slots.back().root_v);
    check(same, "JSON round trip keeps every field bit for bit");
    bool threw = false;
    try { hair_curves_from_json(R"({"schema":"uzasset.hair_curves/1","units":"cm","atlas_slots":[],"strands":[]})"); }
    catch (const std::invalid_argument&) { threw = true; }
    check(threw, "non-metre document rejected");
    threw = false;
    try { hair_curves_from_json("{not json"); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "malformed JSON rejected");
}

void test_validation() {
    HairCurveSet set{{AtlasSlot{}}, {vertical()}};
    set.strands[0].cut_fraction = 0.0;
    bool threw = false;
    try { build_hair_cards(set, HairCardOptions{}); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "zero cut rejected");
    set.strands[0] = vertical();
    set.strands[0].slot = 3;
    threw = false;
    try { build_hair_cards(set, HairCardOptions{}); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "slot out of range rejected");
}

// ---- strand atlas, alpha diagnostics and card LOD ----

double opacity_at(const StrandAtlasImage& img, std::size_t x, std::size_t y) { return img.opacity[y * img.width + x]; }

StrandAtlasPlan one_strand_plan(double root_fade) {
    StrandAtlasPlan plan;
    plan.width = plan.height = 64;
    plan.padding_px = 8;
    plan.root_fade = root_fade;
    plan.root_colour = plan.tip_colour = {0.5, 0.5, 0.5};
    plan.dilation_px = 4;
    plan.slots = {{8, 8, 48, 48}};
    AtlasStrand s;
    s.slot = 0;
    s.points_px = {{32.3, 16.0}, {32.3, 32.0}, {32.3, 48.0}};
    s.half_width_px = {2.0, 2.0, 2.0};
    s.slot_t = {8.0 / 48, 24.0 / 48, 40.0 / 48};
    plan.strands.push_back(s);
    return plan;
}

void test_atlas_single_strand_width() {
    const StrandAtlasPlan plan = one_strand_plan(0.0);
    const StrandAtlasImage img = rasterize_strand_atlas(plan);
    double row = 0.0, total = 0.0, peak = 0.0;
    for (std::size_t x = 0; x < 64; ++x) row += opacity_at(img, x, 24);
    for (float a : img.opacity) {
        total += a;
        peak = std::max(peak, static_cast<double>(a));
    }
    check(near(row, 4.0, 1e-5), "a row across the strand sums to its declared 4 px width");
    // Box-filtered capsule: 2r * L + pi * (r^2 + 1/12) with r = 2 px, L = 32 px.
    const double expected = 4.0 * 32.0 + 3.141592653589793 * (4.0 + 1.0 / 12.0);
    check(std::abs(total - expected) < 0.01 * expected, "strand alpha sum matches width x length plus its round caps");
    check(peak == 1.0, "strand core is fully opaque");
    check(near(img.base_color[3 * (24 * 64 + 38)], 0.5, 1e-6) && img.base_color[3 * (24 * 64 + 40)] == 0.0f,
          "BaseColor is dilated 4 texels past the footprint and no farther");
    const StrandAtlasDiagnostics d = diagnose_strand_atlas(plan, img);
    check(d.bleeding_slots.empty() && d.padding_texels == 0 && d.transparent_slots.empty() && d.slots[0].strands == 1,
          "interior strand neither bleeds nor leaves its slot transparent");
    check(near(d.slots[0].coverage, total / (48.0 * 48.0), 1e-9), "slot coverage is its mean opacity");

    const StrandAtlasImage faded = rasterize_strand_atlas(one_strand_plan(0.5));
    const double near_root = opacity_at(faded, 32, 17), body = opacity_at(faded, 32, 40);
    check(near(near_root, std::pow(9.5 / 24.0, 0.7), 1e-6) && body == 1.0, "opacity fades in from the slot root edge");
    check(near(faded.root_tip[40 * 64 + 32], 1.0 - (40.5 - 8.0) / 48.0, 1e-3), "root-tip gradient follows the slot position");
}

void test_atlas_bleeding_and_transparent() {
    StrandAtlasPlan plan;
    plan.width = 64;
    plan.height = 56;
    plan.root_fade = 0.0;
    plan.slots = {{8, 8, 20, 40}, {36, 8, 20, 40}};
    AtlasStrand s;
    s.slot = 0;
    s.points_px = {{27.5, 14.0}, {27.5, 40.0}}; // slot 0 ends at x = 28: the footprint reaches the ring and the padding
    s.half_width_px = {1.0, 1.0};
    s.slot_t = {0.15, 0.8};
    plan.strands.push_back(s);
    const StrandAtlasDiagnostics d = diagnose_strand_atlas(plan, rasterize_strand_atlas(plan));
    check(d.slots[0].touching_strands.size() == 1 && d.slots[0].border_texels > 0 && d.bleeding_slots == std::vector<std::uint32_t>{0},
          "strand touching its slot border is reported as bleeding");
    check(d.padding_texels > 0, "texels leaking into the padding are counted");
    check(d.transparent_slots == std::vector<std::uint32_t>{1} && d.slots[1].max_opacity == 0.0, "slot without strands is transparent");
    check(strand_atlas_diagnostics_to_json(d).find("\"bleeding_slots\"") != std::string::npos, "atlas diagnostics serialise");
}

void test_atlas_grid_padding() {
    StrandAtlasOptions o;
    o.width = 1000;
    o.height = 600;
    o.slots = 10;
    o.columns = 4;
    o.padding_px = 12;
    o.strands_per_slot = 6;
    o.seed = 5;
    const StrandAtlasPlan plan = plan_strand_atlas(o);
    bool apart = plan.slots.size() == 10, inside = true;
    for (std::size_t i = 0; i < plan.slots.size(); ++i) {
        const auto& a = plan.slots[i];
        inside = inside && a.x >= 12 && a.y >= 12 && a.x + a.width + 12 <= 1000 && a.y + a.height + 12 <= 600;
        for (std::size_t j = 0; j < i; ++j) {
            const auto& b = plan.slots[j];
            const long long gx = std::max<long long>(static_cast<long long>(b.x) - (a.x + a.width), static_cast<long long>(a.x) - (b.x + b.width));
            const long long gy = std::max<long long>(static_cast<long long>(b.y) - (a.y + a.height), static_cast<long long>(a.y) - (b.y + b.height));
            apart = apart && (gx >= 12 || gy >= 12);
        }
    }
    check(apart, "slot rectangles never overlap and keep the padding between them");
    check(inside, "slots keep the padding to the texture border");
    check(plan.slots[5].x == 12 + 235 + 12 && plan.slots[5].y == 12 + 184 + 12 && plan.slots[5].width == 235 && plan.slots[5].height == 184,
          "grid cell of slot 5 (row 1, column 1)");
    const std::vector<AtlasSlot> uv = strand_atlas_uv_slots(plan);
    check(uv.size() == 10 && uv[5].u_min == 259.0 / 1000 && uv[5].u_max == 494.0 / 1000 && uv[5].root_v == 1.0 - 208.0 / 600 &&
              uv[5].tip_v == 1.0 - 392.0 / 600,
          "card UV slot matches the pixel rectangle, root at the top");
    const StrandAtlasDiagnostics d = diagnose_strand_atlas(plan, rasterize_strand_atlas(plan));
    bool covered = true;
    for (const auto& s : d.slots) covered = covered && s.strands == 6 && s.coverage > 0.0 && !s.transparent;
    check(covered && d.bleeding_slots.empty() && d.padding_texels == 0, "generated strands stay inside their slots");
    check(strand_atlas_slots_to_json(plan).find("\"uzasset.hair_atlas/1\"") != std::string::npos, "slot table serialises");
    // The slot table feeds the cards: a strand on slot 5 gets that UV rectangle.
    HairCurveSet set{uv, {vertical()}};
    set.strands[0].slot = 5;
    const HairCards cards = build_hair_cards(set, HairCardOptions{});
    check((*cards.mesh.corner_uv)[0][0].x == uv[5].u_min && (*cards.mesh.corner_uv)[0][0].y == uv[5].root_v, "card UVs use the atlas slot");
}

std::vector<unsigned char> file_bytes(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void test_atlas_determinism_and_png() {
    StrandAtlasOptions o;
    o.width = 512;
    o.height = 256;
    o.slots = 4;
    o.strands_per_slot = 20;
    o.seed = 7;
    o.slot_strands = {20, 0, 20, 20};
    const StrandAtlasPlan a = plan_strand_atlas(o), b = plan_strand_atlas(o);
    bool same = a.strands.size() == b.strands.size() && a.strands.size() == 60;
    for (std::size_t i = 0; same && i < a.strands.size(); ++i)
        for (std::size_t k = 0; same && k < a.strands[i].points_px.size(); ++k)
            same = a.strands[i].points_px[k].x == b.strands[i].points_px[k].x && a.strands[i].points_px[k].y == b.strands[i].points_px[k].y &&
                   a.strands[i].half_width_px[k] == b.strands[i].half_width_px[k] && a.strands[i].id == b.strands[i].id;
    check(same, "same seed gives the identical strand plan");
    const StrandAtlasImage ia = rasterize_strand_atlas(a), ib = rasterize_strand_atlas(b);
    check(ia.opacity == ib.opacity && ia.base_color == ib.base_color && ia.id == ib.id && ia.depth == ib.depth,
          "same seed gives identical maps");
    o.seed = 8;
    check(rasterize_strand_atlas(plan_strand_atlas(o)).opacity != ia.opacity, "another seed gives another atlas");
    const StrandAtlasDiagnostics d = diagnose_strand_atlas(a, ia);
    check(d.transparent_slots == std::vector<std::uint32_t>{1} && d.bleeding_slots.empty(), "the slot given no strands is flagged transparent");

    const auto dir = std::filesystem::temp_directory_path() / ("uzasset_hair_atlas_test_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    const auto p8 = write_strand_atlas_png(ia, dir / "Hair8", 8);
    const auto p16 = write_strand_atlas_png(ia, dir / "Hair16", 16);
    const auto again = write_strand_atlas_png(ib, dir / "Again16", 16);
    bool header = p8.size() == 5 && p16.size() == 5;
    const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    for (std::size_t m = 0; header && m < 5; ++m) {
        for (const auto& [path, depth] : {std::pair{p8[m], 8}, std::pair{p16[m], 16}}) {
            const auto bytes = file_bytes(path);
            header = header && bytes.size() > 33 && std::equal(signature, signature + 8, bytes.begin()) &&
                     bytes[12] == 'I' && bytes[15] == 'R' && bytes[16] == 0 && bytes[17] == 0 && bytes[18] == 2 && bytes[19] == 0 &&
                     bytes[20] == 0 && bytes[21] == 0 && bytes[22] == 1 && bytes[23] == 0 && bytes[24] == depth &&
                     bytes[25] == (m == 0 ? 2 : 0);
        }
        header = header && file_bytes(p16[m]) == file_bytes(again[m]);
    }
    check(header, "PNG maps carry 512x256, the requested bit depth, RGB BaseColor and grey masks; same seed, same bytes");
    check(p8[0].filename() == "Hair8_BaseColor.png" && p16[4].filename() == "Hair16_RootTip.png", "map file names");
    std::filesystem::remove_all(dir);
}

HairCurveSet lod_strands() {
    HairCurveSet set{{AtlasSlot{}}, {}};
    for (int i = 0; i < 10; ++i) {
        HairStrand s = vertical();
        s.points = {{0.05 * i, 0, 0}, {0.05 * i, 0, 0.3 + 0.07 * (i % 3)}};
        s.root_width_m = 0.01 + 0.002 * (i % 4);
        s.tip_width_m = 0.004;
        s.root_taper_fraction = i % 2 ? 0.2 : 0.0;
        s.cut_fraction = i == 7 ? 0.6 : 1.0;
        set.strands.push_back(s);
    }
    for (int i = 0; i < 6; ++i) {
        HairStrand s = vertical();
        s.group = "tail";
        s.points = {{1.0, 0.05 * i, 0}, {1.0, 0.05 * i, -0.5 - 0.1 * i}};
        s.root_width_m = 0.03;
        s.tip_width_m = 0.01;
        set.strands.push_back(s);
    }
    return set;
}

void test_card_lod() {
    HairStrand rect = vertical();
    check(near(hair_strand_card_area(rect), 0.02), "constant 2 cm card over 1 m has 0.02 m2");
    rect.root_taper_fraction = 0.5;
    rect.root_taper_start = 0.5;
    check(near(hair_strand_card_area(rect), 0.02 * 0.875, 1e-14), "root taper area integrates exactly");

    const HairCurveSet set = lod_strands();
    HairCardLodOptions opt;
    opt.card_ratio = 0.5;
    opt.source_segments = 8;
    opt.segment_ratio = 0.5;
    const HairCardLod lod = reduce_hair_cards(set, opt);
    check(lod.segments == 4, "segments per card halved");
    check(lod.groups.at("mane").cards_after == 5 && lod.groups.at("tail").cards_after == 3 && lod.curves.strands.size() == 8,
          "LOD 0.5 halves the cards of each group");
    bool area = std::abs(lod.area_after_m2 - lod.area_before_m2) <= 1e-12 * lod.area_before_m2;
    for (const auto& [name, g] : lod.groups) area = area && std::abs(g.area_after_m2 - g.area_before_m2) <= 1e-12 * g.area_before_m2;
    check(area && lod.area_before_m2 > 0.0, "widened kept cards keep the width-length area of every group");
    bool best = true, widen = true;
    for (std::size_t k = 0; k < lod.kept.size(); ++k) {
        const std::size_t i = lod.kept[k], pair = i % 2 ? i - 1 : i + 1; // groups of 10 and 6: buckets are the pairs
        best = best && hair_strand_card_area(set.strands[i]) >= hair_strand_card_area(set.strands[pair]);
        widen = widen && lod.widen[k] >= 1.0 && lod.widen[k] <= 2.0;
    }
    check(best && widen, "each pair keeps its most visible card, widened at most twice");
    HairCardOptions card_opt;
    card_opt.segments = lod.segments;
    const HairCards cards = build_hair_cards(lod.curves, card_opt);
    std::size_t mane = 0, tail = 0;
    for (const auto& c : cards.cards) (c.group == "mane" ? mane : tail) += 1;
    check(mane == 5 && tail == 3 && cards.mesh.triangles.size() == 8 * 2 * 4, "LOD cards built with half the segments");
    check(reduce_hair_cards(set, opt).kept == lod.kept, "LOD is deterministic");
    check(hair_card_lod_to_json(lod).find("\"uzasset.hair_card_lod/1\"") != std::string::npos, "LOD report serialises");
}

// A strand rising from (x, y, 0) at 45 degrees toward +x, its card facing +z (away from the plane).
HairStrand rising(double x, double y, double z = 0.0) {
    HairStrand s;
    s.group = "mane";
    s.points = {{x, y, z}, {x + 0.25, y, z + 0.25}, {x + 0.5, y, z + 0.5}};
    s.facing = Vec3{0, 0, 1};
    s.slot = 0;
    return s;
}

void test_support_region_coverage_and_rig_ready() {
    const IndexedMesh body = plane_mesh();
    // Triangle 0 = (-1,-1), (1,-1), (1,1): the half y <= x. Triangle 1 is the other half.
    HairCurveSet set{{AtlasSlot{}}, {rising(0.5, -0.5), rising(-0.5, 0.5)}};
    HairCardOptions copt;
    copt.segments = 4;
    const HairCards cards = build_hair_cards(set, copt);

    HairDiagnosticOptions whole;
    whole.coverage_radius_m = 0.3;
    const HairDiagnostics a = diagnose_hair_cards(cards, body, whole);
    check(a.rig_ready && a.rig_ready_blockers.empty() && a.detached_cards.empty(), "roots on the whole-body support are rig-ready");
    check(a.support_triangles == 2 && a.support_area_m2 == 4.0, "whole-body support area is 4 m^2");
    check(a.covered_area_m2 == 4.0 && a.coverage == 1.0, "both triangle centroids lie within 0.3 m of a root");
    whole.coverage_radius_m = 0.2;
    const HairDiagnostics a2 = diagnose_hair_cards(cards, body, whole);
    check(a2.covered_area_m2 == 0.0 && a2.coverage == 0.0, "centroids 0.2357 m from the roots are not covered at 0.2 m");

    // Declared scalp = triangle 0 only: the second root sits on the body but 1/sqrt(2) m from the support.
    HairDiagnosticOptions scalp;
    scalp.support_region = {1, 0};
    const HairDiagnostics b = diagnose_hair_cards(cards, body, scalp);
    check(b.support_triangles == 1 && b.support_area_m2 == 2.0, "declared support is one triangle of 2 m^2");
    check(b.cards[0].root_distance_m == 0.0 && b.cards[0].support_triangle == 0 && !b.cards[0].detached, "root on the support is attached");
    check(near(b.cards[1].root_distance_m, std::sqrt(0.5), 1e-12) && b.cards[1].detached && b.cards[1].support_triangle == 0,
          "root off the declared support is measured to the support (0.7071 m) and detached");
    check(!b.rig_ready && b.rig_ready_blockers.size() == 1 && b.rig_ready_blockers[0].rfind("detached_roots: 1 card(s)", 0) == 0 &&
              b.rig_ready_blockers[0].find("0.707106781") != std::string::npos,
          "a floating root blocks rig-ready and the blocker names the measured distance");
    const std::string json = hair_diagnostics_to_json(b);
    check(json.find("\"rig_ready\": false") != std::string::npos && json.find("\"support_triangle\"") != std::string::npos,
          "rig-ready and support are serialised");

    // Bounds of the cards: x from 0.5 - 0.01 ... the card front is +z, the width runs along y.
    check(near(b.cards[0].bounds_min.x, 0.5) && near(b.cards[0].bounds_max.x, 1.0) && near(b.cards[0].bounds_min.y, -0.51) &&
              near(b.cards[0].bounds_max.y, -0.49) && near(b.cards[0].bounds_min.z, 0.0) && near(b.cards[0].bounds_max.z, 0.5),
          "card bounds");
    check(near(b.bounds_min.x, -0.5) && near(b.bounds_max.x, 1.0) && near(b.bounds_min.y, -0.51) && near(b.bounds_max.y, 0.51) &&
              b.groups.at("mane").bounds_max.x == b.bounds_max.x,
          "bundle and group bounds enclose every card");

    bool threw = false;
    HairDiagnosticOptions bad;
    bad.support_region = {1};
    try { diagnose_hair_cards(cards, body, bad); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "support region of the wrong size refused");
    threw = false;
    bad.support_region = {0, 0};
    try { diagnose_hair_cards(cards, body, bad); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "empty support region refused");
    threw = false;
    HairDiagnosticOptions radius;
    radius.coverage_radius_m = 0.0;
    try { diagnose_hair_cards(cards, body, radius); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "zero coverage radius refused");
    const HairDiagnostics none = diagnose_hair_cards(HairCards{}, body);
    check(!none.rig_ready && none.rig_ready_blockers == std::vector<std::string>{"no_cards"}, "an empty bundle is not rig-ready");
}

void test_tangent_continuity_and_flips() {
    const IndexedMesh body = plane_mesh();
    HairCardOptions copt;
    copt.segments = 8;
    // Straight card: no turn.
    const HairCards straight = build_hair_cards(HairCurveSet{{AtlasSlot{}}, {rising(0, 0)}}, copt);
    const HairDiagnostics s = diagnose_hair_cards(straight, body);
    check(s.cards[0].max_centre_turn_deg < 1e-9 && s.cards[0].max_tangent_turn_deg < 1e-9 && s.cards[0].tangent_flips == 0 &&
              s.cards[0].uv_degenerate == 0 && s.cards[0].tangent_continuous && s.rig_ready,
          "straight card is tangent-continuous");

    // Quarter arc in 8 segments: the centre line turns about 11.25 degrees per segment; the UV tangent (across) stays.
    HairStrand arc = rising(0, 0);
    arc.points.clear();
    for (int i = 0; i <= 64; ++i) {
        const double a = 1.5707963267948966 * i / 64;
        arc.points.push_back({1 - std::cos(a), 0, std::sin(a)});
    }
    arc.facing = Vec3{-1, 0, 0};
    const HairCards curved = build_hair_cards(HairCurveSet{{AtlasSlot{}}, {arc}}, copt);
    HairDiagnosticOptions loose;
    const HairDiagnostics c = diagnose_hair_cards(curved, body, loose);
    check(c.cards[0].max_centre_turn_deg > 10.0 && c.cards[0].max_centre_turn_deg < 12.5 && c.cards[0].tangent_continuous,
          "gentle arc turns about 11 degrees per segment and stays continuous at 45");
    HairDiagnosticOptions tight;
    tight.max_turn_deg = 5.0;
    const HairDiagnostics t = diagnose_hair_cards(curved, body, tight);
    check(!t.cards[0].tangent_continuous && t.tangent_discontinuous_cards == std::vector<std::size_t>{0} &&
              t.groups.at("mane").tangent_discontinuous == 1,
          "the same arc fails a 5 degree turn limit");
    bool blocker = false;
    for (const std::string& b : t.rig_ready_blockers) blocker = blocker || b == "tangent_discontinuous: 1 card(s)";
    check(!t.rig_ready && blocker, "a tangent discontinuity blocks rig-ready");

    // Mirrored UVs on segment 3: the U direction reverses there (a flipped card section).
    HairCards flipped = straight;
    for (std::uint32_t k = 6; k < 8; ++k)
        for (Vec2& uv : (*flipped.mesh.corner_uv)[k]) uv.x = 1.0 - uv.x;
    const HairDiagnostics f = diagnose_hair_cards(flipped, body);
    check(f.cards[0].tangent_flips == 2 && !f.cards[0].tangent_continuous && !f.rig_ready, "mirrored UV section counts two flips");

    // Degenerate UV triangle and missing UVs.
    HairCards degenerate = straight;
    (*degenerate.mesh.corner_uv)[3] = {Vec2{0.5, 0.5}, Vec2{0.5, 0.5}, Vec2{0.5, 0.5}};
    check(diagnose_hair_cards(degenerate, body).cards[0].uv_degenerate == 1, "zero-area UV triangle counted");
    HairCards no_uv = straight;
    no_uv.mesh.corner_uv.reset();
    check(diagnose_hair_cards(no_uv, body).cards[0].uv_degenerate == 16, "cards without UVs have no tangent");

    // A whole card with V reversed (root at the bottom of its slot) is consistent along the card: no flip.
    const HairCards reversed_v = build_hair_cards(HairCurveSet{{AtlasSlot{0, 1, 1, 0}}, {rising(0, 0)}}, copt);
    const HairDiagnostics r = diagnose_hair_cards(reversed_v, body);
    check(r.cards[0].tangent_flips == 0 && r.cards[0].tangent_continuous, "a reversed V convention is not a flip");
    check(hair_diagnostics_to_json(f).find("\"flips\": 2") != std::string::npos, "tangent diagnostics serialise");
}

// Two boxes: a pelvis block weighted to "pelvis" and a tail dock weighted to "tail" (child, head at x = 0.1).
struct TailRig {
    IndexedMesh body;
    rig::Skeleton skeleton;
    rig::VertexWeights weights;
    std::vector<std::uint8_t> dock; // support = the tail dock triangles
};

rig::Bone rig_bone(const char* name, int parent, Vec3 head, Vec3 tail) {
    rig::Bone b;
    b.name = name;
    b.parent = parent;
    b.head = head;
    b.tail = tail;
    b.bind = rig::kIdentity;
    b.bind[3] = head.x;
    b.bind[7] = head.y;
    b.bind[11] = head.z;
    return b;
}

TailRig tail_rig() {
    TailRig r;
    const IndexedMesh pelvis = box_mesh({-0.5, -0.2, -0.2}, {0.05, 0.2, 0.2});
    const IndexedMesh dock = box_mesh({0.1, -0.05, -0.05}, {0.6, 0.05, 0.05});
    r.body = pelvis;
    const auto offset = static_cast<std::uint32_t>(pelvis.positions.size());
    for (const Vec3& p : dock.positions) r.body.positions.push_back(p);
    for (const auto& t : dock.triangles) {
        r.body.triangles.push_back({t[0] + offset, t[1] + offset, t[2] + offset});
        r.body.material_domain.push_back(1);
        r.body.source_triangle.push_back(static_cast<std::uint32_t>(r.body.source_triangle.size()));
    }
    r.skeleton.bones = {rig_bone("pelvis", -1, {0, 0, 0}, {-0.3, 0, 0}), rig_bone("tail", 0, {0.1, 0, 0}, {0.6, 0, 0})};
    for (std::size_t v = 0; v < r.body.positions.size(); ++v) r.weights.push_back({rig::Influence{v < offset ? 0 : 1, 1.0}});
    r.dock.assign(r.body.triangles.size(), 0);
    for (std::size_t t = pelvis.triangles.size(); t < r.body.triangles.size(); ++t) r.dock[t] = 1;
    return r;
}

void test_tail_cards_in_motion() {
    const TailRig r = tail_rig();
    // Two cards rooted on the top face of the dock (z = 0.05) and one floating 3 cm above it.
    HairStrand a = rising(0.3, 0.0, 0.05), b = rising(0.5, 0.0, 0.05), floating = rising(0.4, 0.0, 0.08);
    a.group = b.group = floating.group = "tail";
    HairCardOptions copt;
    copt.segments = 6;
    const HairCards attached = build_hair_cards(HairCurveSet{{AtlasSlot{}}, {a, b}}, copt);
    const HairCards with_floating = build_hair_cards(HairCurveSet{{AtlasSlot{}}, {a, b, floating}}, copt);
    rig::BoneRotation lift;
    lift.bone = "tail";
    lift.space = rig::RotationSpace::armature;
    lift.rotation = rig::quat_from_euler_xyz_deg(0, -40, 0);
    lift.euler_xyz_deg = std::array<double, 3>{0, -40, 0};
    const std::vector<rig::Pose> poses{{"rest", {}}, {"tail_up", {lift}}};
    HairMotionOptions mopt;
    mopt.support_region = r.dock;

    const HairMotion m = hair_cards_in_motion(attached, r.body, r.skeleton, r.weights, poses, mopt);
    check(m.derived_weights && m.card_weights.size() == attached.mesh.positions.size() && m.card_weights[0].size() == 1 &&
              m.card_weights[0][0].bone == 1 && m.card_weights[0][0].weight == 1.0,
          "derived card weights follow the dock bone");
    check(m.rest_root_distance_m[0] == 0.0 && m.rest_root_distance_m[1] == 0.0 && m.detached_at_rest.empty(), "roots on the dock at rest");
    check(m.poses.size() == 2 && m.poses[0].cards[0].posed_offset_m == m.poses[0].cards[0].rest_offset_m &&
              m.poses[0].cards[1].length_ratio == 1.0,
          "the rest pose leaves cards and body bitwise in place");
    const HairPoseMotion& up = m.poses[1];
    check(up.slipped_cards.empty() && up.detached_cards.empty() && up.max_posed_offset_m < 1e-12 &&
              up.max_posed_root_distance_m < 1e-12 && near(up.cards[0].length_ratio, 1.0, 1e-12),
          "tail lifted 40 degrees: roots stay on the posed dock and the cards keep their length");
    check(m.rig_ready && m.rig_ready_blockers.empty(), "attached cards are rig-ready in motion");

    // A floating root stays 3 cm off the dock in every pose and blocks rig-ready.
    const HairMotion fm = hair_cards_in_motion(with_floating, r.body, r.skeleton, r.weights, poses, mopt);
    check(fm.detached_at_rest == std::vector<std::size_t>{2} && near(fm.rest_root_distance_m[2], 0.03, 1e-12) &&
              fm.poses[1].detached_cards == std::vector<std::size_t>{2} && near(fm.poses[1].cards[2].posed_root_distance_m, 0.03, 1e-12),
          "floating root measured 3 cm off at rest and when posed");
    check(!fm.rig_ready && fm.rig_ready_blockers.size() == 3 && fm.rig_ready_blockers[0] == "detached_at_rest: 1 card(s)",
          "a floating root blocks rig-ready in motion");

    // Cards weighted to the pelvis while their dock moves: the roots slip off (chord of a 40 degree turn, about 0.141 m).
    rig::VertexWeights pelvis_weights(attached.mesh.positions.size(), {rig::Influence{0, 1.0}});
    const HairMotion wm = hair_cards_in_motion(attached, r.body, r.skeleton, r.weights, poses, mopt, &pelvis_weights);
    const double chord = 2.0 * std::sqrt(0.2 * 0.2 + 0.05 * 0.05) * std::sin(20.0 * 3.14159265358979323846 / 180.0);
    check(!wm.derived_weights && wm.poses[1].slipped_cards.size() == 2 && near(wm.poses[1].cards[0].posed_offset_m, chord, 1e-9),
          "cards on the wrong bone slip by the measured chord");
    check(!wm.rig_ready && wm.poses[0].slipped_cards.empty(), "slipping blocks rig-ready; the rest pose does not slip");

    // Reproducibility: the same inputs give the same report text.
    check(hair_motion_to_json(m) == hair_motion_to_json(hair_cards_in_motion(attached, r.body, r.skeleton, r.weights, poses, mopt)),
          "motion report is reproducible");
    check(hair_motion_to_json(fm).find("\"schema\": \"uzasset.hair_motion/1\"") != std::string::npos, "motion report serialises");

    bool threw = false;
    try { hair_cards_in_motion(attached, r.body, r.skeleton, rig::VertexWeights{}, poses, mopt); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "body weights of the wrong size refused");
    threw = false;
    rig::BoneRotation ghost = lift;
    ghost.bone = "missing";
    try { hair_cards_in_motion(attached, r.body, r.skeleton, r.weights, {{"ghost", {ghost}}}, mopt); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "pose naming a missing bone refused");
    const HairMotion nopose = hair_cards_in_motion(attached, r.body, r.skeleton, r.weights, {}, mopt);
    check(!nopose.rig_ready && nopose.rig_ready_blockers == std::vector<std::string>{"no_poses"}, "no pose is not rig-ready in motion");
}

void test_card_alpha_and_padding() {
    StrandAtlasOptions o;
    o.width = 128;
    o.height = 64;
    o.slots = 2;
    o.padding_px = 8;
    o.strands_per_slot = 10;
    o.slot_strands = {10, 0}; // slot 1 is left transparent
    const StrandAtlasPlan plan = plan_strand_atlas(o);
    const StrandAtlasImage image = rasterize_strand_atlas(plan);
    HairCurveSet set{strand_atlas_uv_slots(plan), {rising(0, 0), rising(0.2, 0)}};
    set.strands[1].slot = 1;
    HairCardOptions copt;
    copt.segments = 4;
    const HairCards cards = build_hair_cards(set, copt);
    const HairCardAlphaDiagnostics d = diagnose_card_alpha(cards, plan, image);
    const StrandAtlasRect& r0 = plan.slots[0];
    check(d.cards[0].texels == static_cast<std::uint64_t>(r0.width) * r0.height && d.cards[0].padding_texels == 0,
          "a card on its slot covers exactly the slot texels and none of the padding");
    check(d.cards[0].mean_opacity > 0.05 && !d.cards[0].empty && d.cards[0].opaque_fraction > 0.0, "card on drawn strands is visible");
    check(d.cards[1].mean_opacity == 0.0 && d.cards[1].empty && d.empty_cards == std::vector<std::size_t>{1},
          "card on a transparent slot is reported empty");

    // UVs spilling into the padding (the whole atlas) are counted.
    HairCards spill = cards;
    for (std::size_t t = 0; t < 8; ++t)
        for (Vec2& uv : (*spill.mesh.corner_uv)[t]) uv.x = uv.x <= (*cards.mesh.corner_uv)[0][0].x ? 0.0 : 1.0;
    const HairCardAlphaDiagnostics s = diagnose_card_alpha(spill, plan, image);
    check(s.cards[0].padding_texels > 0 && s.padding_cards == std::vector<std::size_t>{0}, "UVs in the padding are reported");
    check(hair_card_alpha_to_json(d) == hair_card_alpha_to_json(diagnose_card_alpha(cards, plan, image)), "card alpha is reproducible");

    bool threw = false;
    HairCards no_uv = cards;
    no_uv.mesh.corner_uv.reset();
    try { diagnose_card_alpha(no_uv, plan, image); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "cards without UVs refused");
}

void test_delivery_contracts() {
    const HairDeliveryFormat& glb = require_hair_delivery_format("cards_glb");
    check(glb.implemented && glb.operation == "hair.cards_glb" && glb.kind == "cards", "cards_glb is the implemented card delivery");
    check(require_hair_delivery_format("hair_curves_json").kind == "curves", "the curves source is declared");
    const HairDeliveryFormat& skinned = require_hair_delivery_format("cards_skinned_glb");
    check(skinned.implemented && skinned.operation == "hair.cards_skinned_glb", "cards_skinned_glb is implemented by hair.cards_skinned_glb");
    for (const char* id : {"groom_alembic", "cards_glb_blend", "fbx"}) {
        bool threw = false;
        std::string message;
        try { require_hair_delivery_format(id); } catch (const std::invalid_argument& e) { threw = true; message = e.what(); }
        check(threw && (std::string(id) == "fbx" ? message.find("unknown") != std::string::npos
                                                 : message.find("not implemented") != std::string::npos),
              std::string("format refused honestly: ") + id);
    }
    bool groom = false;
    for (const HairDeliveryFormat& f : hair_delivery_formats()) groom = groom || (f.kind == "groom" && !f.implemented && f.operation.empty());
    check(groom, "groom is declared and not implemented");
    const std::string json = hair_delivery_contracts_json();
    check(json.find("\"engine_import_verified\": false") != std::string::npos &&
              json.find("\"status\": \"not_implemented\"") != std::string::npos && json == hair_delivery_contracts_json(),
          "contracts serialise deterministically and state that engine import is not verified");
}

void test_diagnostics_reproducible() {
    const HairCurveSet set = many_strands();
    HairCardOptions opt;
    opt.seed = 9;
    opt.width_jitter = 0.3;
    const IndexedMesh body = plane_mesh();
    HairDiagnosticOptions d;
    d.support_region = {1, 1};
    const std::string a = hair_diagnostics_to_json(diagnose_hair_cards(build_hair_cards(set, opt), body, d));
    const std::string b = hair_diagnostics_to_json(diagnose_hair_cards(build_hair_cards(set, opt), body, d));
    check(a == b, "same seed and inputs give the same diagnostics text");
}

} // namespace

int main() {
    test_straight_card();
    test_cut_card_keeps_tip();
    test_seed_determinism();
    test_parallel_transport_no_twist();
    test_crossings();
    test_root_distance_and_reversed();
    test_exact_predicates();
    test_json_round_trip();
    test_validation();
    test_atlas_single_strand_width();
    test_atlas_bleeding_and_transparent();
    test_atlas_grid_padding();
    test_atlas_determinism_and_png();
    test_card_lod();
    test_support_region_coverage_and_rig_ready();
    test_tangent_continuity_and_flips();
    test_tail_cards_in_motion();
    test_card_alpha_and_padding();
    test_delivery_contracts();
    test_diagnostics_reproducible();
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "hair_tests passed\n";
    return 0;
}
