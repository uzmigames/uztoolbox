#include "uzasset/indexed_mesh.hpp"

#include <chrono>
#include <iostream>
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

Triangle tri(Vec3 a, Vec3 b, Vec3 c, std::uint32_t material = 0) {
    Triangle t;
    t.positions = {a, b, c};
    t.uv = std::array<Vec2, 3>{Vec2{0, 0}, Vec2{1, 0}, Vec2{0, 1}};
    t.material_domain = material;
    return t;
}

// Two triangles of a unit square sharing the diagonal (0,0,0)-(1,1,0).
Mesh square() { return {{tri({0, 0, 0}, {1, 0, 0}, {1, 1, 0}), tri({0, 0, 0}, {1, 1, 0}, {0, 1, 0}, 3)}}; }

void test_exact_weld_and_adjacency() {
    const auto m = weld(square());
    check(m.positions.size() == 4, "square welds to 4 positions");
    check(m.triangles.size() == 2 && m.material_domain[1] == 3 && m.source_triangle[1] == 1, "triangles, materials, source ids kept");
    check(m.corner_uv && m.corner_uv->size() == 2, "corner UVs kept per triangle");
    const auto n = edge_neighbors(m);
    check(n[0][2] == 1 && n[1][0] == 0, "shared diagonal links the two triangles");
    check(n[0][0] == kBoundaryEdge && n[1][2] == kBoundaryEdge, "outer edges are boundary");
    const auto soup = to_soup(m);
    check(soup.triangles.size() == 2 && soup.triangles[1].positions[2].y == 1.0 && soup.triangles[1].material_domain == 3, "round trip");
}

void test_tolerance_and_negative_zero() {
    Mesh m = square();
    m.triangles[1].positions[1] = {1.0 + 1e-7, 1.0, 0.0};
    check(weld(m).positions.size() == 5, "exact weld keeps a 0.1 um offset apart");
    check(weld(m, 1e-6).positions.size() == 4, "1 um tolerance merges it");
    Mesh z = square();
    z.triangles[1].positions[0] = {-0.0, 0.0, -0.0};
    check(weld(z).positions.size() == 4, "-0 and +0 weld together");
}

void test_non_manifold_and_errors() {
    Mesh m = square();
    m.triangles.push_back(tri({0, 0, 0}, {1, 1, 0}, {0.5, 0.5, 1}));
    const auto n = edge_neighbors(weld(m));
    check(n[0][2] == kNonManifoldEdge && n[2][0] == kNonManifoldEdge, "three triangles on one edge are non-manifold");
    bool threw = false;
    try { weld(square(), -1.0); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "negative tolerance rejected");
    Mesh mixed = square();
    mixed.triangles[1].uv.reset();
    threw = false;
    try { weld(mixed); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "mixed UV presence rejected");
}

// glTF positions are float32 widened to double (low 29 mantissa bits zero). The exact-weld hash must still spread
// them: a 601 x 601 grid (361,201 positions, 720,000 triangles) welds in well under the bound; the earlier
// xor-multiply hash put every such key in one MSVC bucket and took minutes (quadratic).
void test_float32_positions_weld_fast() {
    constexpr int n = 600;
    Mesh m;
    m.triangles.reserve(2 * n * n);
    auto at = [](int i, int j) { return Vec3{static_cast<float>(i * 0.0137f), static_cast<float>(j * 0.0291f), static_cast<float>(0.5f + i * 1e-4f)}; };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            m.triangles.push_back(tri(at(i, j), at(i + 1, j), at(i + 1, j + 1)));
            m.triangles.push_back(tri(at(i, j), at(i + 1, j + 1), at(i, j + 1)));
        }
    const auto start = std::chrono::steady_clock::now();
    const IndexedMesh w = weld(m);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    check(w.positions.size() == static_cast<std::size_t>(n + 1) * (n + 1), "float32 grid welds to (n+1)^2 positions");
    check(seconds < 10.0, "float32 grid weld finishes under 10 s (took " + std::to_string(seconds) + " s)");
}

} // namespace

int main() {
    test_exact_weld_and_adjacency();
    test_tolerance_and_negative_zero();
    test_non_manifold_and_errors();
    test_float32_positions_weld_fast();
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "indexed_mesh_tests passed\n";
    return 0;
}
