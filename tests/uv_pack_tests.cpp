#include "uzasset/uv_pack.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace uzasset::uv;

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

using Point = std::array<double, 2>;
using Corners = std::array<Point, 3>;

// The same on every machine, unlike the distributions of the standard library.
struct Random {
    std::uint64_t state;
    double next(double low, double high) {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return low + (high - low) * static_cast<double>(state >> 40) / static_cast<double>(1u << 24);
    }
};

void quad(std::vector<PackTriangle>& out, double x0, double y0, double x1, double y1, std::uint32_t source = 0) {
    out.push_back({{{{x0, y0}, {x1, y0}, {x1, y1}}}, source});
    out.push_back({{{{x0, y0}, {x1, y1}, {x0, y1}}}, source});
}

Point moved(const Point& p, const PackPlacement& m) {
    Point q{p[0] * m.scale, p[1] * m.scale};
    for (int i = 0; i < m.quarter_turns; ++i) q = {-q[1], q[0]};
    return {q[0] + m.dx, q[1] + m.dy};
}

Corners placed(const PackTriangle& t, const PackPlacement& m) { return {moved(t.uv[0], m), moved(t.uv[1], m), moved(t.uv[2], m)}; }

// Does the triangle touch the inside of the texel? By separating axes, another way than that of the packer.
bool touches(const Corners& t, int x, int y) {
    constexpr double slack = 1e-7;
    for (int a = 0; a < 2; ++a) {
        const double low = std::min({t[0][a], t[1][a], t[2][a]}), high = std::max({t[0][a], t[1][a], t[2][a]});
        const double cell = a ? y : x;
        if (high <= cell + slack || low >= cell + 1.0 - slack) return false;
    }
    for (int i = 0; i < 3; ++i) {
        const Point& p = t[i];
        const Point& q = t[(i + 1) % 3];
        const double length = std::hypot(q[0] - p[0], q[1] - p[1]);
        if (length < 1e-12) continue;
        const double nx = -(q[1] - p[1]) / length, ny = (q[0] - p[0]) / length;
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (const Point& r : t) {
            const double d = (r[0] - p[0]) * nx + (r[1] - p[1]) * ny;
            low = std::min(low, d);
            high = std::max(high, d);
        }
        const double middle = (x + 0.5 - p[0]) * nx + (y + 0.5 - p[1]) * ny, half = 0.5 * (std::abs(nx) + std::abs(ny));
        if (high <= middle - half + slack || low >= middle + half - slack) return false;
    }
    return true;
}

// Rasters the packed sheet and proves that no texel has two clusters, that the gutter is free, and the border too.
void check_sheet(const std::vector<PackTriangle>& triangles, const PackResult& r, const PackOptions& o, const std::string& what) {
    const int n = static_cast<int>(o.sheet), gutter = static_cast<int>(o.gutter);
    std::vector<int> owner(static_cast<std::size_t>(n) * n, -1);
    bool inside = true, single = true;
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        const int cluster = static_cast<int>(r.cluster_of_triangle[t]);
        const Corners q = placed(triangles[t], r.placement[cluster]);
        for (const Point& p : q)
            for (const double v : p) inside = inside && v >= gutter * 0.5 - 1e-6 && v <= n - gutter * 0.5 + 1e-6;
        if (!inside) break;
        const int x0 = static_cast<int>(std::floor(std::min({q[0][0], q[1][0], q[2][0]}))), x1 = static_cast<int>(std::ceil(std::max({q[0][0], q[1][0], q[2][0]})));
        const int y0 = static_cast<int>(std::floor(std::min({q[0][1], q[1][1], q[2][1]}))), y1 = static_cast<int>(std::ceil(std::max({q[0][1], q[1][1], q[2][1]})));
        for (int y = std::max(0, y0); y < std::min(n, y1); ++y)
            for (int x = std::max(0, x0); x < std::min(n, x1); ++x) {
                int& here = owner[static_cast<std::size_t>(y) * n + x];
                if (here == cluster || !touches(q, x, y)) continue;
                single = single && here == -1;
                here = cluster;
            }
    }
    check(inside, what + ": half a gutter is free at the border");
    check(single, what + ": no texel has two clusters");
    std::vector<std::array<int, 2>> disc;
    for (int dy = 0; dy <= gutter; ++dy)
        for (int dx = -gutter; dx <= gutter; ++dx)
            if (std::hypot(std::max(std::abs(dx) - 1, 0), std::max(dy - 1, 0)) < gutter) disc.push_back({dx, dy});
    bool apart = true;
    std::size_t covered = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const int here = owner[static_cast<std::size_t>(y) * n + x];
            if (here < 0) continue;
            ++covered;
            for (const auto& [dx, dy] : disc) {
                if (x + dx < 0 || x + dx >= n || y + dy >= n) continue;
                const int there = owner[static_cast<std::size_t>(y + dy) * n + x + dx];
                if (there >= 0 && there != here) apart = false;
            }
        }
    check(apart, what + ": the gutter between two clusters is free");
    check(std::abs(static_cast<double>(covered) / (static_cast<double>(n) * n) - r.fill) < 0.002, what + ": the fill is the share of touched texels");
}

bool same_bytes(const PackResult& a, const PackResult& b) {
    const auto bits = [](double v) { return std::bit_cast<std::uint64_t>(v); };
    if (a.cluster_of_triangle != b.cluster_of_triangle || a.placement.size() != b.placement.size() || a.source_scale.size() != b.source_scale.size() || bits(a.fill) != bits(b.fill)) return false;
    for (std::size_t i = 0; i < a.placement.size(); ++i) {
        const PackPlacement &p = a.placement[i], &q = b.placement[i];
        if (bits(p.scale) != bits(q.scale) || p.quarter_turns != q.quarter_turns || bits(p.dx) != bits(q.dx) || bits(p.dy) != bits(q.dy)) return false;
    }
    for (std::size_t i = 0; i < a.source_scale.size(); ++i)
        if (bits(a.source_scale[i]) != bits(b.source_scale[i])) return false;
    return true;
}

template <class Error>
std::string refusal(const std::vector<PackTriangle>& t, const std::vector<PackSource>& s, const PackOptions& o) {
    try {
        pack_clusters(t, s, o);
    } catch (const Error& e) {
        return e.what();
    } catch (...) {
    }
    return {};
}

// Fans with a random outline: islands that are not convex, one next to the other on a grid of the old sheet.
void islands(std::vector<PackTriangle>& out, Random& random, int per_side, double pitch, std::uint32_t source) {
    for (int gy = 0; gy < per_side; ++gy)
        for (int gx = 0; gx < per_side; ++gx) {
            const Point c{(gx + 0.5) * pitch, (gy + 0.5) * pitch};
            std::vector<Point> rim;
            const double sx = random.next(0.2, 1.0), sy = random.next(0.2, 1.0);
            for (int i = 0; i < 24; ++i) {
                const double r = random.next(0.2, 0.48) * pitch, a = i * 3.14159265358979 / 12.0;
                rim.push_back({c[0] + r * sx * std::cos(a), c[1] + r * sy * std::sin(a)});
            }
            for (int i = 0; i < 24; ++i) out.push_back({{c, rim[i], rim[(i + 1) % 24]}, source});
        }
}

void test_clusters() {
    std::vector<PackTriangle> t;
    quad(t, 0, 0, 100, 100);            // 0, 1: level 0
    quad(t, 200, 0, 300, 100);          // 2, 3: an island of its own
    quad(t, 10, 10, 60, 60);            // 4, 5: another level, no shared point, inside the first
    quad(t, 100, 100, 150, 150);        // 6, 7: shares one point with the first
    quad(t, 0, 0, 100, 100, 1);         // 8, 9: the same place in another source
    quad(t, 300.001, 0, 350, 100);      // 10, 11: the same points as the second, but for the rounding
    quad(t, 400, 0, 450, 50);           // 12, 13
    quad(t, 450, 10, 500, 40);          // 14, 15: only touches the one before
    t.push_back({{{{100, 20}, {0, 90}, {0, 90}}}, 0});       // 16: no area, crosses the first
    t.push_back({{{{420, 10}, {425, 10}, {430, 10}}}, 0});   // 17: no area, inside 12
    t.push_back({{{{600, 600}, {600, 600}, {600, 600}}}, 0});  // 18: a lone point
    const auto r = pack_clusters(t, std::vector<PackSource>{{10}, {10}}, {1024, 8, 1});
    const std::vector<std::uint32_t> expected{0, 0, 1, 1, 0, 0, 0, 0, 2, 2, 1, 1, 3, 3, 4, 4, 0, 3, 5};
    check(r.cluster_of_triangle == expected, "points and overlaps make the clusters, sources and touching edges do not");
    check(r.placement.size() == 6, "six clusters");
    check(r.source_scale == std::vector<double>{1.0, 1.0}, "what fits as it is keeps its size");
    bool whole = true;
    for (const auto& p : r.placement) whole = whole && p.dx == std::floor(p.dx) && p.dy == std::floor(p.dy) && p.scale == 1.0;
    check(whole, "at scale 1 the texels move by whole texels");
    check_sheet(t, r, {1024, 8, 1}, "clusters");
}

void test_mirrored_halves_share() {
    std::vector<PackTriangle> t;
    t.push_back({{{{0, 0}, {50, 0}, {0, 80}}}, 0});
    t.push_back({{{{0, 80}, {50, 0}, {0, 0}}}, 0});  // the mirrored side on the same texels
    t.push_back({{{{5, 5}, {5, 40}, {25, 5}}}, 0});  // mirrored, inside, without a shared point
    const auto r = pack_clusters(t, std::vector<PackSource>{{3}}, {256, 4, 1});
    check(r.placement.size() == 1, "mirrored triangles on the same texels are one cluster");
    check_sheet(t, r, {256, 4, 1}, "mirrored");
}

void test_scales() {
    std::vector<PackTriangle> t;
    Random random{7};
    islands(t, random, 6, 170, 0);
    islands(t, random, 6, 170, 1);
    islands(t, random, 6, 170, 2);
    const std::vector<PackSource> sources{{10}, {40}, {40, 2.0}, {5}};
    const PackOptions o{640, 8, 2};
    const auto r = pack_clusters(t, sources, o);
    check(r.source_scale.size() == 4 && r.source_scale[3] == 0.0, "a source without triangles has scale 0");
    const double k = r.source_scale[1] * 40;
    check(std::abs(r.source_scale[2] * 20 - k) < 1e-9, "the weight doubles the density");
    check(std::abs(r.source_scale[0] - std::min(k / 10, 1.0)) < 1e-12, "the same density, but never more texels than the source has");
    bool one = true;
    for (std::size_t i = 0; i < t.size(); ++i) one = one && r.placement[r.cluster_of_triangle[i]].scale == r.source_scale[t[i].source];
    check(one, "every cluster has the scale of its source");
    check(r.placement.size() == 108, "108 islands are 108 clusters");
    check_sheet(t, r, o, "scales");
}

void test_many_and_threads() {
    std::vector<PackTriangle> t;
    Random random{42};
    islands(t, random, 4, 400, 0);
    islands(t, random, 9, 128, 1);
    islands(t, random, 14, 60, 2);
    const std::vector<PackSource> sources{{12}, {15}, {45}};
    for (const std::uint32_t gutter : {0u, 5u, 16u}) {
        const PackOptions o{1024, gutter, 1};
        const auto r = pack_clusters(t, sources, o);
        check_sheet(t, r, o, "random islands, gutter " + std::to_string(gutter));
        check(r.fill > (gutter == 16 ? 0.35 : 0.45), "random islands fill the sheet: " + std::to_string(r.fill));
        if (gutter != 5) continue;
        for (const unsigned threads : {1u, 2u, 3u, 8u, 0u})
            check(same_bytes(r, pack_clusters(t, sources, {1024, gutter, threads})), "the same bytes with threads " + std::to_string(threads));
    }
    const PackOptions large{4096, 16, 2};  // cells of two texels
    check_sheet(t, pack_clusters(t, sources, large), large, "sheet of 4096");
}

void test_whole_sheet() {
    // One island as large as its old sheet, at negative coordinates: the border alone makes it smaller.
    std::vector<PackTriangle> t;
    quad(t, -512, -512, 0, 0);
    const PackOptions o{512, 16, 2};
    const auto r = pack_clusters(t, std::vector<PackSource>{{10}}, o);
    check(r.source_scale[0] > 0.96 && r.source_scale[0] <= 496.0 / 512.0, "a full sheet shrinks by the border only");
    check_sheet(t, r, o, "whole sheet");
}

void test_hole_is_used() {
    // A frame with a hole: the square of the other source goes into it.
    std::vector<PackTriangle> t;
    quad(t, 0, 0, 480, 60);
    quad(t, 0, 420, 480, 480);
    quad(t, 0, 60, 60, 420);
    quad(t, 420, 60, 480, 420);
    quad(t, 0, 0, 300, 300, 1);
    const PackOptions o{512, 8, 1};
    const auto r = pack_clusters(t, std::vector<PackSource>{{10}, {10}}, o);
    check(r.placement.size() == 2 && r.source_scale[0] == 1.0, "a hole takes another cluster");
    check_sheet(t, r, o, "hole");
}

void test_refusals() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<PackTriangle> t;
    quad(t, 0, 0, 100, 100);
    const std::vector<PackSource> s{{10}};
    using Bad = std::invalid_argument;
    check(!refusal<Bad>({}, s, {}).empty(), "no triangles are refused");
    check(!refusal<Bad>(t, {}, {}).empty(), "a source that is not there is refused");
    check(!refusal<Bad>(t, {{0}}, {}).empty() && !refusal<Bad>(t, {{nan}}, {}).empty() && !refusal<Bad>(t, {{10, -1}}, {}).empty(),
          "a density or weight that is not positive is refused");
    check(!refusal<Bad>(t, s, {0, 0, 1}).empty() && !refusal<Bad>(t, s, {1023, 8, 1}).empty() && !refusal<Bad>(t, s, {1024, 300, 1}).empty(),
          "a wrong sheet or gutter is refused");
    auto broken = t;
    broken[1].uv[2][0] = nan;
    check(!refusal<Bad>(broken, s, {}).empty(), "a UV that is not finite is refused");
    std::vector<PackTriangle> many;
    for (int i = 0; i < 400; ++i) quad(many, i * 10, 0, i * 10 + 5, 5);
    const std::string why = refusal<std::runtime_error>(many, s, {128, 32, 2});
    check(why.find("400 clusters") != std::string::npos && why.find("gutter of 32") != std::string::npos && why.find("sheet of 128") != std::string::npos,
          "too many clusters for the gutter: the reason has the numbers");
}

} // namespace

int main() {
    test_clusters();
    test_mirrored_halves_share();
    test_scales();
    test_many_and_threads();
    test_whole_sheet();
    test_hole_is_used();
    test_refusals();
    if (failures) {
        std::cerr << failures << " of " << checks << " check(s) failed\n";
        return 1;
    }
    std::cout << "uv_pack_tests passed (" << checks << " checks)\n";
    return 0;
}
