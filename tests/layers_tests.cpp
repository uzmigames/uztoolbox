#include "uzasset/layers.hpp"
#include "uzasset/gltf_write.hpp"

#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace uzasset;

namespace {

int failures = 0;
constexpr double kPi = 3.14159265358979323846;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

template <class F>
void expect_invalid(F f, const std::string& what) {
    try {
        f();
        check(false, what + " should throw");
    } catch (const std::invalid_argument&) {
    }
}

// Appends `other` to `m`, labelling its triangles `label` in `labels`.
void append(IndexedMesh& m, std::vector<std::uint32_t>& labels, const IndexedMesh& other, std::uint32_t label) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    m.positions.insert(m.positions.end(), other.positions.begin(), other.positions.end());
    for (const auto& t : other.triangles) {
        m.triangles.push_back({t[0] + base, t[1] + base, t[2] + base});
        m.material_domain.push_back(0);
        labels.push_back(label);
    }
}

// n x n quads over [0, size]^2 at height z.
IndexedMesh plane(int n, double size, double z) {
    IndexedMesh m;
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) m.positions.push_back({size * i / n, size * j / n, z});
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const auto a = static_cast<std::uint32_t>(j * (n + 1) + i), b = a + 1, c = a + static_cast<std::uint32_t>(n + 1), d = c + 1;
            m.triangles.push_back({a, b, d});
            m.triangles.push_back({a, d, c});
        }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

// Closed UV sphere: poles plus (rings - 1) latitude rows of `segments` vertices.
IndexedMesh sphere(double radius, int segments, int rings) {
    IndexedMesh m;
    m.positions.push_back({0, 0, radius});
    for (int r = 1; r < rings; ++r) {
        const double theta = kPi * r / rings;
        for (int s = 0; s < segments; ++s) {
            const double phi = 2.0 * kPi * s / segments;
            m.positions.push_back({radius * std::sin(theta) * std::cos(phi), radius * std::sin(theta) * std::sin(phi), radius * std::cos(theta)});
        }
    }
    m.positions.push_back({0, 0, -radius});
    const auto south = static_cast<std::uint32_t>(m.positions.size() - 1);
    auto at = [&](int r, int s) { return static_cast<std::uint32_t>(1 + (r - 1) * segments + (s % segments)); };
    for (int s = 0; s < segments; ++s) m.triangles.push_back({0, at(1, s), at(1, s + 1)});
    for (int r = 1; r < rings - 1; ++r)
        for (int s = 0; s < segments; ++s) {
            m.triangles.push_back({at(r, s), at(r + 1, s), at(r + 1, s + 1)});
            m.triangles.push_back({at(r, s), at(r + 1, s + 1), at(r, s + 1)});
        }
    for (int s = 0; s < segments; ++s) m.triangles.push_back({south, at(rings - 1, s + 1), at(rings - 1, s)});
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

// Open tube of k flat facets (one row, height h); vertex j at angle (j + phase) * 2 pi / k.
IndexedMesh tube(double radius, int k, double phase, double h) {
    IndexedMesh m;
    for (int j = 0; j < k; ++j) {
        const double a = 2.0 * kPi * (j + phase) / k;
        m.positions.push_back({radius * std::cos(a), radius * std::sin(a), 0.0});
        m.positions.push_back({radius * std::cos(a), radius * std::sin(a), h});
    }
    for (int j = 0; j < k; ++j) {
        const auto b0 = static_cast<std::uint32_t>(2 * j), t0 = b0 + 1, b1 = static_cast<std::uint32_t>(2 * ((j + 1) % k)), t1 = b1 + 1;
        m.triangles.push_back({b0, b1, t1});
        m.triangles.push_back({b0, t1, t0});
    }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

constexpr double kInner = 0.100, kOuter = 0.102, kGap = 0.002, kHeight = 0.05;

// Two tubes 2 mm apart; the inner one rotated half a facet when staggered. Labels: 0 inner, 1 outer.
LayerCandidate two_tubes(int k, bool staggered) {
    LayerCandidate c;
    append(c.mesh, c.labels, tube(kInner, k, staggered ? 0.5 : 0.0, kHeight), 0);
    append(c.mesh, c.labels, tube(kOuter, k, 0.0, kHeight), 1);
    return c;
}

void test_flat_planes_never_cross() {
    IndexedMesh src;
    std::vector<std::uint32_t> labels;
    append(src, labels, plane(24, 0.2, 0.0), 0);
    append(src, labels, plane(24, 0.2, kGap), 1);
    check(labels == triangle_components(src), "plane layers are the source components");
    const auto source_cross = layer_crossings(src, labels);
    check(source_cross.cross_layer_pairs == 0 && source_cross.same_layer_pairs == 0 && !source_cross.incomplete, "source planes do not cross");
    for (double ratio : {0.9, 0.02}) {
        SimplifyOptions o;
        o.target_ratio = ratio;
        o.lock_borders = false;
        const auto low = simplify(src, o).mesh;
        const auto t = transfer_layer_labels(src, labels, low);
        check(t.by_vertices == low.triangles.size() && t.by_nearest == 0, "simplified planes take labels from their vertices");
        const auto cross = layer_crossings(low, t.labels);
        check(cross.cross_layer_pairs == 0 && cross.per_layer_pair.empty(), "flat parallel planes never cross at ratio " + std::to_string(ratio));
        const auto gap = layer_gaps(src, labels, low, t.labels);
        check(gap.thin_samples == gap.samples && gap.samples > 0, "every plane sample is thin");
        check(std::abs(gap.source_min_gap_m - kGap) < 1e-12 && std::abs(gap.low_min_gap_m - kGap) < 1e-12 &&
                  std::abs(gap.worst_ratio - 1.0) < 1e-12 && gap.collapsed_samples == 0,
              "flat planes keep their 2 mm gap exactly");
        std::cout << "planes ratio " << ratio << ": " << low.triangles.size() << " triangles, 0 crossings, gap " << gap.low_min_gap_m << " m\n";
    }
}

void test_tube_crossings_known_answer() {
    // Staggered tubes cross when the outer facet's mid radius R cos(pi / k) drops below r: k <= 15 for 102/100 mm.
    for (int k : {15, 16}) {
        const auto c = two_tubes(k, true);
        const auto r = layer_crossings(c.mesh, c.labels);
        if (k == 15) {
            // Each outer facet crosses two inner facets along a vertical line; two quads split at different heights
            // give three intersecting triangle pairs per line: 15 * 2 * 3 = 90.
            check(r.cross_layer_pairs == 90 && r.same_layer_pairs == 0 && !r.incomplete, "k = 15 staggered tubes cross in 90 pairs");
            check(r.per_layer_pair.size() == 1 && r.per_layer_pair[0].a == 0 && r.per_layer_pair[0].b == 1 && r.per_layer_pair[0].pairs == 90,
                  "the 90 pairs are between layers 0 and 1");
            check(r.per_layer.size() == 2 && r.per_layer[0].pairs == 90 && r.per_layer[1].pairs == 90, "both layers count 90 pairs");
            std::cout << "tubes k=15: " << r.cross_layer_pairs << " crossing pairs (" << r.pairs_tested << " tested)\n";
        } else {
            check(r.cross_layer_pairs == 0 && !r.incomplete, "k = 16 staggered tubes do not cross");
        }
    }
    LayerCrossingOptions tight;
    tight.max_pairs_tested = 1;
    const auto c = two_tubes(15, true);
    const auto capped = layer_crossings(c.mesh, c.labels, tight);
    check(capped.incomplete && capped.pairs_tested == 1, "the pair budget marks crossings incomplete");
}

void test_tube_gap_known_answer() {
    // Aligned tubes: facets are parallel at R cos(pi/k) and r cos(pi/k), so the low gap is 2 mm * cos(pi/k).
    const auto src = two_tubes(240, false);
    const auto low = two_tubes(16, false);
    LayerGapOptions o;
    o.min_ratio = 0.99;
    const auto g = layer_gaps(src.mesh, src.labels, low.mesh, low.labels, o);
    const double expected_low = kGap * std::cos(kPi / 16), expected_source = kGap * std::cos(kPi / 240);
    check(g.thin_samples == g.samples && g.samples > 0, "every tube sample is thin");
    check(std::abs(g.low_min_gap_m - expected_low) < 1e-9, "low gap is 2 mm cos(pi/16)");
    check(std::abs(g.source_min_gap_m - expected_source) < 1e-9, "source gap is 2 mm cos(pi/240)");
    check(g.worst_ratio >= std::cos(kPi / 16) - 1e-9 && g.worst_ratio <= std::cos(kPi / 16) / std::cos(kPi / 240) + 1e-9,
          "worst ratio between cos(pi/16) and cos(pi/16)/cos(pi/240)");
    check(g.collapsed_samples > 0, "ratio 0.981 is a collapse under min_ratio 0.99");
    o.min_ratio = 0.9;
    check(layer_gaps(src.mesh, src.labels, low.mesh, low.labels, o).collapsed_samples == 0, "no collapse under min_ratio 0.9");
    std::cout << "tubes gap: source " << g.source_min_gap_m << " m, low " << g.low_min_gap_m << " m, worst ratio " << g.worst_ratio << '\n';

    // Nearest-triangle label fallback for a low that is not a vertex subset: exact while deviation < half the gap.
    const auto fine = two_tubes(64, false);
    const auto t = transfer_layer_labels(src.mesh, src.labels, fine.mesh);
    check(t.by_nearest == fine.mesh.triangles.size() && t.labels == fine.labels, "nearest fallback labels a k = 64 low correctly");
    check(t.nearest_max_distance_m > 0.0 && t.nearest_max_distance_m < 0.001,
          "nearest fallback reach is under half the 2 mm gap (" + std::to_string(t.nearest_max_distance_m) + " m)");
}

void test_search_known_threshold() {
    const auto src = two_tubes(240, true);
    auto candidate = [](std::size_t target) { return two_tubes(static_cast<int>(target / 4), true); };
    LayerSearchOptions o;
    o.min_triangles = 12;
    o.samples_per_layer = 2000;
    const auto r = search_layer_safe_count(src.mesh, src.labels, candidate, o);
    check(r.found && r.best_target == 64 && r.best_triangles == 64 && r.consistent, "crossing-only search finds 64 triangles (k = 16)");
    bool bracket = false;
    for (const auto& p : r.curve) bracket = bracket || (p.target_triangles == 63 && !p.passes && p.cross_layer_pairs == 90);
    check(bracket, "the curve holds the failing neighbour 63 (k = 15, 90 crossings)");
    std::cout << "search (crossings): best " << r.best_target << " after " << r.curve.size() << " evaluations\n";

    // Measured error bound: per-layer max distance is about R (1 - cos(pi/k)); 1.32 mm needs k >= 20.
    o.max_error_m = 0.00132;
    const auto e = search_layer_safe_count(src.mesh, src.labels, candidate, o);
    check(e.found && e.best_target == 80 && e.consistent, "error-bounded search finds 80 triangles (k = 20)");
    for (const auto& p : e.curve) {
        if (p.target_triangles == 79) check(!p.passes && p.cross_layer_pairs == 0 && p.error_max_m > 0.00132, "k = 19 fails on error only");
        if (p.target_triangles == 80) check(p.passes && std::abs(p.error_max_m - kOuter * (1 - std::cos(kPi / 20))) < 2e-5, "k = 20 error near the sagitta");
    }
    std::cout << "search (crossings + 1.32 mm): best " << e.best_target << '\n';
    for (const auto& p : e.curve)
        std::cout << "  target " << p.target_triangles << " triangles " << p.result_triangles << " crossings " << p.cross_layer_pairs
                  << " error max " << p.error_max_m << " p95 " << p.error_p95_m << (p.passes ? " pass" : " fail") << '\n';

    auto failing_source = [](std::size_t target) { return two_tubes(target == 960 ? 15 : static_cast<int>(target / 4), true); };
    check(!search_layer_safe_count(src.mesh, src.labels, failing_source, o).found, "a failing source count ends the search unfound");
}

void test_sphere_decimation() {
    // Two closed shells 2 mm apart (102 / 100 mm): hard decimation pushes one through the other, gentle does not.
    IndexedMesh src;
    std::vector<std::uint32_t> labels;
    append(src, labels, sphere(kInner, 64, 32), 0);
    append(src, labels, sphere(kOuter, 64, 32), 1);
    check(layer_crossings(src, labels).cross_layer_pairs == 0, "source spheres do not cross");
    SimplifyOptions so;
    for (double ratio : {0.9, 0.02}) {
        so.target_ratio = ratio;
        const auto low = simplify(src, so).mesh;
        const auto t = transfer_layer_labels(src, labels, low);
        check(t.by_nearest == 0, "simplified spheres label by vertices");
        const auto cross = layer_crossings(low, t.labels);
        const auto gap = layer_gaps(src, labels, low, t.labels);
        const auto sil = silhouette_difference(src, low);
        if (ratio == 0.9)
            check(cross.cross_layer_pairs == 0 && gap.collapsed_samples == 0, "gentle decimation keeps the shells apart");
        else
            check(cross.cross_layer_pairs > 0 && gap.collapsed_samples > 0 && gap.worst_ratio < 0.1, "hard decimation crosses the shells");
        check(sil.views.size() == 7 && sil.max_relative_difference > 0.0, "decimated sphere silhouettes differ");
        std::cout << "spheres ratio " << ratio << ": " << low.triangles.size() << " triangles, " << cross.cross_layer_pairs
                  << " crossing pairs, low min gap " << gap.low_min_gap_m << " m, collapsed " << gap.collapsed_samples << '/' << gap.thin_samples
                  << ", silhouette max relative " << sil.max_relative_difference << '\n';
    }
    LayerSearchOptions o;
    o.min_triangles = 16;
    o.samples_per_layer = 2000;
    const auto r = search_decimation(src, labels, so, o);
    check(r.found && r.best_target < src.triangles.size(), "decimation search finds a crossing-free count");
    bool neighbour_fails = r.best_target == o.min_triangles;
    for (const auto& p : r.curve) {
        if (p.target_triangles == r.best_target) check(p.passes && p.cross_layer_pairs == 0, "best target passes");
        if (p.target_triangles + 1 == r.best_target && !p.passes) neighbour_fails = true;
    }
    check(neighbour_fails, "the target just below the best fails");
    std::cout << "sphere search: best " << r.best_target << " (" << r.best_triangles << " triangles), consistent " << r.consistent << '\n';
    for (const auto& p : r.curve)
        std::cout << "  target " << p.target_triangles << " triangles " << p.result_triangles << " crossings " << p.cross_layer_pairs
                  << " error max " << p.error_max_m << (p.passes ? " pass" : " fail") << '\n';
}

void test_silhouette_known_answer() {
    const auto a = plane(4, 1.0, 0.0);
    const auto same = silhouette_difference(a, a);
    check(same.views.size() == 7 && same.max_relative_difference == 0.0 && same.max_difference_area_m2 == 0.0, "identical meshes differ by 0");
    const auto s = sphere(0.1, 32, 16);
    check(silhouette_difference(s, s).max_difference_area_m2 == 0.0, "identical spheres differ by 0 in every view");
    IndexedMesh b = a;
    for (auto& p : b.positions) p.x += 0.25;
    SilhouetteOptions o;
    o.views = {{0, 0, 2}};
    o.resolution = 500;
    const auto r = silhouette_difference(a, b, o);
    const auto& v = r.views[0];
    check(v.difference_pixels == 80000 && v.source_pixels == 160000 && v.low_pixels == 160000, "shift 0.25 m: 80000 of 160000 pixels differ");
    check(std::abs(v.difference_area_m2 - 0.5) < 1e-9 && std::abs(v.source_area_m2 - 1.0) < 1e-9 && std::abs(v.relative_difference - 0.5) < 1e-12,
          "shift 0.25 m of a 1 m square: symmetric difference 0.5 m2");
    std::cout << "silhouette shift: " << v.difference_area_m2 << " m2 over " << v.width << "x" << v.height << " pixels\n";
}

bool is2(const std::vector<std::uint8_t>& rgb, std::size_t i, const std::array<std::uint8_t, 3>& c) {
    return rgb[i] == c[0] && rgb[i + 1] == c[1] && rgb[i + 2] == c[2];
}

void test_silhouette_preview_known_answer() {
    const auto a = plane(4, 1.0, 0.0);
    IndexedMesh b = a;
    for (auto& p : b.positions) p.x += 0.25;
    SilhouetteOptions o;
    o.views = {{0, 0, 2}};
    o.resolution = 500;
    expect_invalid([&] { silhouette_preview_rgb(silhouette_difference(a, b, o).views[0]); }, "preview without kept masks");
    o.keep_masks = true;
    const auto r = silhouette_difference(a, b, o);
    const auto& v = r.views[0];
    check(v.source_mask.size() == static_cast<std::size_t>(v.width) * v.height && v.low_mask.size() == v.source_mask.size(),
          "kept masks cover the view");
    const auto rgb = silhouette_preview_rgb(v);
    std::size_t both = 0, source_only = 0, low_only = 0, empty = 0;
    auto is = [&](std::size_t i, const std::array<std::uint8_t, 3>& c) { return rgb[i] == c[0] && rgb[i + 1] == c[1] && rgb[i + 2] == c[2]; };
    for (std::size_t i = 0; i < rgb.size(); i += 3) {
        if (is(i, kPreviewBoth)) ++both;
        else if (is(i, kPreviewSourceOnly)) ++source_only;
        else if (is(i, kPreviewLowOnly)) ++low_only;
        else if (is(i, {0, 0, 0})) ++empty;
    }
    check(both == 120000 && source_only == 40000 && low_only == 40000 && empty == 0,
          "preview colours: 120000 both, 40000 lost (source only), 40000 added (low only)");
    check(source_only + both == v.source_pixels && low_only + both == v.low_pixels && source_only + low_only == v.difference_pixels,
          "preview colours agree with the measured counts");
    const std::size_t row = 3 * static_cast<std::size_t>(v.width);
    check(is(0, kPreviewSourceOnly) && is(row - 3, kPreviewLowOnly), "the lost strip is left (low x), the added strip right");
    const std::string png = silhouette_preview_png(v);
    const PngInfo info = inspect_png(png);
    check(info.width == v.width && info.height == v.height && info.bit_depth == 8 && info.color_type == 2, "preview PNG decodes as 8-bit RGB of the view size");
    check(silhouette_preview_png(silhouette_difference(a, b, o).views[0]) == png, "preview PNG bytes are deterministic");
    // Row order: a mesh only in the upper half of the image lands in the top PNG rows.
    IndexedMesh top = a;
    for (auto& p : top.positions) p.y = 0.5 + 0.5 * p.y;
    o.resolution = 64;
    const auto t = silhouette_difference(a, top, o).views[0];
    const auto trgb = silhouette_preview_rgb(t);
    const std::size_t last_row = 3 * static_cast<std::size_t>(t.width) * (t.height - 1);
    check(is2(trgb, 0, kPreviewBoth) && is2(trgb, last_row, kPreviewSourceOnly), "image v up is PNG row up");
}

void test_transfer_float_positions_scale() {
    // Positions read from glTF floats have zero low mantissa bits; the transfer's position hash must still spread them
    // (regression: one hash bucket made a 652k-triangle Meshy high quadratic). 300 x 300 quads, float-rounded.
    IndexedMesh m = plane(300, 1.0, 0.0);
    for (auto& p : m.positions) p = {static_cast<float>(p.x * 0.731), static_cast<float>(p.y * 1.37), static_cast<float>(0.25)};
    const std::vector<std::uint32_t> labels(m.triangles.size(), 7);
    const auto start = std::chrono::steady_clock::now();
    const LayerLabels r = transfer_layer_labels(m, labels, m);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    check(r.by_vertices == m.triangles.size() && r.by_nearest == 0 && r.nearest_max_distance_m == 0.0,
          "every float-position triangle is carried by its vertices");
    check(seconds < 10.0, "180k-triangle float-position transfer in under 10 s (" + std::to_string(seconds) + " s)");
    std::cout << "float-position transfer: " << m.triangles.size() << " triangles in " << seconds << " s\n";
}

void test_invalid_input() {
    const auto c = two_tubes(16, true);
    std::vector<std::uint32_t> short_labels(c.labels.begin(), c.labels.end() - 1);
    expect_invalid([&] { layer_crossings(c.mesh, short_labels); }, "label count mismatch");
    expect_invalid([&] { layer_crossings(c.mesh, c.labels, LayerCrossingOptions{0}); }, "zero pair budget");
    IndexedMesh bad = c.mesh;
    bad.triangles[0][0] = 9999;
    expect_invalid([&] { layer_crossings(bad, c.labels); }, "index out of range");
    bad = c.mesh;
    bad.positions[0].x = std::nan("");
    expect_invalid([&] { silhouette_difference(bad, c.mesh); }, "nonfinite position");
    expect_invalid([&] { transfer_layer_labels(IndexedMesh{}, {}, c.mesh); }, "empty source");
    LayerGapOptions g;
    g.min_ratio = 0.0;
    expect_invalid([&] { layer_gaps(c.mesh, c.labels, c.mesh, c.labels, g); }, "min_ratio 0");
    g = {};
    g.max_source_gap_m = 0.0;
    expect_invalid([&] { layer_gaps(c.mesh, c.labels, c.mesh, c.labels, g); }, "max_source_gap 0");
    auto cand = [&](std::size_t) { return c; };
    LayerSearchOptions s;
    s.min_triangles = 0;
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, cand, s); }, "min_triangles 0");
    s.min_triangles = c.mesh.triangles.size();
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, cand, s); }, "min_triangles at the source count");
    s = {};
    s.tolerance_triangles = 0;
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, cand, s); }, "tolerance 0");
    s = {};
    s.max_error_m = 0.0;
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, cand, s); }, "max_error 0");
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, LayerCandidateFn{}, LayerSearchOptions{}); }, "missing candidate");
    auto wrong = [&](std::size_t) { return LayerCandidate{c.mesh, short_labels}; };
    expect_invalid([&] { search_layer_safe_count(c.mesh, c.labels, wrong, LayerSearchOptions{}); }, "candidate label mismatch");
    SilhouetteOptions so;
    so.resolution = 8;
    expect_invalid([&] { silhouette_difference(c.mesh, c.mesh, so); }, "resolution 8");
    so = {};
    so.views = {{0, 0, 0}};
    expect_invalid([&] { silhouette_difference(c.mesh, c.mesh, so); }, "zero view");
    expect_invalid([&] { silhouette_difference(IndexedMesh{}, c.mesh); }, "empty silhouette mesh");
}

} // namespace

int main() {
    test_flat_planes_never_cross();
    test_tube_crossings_known_answer();
    test_tube_gap_known_answer();
    test_search_known_threshold();
    test_sphere_decimation();
    test_silhouette_known_answer();
    test_silhouette_preview_known_answer();
    test_transfer_float_positions_scale();
    test_invalid_input();
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "layers_tests: all passed\n";
    return 0;
}
