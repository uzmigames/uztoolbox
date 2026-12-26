// audit_uv on sheets whose answers are known: four squares of 0.1 m, each 1/4 of the tile wide, 1/8 apart and from the border.
#include "uzasset/uv_audit.hpp"

#include <cmath>
#include <functional>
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

bool near(double a, double b) { return std::abs(a - b) <= 1e-9 * std::max(1.0, std::abs(b)); }

IndexedMesh sheet() {
    IndexedMesh m;
    m.corner_uv.emplace();
    for (int k = 0; k < 4; ++k) {
        const double x = k % 2, y = k / 2, u = 0.125 + 0.5 * x, v = 0.125 + 0.5 * y;
        const auto b = static_cast<std::uint32_t>(m.positions.size());
        for (const Vec2 c : {Vec2{0, 0}, Vec2{1, 0}, Vec2{1, 1}, Vec2{0, 1}}) m.positions.push_back({x + c.x / 10, y + c.y / 10, 0});
        const Vec2 p{u, v}, q{u + 0.25, v}, r{u + 0.25, v + 0.25}, s{u, v + 0.25};
        m.triangles.push_back({b, b + 1, b + 2});
        m.triangles.push_back({b, b + 2, b + 3});
        m.corner_uv->push_back({p, q, r});
        m.corner_uv->push_back({p, r, s});
    }
    return m;
}

void move(IndexedMesh& m, std::size_t island, double u, double v) {
    for (std::size_t t = island * 2; t < island * 2 + 2; ++t)
        for (Vec2& c : (*m.corner_uv)[t]) c = {c.x + u, c.y + v};
}

UvAudit changed(const std::function<void(IndexedMesh&)>& change, double floor = 50) {
    IndexedMesh m = sheet();
    change(m);
    return audit_uv(m, 1024, floor);
}

void test_good() {
    const UvAudit a = changed([](IndexedMesh&) {});
    check(a.pass, "a good sheet passes");
    check(a.island_triangles == std::vector<std::size_t>{2, 2, 2, 2}, "four islands of two triangles");
    check(near(a.island_gap_px, 256) && near(a.tile_border_px, 128) && near(a.occupancy, 0.25), "gap, border, occupancy");
    // 256 px over 10 cm.
    check(near((*a.density)[0], 25.6) && near((*a.density)[2], 25.6) && near(*a.global_density, 25.6), "density");
    check(near((*a.anisotropy)[3], 1) && near(*a.over_twice_stretched, 0), "no stretch");
    check(near(*a.under_floor, 1) && near(*changed([](IndexedMesh&) {}, 20).under_floor, 0), "the share below the floor");
    check(!audit_uv(sheet(), 1024).under_floor, "without a floor nothing is said about it");
    check(a.uv_sha256.size() == 64 && a.uv_sha256 != a.geometry_sha256, "two hashes");
    check(changed([](IndexedMesh& m) { move(m, 0, 0.01, 0); }).geometry_sha256 == a.geometry_sha256, "the UV is not in the hash of the geometry");
}

void test_overlap() {
    UvAudit a = changed([](IndexedMesh& m) { move(m, 0, 0.375, 0); });
    check(!a.pass && near(a.overlap_area, 0.125 * 0.25) && near(a.island_gap_px, 0), "half a square over its neighbour");
    a = changed([](IndexedMesh& m) { move(m, 0, 0.5, 0); });
    check(!a.pass && a.overlaps.size() == 2 && a.overlaps[0].first == 0 && a.overlaps[0].second == 2 && near(a.overlap_area, 0.0625), "in the same place");
    a = changed([](IndexedMesh& m) { move(m, 0, 0.25, 0); });
    check(!a.pass && a.overlaps.empty() && near(a.island_gap_px, 0), "side by side they do not overlap, only the gap fails");
    a = changed([](IndexedMesh& m) { (*m.corner_uv)[1][2] = {0.35, 0.15}; });
    check(!a.pass && a.overlaps.size() == 1 && a.flipped == 1 && a.island_triangles.size() == 4, "a fold between neighbours");
}

void test_faults() {
    UvAudit a = changed([](IndexedMesh& m) {
        for (std::size_t t : {0, 1})
            for (Vec2& c : (*m.corner_uv)[t]) c.x = 0.5 - c.x;
    });
    check(!a.pass && a.flipped == 2 && a.overlaps.empty(), "a mirrored island");
    a = changed([](IndexedMesh& m) { move(m, 0, 0.25 - 15.0 / 1024, 0); });
    check(!a.pass && near(a.island_gap_px, 15), "15 px between two islands are too few");
    check(changed([](IndexedMesh& m) { move(m, 0, 0.25 - 16.0 / 1024, 0); }).pass, "16 px are enough");
    a = changed([](IndexedMesh& m) { move(m, 0, 7.0 / 1024 - 0.125, 0); });
    check(!a.pass && near(a.tile_border_px, 7) && !a.outside, "7 px to the border");
    a = changed([](IndexedMesh& m) { move(m, 0, -0.25, 0); });
    check(!a.pass && a.outside == 2 && near(a.tile_border_px, -128), "outside the tile");
    a = changed([](IndexedMesh& m) { (*m.corner_uv)[7] = {Vec2{0.7, 0.7}, Vec2{0.7, 0.7}, Vec2{0.7, 0.7}}; });
    check(!a.pass && a.zero_area == 1 && a.island_triangles == std::vector<std::size_t>{1, 1, 2, 2, 2}, "a face without area in the UV");
    a = changed([](IndexedMesh& m) { m.positions[2] = m.positions[0]; });
    check(a.pass && near(*a.global_density, 25.6 * std::sqrt(8.0 / 6.0)), "faces without area in space have no stretch and no density");
    a = changed([](IndexedMesh& m) {
        for (Vec3& p : m.positions) p.x *= 1.5;
    });
    check(!a.pass && near((*a.anisotropy)[1], 1.5) && near(*a.over_twice_stretched, 0), "stretch of 1.5");
    a = changed([](IndexedMesh& m) {
        for (Vec3& p : m.positions) p = {0, 0, 0};
    });
    check(!a.pass && !a.anisotropy && !a.density && !a.global_density, "no area in space at all: nothing measured, not passed");
}

void test_percentiles() {
    // One of the four squares is stretched by 3: a quarter of the triangles, half of the surface.
    const UvAudit a = changed([](IndexedMesh& m) {
        for (std::size_t v = 4; v < 8; ++v) m.positions[v].x = 1 + (m.positions[v].x - 1) * 3;
    });
    check(near((*a.anisotropy)[0], 1) && near((*a.anisotropy)[1], 3) && near(*a.over_twice_stretched, 0.5), "percentiles go by surface");
}

void test_islands() {
    // Three faces at one edge with the same UV hang together; the same edge with another UV does not.
    IndexedMesh m = sheet();
    m.positions.push_back({0, 0, 1});
    m.triangles.push_back({0, 2, 16});
    m.corner_uv->push_back({(*m.corner_uv)[0][0], (*m.corner_uv)[0][2], Vec2{0.1, 0.4}});
    check(audit_uv(m, 1024).island_triangles == std::vector<std::size_t>{2, 2, 2, 3}, "a third face at an edge");
    m.corner_uv->back()[0].x += 2e-6;
    check(audit_uv(m, 1024).island_triangles == std::vector<std::size_t>{1, 2, 2, 2, 2}, "two millionths apart it is a seam");
    m = sheet();
    m.triangles.resize(2);
    m.corner_uv->resize(2);
    check(near(audit_uv(m, 1024).island_gap_px, 1024), "one island alone has the whole side");
}

void refused(const std::function<void(IndexedMesh&)>& change, const std::string& what) {
    try {
        changed(change);
        check(false, what);
    } catch (const std::invalid_argument&) {
        check(true, what);
    }
}

void test_refusals() {
    refused([](IndexedMesh& m) { m.corner_uv.reset(); }, "no UV");
    refused([](IndexedMesh& m) { m.triangles.clear(); m.corner_uv->clear(); }, "no triangles");
    refused([](IndexedMesh& m) { m.triangles[0][1] = 99; }, "index out of range");
    refused([](IndexedMesh& m) { (*m.corner_uv)[0][0].x = std::numeric_limits<double>::quiet_NaN(); }, "UV that is no number");
    refused([](IndexedMesh& m) { m.positions[0].x = std::numeric_limits<double>::infinity(); }, "position without end");
}

} // namespace

int main() {
    test_good();
    test_overlap();
    test_faults();
    test_percentiles();
    test_islands();
    test_refusals();
    if (failures) {
        std::cerr << failures << " of " << checks << " check(s) failed\n";
        return 1;
    }
    std::cout << "uv_audit_tests passed (" << checks << " checks)\n";
    return 0;
}
