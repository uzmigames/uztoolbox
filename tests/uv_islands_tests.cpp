#include "uzasset/uv_islands.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace uzasset;

namespace {

int failures = 0;
int checks = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

bool near(double a, double b, double tol = 1e-9) { return std::abs(a - b) <= tol * std::max(1.0, std::abs(b)); }

Triangle tri(Vec3 a, Vec3 b, Vec3 c, Vec2 ua, Vec2 ub, Vec2 uc, std::uint32_t material = 0) {
    Triangle t;
    t.positions = {a, b, c};
    t.uv = std::array<Vec2, 3>{ua, ub, uc};
    t.material_domain = material;
    return t;
}

// Axis-aligned square of side s metres at (x, y), UV rectangle [u0,u1] x [v0,v1]; two triangles share the diagonal.
void square(Mesh& m, double x, double y, double s, double u0, double v0, double u1, double v1, std::uint32_t mat0 = 0,
            std::uint32_t mat1 = 0) {
    m.triangles.push_back(tri({x, y, 0}, {x + s, y, 0}, {x + s, y + s, 0}, {u0, v0}, {u1, v0}, {u1, v1}, mat0));
    m.triangles.push_back(tri({x, y, 0}, {x + s, y + s, 0}, {x, y + s, 0}, {u0, v0}, {u1, v1}, {u0, v1}, mat1));
}

void test_unit_right_triangle() {
    const Mesh m{{tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}};
    const auto r = analyze_uv_islands(weld(m));
    const auto& d = r.triangles[0];
    check(d.sigma_max_px_m == 4096.0 && d.sigma_min_px_m == 4096.0, "unit triangle singular values are 4096 px/m");
    check(d.anisotropy == 1.0, "unit triangle anisotropy is 1");
    check(d.min_density_px_cm == 4096.0 / 100.0 && d.area_density_px_cm == 4096.0 / 100.0, "unit density 40.96 px/cm");
    check(!d.flipped && !d.folded && !d.degenerate_uv && !d.under_floor, "unit triangle has no flags");
    check(r.islands.size() == 1 && r.islands[0].udims == std::vector<int>{1001} && !r.islands[0].crosses_tile_boundary,
          "unit triangle is one island in 1001");
    check(r.islands[0].mean_density_px_cm == 4096.0 / 100.0, "island mean density 40.96");
    check(r.islands[0].tile_border_distance_px == 0.0, "corners on the tile border give 0 px");
    check(r.tile_padding.size() == 1 && r.tile_padding[0].islands == 1 && !r.tile_padding[0].closest,
          "single island has no padding pair");
}

void test_stretched_triangle() {
    // 2 m along x mapped to the same 4096 px as 1 m along y: sigma 4096 and 2048 px/m.
    const Mesh m{{tri({0, 0, 0}, {2, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}};
    UvIslandOptions o;
    o.density_floor_px_cm = 25.0;
    const auto r = analyze_uv_islands(weld(m), o);
    const auto& d = r.triangles[0];
    check(d.sigma_max_px_m == 4096.0 && d.sigma_min_px_m == 2048.0, "stretched singular values 4096/2048");
    check(d.anisotropy == 2.0, "stretched anisotropy is exactly 2");
    check(d.min_density_px_cm == 20.48, "local minimum density 20.48 px/cm");
    check(near(*d.area_density_px_cm, std::sqrt(2048.0 * 4096.0) / 100.0), "area density 28.96 px/cm");
    check(*d.area_density_px_cm >= o.density_floor_px_cm && d.under_floor,
          "area density passes 25 px/cm while the local floor fails");
    check(near(r.islands[0].under_floor_area_m2, 1.0) && r.islands[0].max_anisotropy == 2.0, "island carries the failure");

    // Same triangle tilted in 3D and translated: the Jacobian is frame independent.
    const Vec3 p0{1, 2, 3};
    const Mesh tilted{{tri(p0, {p0.x, p0.y + 2 * 0.6, p0.z + 2 * 0.8}, {p0.x + 1, p0.y, p0.z}, {0, 0}, {1, 0}, {0, 1})}};
    const auto& t = analyze_uv_islands(weld(tilted)).triangles[0];
    check(near(*t.sigma_max_px_m, 4096.0) && near(*t.sigma_min_px_m, 2048.0) && near(*t.anisotropy, 2.0),
          "tilted 3D frame gives the same singular values");
    check(!t.flipped, "UV orientation is judged in UV space, not by the 3D frame");
}

void test_local_floor_in_healthy_chart() {
    // One chart of two unit squares sharing x = 1: the first at 2048 px/m, the second squeezed to 0.1 in u.
    Mesh m;
    square(m, 0, 0, 1, 0.0, 0.0, 0.5, 0.5);
    square(m, 1, 0, 1, 0.5, 0.0, 0.6, 0.5);
    UvIslandOptions o;
    o.density_floor_px_cm = 15.0;
    const auto r = analyze_uv_islands(weld(m), o);
    check(r.islands.size() == 1, "the two squares form one chart");
    const auto& island = r.islands[0];
    check(near(*island.mean_density_px_cm, std::sqrt(0.3 / 2.0) * 4096.0 / 100.0) && *island.mean_density_px_cm > 15.0,
          "chart mean density 15.86 px/cm passes the 15 px/cm floor");
    check(near(*island.min_local_density_px_cm, 0.1 * 4096.0 / 100.0), "local minimum 4.096 px/cm in the squeezed square");
    check(near(island.under_floor_area_m2, 1.0) && !r.triangles[0].under_floor && !r.triangles[1].under_floor &&
              r.triangles[2].under_floor && r.triangles[3].under_floor,
          "only the squeezed square is identified under the floor");
    check(near(*island.max_anisotropy, 5.0), "squeezed square anisotropy 5");
}

// The floor is a strict boundary: a local density exactly at the floor holds it, one ulp below fails, and the
// unit triangle's exact 40.96 px/cm is the measured value on both sides.
void test_exact_floor() {
    const Mesh m{{tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}};
    const auto mesh = weld(m);
    UvIslandOptions at;
    at.density_floor_px_cm = 4096.0 / 100.0;
    const auto r = analyze_uv_islands(mesh, at);
    check(r.triangles[0].min_density_px_cm == at.density_floor_px_cm && !r.triangles[0].under_floor &&
              r.islands[0].under_floor_area_m2 == 0.0,
          "a local density exactly at the floor holds it");
    UvIslandOptions above;
    above.density_floor_px_cm = std::nextafter(4096.0 / 100.0, std::numeric_limits<double>::infinity());
    const auto s = analyze_uv_islands(mesh, above);
    check(s.triangles[0].under_floor && near(s.islands[0].under_floor_area_m2, 0.5),
          "a floor one ulp above the measured density flags the triangle and its area");
}

void test_fold() {
    // Shared edge (1,0,0)-(0,1,0); the second triangle's third corner folds back to the first one's side.
    const Mesh m{{tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1}),
                  tri({1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {1, 0}, {0.5, 0.25}, {0, 1})}};
    const auto r = analyze_uv_islands(weld(m));
    check(r.islands.size() == 1, "folded pair stays one island");
    check(r.triangles[0].folded && r.triangles[1].folded, "both triangles of the fold are folded");
    check(!r.triangles[0].flipped && r.triangles[1].flipped, "only the folded-back triangle is flipped");
    check(r.islands[0].folded_triangles == 2 && r.islands[0].flipped_triangles == 1, "island fold/flip counts");

    // The unfolded control: third corner across the edge.
    const Mesh ok{{tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1}),
                   tri({1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {1, 0}, {1, 1}, {0, 1})}};
    const auto c = analyze_uv_islands(weld(ok));
    check(!c.triangles[0].folded && !c.triangles[1].folded && !c.triangles[1].flipped, "unfolded control has no flags");
}

void test_tile_crossing() {
    Mesh m;
    square(m, 0, 0, 0.2, 0.9, 0.1, 1.1, 0.3);   // crosses u = 1
    square(m, 1, 0, 0.2, 0.5, 0.5, 1.0, 1.0);   // touches u = 1 and v = 1 exactly, stays in 1001
    const auto r = analyze_uv_islands(weld(m));
    check(r.islands.size() == 2, "two islands");
    check(r.islands[0].udims == std::vector<int>({1001, 1002}) && r.islands[0].crosses_tile_boundary,
          "island across u = 1 touches 1001 and 1002");
    check(r.islands[1].udims == std::vector<int>{1001} && !r.islands[1].crosses_tile_boundary,
          "island ending on u = 1 stays in 1001");
    check(!r.islands[0].tile_border_distance_px && r.islands[1].tile_border_distance_px == 0.0,
          "border distance only for single-tile islands");

    Mesh bad;
    square(bad, 0, 0, 0.2, -0.5, 0.1, -0.2, 0.3);
    const auto b = analyze_uv_islands(weld(bad));
    check(b.islands[0].invalid_tile && b.islands[0].udims.empty() && b.tile_padding.empty(), "negative u is invalid");
}

void test_known_gap() {
    // Island A u 512..1024 px, island B u 1032..1536 px, both v 512..1024 px: an exact 8 px gap.
    Mesh m;
    square(m, 0, 0, 0.1, 0.125, 0.125, 0.25, 0.25);
    square(m, 1, 0, 0.1, 1032.0 / 4096.0, 0.125, 0.375, 0.25);
    const auto r = analyze_uv_islands(weld(m));
    check(r.islands.size() == 2, "two separate squares are two islands");
    check(near(*r.islands[0].mean_density_px_cm, 51.2), "512 px over 0.1 m is 51.2 px/cm");
    check(r.tile_padding.size() == 1 && r.tile_padding[0].islands == 2 && r.tile_padding[0].closest &&
              r.tile_padding[0].closest->distance_px == 8.0,
          "tile minimum gap is exactly 8 px");
    check(r.close_pairs.size() == 1 && r.close_pairs[0].distance_px == 8.0 && r.close_pairs[0].first_island == 0 &&
              r.close_pairs[0].second_island == 1 && r.close_pairs[0].udim == 1001,
          "8 px pair reported under 16 px padding");
    check(r.padding_complete && r.padding_candidates > 0, "padding complete");
    check(r.islands[0].tile_border_distance_px == 512.0, "island A is 512 px from the tile border");

    UvIslandOptions exact;
    exact.padding_px = 8.0;
    check(analyze_uv_islands(weld(m), exact).close_pairs.empty(), "a gap equal to padding is not a violation");
    UvIslandOptions short_search;
    short_search.padding_px = 4.0;
    short_search.gap_search_px = 7.0;
    const auto s = analyze_uv_islands(weld(m), short_search);
    check(!s.tile_padding[0].closest && s.close_pairs.empty(), "no pair within a 7 px search radius");

    // A UV seam: the shared position edge with different UVs splits the square into two islands touching at 0 px.
    Mesh seam;
    seam.triangles.push_back(tri({0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0.1, 0.1}, {0.2, 0.1}, {0.2, 0.2}));
    seam.triangles.push_back(tri({0, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0.1, 0.1}, {0.2, 0.2}, {0.1, 0.2}));
    seam.triangles.push_back(tri({2, 0, 0}, {3, 0, 0}, {3, 1, 0}, {0.6, 0.6}, {0.7, 0.6}, {0.7, 0.7}));
    seam.triangles.push_back(tri({2, 0, 0}, {3, 1, 0}, {2, 1, 0}, {0.6, 0.6}, {0.7, 0.71}, {0.6, 0.7}));
    const auto sr = analyze_uv_islands(weld(seam));
    check(sr.islands.size() == 3, "mismatched corner UVs split the second square");
}

void test_material_domains() {
    Mesh m;
    square(m, 0, 0, 1, 0.1, 0.1, 0.4, 0.4, 0, 1);
    const auto r = analyze_uv_islands(weld(m));
    check(r.islands.size() == 2 && r.islands[0].material_domain == 0 && r.islands[1].material_domain == 1,
          "continuous UVs in different material domains are not merged");
    check(r.tile_padding.size() == 2 && r.close_pairs.empty(), "padding is measured per material domain");
    Mesh same;
    square(same, 0, 0, 1, 0.1, 0.1, 0.4, 0.4, 2, 2);
    check(analyze_uv_islands(weld(same)).islands.size() == 1, "same domain merges");
}

void test_candidate_bound() {
    Mesh m;
    for (int i = 0; i < 4; ++i) square(m, i * 2.0, 0, 0.1, 0.1 + i * 0.1, 0.1, 0.19 + i * 0.1, 0.2);
    UvIslandOptions o;
    o.max_padding_candidates = 1;
    o.padding_px = 64.0;
    const auto r = analyze_uv_islands(weld(m), o);
    check(!r.padding_complete && r.padding_candidates == 1, "candidate bound marks padding incomplete");
    o.max_padding_candidates = 2000000;
    const auto full = analyze_uv_islands(weld(m), o);
    check(full.padding_complete && full.close_pairs.size() == 3 && near(full.close_pairs[0].distance_px, 0.01 * 4096),
          "three adjacent 40.96 px gaps without the bound");
}

template <typename F>
void expect_invalid(F f, const std::string& what) {
    bool threw = false;
    try {
        f();
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, what);
}

void test_invalid_input() {
    const IndexedMesh good = weld(Mesh{{tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}});
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    auto with = [&](auto edit) {
        UvIslandOptions o;
        edit(o);
        return [&good, o] { analyze_uv_islands(good, o); };
    };
    expect_invalid(with([](UvIslandOptions& o) { o.texture_width = 0; }), "zero width");
    expect_invalid(with([](UvIslandOptions& o) { o.texture_height = 0; }), "zero height");
    expect_invalid(with([&](UvIslandOptions& o) { o.uv_match_epsilon = nan; }), "NaN match epsilon");
    expect_invalid(with([](UvIslandOptions& o) { o.uv_match_epsilon = -1e-9; }), "negative match epsilon");
    expect_invalid(with([](UvIslandOptions& o) { o.uv_area_epsilon = 0.0; }), "zero UV area epsilon");
    expect_invalid(with([&](UvIslandOptions& o) { o.geometry_area_epsilon_m2 = inf; }), "infinite area epsilon");
    expect_invalid(with([](UvIslandOptions& o) { o.tile_epsilon = 0.5; }), "tile epsilon 0.5");
    expect_invalid(with([&](UvIslandOptions& o) { o.density_floor_px_cm = nan; }), "NaN floor");
    expect_invalid(with([](UvIslandOptions& o) { o.padding_px = -1.0; }), "negative padding");
    expect_invalid(with([&](UvIslandOptions& o) { o.gap_search_px = inf; }), "infinite search radius");
    expect_invalid(with([](UvIslandOptions& o) { o.gap_search_px = 8.0; }), "search radius below padding");
    expect_invalid(with([](UvIslandOptions& o) { o.max_padding_candidates = 0; }), "zero candidate bound");

    expect_invalid([] { analyze_uv_islands(IndexedMesh{}); }, "empty mesh");
    IndexedMesh no_uv = good;
    no_uv.corner_uv.reset();
    expect_invalid([&] { analyze_uv_islands(no_uv); }, "missing UV");
    IndexedMesh nan_uv = good;
    (*nan_uv.corner_uv)[0][1].x = nan;
    expect_invalid([&] { analyze_uv_islands(nan_uv); }, "non-finite UV");
    IndexedMesh nan_pos = good;
    nan_pos.positions[0].z = inf;
    expect_invalid([&] { analyze_uv_islands(nan_pos); }, "non-finite position");
    IndexedMesh bad_index = good;
    bad_index.triangles[0][2] = 99;
    expect_invalid([&] { analyze_uv_islands(bad_index); }, "index out of range");
    IndexedMesh bad_domain = good;
    bad_domain.material_domain.clear();
    expect_invalid([&] { analyze_uv_islands(bad_domain); }, "material domain size mismatch");
}

} // namespace

int main() {
    test_unit_right_triangle();
    test_stretched_triangle();
    test_local_floor_in_healthy_chart();
    test_exact_floor();
    test_fold();
    test_tile_crossing();
    test_known_gap();
    test_material_domains();
    test_candidate_bound();
    test_invalid_input();
    if (failures) {
        std::cerr << failures << " of " << checks << " check(s) failed\n";
        return 1;
    }
    std::cout << "uv_islands_tests passed (" << checks << " checks)\n";
    return 0;
}
