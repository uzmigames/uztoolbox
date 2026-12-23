#include "uzasset/uv_charts.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <set>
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

// Axis-aligned cube of the given side, outward counter-clockwise winding.
IndexedMesh cube(double s) {
    IndexedMesh m;
    for (int i = 0; i < 8; ++i) m.positions.push_back({(i & 1) * s, ((i >> 1) & 1) * s, ((i >> 2) & 1) * s});
    const std::array<std::array<std::uint32_t, 4>, 6> quads{{{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}}};
    for (const auto& q : quads) {
        m.triangles.push_back({q[0], q[1], q[2]});
        m.triangles.push_back({q[0], q[2], q[3]});
    }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

// Flat grid in the XY plane, w x h metres, nx x ny quads. domain_split_x: quads with column >= it get domain 1.
IndexedMesh plane(double w, double h, std::uint32_t nx, std::uint32_t ny, std::uint32_t domain_split_x = UINT32_MAX) {
    IndexedMesh m;
    for (std::uint32_t y = 0; y <= ny; ++y)
        for (std::uint32_t x = 0; x <= nx; ++x) m.positions.push_back({w * x / nx, h * y / ny, 0.0});
    for (std::uint32_t y = 0; y < ny; ++y)
        for (std::uint32_t x = 0; x < nx; ++x) {
            const std::uint32_t a = y * (nx + 1) + x, b = a + 1, c = a + nx + 2, d = a + nx + 1;
            const std::uint32_t domain = x >= domain_split_x ? 1u : 0u;
            m.triangles.push_back({a, b, c});
            m.triangles.push_back({a, c, d});
            m.material_domain.push_back(domain);
            m.material_domain.push_back(domain);
        }
    return m;
}

// Closed UV sphere: curved surface whose LSCM charts carry real area distortion.
IndexedMesh sphere(double r, std::uint32_t seg, std::uint32_t rings) {
    IndexedMesh m;
    const double pi = 3.14159265358979323846;
    m.positions.push_back({0, 0, r});
    for (std::uint32_t i = 1; i < rings; ++i)
        for (std::uint32_t j = 0; j < seg; ++j) {
            const double th = pi * i / rings, ph = 2 * pi * j / seg;
            m.positions.push_back({r * std::sin(th) * std::cos(ph), r * std::sin(th) * std::sin(ph), r * std::cos(th)});
        }
    m.positions.push_back({0, 0, -r});
    const auto ring = [&](std::uint32_t i, std::uint32_t j) { return 1 + (i - 1) * seg + j % seg; };
    const std::uint32_t south = static_cast<std::uint32_t>(m.positions.size() - 1);
    for (std::uint32_t j = 0; j < seg; ++j) m.triangles.push_back({0, ring(1, j), ring(1, j + 1)});
    for (std::uint32_t i = 1; i + 1 < rings; ++i)
        for (std::uint32_t j = 0; j < seg; ++j) {
            m.triangles.push_back({ring(i, j), ring(i + 1, j), ring(i + 1, j + 1)});
            m.triangles.push_back({ring(i, j), ring(i + 1, j + 1), ring(i, j + 1)});
        }
    for (std::uint32_t j = 0; j < seg; ++j) m.triangles.push_back({south, ring(rings - 1, j + 1), ring(rings - 1, j)});
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

double seg_dist(Vec2 p, Vec2 a, Vec2 b) {
    const double dx = b.x - a.x, dy = b.y - a.y, len = dx * dx + dy * dy;
    double t = len > 0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / len : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
}

bool segments_cross(Vec2 a, Vec2 b, Vec2 c, Vec2 d) {
    const auto side = [](Vec2 o, Vec2 p, Vec2 q) { return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x); };
    return side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0;
}

// Minimum distance in texels between triangles of different charts in the same tile.
double min_chart_gap_px(const UvChartResult& r, double res) {
    double best = 1e30;
    const auto& uv = *r.mesh.corner_uv;
    for (std::size_t i = 0; i < uv.size(); ++i)
        for (std::size_t j = i + 1; j < uv.size(); ++j) {
            if (r.triangle_chart[i] == r.triangle_chart[j]) continue;
            if (std::floor(uv[i][0].x) != std::floor(uv[j][0].x) || std::floor(uv[i][0].y) != std::floor(uv[j][0].y)) continue;
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b) {
                    const Vec2 p0 = uv[i][a], p1 = uv[i][(a + 1) % 3], q0 = uv[j][b], q1 = uv[j][(b + 1) % 3];
                    double d = segments_cross(p0, p1, q0, q1) ? 0.0
                                                              : std::min({seg_dist(p0, q0, q1), seg_dist(p1, q0, q1), seg_dist(q0, p0, p1),
                                                                          seg_dist(q1, p0, p1)});
                    best = std::min(best, d * res);
                }
        }
    return best;
}

double min_border_px(const UvChartResult& r, double res) {
    double best = 1e30;
    for (const auto& t : *r.mesh.corner_uv)
        for (const Vec2& q : t) {
            const double fu = q.x - std::floor((t[0].x + t[1].x + t[2].x) / 3.0), fv = q.y - std::floor((t[0].y + t[1].y + t[2].y) / 3.0);
            best = std::min({best, fu * res, (1.0 - fu) * res, fv * res, (1.0 - fv) * res});
        }
    return best;
}

std::set<int> udims(const UvChartResult& r, std::uint32_t set_id = 0) {
    std::set<int> out;
    for (const auto& t : r.tiles)
        if (t.tile_set == set_id) out.insert(t.udim);
    return out;
}

template <class F>
UvChartResult timed(const char* name, F&& f) {
    const auto start = std::chrono::steady_clock::now();
    UvChartResult r = f();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << name << ": " << ms << " ms, charts " << r.chart_count << ", tiles " << r.tiles.size() << ", min " << r.min_density_px_cm
              << " px/cm, mean " << r.mean_density_px_cm << " px/cm, applied " << r.applied_density_px_cm << " px/cm, attempts "
              << r.density_attempts;
    for (const auto& t : r.tiles) std::cout << ", set " << t.tile_set << " tile " << t.udim << " occupancy " << t.occupancy;
    std::cout << '\n';
    return r;
}

// Locked edges whose two incident triangles differ in UV at one endpoint at least.
std::size_t locked_sides_differ(const UvChartResult& r, const std::vector<std::array<std::uint32_t, 2>>& locked) {
    std::size_t cut = 0;
    for (const auto& e : locked) {
        std::vector<std::array<Vec2, 2>> sides;
        for (std::size_t t = 0; t < r.mesh.triangles.size(); ++t) {
            const auto& tri = r.mesh.triangles[t];
            int ka = -1, kb = -1;
            for (int k = 0; k < 3; ++k) {
                if (tri[k] == e[0]) ka = k;
                if (tri[k] == e[1]) kb = k;
            }
            if (ka >= 0 && kb >= 0) sides.push_back({(*r.mesh.corner_uv)[t][ka], (*r.mesh.corner_uv)[t][kb]});
        }
        const auto same = [](Vec2 a, Vec2 b) { return a.x == b.x && a.y == b.y; };
        if (sides.size() == 2 && !(same(sides[0][0], sides[1][0]) && same(sides[0][1], sides[1][1]))) ++cut;
    }
    return cut;
}

void test_cube_one_tile() {
    const IndexedMesh m = cube(0.4); // 0.96 m2: a 1 m cube (6 m2) cannot fit one 4K tile at 30 px/cm (1.86 m2)
    UvChartOptions o;
    const auto r = timed("cube 0.4 m", [&] { return generate_uv_charts(m, o); });
    check(r.complete && r.verification.passed, "cube: complete and verified");
    check(udims(r) == std::set<int>{1001}, "cube: one tile 1001");
    check(r.chart_count == 6, "cube: one chart per face");
    check(r.verification.overlaps == 0 && r.verification.overlap_complete, "cube: zero overlaps");
    check(r.min_density_px_cm >= 30.0, "cube: min density >= 30 px/cm");
    check(r.verification.flipped == 0, "cube: no flipped UV");
    bool same = r.mesh.positions.size() == m.positions.size() && r.mesh.triangles == m.triangles;
    for (std::size_t i = 0; same && i < m.positions.size(); ++i)
        same = r.mesh.positions[i].x == m.positions[i].x && r.mesh.positions[i].y == m.positions[i].y && r.mesh.positions[i].z == m.positions[i].z;
    check(same, "cube: positions and triangles untouched");
    const double gap = min_chart_gap_px(r, 4096.0), border = min_border_px(r, 4096.0);
    std::cout << "cube gap " << gap << " px, border " << border << " px\n";
    check(gap >= o.padding_px, "cube: charts at least padding_px apart");
    check(border >= o.padding_px / 2.0, "cube: half the padding kept at the tile border");
}

void test_padding_respected() {
    UvChartOptions o;
    o.padding_px = 40;
    const auto r = timed("cube 0.3 m padding 40", [&] { return generate_uv_charts(cube(0.3), o); });
    const double gap = min_chart_gap_px(r, 4096.0), border = min_border_px(r, 4096.0);
    std::cout << "padding 40 gap " << gap << " px, border " << border << " px\n";
    check(r.complete && gap >= 40.0 && border >= 20.0, "padding 40: gap and border respected");
}

void test_large_plane_two_tiles() {
    // 2.0 m2 at 30 px/cm needs 18.0 M texels; one 4096 tile holds 16.8 M: exactly two tiles at >= 54 % packing.
    const double tile_m2 = (4096.0 / 3000.0) * (4096.0 / 3000.0);
    check(2.0 > tile_m2 && 2.0 < 2 * tile_m2, "plane: area between one and two tiles");
    const auto r = timed("plane 2x1 m", [&] { return generate_uv_charts(plane(2.0, 1.0, 20, 10), UvChartOptions{}); });
    check(r.complete && r.verification.passed, "plane: complete and verified");
    check(udims(r) == std::set<int>{1001, 1002}, "plane: tiles 1001 and 1002");
    check(r.min_density_px_cm >= 30.0, "plane: density never shrunk to fit");
    check(r.verification.overlaps == 0, "plane: zero same-tile overlaps");
}

void test_material_domains() {
    const IndexedMesh m = plane(0.4, 0.2, 4, 2, 2); // coplanar: one chart unless the domains split it
    for (TileSetMode mode : {TileSetMode::shared, TileSetMode::per_material_domain}) {
        UvChartOptions o;
        o.tile_sets = mode;
        const auto r = generate_uv_charts(m, o);
        bool pure = true;
        for (std::size_t a = 0; a < m.triangles.size(); ++a)
            for (std::size_t b = 0; b < m.triangles.size(); ++b)
                if (r.triangle_chart[a] == r.triangle_chart[b] && m.material_domain[a] != m.material_domain[b]) pure = false;
        check(pure, "domains: no chart holds two material domains");
        check(r.chart_count == 2, "domains: coplanar strip splits into exactly one chart per domain");
        check(r.complete && r.verification.passed && r.verification.overlaps == 0, "domains: verified without overlaps");
        if (mode == TileSetMode::shared) check(udims(r) == std::set<int>{1001} && r.tiles.size() == 1, "shared: both domains in tile 1001");
        else check(udims(r, 0) == std::set<int>{1001} && udims(r, 1) == std::set<int>{1001} && r.tiles.size() == 2,
                   "per domain: each domain starts its own set at 1001");
    }
    const auto single = generate_uv_charts(plane(0.4, 0.2, 4, 2), UvChartOptions{});
    check(single.chart_count == 1, "domains: the same strip in one domain is one chart");
}

void test_locked_seams() {
    IndexedMesh m = plane(0.4, 0.2, 4, 2); // vertices 5 per row; column x=2 runs 2, 7, 12
    UvChartOptions o;
    o.locked_seam_edges = {{2, 7}, {12, 7}};
    const auto r = generate_uv_charts(m, o);
    check(r.chart_count == 2 && r.verification.locked_edges_uncut == 0 && r.complete, "locked: separating seam cuts the strip in two");
    // An open cut that does not separate the surface is forced too: the corners on its two sides are split first.
    UvChartOptions open;
    open.locked_seam_edges = {{2, 7}};
    const auto partial = generate_uv_charts(m, open);
    std::cout << "open locked cut: uncut " << partial.verification.locked_edges_uncut << ", complete " << partial.complete << '\n';
    check(partial.complete && partial.verification.passed && partial.verification.locked_edges_uncut == 0,
          "locked: an open cut inside the strip is cut and verified");
    check(locked_sides_differ(partial, open.locked_seam_edges) == 1, "locked: the open cut has different UVs on its two sides");
}

// Open tube (a sleeve) of radius r and length len, seg around, rings along z; vertex (i, j) = i * seg + j.
IndexedMesh tube(double r, double len, std::uint32_t seg, std::uint32_t rings) {
    IndexedMesh m;
    const double pi = 3.14159265358979323846;
    for (std::uint32_t i = 0; i <= rings; ++i)
        for (std::uint32_t j = 0; j < seg; ++j)
            m.positions.push_back({r * std::cos(2 * pi * j / seg), r * std::sin(2 * pi * j / seg), len * i / rings});
    for (std::uint32_t i = 0; i < rings; ++i)
        for (std::uint32_t j = 0; j < seg; ++j) {
            const std::uint32_t a = i * seg + j, b = i * seg + (j + 1) % seg, c = b + seg, d = a + seg;
            m.triangles.push_back({a, b, c});
            m.triangles.push_back({a, c, d});
        }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

void test_sleeve_seams() {
    const std::uint32_t seg = 24, rings = 10;
    const IndexedMesh m = tube(0.05, 0.3, seg, rings);
    // The full-length sleeve seam and a cut from one end to the middle: neither splits the tube into two regions.
    UvChartOptions o;
    for (std::uint32_t i = 0; i < rings; ++i) o.locked_seam_edges.push_back({i * seg, (i + 1) * seg});
    for (std::uint32_t i = 0; i < rings / 2; ++i) o.locked_seam_edges.push_back({i * seg + seg / 2, (i + 1) * seg + seg / 2});
    const auto r = timed("sleeve 0.05 x 0.3 m, forced seams", [&] { return generate_uv_charts(m, o); });
    check(r.complete && r.verification.passed, "sleeve: complete and verified");
    check(r.verification.locked_edges_uncut == 0, "sleeve: no locked edge left uncut");
    check(locked_sides_differ(r, o.locked_seam_edges) == o.locked_seam_edges.size(),
          "sleeve: every locked edge has different UVs on its two sides");
    check(r.verification.overlaps == 0 && r.verification.flipped == 0 && r.min_density_px_cm >= 30.0,
          "sleeve: no overlap, flip or under-floor");
    // The cut opens in UV: the widest separation of each locked edge's two sides, in texels.
    double narrowest = 1e30;
    for (const auto& e : o.locked_seam_edges) {
        std::vector<std::array<Vec2, 2>> sides;
        for (std::size_t t = 0; t < r.mesh.triangles.size(); ++t) {
            int ka = -1, kb = -1;
            for (int k = 0; k < 3; ++k) {
                if (r.mesh.triangles[t][k] == e[0]) ka = k;
                if (r.mesh.triangles[t][k] == e[1]) kb = k;
            }
            if (ka >= 0 && kb >= 0) sides.push_back({(*r.mesh.corner_uv)[t][ka], (*r.mesh.corner_uv)[t][kb]});
        }
        if (sides.size() != 2) continue;
        const double sa = std::hypot(sides[0][0].x - sides[1][0].x, sides[0][0].y - sides[1][0].y) * 4096.0;
        const double sb = std::hypot(sides[0][1].x - sides[1][1].x, sides[0][1].y - sides[1][1].y) * 4096.0;
        narrowest = std::min(narrowest, std::max(sa, sb));
    }
    std::cout << "sleeve: narrowest locked-edge opening " << narrowest << " px\n";
    check(narrowest >= 0.25, "sleeve: every locked edge opens by at least a quarter texel");
}

// UV of a 0.1 m quad (positions offset by dx along x) as two triangles at `density` px/cm placed at (u0, v0); the
// second triangle's far corner is pulled toward the diagonal by `squeeze` (1 = undistorted).
void add_quad(IndexedMesh& m, double dx, double u0, double v0, double density, double squeeze) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    for (const auto& p : {std::array<double, 2>{0, 0}, {0.1, 0}, {0.1, 0.1}, {0, 0.1}}) m.positions.push_back({p[0] + dx, p[1], 0.0});
    m.triangles.push_back({base, base + 1, base + 2});
    m.triangles.push_back({base, base + 2, base + 3});
    m.material_domain.push_back(0);
    m.material_domain.push_back(0);
    const double s = 0.1 * density * 100.0 / 4096.0;
    const Vec2 a{u0, v0}, b{u0 + s, v0}, c{u0 + s, v0 + s}, mid{u0 + s / 2, v0 + s / 2};
    const Vec2 d{mid.x + (u0 - mid.x) * squeeze, mid.y + (v0 + s - mid.y) * squeeze};
    if (!m.corner_uv) m.corner_uv.emplace();
    m.corner_uv->push_back({a, b, c});
    m.corner_uv->push_back({a, c, d});
}

bool same_uv(const std::array<Vec2, 3>& a, const std::array<Vec2, 3>& b) {
    for (int k = 0; k < 3; ++k)
        if (a[k].x != b[k].x || a[k].y != b[k].y) return false;
    return true;
}

void test_floor_repair() {
    IndexedMesh m;
    add_quad(m, 0.0, 0.10, 0.10, 31.0, 1.0);  // A: above floor x 1.02, stays
    add_quad(m, 0.2, 0.30, 0.10, 25.0, 1.0);  // B: squeezed island, lifted by 1.224 (under the 1.3 cap)
    add_quad(m, 0.4, 0.50, 0.10, 31.0, 0.3);  // C: one triangle at sigma_min 9.3 px/cm, a sliver no cap lifts
    UvFloorRepairOptions o;
    const auto r = repair_uv_density_floor(m, o);
    std::cout << "floor repair: islands " << r.islands_before << ", moved " << r.scaled_islands << ", detached " << r.detached_triangles
              << ", capped " << r.capped_islands << ", largest scale " << r.largest_scale << ", before under-floor "
              << r.under_floor_area_m2_before << " m2, after min local "
              << r.verification.min_local_density_px_cm.value_or(0.0) << " px/cm, new tiles " << r.new_tiles.size() << '\n';
    check(r.islands_before == 3 && r.under_floor_area_m2_before > 0.0, "floor: three islands, surface under the floor before");
    check(r.detached_triangles == 1 && r.capped_islands == 1 && r.scaled_islands == 3, "floor: B scaled, C's sliver detached, C's rest scaled");
    check(r.passed && r.unplaced == 0 && r.verification.passed, "floor: repair passes");
    check(r.verification.under_floor_area_m2 == 0.0 && r.verification.min_local_density_px_cm.value_or(0.0) >= 30.0,
          "floor: no surface under the floor after");
    check(r.verification.overlaps == 0 && r.verification.flipped == 0 && r.verification.close_pairs_moved == 0,
          "floor: no overlap, flip or close pair");
    check(same_uv((*r.mesh.corner_uv)[0], (*m.corner_uv)[0]) && same_uv((*r.mesh.corner_uv)[1], (*m.corner_uv)[1]),
          "floor: island A bitwise kept");
    check(!same_uv((*r.mesh.corner_uv)[2], (*m.corner_uv)[2]) && !same_uv((*r.mesh.corner_uv)[5], (*m.corner_uv)[5]),
          "floor: B and the sliver moved");
    check(r.kept_triangles == 2 && r.moved_triangles == 4, "floor: 2 kept, 4 moved triangles");
    bool positions = r.mesh.triangles == m.triangles;
    for (std::size_t i = 0; positions && i < m.positions.size(); ++i)
        positions = r.mesh.positions[i].x == m.positions[i].x && r.mesh.positions[i].y == m.positions[i].y;
    check(positions, "floor: geometry untouched");
    bool threw = false;
    try {
        IndexedMesh bare = m;
        bare.corner_uv.reset();
        repair_uv_density_floor(bare, o);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "floor: a mesh without UVs is rejected");
}

void test_region_repair() {
    const IndexedMesh base = sphere(0.3, 32, 16);
    const auto charted = generate_uv_charts(base, UvChartOptions{});
    check(charted.complete, "region: the previous layout is complete");
    // Move one vertex outward by 2 %: every triangle around it changes.
    IndexedMesh edited = base;
    const std::uint32_t moved_vertex = 1 + (8 - 1) * 32 + 5;
    Vec3& p = edited.positions[moved_vertex];
    p = {p.x * 1.02, p.y * 1.02, p.z * 1.02};
    std::vector<std::uint32_t> changed;
    for (std::uint32_t t = 0; t < edited.triangles.size(); ++t)
        for (std::uint32_t v : edited.triangles[t])
            if (v == moved_vertex) changed.push_back(t);
    const auto start = std::chrono::steady_clock::now();
    const auto r = repair_uv_changed_region(edited, charted.mesh, changed, UvRegionRepairOptions{});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "region repair: " << ms << " ms, changed " << r.changed_triangles << ", recharted " << r.recharted_triangles
              << ", kept " << r.kept_triangles << ", islands kept " << r.islands_kept << ", moved " << r.islands_moved
              << ", new charts " << r.new_charts << ", new tiles " << r.new_tiles.size() << ", min local "
              << r.verification.min_local_density_px_cm.value_or(0.0) << " px/cm\n";
    check(r.changed_triangles == changed.size() && r.recharted_triangles > changed.size(), "region: changed plus touching islands re-charted");
    check(r.islands_moved >= 1 && r.islands_kept >= 1 && r.islands_kept + r.islands_moved <= charted.chart_count,
          "region: some islands kept, the touching ones moved");
    check(r.passed && r.unplaced == 0 && r.verification.passed, "region: repair passes inspect and island checks");
    check(r.verification.overlaps == 0 && r.verification.flipped == 0 && r.verification.under_floor_area_m2_moved == 0.0 &&
              r.verification.close_pairs_moved == 0,
          "region: no overlap, flip, close pair or under-floor surface on the re-charted islands");
    std::cout << "region repair: kept islands' surface under the local floor " << r.verification.under_floor_area_m2 << " m2\n";
    std::size_t kept_same = 0;
    for (std::size_t t = 0; t < base.triangles.size(); ++t)
        kept_same += same_uv((*r.mesh.corner_uv)[t], (*charted.mesh.corner_uv)[t]);
    check(kept_same >= r.kept_triangles && r.kept_triangles > 0, "region: every kept triangle bitwise unchanged");
    std::vector<std::uint32_t> partial(changed.begin() + 1, changed.end());
    bool threw = false;
    try {
        repair_uv_changed_region(edited, charted.mesh, partial, UvRegionRepairOptions{});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "region: an unlisted changed triangle is rejected");
    // uv.charts gates the floor on area density; the local (sigma_min) floor of the same layout is lifted by the repair.
    const auto floor = repair_uv_density_floor(charted.mesh, UvFloorRepairOptions{});
    std::cout << "sphere floor repair: before " << floor.under_floor_area_m2_before << " m2, moved islands " << floor.scaled_islands
              << ", detached " << floor.detached_triangles << ", largest scale " << floor.largest_scale << ", new tiles "
              << floor.new_tiles.size() << ", after min local " << floor.verification.min_local_density_px_cm.value_or(0.0) << " px/cm\n";
    check(floor.passed && floor.verification.under_floor_area_m2 == 0.0, "sphere floor repair: no surface under the local floor");
}

void test_determinism_and_floor() {
    const IndexedMesh m = sphere(0.3, 32, 16);
    const auto a = timed("sphere r 0.3 m run 1", [&] { return generate_uv_charts(m, UvChartOptions{}); });
    const auto b = timed("sphere r 0.3 m run 2", [&] { return generate_uv_charts(m, UvChartOptions{}); });
    bool same = a.triangle_chart == b.triangle_chart && a.chart_count == b.chart_count;
    for (std::size_t t = 0; same && t < m.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k)
            same = same && (*a.mesh.corner_uv)[t][k].x == (*b.mesh.corner_uv)[t][k].x && (*a.mesh.corner_uv)[t][k].y == (*b.mesh.corner_uv)[t][k].y;
    check(same, "determinism: identical UVs and charts on two runs");
    check(a.complete && a.verification.passed, "sphere: complete and verified");
    check(a.min_density_px_cm >= 30.0 && a.verification.under_floor_area_m2 == 0.0, "sphere: no area under the floor");
}

template <class F>
void expect_invalid(F&& f, const std::string& what) {
    bool threw = false;
    try {
        f();
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "invalid: " + what);
}

void test_invalid() {
    const IndexedMesh m = cube(0.1);
    const auto with = [&](auto edit) {
        return [&m, edit] {
            UvChartOptions o;
            edit(o);
            generate_uv_charts(m, o);
        };
    };
    expect_invalid(with([](UvChartOptions& o) { o.texture_resolution = 0; }), "zero resolution");
    expect_invalid(with([](UvChartOptions& o) { o.padding_px = 1024; }), "padding a quarter of the tile");
    expect_invalid(with([](UvChartOptions& o) { o.target_density_px_cm = 0.0; }), "zero density");
    expect_invalid(with([](UvChartOptions& o) { o.target_density_px_cm = std::nan(""); }), "nonfinite density");
    expect_invalid(with([](UvChartOptions& o) { o.density_floor_px_cm = 40.0; }), "floor above target");
    expect_invalid(with([](UvChartOptions& o) { o.max_tiles_per_set = 0; }), "zero tiles");
    expect_invalid(with([](UvChartOptions& o) { o.max_density_attempts = 0; }), "zero attempts");
    expect_invalid(with([](UvChartOptions& o) { o.locked_seam_edges = {{0, 7}}; }), "locked edge not in the mesh");
    expect_invalid(with([](UvChartOptions& o) { o.locked_seam_edges = {{0, 99}}; }), "locked edge index out of range");
    expect_invalid([] { generate_uv_charts(IndexedMesh{}, UvChartOptions{}); }, "empty mesh");
    IndexedMesh bad = m;
    bad.material_domain.pop_back();
    expect_invalid([&] { generate_uv_charts(bad, UvChartOptions{}); }, "material domain count");
}

void test_degenerate_face() {
    IndexedMesh m = cube(0.4);
    m.positions.push_back({0.2, 0.0, 0.0}); // midpoint of edge 0-1: the added face has zero area
    m.triangles.push_back({0, 8, 1});
    m.material_domain.push_back(0);
    const auto r = generate_uv_charts(m, UvChartOptions{});
    check(r.verification.degenerate_faces == 1 && r.triangle_chart.back() == kNoChart, "degenerate: zero-area face left uncharted");
    const auto& q = r.mesh.corner_uv->back();
    check(q[0].x == q[1].x && q[1].x == q[2].x && q[0].y == q[1].y && q[1].y == q[2].y, "degenerate: collapsed to one UV point");
    check(r.complete && r.verification.passed && r.chart_count == 6, "degenerate: the rest of the cube still verifies");
}

// uv.charts gates the floor on area density: the 0.3 m sphere's pole fans and seam charts keep triangles under the local
// (sigma_min) floor. The composed charts + floor repair must end with none, without overlap and with stretch in the gate.
void print_domains(const char* label, const std::vector<UvDomainDensity>& domains) {
    for (const UvDomainDensity& d : domains)
        std::cout << label << " domain " << d.material_domain << ": area density mean " << d.mean_area_density_px_cm.value_or(0.0)
                  << " min " << d.min_area_density_px_cm.value_or(0.0) << ", local min " << d.min_local_density_px_cm.value_or(0.0)
                  << " px/cm, under floor " << d.under_floor_triangles << " tris (" << d.under_floor_area_m2 << " m2), anisotropy p90 "
                  << d.anisotropy_p90.value_or(0.0) << '\n';
}

UvFloorRepairOptions repair_for(const UvChartOptions& c) {
    UvFloorRepairOptions r;
    r.pack.texture_resolution = c.texture_resolution;
    r.pack.tile_sets = c.tile_sets;
    r.density_floor_px_cm = c.density_floor_px_cm;
    return r;
}

void test_charts_floor() {
    const IndexedMesh m = sphere(0.3, 32, 16);
    const UvChartOptions c;
    const auto charts = generate_uv_charts(m, c);
    const auto alone = measure_uv_domain_density(charts.mesh, c.texture_resolution, c.density_floor_px_cm);
    print_domains("charts alone", alone);
    check(charts.complete && charts.verification.passed && charts.min_density_px_cm >= 30.0,
          "charts floor: uv.charts alone passes its area-density gate");
    check(alone.size() == 1 && alone[0].under_floor_triangles > 0 && alone[0].min_local_density_px_cm.value_or(99.0) < 30.0,
          "charts floor: uv.charts alone leaves triangles under the local floor");

    const auto a = timed("charts floor run 1", [&] { return generate_uv_charts_floor(m, c, repair_for(c)).charts; });
    const auto r = generate_uv_charts_floor(m, c, repair_for(c));
    print_domains("charts floor before", r.before);
    print_domains("charts floor after", r.after);
    std::cout << "charts floor: under floor " << r.under_floor_triangles_before << " -> " << r.under_floor_triangles_after << ", fixed "
              << r.fixed_triangles << ", tiles " << r.tiles.size() << ", refusal '" << r.refusal << "'\n";
    check(a.chart_count == r.charts.chart_count, "charts floor: the composed charts stage is the uv.charts layout");
    check(r.passed && r.refusal.empty() && r.repair && r.repair->passed, "charts floor: composed operation passes");
    check(r.under_floor_triangles_before == alone[0].under_floor_triangles && r.under_floor_triangles_after == 0 &&
              r.fixed_triangles == r.under_floor_triangles_before && r.min_local_density_px_cm.value_or(0.0) >= 30.0,
          "charts floor: every triangle under the local floor fixed, none left");
    const UvRepairVerification& v = r.repair->verification;
    check(v.overlaps == 0 && v.overlap_complete && v.flipped == 0 && v.tile_straddles == 0 && v.degenerate_uv == 0 && v.close_pairs_moved == 0,
          "charts floor: no overlap, flip, straddle or close moved pair");
    check(r.after.size() == 1 && r.after[0].anisotropy_p90.value_or(99.0) <= 1.3 && r.domains_over_stretch == 0 &&
              r.max_anisotropy_p90 == r.after[0].anisotropy_p90,
          "charts floor: stretch p90 within the default 1.3 gate");
    const auto stretched = generate_uv_charts_floor(m, c, repair_for(c), 1.2);
    std::cout << "charts floor stretch limit 1.2: refusal '" << stretched.refusal << "'\n";
    check(!stretched.passed && stretched.domains_over_stretch == 1 && stretched.under_floor_triangles_after == 0 &&
              stretched.refusal.find("stretch") != std::string::npos,
          "charts floor: a domain over the stretch limit is refused with its measured p90");
    bool positions = r.mesh.triangles == m.triangles && r.mesh.positions.size() == m.positions.size();
    for (std::size_t i = 0; positions && i < m.positions.size(); ++i)
        positions = r.mesh.positions[i].x == m.positions[i].x && r.mesh.positions[i].y == m.positions[i].y && r.mesh.positions[i].z == m.positions[i].z;
    check(positions, "charts floor: geometry untouched");
    const auto again = generate_uv_charts_floor(m, c, repair_for(c));
    bool same = again.passed == r.passed;
    for (std::size_t t = 0; same && t < m.triangles.size(); ++t) same = same_uv((*again.mesh.corner_uv)[t], (*r.mesh.corner_uv)[t]);
    check(same, "charts floor: deterministic UVs");

    // Page budget: no new tile may open and the charts' own tiles hold no room for the lifted islands.
    UvChartOptions tight = c;
    tight.texture_resolution = 2048;
    UvFloorRepairOptions none = repair_for(tight);
    none.pack.max_new_tiles = 0;
    const auto refused = generate_uv_charts_floor(m, tight, none);
    std::cout << "charts floor refused: tiles " << refused.tiles.size() << ", unplaced " << (refused.repair ? refused.repair->unplaced : 0)
              << ", shortfall " << refused.shortfall_px_cm << " px/cm, refusal '" << refused.refusal << "'\n";
    check(!refused.passed && refused.charts.complete && refused.repair && refused.repair->unplaced > 0 && refused.shortfall_px_cm > 0.0 &&
              refused.under_floor_triangles_after > 0 && !refused.refusal.empty(),
          "charts floor: a layout that cannot reach the floor within the page budget is refused with its shortfall");
    bool threw = false;
    try {
        UvFloorRepairOptions other = repair_for(c);
        other.pack.texture_resolution = 2048;
        generate_uv_charts_floor(m, c, other);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "charts floor: a repair at another resolution is rejected");
}

void test_tile_limit_reported() {
    UvChartOptions o;
    o.max_tiles_per_set = 1;
    const auto r = generate_uv_charts(plane(2.0, 1.0, 20, 10), o);
    check(!r.complete && r.incomplete_reason.find("max_tiles_per_set") != std::string::npos, "tile limit: overflow reported incomplete");
}

} // namespace

int main() {
    try {
        test_cube_one_tile();
        test_padding_respected();
        test_large_plane_two_tiles();
        test_material_domains();
        test_locked_seams();
        test_sleeve_seams();
        test_floor_repair();
        test_region_repair();
        test_determinism_and_floor();
        test_invalid();
        test_degenerate_face();
        test_tile_limit_reported();
        test_charts_floor();
    } catch (const std::exception& e) {
        std::cerr << "unexpected exception: " << e.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "uv_charts_tests passed\n";
    return 0;
}
