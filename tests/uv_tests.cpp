#include "uzasset/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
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

bool near(double a, double b, double tol = 1e-9) { return std::abs(a - b) <= tol; }

bool has(const FaceDiagnostic& f, const std::string& issue) {
    return std::find(f.issues.begin(), f.issues.end(), issue) != f.issues.end();
}

Triangle tri(Vec3 a, Vec3 b, Vec3 c, Vec2 ua, Vec2 ub, Vec2 uc, std::uint32_t material = 0) {
    Triangle t;
    t.positions = {a, b, c};
    t.uv = std::array<Vec2, 3>{ua, ub, uc};
    t.material_domain = material;
    return t;
}

// Unit right triangle in metres with the given UV corners.
Triangle unit(Vec2 ua, Vec2 ub, Vec2 uc, std::uint32_t material = 0) {
    return tri({0, 0, 0}, {1, 0, 0}, {0, 1, 0}, ua, ub, uc, material);
}

bool throws(const Mesh& mesh, const InspectionOptions& options = {}) {
    try {
        inspect_uv(mesh, options);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

void test_density() {
    const auto r = inspect_uv({{unit({0, 0}, {1, 0}, {0, 1})}});
    const auto& f = r.faces.at(0);
    check(f.triangle == 0 && f.issues.empty(), "unit triangle has no issues");
    check(near(f.area_m2, 0.5) && near(*f.signed_uv_area, 0.5), "unit areas");
    check(f.density_px_cm && near(*f.density_px_cm, 40.96), "unit density 40.96 px/cm at 4096");
    check(f.udim == 1001, "unit udim 1001");
    check(near(*r.minimum_density_px_cm, 40.96) && near(r.under_floor_area_m2, 0.0), "unit report totals");

    const auto d = inspect_uv({{tri({0, 0, 0}, {2, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}});
    check(near(*d.faces[0].density_px_cm, 40.96 / std::sqrt(2.0)), "doubled X density / sqrt2");

    const auto huge = inspect_uv({{unit({0, 0}, {1e150, 0}, {0, 1e150})}});
    check(huge.faces[0].density_px_cm && std::isfinite(*huge.faces[0].density_px_cm) &&
              near(*huge.faces[0].density_px_cm / 1e150, 40.96),
          "density avoids overflowing finite UV area times texels");
}

void test_orientation_and_epsilon() {
    const auto r = inspect_uv({{unit({0, 0}, {0, 1}, {1, 0})}});
    check(has(r.faces[0], "flipped_uv") && near(*r.faces[0].signed_uv_area, -0.5), "reversed UV is flipped");
    check(near(*r.faces[0].density_px_cm, 40.96), "flipped face keeps abs density");

    InspectionOptions o;
    o.uv_area_epsilon = 0.125;
    const auto e = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0, 0}, {0, 0.5}, {0.5, 0}),
                                unit({0, 0}, {1, 0}, {0, 0.5}), unit({0, 0}, {0, 0.5}, {1, 0})}},
                              o);
    check(has(e.faces[0], "degenerate_uv") && !e.faces[0].density_px_cm, "area == epsilon is degenerate");
    check(has(e.faces[1], "degenerate_uv") && !has(e.faces[1], "flipped_uv"), "-epsilon is degenerate not flipped");
    check(!has(e.faces[2], "degenerate_uv") && !has(e.faces[2], "flipped_uv"), "area > epsilon is valid");
    check(has(e.faces[3], "flipped_uv"), "area < -epsilon is flipped");
    check(e.overlaps.size() == 1 && e.overlaps[0].first == 2 && e.overlaps[0].second == 3,
          "degenerate UV faces stay out of overlap");
}

void test_degenerate_and_missing() {
    const auto c = inspect_uv({{tri({0, 0, 0}, {1, 1, 1}, {2, 2, 2}, {0, 0}, {1, 0}, {0, 1})}});
    check(has(c.faces[0], "degenerate_geometry") && !c.faces[0].density_px_cm, "collapsed 3D is explicit");
    check(!c.minimum_density_px_cm && near(c.density_evaluated_area_m2, 0.0), "collapsed face not in density");

    Triangle t = unit({0, 0}, {1, 0}, {0, 1});
    t.uv.reset();
    const auto m = inspect_uv({{t}});
    check(has(m.faces[0], "missing_uv") && !m.faces[0].signed_uv_area && !m.faces[0].udim, "missing UV explicit");
}

void test_rejection() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    check(throws({}), "empty mesh rejected");
    check(throws({{tri({nan, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0}, {1, 0}, {0, 1})}}), "NaN position rejected");
    check(throws({{unit({inf, 0}, {1, 0}, {0, 1})}}), "Inf UV rejected");
    const Mesh ok{{unit({0, 0}, {1, 0}, {0, 1})}};
    InspectionOptions o;
    o.texture_width = 0;
    check(throws(ok, o), "zero width rejected");
    o = {};
    o.texture_height = 0;
    check(throws(ok, o), "zero height rejected");
    o = {};
    o.density_floor_px_cm = nan;
    check(throws(ok, o), "NaN floor rejected");
    o = {};
    o.uv_area_epsilon = -1e-12;
    check(throws(ok, o), "negative UV epsilon rejected");
    o = {};
    o.geometry_area_epsilon_m2 = 0.0;
    check(throws(ok, o), "zero geometry epsilon rejected");
    o = {};
    o.tile_epsilon = inf;
    check(throws(ok, o), "Inf tile epsilon rejected");
    o = {};
    o.max_overlap_candidates = 0;
    check(throws(ok, o), "zero candidate budget rejected");

    Triangle huge = tri({0, 0, 0}, {1e154, 0, 0}, {0, 1e154, 0}, {0, 0}, {1, 0}, {0, 1});
    huge.uv.reset();
    check(throws({{huge, huge, huge, huge}}), "overflowing total physical area rejected");
    check(throws({{unit({0, 0}, {1e154, 0}, {0, 1e154}),
                   unit({0, 0}, {-1e154, 0}, {0, -1e154})}}),
          "overflowing clip arithmetic rejected instead of silently excluding overlap");
}

void test_overlaps() {
    const auto sq = inspect_uv({{unit({0, 0}, {0.5, 0}, {0.5, 0.5}), unit({0, 0}, {0.5, 0.5}, {0, 0.5})}});
    check(sq.overlaps.empty() && sq.overlap_complete, "square diagonal shares an edge without overlap");

    // B shares edge (0.5,0)-(0,0.5) with A and folds back onto it.
    const auto fold = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0.5, 0}, {0, 0.5}, {0.1, 0.1})}});
    check(fold.overlaps.size() == 1 && near(fold.overlaps[0].area_uv2, 0.075), "folded shared-edge overlap");

    const auto same = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0, 0}, {0.5, 0}, {0, 0.5})}});
    check(same.overlaps.size() == 1 && near(same.overlaps[0].area_uv2, 0.125), "identical overlap once");

    const auto in = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0.1, 0.1}, {0.2, 0.1}, {0.1, 0.2})}});
    check(in.overlaps.size() == 1 && near(in.overlaps[0].area_uv2, 0.005), "contained overlap once");

    const auto part = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0.1, 0.1}, {0.6, 0.1}, {0.1, 0.6})}});
    check(part.overlaps.size() == 1 && part.overlaps[0].first == 0 && part.overlaps[0].second == 1 &&
              near(part.overlaps[0].area_uv2, 0.045),
          "partial crossing overlap once with area 0.045");

    const auto rev = inspect_uv({{unit({0, 0}, {0, 0.5}, {0.5, 0}), unit({0.1, 0.1}, {0.6, 0.1}, {0.1, 0.6})}});
    check(rev.overlaps.size() == 1 && near(rev.overlaps[0].area_uv2, 0.045), "overlap independent of orientation");

    const auto mats = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}, 0), unit({0, 0}, {0.5, 0}, {0, 0.5}, 1)}});
    check(mats.overlaps.empty(), "separate material domains do not overlap");

    const auto tiles = inspect_uv({{unit({0.1, 0.1}, {0.6, 0.1}, {0.1, 0.6}), unit({1.1, 0.1}, {1.6, 0.1}, {1.1, 0.6})}});
    check(tiles.overlaps.empty() && tiles.faces[0].udim == 1001 && tiles.faces[1].udim == 1002,
          "separate tiles do not overlap");

    const auto touch = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}), unit({0.5, 0}, {0.9, 0}, {0.5, 0.4})}});
    check(touch.overlaps.empty(), "point contact is zero area");
}

void test_tiles() {
    const auto r = inspect_uv({{unit({0.9, 0.1}, {1.2, 0.1}, {0.9, 0.4}), unit({9.1, 0.1}, {9.6, 0.1}, {9.1, 0.6}),
                                unit({0.1, 1.1}, {0.6, 1.1}, {0.1, 1.6}), unit({10.1, 0.1}, {10.6, 0.1}, {10.1, 0.6}),
                                unit({-0.9, 0.1}, {-0.4, 0.1}, {-0.9, 0.6}), unit({1e15, 0.1}, {1e15 + 1, 0.1}, {1e15, 1.1}),
                                unit({0.1, 1e15}, {0.6, 1e15}, {0.1, 1e15 + 1})}});
    check(has(r.faces[0], "tile_straddle"), "tile straddle reported");
    check(r.faces[1].udim == 1010 && !has(r.faces[1], "invalid_tile") &&
              !has(r.faces[1], "tile_straddle"), "udim 1010");
    check(r.faces[2].udim == 1011 && !has(r.faces[2], "invalid_tile") &&
              !has(r.faces[2], "tile_straddle"), "udim 1011");
    check(has(r.faces[3], "invalid_tile") && !r.faces[3].udim, "u tile 10 invalid");
    check(has(r.faces[4], "invalid_tile"), "negative u invalid");
    check(has(r.faces[5], "invalid_tile") && has(r.faces[6], "invalid_tile"), "huge coords invalid without overflow");

    const auto edge = inspect_uv({{unit({1.0 - 5e-8, 0.1}, {1.5, 0.1}, {1.0 - 5e-8, 0.6})}});
    check(edge.faces[0].udim == 1002 && !has(edge.faces[0], "invalid_tile") &&
              !has(edge.faces[0], "tile_straddle"), "corner within tile epsilon passes");

    // A straddling face still meets a face in the neighbouring tile.
    const auto cross = inspect_uv({{unit({0.9, 0.1}, {1.3, 0.1}, {0.9, 0.5}), unit({1.0, 0.1}, {1.3, 0.1}, {1.0, 0.4})}});
    check(has(cross.faces[0], "tile_straddle") && cross.overlaps.size() == 1, "straddler overlap not hidden");
}

void test_low_density_and_budget() {
    const auto r = inspect_uv({{unit({0, 0}, {1, 0}, {0, 1}),
                                tri({0, 0, 0}, {0.001, 0, 0}, {0, 0.001, 0}, {0, 0}, {1e-5, 0}, {0, 1e-5})}});
    check(!has(r.faces[0], "under_density_floor"), "good face above floor");
    check(has(r.faces[1], "under_density_floor") && near(*r.faces[1].density_px_cm, 0.4096, 1e-9),
          "tiny low-density face flagged");
    check(near(r.under_floor_area_m2, 5e-7, 1e-15) && near(*r.minimum_density_px_cm, 0.4096, 1e-9),
          "tiny face drives minimum and under-floor area");

    const Triangle t = unit({0, 0}, {0.5, 0}, {0, 0.5});
    InspectionOptions o;
    o.max_overlap_candidates = 1;
    const auto cut = inspect_uv({{t, t, t}}, o);
    check(!cut.overlap_complete && cut.overlap_candidates == 1 && cut.overlaps.size() == 1, "budget exhausted is incomplete");
    o.max_overlap_candidates = 3;
    const auto full = inspect_uv({{t, t, t}}, o);
    check(full.overlap_complete && full.overlap_candidates == 3 && full.overlaps.size() == 3 &&
              full.overlaps[0].first == 0 && full.overlaps[0].second == 1 && full.overlaps[1].second == 2 &&
              full.overlaps[2].first == 1 && full.overlaps[2].second == 2,
          "exact budget is complete with sorted i<j pairs");

    o.max_overlap_candidates = 1;
    const auto separated = inspect_uv({{unit({0, 0}, {0.5, 0}, {0, 0.5}),
                                       unit({0, 2}, {0.5, 2}, {0, 2.5}),
                                       unit({0, 4}, {0.5, 4}, {0, 4.5})}}, o);
    check(!separated.overlap_complete && separated.overlap_candidates == 1 && separated.overlaps.empty(),
          "V-disjoint pairs consume broadphase work budget");
}

} // namespace

int main() {
    test_density();
    test_orientation_and_epsilon();
    test_degenerate_and_missing();
    test_rejection();
    test_overlaps();
    test_tiles();
    test_low_density_and_budget();
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "uv_tests: all checks passed\n";
    return 0;
}
