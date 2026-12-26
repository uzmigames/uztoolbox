#include "uzasset/fbx_scene.hpp"
#include "uzasset/geometry.hpp"
#include "uzasset/uv_islands.hpp"

#include <fstream>
#include <filesystem>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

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

double dist(const Vec3& a, const Vec3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

enum class Split { None, UvSeam, Material };

// n x n quads over [0,1]^2 at height z(x, y). UV is (x, y), or (x + 1, y) on the right half when split by a UV seam
// at x = 0.5; right-half quads get material 1 when split by material.
IndexedMesh grid(int n, Split split, const std::function<double(double, double)>& z, bool with_uv = true) {
    Mesh soup;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            const bool right = (i + 0.5) / n > 0.5;
            auto corner = [&](int a, int b) {
                const double x = static_cast<double>(a) / n, y = static_cast<double>(b) / n;
                return std::pair{Vec3{x, y, z(x, y)}, Vec2{x + (split == Split::UvSeam && right ? 1.0 : 0.0), y}};
            };
            const auto c00 = corner(i, j), c10 = corner(i + 1, j), c11 = corner(i + 1, j + 1), c01 = corner(i, j + 1);
            for (const auto& q : {std::array{c00, c10, c11}, std::array{c00, c11, c01}}) {
                Triangle t;
                t.positions = {q[0].first, q[1].first, q[2].first};
                if (with_uv) t.uv = std::array<Vec2, 3>{q[0].second, q[1].second, q[2].second};
                t.material_domain = split == Split::Material && right ? 1u : 0u;
                soup.triangles.push_back(t);
            }
        }
    return weld(soup);
}

double flat(double, double) { return 0.0; }
double dome(double x, double y) { return 0.2 * std::sin(kPi * x) * std::sin(kPi * y); }

// Closed axis-aligned box made of 12 outward-wound triangles, appended to a soup without UV.
void add_box(Mesh& soup, Vec3 lo, Vec3 hi) {
    const Vec3 v[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z},
                       {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
    const int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                          {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
    for (const auto& t : f) {
        Triangle tri;
        tri.positions = {v[t[0]], v[t[1]], v[t[2]]};
        soup.triangles.push_back(tri);
    }
}

// Total length of position edges used by exactly one triangle.
double border_length(const IndexedMesh& m) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
    for (const auto& t : m.triangles)
        for (int k = 0; k < 3; ++k) uses[std::minmax(t[k], t[(k + 1) % 3])]++;
    double len = 0.0;
    for (const auto& [e, c] : uses)
        if (c == 1) len += dist(m.positions[e.first], m.positions[e.second]);
    return len;
}

// Length of edges lying on x = 0.5 used by triangles whose side() is s.
double seam_length(const IndexedMesh& m, const std::function<int(std::size_t)>& side, int s) {
    std::set<std::pair<std::uint32_t, std::uint32_t>> edges;
    for (std::size_t t = 0; t < m.triangles.size(); ++t) {
        if (side(t) != s) continue;
        const auto& tri = m.triangles[t];
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = tri[k], b = tri[(k + 1) % 3];
            if (m.positions[a].x == 0.5 && m.positions[b].x == 0.5) edges.insert(std::minmax(a, b));
        }
    }
    double len = 0.0;
    for (const auto& e : edges) len += dist(m.positions[e.first], m.positions[e.second]);
    return len;
}

double area(const IndexedMesh& m) { return validate(m).surface_area_m2; }

void test_validation_known_answer() {
    IndexedMesh m;
    m.positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0.5, 0.5, 1}, {2, 0, 0}, {5, 5, 5}, {6, 5, 5}, {5, 6, 5}};
    m.triangles = {{0, 1, 2}, {1, 3, 2}, {1, 2, 4}, {0, 0, 3}, {0, 1, 5}, {6, 7, 8}};
    m.material_domain.assign(6, 0);
    const auto r = validate(m);
    check(r.triangles == 6 && r.vertices == 9 && r.referenced_vertices == 9, "validation counts");
    check(r.components.size() == 2 && r.components[0].triangles == 5 && r.components[0].vertices == 6 && r.components[1].triangles == 1 &&
              r.components[1].first_triangle == 5,
          "two components with exact sizes");
    check(r.repeated_index_triangles == 1 && r.zero_area_triangles == 1, "one repeated-index and one collinear zero-area triangle");
    check(r.edges == 13 && r.boundary_edges == 10 && r.non_manifold_edges == 1 && r.inconsistent_winding_edges == 1,
          "edges 13, boundary 10, non-manifold 1, inconsistent winding 1");
    check(r.bounds.min.x == 0 && r.bounds.min.z == 0 && r.bounds.max.x == 6 && r.bounds.max.y == 6 && r.bounds.max.z == 5, "bounds");
    check(std::abs(r.surface_area_m2 - (1.5 + std::sqrt(2.0) / 2.0)) < 1e-12, "surface area");
    check(!r.self_intersections_checked, "self intersections off by default");
    const auto closed = validate(grid(4, Split::None, flat));
    check(closed.boundary_edges == 16 && closed.non_manifold_edges == 0 && closed.inconsistent_winding_edges == 0 &&
              closed.repeated_index_triangles == 0 && closed.zero_area_triangles == 0 && closed.components.size() == 1,
          "clean 4x4 grid has only its 16 border edges");
}

void test_self_intersections() {
    IndexedMesh m;
    m.positions = {{0, 0, 0},     {1, 0, 0},     {0, 1, 0},          // A in z = 0
                   {0.2, 0.2, -0.5}, {0.2, 0.2, 0.5}, {0.2, 0.6, 0},  // B crosses A
                   {5, 5, 0},     {6, 5, 0},     {5, 6, 0},          // D
                   {5.2, 5.2, 0}, {6.2, 5.2, 0}, {5.2, 6.2, 0},      // E coplanar, overlapping D
                   {0, 0, 2},     {1, 0, 2},     {0, 1, 2}};         // F parallel to A, apart
    m.triangles = {{0, 1, 2}, {3, 4, 5}, {6, 7, 8}, {9, 10, 11}, {12, 13, 14}};
    m.material_domain.assign(5, 0);
    ValidationOptions o;
    o.self_intersections = true;
    const auto r = validate(m, o);
    check(r.self_intersections_checked && r.self_intersecting_pairs == 2 && !r.self_intersections_incomplete,
          "crossing and coplanar-overlap pairs counted exactly");
    o.max_intersection_pairs = 1;
    const auto capped = validate(m, o);
    check(capped.self_intersections_incomplete && capped.intersection_pairs_tested == 1, "pair budget marks the count incomplete");
    const auto clean = validate(grid(6, Split::None, dome), ValidationOptions{1e-14, true, 1000000});
    check(clean.self_intersecting_pairs == 0 && !clean.self_intersections_incomplete, "a clean dome has no self intersection");
}

void test_uv_seam_kept() {
    const IndexedMesh src = grid(16, Split::UvSeam, flat);
    const IndexedMesh before = src;
    SimplifyOptions o;
    o.target_ratio = 0.1;
    const auto s = simplify(src, o);
    check(src.positions.size() == before.positions.size() && src.triangles == before.triangles, "input mesh untouched");
    check(s.result_triangles < s.source_triangles / 2, "seamed plane simplified to under half (" + std::to_string(s.result_triangles) + ")");
    bool uv_ok = true, side_ok = true;
    for (std::size_t t = 0; t < s.mesh.triangles.size(); ++t) {
        // UV u is x on the left half and x + 1 on the right half, so the first corner tells the side.
        const bool right = (*s.mesh.corner_uv)[t][0].x - s.mesh.positions[s.mesh.triangles[t][0]].x > 0.5;
        for (int k = 0; k < 3; ++k) {
            const Vec3& p = s.mesh.positions[s.mesh.triangles[t][k]];
            const Vec2& uv = (*s.mesh.corner_uv)[t][k];
            uv_ok = uv_ok && uv.x == p.x + (right ? 1.0 : 0.0) && uv.y == p.y;
            side_ok = side_ok && (right ? p.x >= 0.5 : p.x <= 0.5);
        }
    }
    check(uv_ok, "every output corner keeps its own side's UV");
    check(side_ok, "no triangle crosses the seam");
    auto side = [&](std::size_t t) { return (*s.mesh.corner_uv)[t][0].x - s.mesh.positions[s.mesh.triangles[t][0]].x > 0.5 ? 1 : 0; };
    check(std::abs(seam_length(s.mesh, side, 0) - 1.0) < 1e-12 && std::abs(seam_length(s.mesh, side, 1) - 1.0) < 1e-12,
          "seam spans its full length on both sides");
    check(std::abs(border_length(s.mesh) - 4.0) < 1e-12 && std::abs(area(s.mesh) - 1.0) < 1e-12, "locked border and area kept");
    bool ids_ok = true;
    std::size_t kept_ids = 0;
    for (std::size_t t = 0; t < s.mesh.triangles.size(); ++t) {
        const std::uint32_t id = s.mesh.source_triangle[t];
        if (id == kNoSourceTriangle) continue;
        ++kept_ids;
        for (int k = 0; k < 3; ++k) {
            const Vec3& p = s.mesh.positions[s.mesh.triangles[t][k]];
            bool found = false;
            for (std::uint32_t i : src.triangles[id]) found = found || (src.positions[i].x == p.x && src.positions[i].y == p.y);
            ids_ok = ids_ok && found;
        }
    }
    check(ids_ok, "kept source triangle ids point at the same corners (" + std::to_string(kept_ids) + " kept)");
    const auto identity = simplify(src, SimplifyOptions{});
    bool same = identity.result_triangles == src.triangles.size();
    for (std::size_t t = 0; same && t < identity.mesh.triangles.size(); ++t) same = identity.mesh.source_triangle[t] == t;
    check(same && identity.passes == 1, "ratio 1.0 keeps every triangle and its id");
    o.seams = SeamPolicy::Lock;
    const auto locked = simplify(src, o);
    int seam_vertices = 0;
    for (const Vec3& p : locked.mesh.positions) seam_vertices += p.x == 0.5;
    check(seam_vertices == 17, "locked seam keeps all 17 seam vertices");
    std::cout << "uv seam plane: " << s.source_triangles << " -> " << s.result_triangles << " tris (collapse along), " << locked.result_triangles
              << " tris (locked seam)\n";
}

void test_material_boundary_kept() {
    const IndexedMesh src = grid(16, Split::Material, flat);
    SimplifyOptions o;
    o.target_ratio = 0.1;
    const auto s = simplify(src, o);
    check(s.result_triangles < s.source_triangles / 2, "two-material plane simplified");
    bool ok = true;
    for (std::size_t t = 0; t < s.mesh.triangles.size(); ++t)
        for (std::uint32_t i : s.mesh.triangles[t]) ok = ok && (s.mesh.material_domain[t] == 1 ? s.mesh.positions[i].x >= 0.5 : s.mesh.positions[i].x <= 0.5);
    check(ok, "no triangle of either material crosses the boundary");
    auto side = [&](std::size_t t) { return static_cast<int>(s.mesh.material_domain[t]); };
    check(std::abs(seam_length(s.mesh, side, 0) - 1.0) < 1e-12 && std::abs(seam_length(s.mesh, side, 1) - 1.0) < 1e-12,
          "material boundary edge spans its full length on both sides");
    std::cout << "material plane: " << s.source_triangles << " -> " << s.result_triangles << " tris\n";
}

void test_small_components_survive() {
    Mesh soup = to_soup(grid(20, Split::None, dome, false));
    add_box(soup, {2.0, 0.0, 0.0}, {2.01, 0.01, 0.03});   // a 1 x 1 x 3 cm bone
    add_box(soup, {-1.0, 0.5, 0.0}, {-0.995, 0.505, 0.005});
    const IndexedMesh src = weld(soup);
    check(validate(src).components.size() == 3, "fixture has three components");
    SimplifyOptions o;
    o.target_triangles = 10;
    o.lock_borders = false;
    const auto s = simplify(src, o);
    const auto r = validate(s.mesh);
    bool areas = r.components.size() == 3;
    for (const auto& c : r.components) areas = areas && c.area_m2 > 0.0;
    check(areas, "both small boxes survive with area (" + std::to_string(r.components.size()) + " components)");
    check(!s.target_met, "target below what the components allow is reported as not met");
    Mesh boxes;
    add_box(boxes, {0, 0, 0}, {0.01, 0.01, 0.01});
    add_box(boxes, {1, 0, 0}, {1.01, 0.01, 0.02});
    o.target_triangles = 2;
    const auto b = simplify(weld(boxes), o);
    const auto rb = validate(b.mesh);
    check(rb.components.size() == 2 && rb.components[0].area_m2 > 0 && rb.components[1].area_m2 > 0 && !b.target_met,
          "two boxes alone survive an unreachable target");
    std::cout << "small components: grid+boxes " << s.result_triangles << " tris (locked " << s.locked_components.size() << ", passes "
              << s.passes << "); boxes " << b.result_triangles << " tris (locked " << b.locked_components.size() << ", passes " << b.passes
              << ")\n";
}

// Closed tube (a bone shaft with flat caps) along x from x0 to x0 + len at (y, z), radius r, `ring` sides and `rows`
// segments; triangles whose centre lies beyond split_x get material 1 (a material boundary loop on a curved surface).
void add_tube(Mesh& soup, double x0, double len, double y, double z, double r, int ring, int rows, double split_x = 1e9) {
    auto at = [&](int i, int k) {
        const double a = 2.0 * kPi * (k % ring) / ring;
        return Vec3{x0 + len * i / rows, y + r * std::cos(a), z + r * std::sin(a)};
    };
    auto push = [&](Vec3 a, Vec3 b, Vec3 c) {
        Triangle t;
        t.positions = {a, b, c};
        t.material_domain = (a.x + b.x + c.x) / 3.0 > split_x ? 1u : 0u;
        soup.triangles.push_back(t);
    };
    for (int i = 0; i < rows; ++i)
        for (int k = 0; k < ring; ++k) {
            push(at(i, k), at(i + 1, k), at(i + 1, k + 1));
            push(at(i, k), at(i + 1, k + 1), at(i, k + 1));
        }
    const Vec3 c0{x0, y, z}, c1{x0 + len, y, z};
    for (int k = 0; k < ring; ++k) {
        push(c0, at(0, k), at(0, k + 1));
        push(c1, at(rows, k + 1), at(rows, k));
    }
}

void test_disconnected_bones() {
    // Twelve separate ribs (8 mm shafts, 30 cm long, 2 cm apart) and one long bone whose distal third is a second
    // material (cartilage): components never merge or vanish and the material loop stays a closed two-sided boundary.
    Mesh soup;
    for (int b = 0; b < 12; ++b) add_tube(soup, 0.0, 0.3, 0.02 * b, 0.0, 0.004, 16, 24);
    add_tube(soup, 0.0, 0.45, -0.1, 0.0, 0.012, 24, 36, 0.3);
    const IndexedMesh src = weld(soup);
    const IndexedMesh before = src;
    const auto source_check = validate(src);
    check(source_check.components.size() == 13 && source_check.boundary_edges == 0 && source_check.non_manifold_edges == 0,
          "bones fixture: 13 closed manifold components");
    const auto source_component = triangle_components(src);
    SimplifyOptions o;
    o.target_ratio = 0.1;
    const auto s = simplify(src, o);
    check(src.positions.size() == before.positions.size() && src.triangles == before.triangles && src.material_domain == before.material_domain,
          "bones source untouched");
    const auto r = validate(s.mesh);
    check(r.components.size() == 13, "every bone survives as its own component (" + std::to_string(r.components.size()) + ")");
    check(r.repeated_index_triangles == 0 && r.zero_area_triangles == 0 && r.non_manifold_edges == 0 && r.inconsistent_winding_edges == 0 &&
              r.boundary_edges == 0,
          "simplified bones stay closed, manifold and consistently wound");
    // Result positions are a subset of the source's: map each to its source component; no result component may span two.
    std::map<std::tuple<double, double, double>, std::uint32_t> component_of;
    for (std::size_t t = 0; t < src.triangles.size(); ++t)
        for (std::uint32_t i : src.triangles[t]) component_of[{src.positions[i].x, src.positions[i].y, src.positions[i].z}] = source_component[t];
    const auto result_component = triangle_components(s.mesh);
    std::map<std::uint32_t, std::set<std::uint32_t>> spans;
    bool subset = true;
    for (std::size_t t = 0; t < s.mesh.triangles.size(); ++t)
        for (std::uint32_t i : s.mesh.triangles[t]) {
            const auto it = component_of.find({s.mesh.positions[i].x, s.mesh.positions[i].y, s.mesh.positions[i].z});
            subset = subset && it != component_of.end();
            if (it != component_of.end()) spans[result_component[t]].insert(it->second);
        }
    bool one_each = subset && spans.size() == 13;
    for (const auto& entry : spans) one_each = one_each && entry.second.size() == 1;
    check(one_each, "each simplified bone maps to exactly one source bone");
    // Material boundary: position edges used by triangles of both materials.
    auto boundary = [](const IndexedMesh& m) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::set<std::uint32_t>> materials;
        for (std::size_t t = 0; t < m.triangles.size(); ++t)
            for (int k = 0; k < 3; ++k)
                materials[std::minmax(m.triangles[t][k], m.triangles[t][(k + 1) % 3])].insert(m.material_domain[t]);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
        for (const auto& [e, set] : materials)
            if (set.size() == 2) edges.push_back(e);
        return edges;
    };
    auto key = [](const Vec3& p) { return std::tuple{p.x, p.y, p.z}; };
    std::set<std::tuple<double, double, double>> source_ring;
    double ring_x = 1e9;
    for (const auto& e : boundary(src))
        for (std::uint32_t i : {e.first, e.second}) {
            source_ring.insert(key(src.positions[i]));
            ring_x = std::min(ring_x, src.positions[i].x);
        }
    const auto result_edges = boundary(s.mesh);
    std::map<std::uint32_t, int> degree;
    bool on_ring = !result_edges.empty();
    for (const auto& e : result_edges)
        for (std::uint32_t i : {e.first, e.second}) {
            ++degree[i];
            on_ring = on_ring && source_ring.count(key(s.mesh.positions[i])) == 1;
        }
    bool closed = result_edges.size() >= 3;
    for (const auto& entry : degree) closed = closed && entry.second == 2;
    check(source_ring.size() == 24 && on_ring && closed,
          "the cartilage boundary stays a closed loop on source boundary vertices (" + std::to_string(result_edges.size()) + " edges)");
    bool kept_side = true;
    for (std::size_t t = 0; t < s.mesh.triangles.size(); ++t)
        if (s.mesh.material_domain[t] == 1)
            for (std::uint32_t i : s.mesh.triangles[t]) kept_side = kept_side && s.mesh.positions[i].x >= ring_x;
    check(kept_side, "no cartilage triangle reaches back over the material boundary");
    const auto d = surface_distance(src, s.mesh, 20000);
    check(d.max_m < 0.004, "measured bone error below the 4 mm rib radius (" + std::to_string(d.max_m) + " m)");
    std::cout << "bones: " << s.source_triangles << " -> " << s.result_triangles << " tris, " << r.components.size()
              << " components, max " << d.max_m << " m\n";
}

void test_degenerate_input() {
    // A dome with an injected repeated-index triangle, a collinear zero-area triangle and a duplicated triangle.
    IndexedMesh src = grid(16, Split::None, dome, false);
    src.triangles.push_back({0, 0, 1});
    auto index_of = [&](double x) {
        for (std::uint32_t i = 0; i < src.positions.size(); ++i)
            if (src.positions[i].x == x && src.positions[i].y == 0.0) return i;
        throw std::logic_error("grid position not found");
    };
    src.triangles.push_back({index_of(0.0), index_of(1.0 / 16), index_of(2.0 / 16)});  // collinear along y = 0, z = 0
    src.triangles.push_back(src.triangles[40]);
    for (int k = 0; k < 3; ++k) {
        src.material_domain.push_back(0);
        src.source_triangle.push_back(static_cast<std::uint32_t>(src.source_triangle.size()));
    }
    const auto v = validate(src);
    check(v.repeated_index_triangles == 1 && v.zero_area_triangles == 1 && v.non_manifold_edges > 0, "degenerate fixture is measured");
    const IndexedMesh before = src;
    SimplifyOptions o;
    o.target_ratio = 0.25;
    const auto s = simplify(src, o);
    check(src.triangles == before.triangles && src.positions.size() == before.positions.size(), "degenerate source untouched");
    const auto r = validate(s.mesh);
    std::cout << "degenerate: " << s.source_triangles << " -> " << s.result_triangles << " tris; result repeated " << r.repeated_index_triangles
              << ", zero-area " << r.zero_area_triangles << ", non-manifold " << r.non_manifold_edges << " (source " << v.non_manifold_edges
              << "), locked positions " << s.locked_positions << ", passes " << s.passes << ", max distance "
              << surface_distance(src, s.mesh).max_m << '\n';
    // Measured contract: a repeated-index triangle is dropped; a zero-area triangle whose corners are all locked border
    // vertices is carried (never created), so geometry.simplify's no-new-defect check reports it.
    check(r.repeated_index_triangles == 0 && r.zero_area_triangles <= v.zero_area_triangles, "simplify adds no degenerate triangle");
    check(r.non_manifold_edges <= v.non_manifold_edges, "no non-manifold edge beyond the source's");
    check(surface_distance(src, s.mesh).max_m < 0.05, "measured error stays bounded on degenerate input");
}

void test_source_fin_kept() {
    // A back-to-back pair already in the source (a fin on the dome, both windings of one triangle) is not a created
    // fin: at ratio 1.0 simplify keeps every triangle and drops nothing.
    IndexedMesh src = grid(16, Split::None, dome, false);
    const auto fin = src.triangles[100];
    src.triangles.push_back({fin[0], fin[2], fin[1]});
    src.material_domain.push_back(0);
    src.source_triangle.push_back(static_cast<std::uint32_t>(src.source_triangle.size()));
    SimplifyOptions o;
    o.target_ratio = 1.0;
    const auto same = simplify(src, o);
    check(same.result_triangles == src.triangles.size() && same.dropped_fin_pairs == 0, "ratio 1.0 keeps a source fin");
    o.target_ratio = 0.25;
    const auto s = simplify(src, o);
    const auto r = validate(s.mesh);
    std::cout << "source fin: " << s.source_triangles << " -> " << s.result_triangles << " tris, dropped created fins "
              << s.dropped_fin_pairs << ", non-manifold " << r.non_manifold_edges << "\n";
}

bool same_uv(const IndexedMesh& a, const IndexedMesh& b) {
    if (a.corner_uv.has_value() != b.corner_uv.has_value()) return false;
    if (!a.corner_uv) return true;
    if (a.corner_uv->size() != b.corner_uv->size()) return false;
    for (std::size_t t = 0; t < a.corner_uv->size(); ++t)
        for (int k = 0; k < 3; ++k)
            if ((*a.corner_uv)[t][k].x != (*b.corner_uv)[t][k].x || (*a.corner_uv)[t][k].y != (*b.corner_uv)[t][k].y) return false;
    return true;
}

void test_stale_lod_invalidated() {
    // Preservation: building a chain leaves the source untouched. Invalidation: after the source is edited (one vertex
    // lifted 5 cm), the old LOD measured against the edited source shows the edit, so a stale LOD is detected.
    const IndexedMesh src = grid(24, Split::None, dome);
    const IndexedMesh before = src;
    LodOptions o;
    o.ratios = {1.0, 0.25};
    o.samples_per_side = 5000;
    const auto chain = build_lod_chain(src, o);
    check(src.positions.size() == before.positions.size() && src.triangles == before.triangles && same_uv(src, before),
          "LOD chain leaves the source untouched");
    IndexedMesh edited = src;
    std::uint32_t centre = 0;
    for (std::uint32_t i = 0; i < edited.positions.size(); ++i)
        if (dist(edited.positions[i], {0.5, 0.5, dome(0.5, 0.5)}) < 1e-9) centre = i;
    edited.positions[centre].z += 0.05;
    const auto fresh = surface_distance(src, chain.levels[1].result.mesh, 5000);
    const auto stale = surface_distance(edited, chain.levels[1].result.mesh, 5000);
    check(fresh.max_m == chain.levels[1].error.max_m, "re-measuring the same pair reproduces the recorded error");
    check(stale.max_m > fresh.max_m && stale.max_m > 0.04,
          "the stale LOD measured against the edited source shows the 5 cm edit (" + std::to_string(stale.max_m) + " m)");
}

void test_lod_chain() {
    const IndexedMesh src = grid(32, Split::None, dome);
    LodOptions o;
    o.ratios = {1.0, 0.5, 0.25, 0.1};
    o.samples_per_side = 20000;
    const auto chain = build_lod_chain(src, o);
    check(chain.levels.size() == 4 && chain.source_triangles == 2048, "four levels");
    check(chain.levels[0].error.max_m <= 1e-12 && chain.levels[0].result.result_triangles == 2048, "ratio 1.0 is exact");
    check(chain.error_non_decreasing, "error never decreases along the chain");
    for (std::size_t i = 1; i < chain.levels.size(); ++i) {
        const auto& l = chain.levels[i];
        check(l.result.result_triangles < chain.levels[i - 1].result.result_triangles, "triangle count decreases");
        check(l.result.target_met, "target met at ratio " + std::to_string(l.ratio));
        check(l.error.max_m > 0.0 && l.error.p95_m <= l.error.max_m && l.error.samples >= 40000, "measured error is positive and ordered");
    }
    for (const auto& l : chain.levels)
        std::cout << "lod ratio " << l.ratio << ": " << l.result.result_triangles << " tris, max " << l.error.max_m << " m, p95 " << l.error.p95_m
                  << " m, samples " << l.error.samples << ", simplifier estimate " << l.result.simplifier_error_m << " m\n";
    const auto again = build_lod_chain(src, o);
    check(again.levels[3].error.max_m == chain.levels[3].error.max_m && again.levels[3].result.mesh.triangles == chain.levels[3].result.mesh.triangles,
          "LOD chain is deterministic");
}

// Defect comparisons of the geometry operations (root review 2026-11-02): a gate never passes on a lower bound.
// A result with a newly collapsed (zero-area) UV triangle fails against a clean source; flips, folds and overlaps are
// gated too; a capped overlap or self-intersection search on either side is inconclusive and never passes; meshes
// without UVs compare conclusive with nothing added, and a searched result against an unsearched source is not
// comparable.
void test_defect_comparisons() {
    const IndexedMesh src = grid(8, Split::None, dome);
    const UvDefectCounts clean = uv_defect_counts(src);
    check(clean.checked && clean.flipped == 0 && clean.folded == 0 && clean.degenerate == 0 && clean.overlap_pairs == 0 &&
              clean.overlap_complete,
          "dome grid UVs are clean and the overlap search completes");
    IndexedMesh collapsed = src;
    const Vec2 point = (*collapsed.corner_uv)[5][0];
    (*collapsed.corner_uv)[5] = {point, point, point};  // the UV triangle collapsed onto one point, the 3D one intact
    const UvDefectCounts bad = uv_defect_counts(collapsed);
    check(bad.degenerate == 1 && bad.flipped == 0, "a collapsed UV triangle is counted as degenerate, not flipped");
    check(clean.under_floor == 0 && bad.under_floor == 1 && uv_defect_counts(collapsed, 2'000'000, 0).under_floor == 0,
          "the collapsed UV triangle is under the density floor at 4096 px; texture 0 counts no density");
    const DefectComparison added = compare_uv_defects(bad, clean);
    check(added.conclusive && added.added && !added.passed(), "a newly collapsed UV triangle fails the UV gate");
    check(compare_uv_defects(clean, bad).passed(), "fewer degenerate UV triangles than the source pass");
    UvDefectCounts worse = clean;
    worse.folded = 1;
    check(compare_uv_defects(worse, clean).conclusive && !compare_uv_defects(worse, clean).passed(), "a new fold fails the UV gate");
    worse = clean;
    worse.flipped = 1;
    check(!compare_uv_defects(worse, clean).passed(), "a new flip fails the UV gate");
    worse = clean;
    worse.overlap_pairs = 1;
    check(!compare_uv_defects(worse, clean).passed(), "a new overlap pair fails the UV gate");
    worse = clean;
    worse.under_floor = 1;
    check(!compare_uv_defects(worse, clean).passed(), "a new under-floor triangle fails the UV gate");
    const UvDefectCounts capped = uv_defect_counts(src, 1);
    check(capped.checked && !capped.overlap_complete, "a one-candidate budget leaves the overlap search incomplete");
    const DefectComparison inconclusive = compare_uv_defects(capped, clean);
    check(!inconclusive.conclusive && !inconclusive.added && !inconclusive.passed(),
          "a capped result search is inconclusive and never passes, even with zero counted overlaps");
    check(!compare_uv_defects(clean, capped).passed(), "a capped source search is inconclusive too");
    const UvDefectCounts none = uv_defect_counts(grid(4, Split::None, flat, false));
    check(!none.checked && compare_uv_defects(none, none).passed(), "meshes without UVs compare conclusive with nothing added");
    check(!compare_uv_defects(none, clean).conclusive && !compare_uv_defects(clean, none).conclusive,
          "a UV-less mesh against a UV mesh is not comparable");
    bool refused = false;
    try {
        uv_defect_counts(src, 0);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    check(refused, "zero overlap budget rejected");

    const ValidationReport plain = validate(src);
    ValidationOptions searched_options;
    searched_options.self_intersections = true;
    const ValidationReport searched = validate(src, searched_options);
    check(compare_topology_defects(plain, plain).passed() && compare_topology_defects(searched, searched).passed(), "equal reports pass");
    check(!compare_topology_defects(searched, plain).conclusive && !compare_topology_defects(plain, searched).conclusive,
          "a searched report against an unsearched one is not comparable");
    searched_options.max_intersection_pairs = 1;
    const ValidationReport capped_search = validate(src, searched_options);
    check(capped_search.self_intersections_incomplete, "a one-pair budget leaves the self-intersection search incomplete");
    check(!compare_topology_defects(capped_search, searched).conclusive && !compare_topology_defects(capped_search, searched).passed() &&
              !compare_topology_defects(searched, capped_search).passed(),
          "an incomplete self-intersection search on either side is inconclusive and never passes");
    ValidationReport more = searched;
    more.self_intersecting_pairs += 1;
    check(compare_topology_defects(more, searched).added && !compare_topology_defects(more, searched).passed(), "a new self-intersecting pair fails");
    more = plain;
    more.zero_area_triangles += 1;
    check(!compare_topology_defects(more, plain).passed(), "a new zero-area triangle fails");
    more = plain;
    more.non_manifold_edges += 1;
    check(!compare_topology_defects(more, plain).passed(), "a new non-manifold edge fails");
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

void test_invalid_options() {
    const IndexedMesh src = grid(4, Split::None, flat);
    SimplifyOptions o;
    o.target_ratio = 0.0;
    expect_invalid([&] { simplify(src, o); }, "ratio 0 rejected");
    o.target_ratio = 1.5;
    expect_invalid([&] { simplify(src, o); }, "ratio above 1 rejected");
    o.target_ratio = std::nan("");
    expect_invalid([&] { simplify(src, o); }, "NaN ratio rejected");
    o = {};
    o.target_triangles = 33;
    expect_invalid([&] { simplify(src, o); }, "target above the source count rejected");
    o = {};
    o.max_error_m = 0.0;
    expect_invalid([&] { simplify(src, o); }, "zero error bound rejected");
    o = {};
    o.uv_weight = -1.0;
    expect_invalid([&] { simplify(src, o); }, "negative UV weight rejected");
    o = {};
    o.uv_texture_px = 4096;
    o.uv_density_floor_px_cm = 0.0;
    expect_invalid([&] { simplify(src, o); }, "zero UV density floor rejected by the guard");
    o.uv_density_floor_px_cm = std::nan("");
    expect_invalid([&] { simplify(src, o); }, "NaN UV density floor rejected by the guard");
    o.uv_density_floor_px_cm = 1.0;
    o.uv_area_epsilon = 0.0;
    expect_invalid([&] { simplify(src, o); }, "zero UV area epsilon rejected by the guard");
    expect_invalid([&] { uv_defect_counts(src, 1000, 4096, 0.0); }, "zero density floor rejected by the UV count");
    expect_invalid([&] { simplify(IndexedMesh{}, SimplifyOptions{}); }, "empty mesh rejected");
    IndexedMesh bad = src;
    bad.triangles[0][0] = 999;
    expect_invalid([&] { validate(bad); }, "out-of-range index rejected");
    bad = src;
    bad.material_domain.pop_back();
    expect_invalid([&] { validate(bad); }, "short material array rejected");
    LodOptions l;
    expect_invalid([&] { build_lod_chain(src, l); }, "empty LOD ratios rejected");
    l.ratios = {0.5, 0.5};
    expect_invalid([&] { build_lod_chain(src, l); }, "non-decreasing LOD ratios rejected");
    l.ratios = {1.0, 0.5};
    l.samples_per_side = 0;
    expect_invalid([&] { build_lod_chain(src, l); }, "zero samples rejected");
    expect_invalid([&] { surface_distance(src, IndexedMesh{}); }, "distance to an empty mesh rejected");
}

} // namespace

// A thin closed slab (two wavy sheets 1.5 mm apart joined by a rim): the front and back of cloth. meshoptimizer can
// glue both sheets onto one edge with four triangles; simplify locks the region and runs again, so no edge used by
// more than two triangles is created.
IndexedMesh thin_slab(int n, double gap) {
    IndexedMesh m;
    auto wave = [](double x, double y) { return 0.05 * std::sin(6.0 * x) * std::cos(5.0 * y) + 0.02 * std::sin(17.0 * x * y); };
    auto id = [n](int sheet, int i, int j) { return static_cast<std::uint32_t>(sheet * (n + 1) * (n + 1) + j * (n + 1) + i); };
    for (int sheet = 0; sheet < 2; ++sheet)
        for (int j = 0; j <= n; ++j)
            for (int i = 0; i <= n; ++i) {
                const double x = static_cast<double>(i) / n, y = static_cast<double>(j) / n;
                m.positions.push_back({x, y, wave(x, y) + (sheet ? gap : 0.0)});
            }
    auto quad = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        m.triangles.push_back({a, b, c});
        m.triangles.push_back({a, c, d});
    };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            quad(id(1, i, j), id(1, i + 1, j), id(1, i + 1, j + 1), id(1, i, j + 1)); // top faces up
            quad(id(0, i, j), id(0, i, j + 1), id(0, i + 1, j + 1), id(0, i + 1, j)); // bottom faces down
        }
    for (int k = 0; k < n; ++k) { // rim walls, outward
        quad(id(0, k, 0), id(0, k + 1, 0), id(1, k + 1, 0), id(1, k, 0));
        quad(id(0, n, k), id(0, n, k + 1), id(1, n, k + 1), id(1, n, k));
        quad(id(0, k + 1, n), id(0, k, n), id(1, k, n), id(1, k + 1, n));
        quad(id(0, 0, k + 1), id(0, 0, k), id(1, 0, k), id(1, 0, k + 1));
    }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

void test_thin_layers_stay_manifold() {
    // 30 x 30 cells, 0.1 mm apart: at these ratios meshoptimizer glues the two sheets (measured), so the lock rounds run.
    const IndexedMesh src = thin_slab(30, 0.0001);
    const auto before = validate(src);
    check(before.non_manifold_edges == 0 && before.boundary_edges == 0 && before.components.size() == 1, "thin slab fixture is closed and manifold");
    for (const double ratio : {0.5, 0.04}) {
        SimplifyOptions o;
        o.target_ratio = ratio;
        o.lock_borders = false;
        const auto s = simplify(src, o);
        const auto r = validate(s.mesh);
        const std::string at = "ratio " + std::to_string(ratio) + ": ";
        check(s.locked_positions > 0 && s.passes > 1, at + "the glued sheets were detected and locked (" + std::to_string(s.locked_positions) + ")");
        check(r.non_manifold_edges == 0, at + "no edge used by more than two triangles (" + std::to_string(r.non_manifold_edges) + ")");
        check(r.components.size() == 1, at + "the slab stays one component");
        std::cout << "thin slab " << ratio << ": " << s.result_triangles << " tris, locked positions " << s.locked_positions
                  << ", passes " << s.passes << ", max distance " << surface_distance(src, s.mesh).max_m << '\n';
    }
}

// Two thin plates joined by a bridge one cell wide, as one closed slab (top, bottom and walls on every open cell edge).
// A connectivity regression only: meshoptimizer keeps this bridge without help, so the split lock is not exercised here;
// its evidence is the Meshy tunic high, where a 14-triangle piece pinched off at 25 % and 10 % and stays attached now.
IndexedMesh bridged_slab(int n, double gap) {
    const auto inside = [n](int i, int j) {
        if (i < 0 || j < 0 || i >= 2 * n + 4 || j >= n) return false;
        return i < n || i >= n + 4 || j == n / 2;  // plate, bridge of four cells, plate
    };
    IndexedMesh m;
    std::map<std::tuple<int, int, int>, std::uint32_t> ids;
    auto id = [&](int sheet, int i, int j) {
        const auto [it, added] = ids.try_emplace({sheet, i, j}, static_cast<std::uint32_t>(m.positions.size()));
        if (added) m.positions.push_back({i / static_cast<double>(n), j / static_cast<double>(n), sheet ? gap : 0.0});
        return it->second;
    };
    auto quad = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        m.triangles.push_back({a, b, c});
        m.triangles.push_back({a, c, d});
    };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < 2 * n + 4; ++i) {
            if (!inside(i, j)) continue;
            quad(id(1, i, j), id(1, i + 1, j), id(1, i + 1, j + 1), id(1, i, j + 1));
            quad(id(0, i, j), id(0, i, j + 1), id(0, i + 1, j + 1), id(0, i + 1, j));
            if (!inside(i, j - 1)) quad(id(0, i, j), id(0, i + 1, j), id(1, i + 1, j), id(1, i, j));
            if (!inside(i + 1, j)) quad(id(0, i + 1, j), id(0, i + 1, j + 1), id(1, i + 1, j + 1), id(1, i + 1, j));
            if (!inside(i, j + 1)) quad(id(0, i + 1, j + 1), id(0, i, j + 1), id(1, i, j + 1), id(1, i + 1, j + 1));
            if (!inside(i - 1, j)) quad(id(0, i, j + 1), id(0, i, j), id(1, i, j), id(1, i, j + 1));
        }
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

// ---- Voxel remesh (phase20 1.3, panel decision 2026-11-02) -----------------------------------------------------------

// Closed UV sphere (poles as single vertices), outward winding, appended to a soup without UV.
void add_sphere(Mesh& soup, Vec3 centre, double r, int segments, int rings) {
    auto at = [&](int i, int j) {
        const double theta = kPi * i / rings, phi = 2.0 * kPi * (j % segments) / segments;
        return Vec3{centre.x + r * std::sin(theta) * std::cos(phi), centre.y + r * std::cos(theta), centre.z + r * std::sin(theta) * std::sin(phi)};
    };
    auto push = [&](Vec3 a, Vec3 b, Vec3 c) {
        Triangle t;
        t.positions = {a, b, c};
        soup.triangles.push_back(t);
    };
    for (int j = 0; j < segments; ++j) {
        push(at(0, 0), at(1, j + 1), at(1, j));
        for (int i = 1; i < rings - 1; ++i) {
            push(at(i, j), at(i, j + 1), at(i + 1, j + 1));
            push(at(i, j), at(i + 1, j + 1), at(i + 1, j));
        }
        push(at(rings, 0), at(rings - 1, j), at(rings - 1, j + 1));
    }
}

// A quad (a, b, c, d) counter-clockwise seen from outside, appended to a soup without UV.
void add_quad(Mesh& soup, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    for (const auto& tri : {std::array{a, b, c}, std::array{a, c, d}}) {
        Triangle t;
        t.positions = {tri[0], tri[1], tri[2]};
        soup.triangles.push_back(t);
    }
}

// Axis-aligned rectangle on a plane, outward along `normal` (+-x, +-y or +-z): the rectangle spans [u0, u1] x [v0, v1]
// on the two other axes (in axis order), at coordinate `at` on the normal axis.
void add_rect(Mesh& soup, int axis, double sign, double at, double u0, double u1, double v0, double v1) {
    auto point = [&](double u, double v) {
        double c[3];
        c[axis] = at;
        c[(axis + 1) % 3] = u;
        c[(axis + 2) % 3] = v;
        return Vec3{c[0], c[1], c[2]};
    };
    // (u, v, axis) is right-handed: counter-clockwise in (u, v) faces +axis.
    if (sign > 0) add_quad(soup, point(u0, v0), point(u1, v0), point(u1, v1), point(u0, v1));
    else add_quad(soup, point(u0, v0), point(u0, v1), point(u1, v1), point(u1, v0));
}

// The exterior of a union of axis-aligned boxes, built as the boundary of the cells of the tensor grid of all box
// coordinates that lie inside the union: every face is a whole grid cell face, so adjacent faces share whole edges
// and the mesh is closed and manifold by construction (no T-junction), with exactly the union's volume.
struct Box {
    Vec3 lo, hi;
    bool contains(Vec3 p) const { return p.x > lo.x && p.x < hi.x && p.y > lo.y && p.y < hi.y && p.z > lo.z && p.z < hi.z; }
};

IndexedMesh union_exterior(const std::vector<Box>& boxes) {
    std::vector<double> axes[3];
    for (const Box& b : boxes) {
        axes[0].insert(axes[0].end(), {b.lo.x, b.hi.x});
        axes[1].insert(axes[1].end(), {b.lo.y, b.hi.y});
        axes[2].insert(axes[2].end(), {b.lo.z, b.hi.z});
    }
    for (auto& a : axes) {
        std::sort(a.begin(), a.end());
        a.erase(std::unique(a.begin(), a.end()), a.end());
    }
    auto inside = [&](long long i, long long j, long long k) {
        if (i < 0 || j < 0 || k < 0 || i + 1 >= static_cast<long long>(axes[0].size()) || j + 1 >= static_cast<long long>(axes[1].size()) ||
            k + 1 >= static_cast<long long>(axes[2].size()))
            return false;
        const Vec3 centre{(axes[0][i] + axes[0][i + 1]) * 0.5, (axes[1][j] + axes[1][j + 1]) * 0.5, (axes[2][k] + axes[2][k + 1]) * 0.5};
        for (const Box& b : boxes)
            if (b.contains(centre)) return true;
        return false;
    };
    Mesh m;
    for (long long i = 0; i + 1 < static_cast<long long>(axes[0].size()); ++i)
        for (long long j = 0; j + 1 < static_cast<long long>(axes[1].size()); ++j)
            for (long long k = 0; k + 1 < static_cast<long long>(axes[2].size()); ++k) {
                if (!inside(i, j, k)) continue;
                const double x0 = axes[0][i], x1 = axes[0][i + 1], y0 = axes[1][j], y1 = axes[1][j + 1], z0 = axes[2][k], z1 = axes[2][k + 1];
                if (!inside(i - 1, j, k)) add_rect(m, 0, -1, x0, y0, y1, z0, z1);
                if (!inside(i + 1, j, k)) add_rect(m, 0, +1, x1, y0, y1, z0, z1);
                if (!inside(i, j - 1, k)) add_rect(m, 1, -1, y0, z0, z1, x0, x1);
                if (!inside(i, j + 1, k)) add_rect(m, 1, +1, y1, z0, z1, x0, x1);
                if (!inside(i, j, k - 1)) add_rect(m, 2, -1, z0, x0, x1, y0, y1);
                if (!inside(i, j, k + 1)) add_rect(m, 2, +1, z1, x0, x1, y0, y1);
            }
    return weld(m);
}

// The exterior of the union of the 5 cm cube [0, 0.05]^3 and the 1 mm plate [0.049, 0.079] x [0.02, 0.021] x
// [0.02, 0.04]: the plate's buried cap is absent, the cube face carries its footprint.
IndexedMesh plate_union_exterior() {
    return union_exterior({Box{{0, 0, 0}, {0.05, 0.05, 0.05}}, Box{{0.049, 0.02, 0.02}, {0.079, 0.021, 0.04}}});
}

// The exterior of the union of the palm [0, 0.1] x [0, 0.03] x [0, 0.02] and four fingers [x0, x0 + 0.02] x
// [0.028, 0.09] x [0.004, 0.016], x0 = 0.004 + 0.025 f: the finger roots are buried.
IndexedMesh fingers_union_exterior() {
    std::vector<Box> boxes{Box{{0, 0, 0}, {0.1, 0.03, 0.02}}};
    for (int f = 0; f < 4; ++f) {
        const double x0 = 0.004 + f * 0.025;
        boxes.push_back(Box{{x0, 0.028, 0.004}, {x0 + 0.02, 0.09, 0.016}});
    }
    return union_exterior(boxes);
}

double signed_volume(const IndexedMesh& m) {
    double v = 0.0;
    for (const auto& t : m.triangles) {
        const Vec3 &a = m.positions[t[0]], &b = m.positions[t[1]], &c = m.positions[t[2]];
        v += (a.x * (b.y * c.z - b.z * c.y) - a.y * (b.x * c.z - b.z * c.x) + a.z * (b.x * c.y - b.y * c.x)) / 6.0;
    }
    return v;
}

bool closed_manifold(const ValidationReport& v) {
    return v.boundary_edges == 0 && v.non_manifold_edges == 0 && v.inconsistent_winding_edges == 0 && v.repeated_index_triangles == 0 &&
           v.zero_area_triangles == 0;
}

bool same_mesh(const IndexedMesh& a, const IndexedMesh& b) {
    if (a.positions.size() != b.positions.size() || a.triangles != b.triangles) return false;
    for (std::size_t i = 0; i < a.positions.size(); ++i)
        if (a.positions[i].x != b.positions[i].x || a.positions[i].y != b.positions[i].y || a.positions[i].z != b.positions[i].z) return false;
    return true;
}

// Connected loops of the triangles straddling the plane y = level: a digit count by slice (the production count's idea).
std::size_t slice_loops(const IndexedMesh& m, double level) {
    std::vector<std::uint32_t> parent(m.positions.size());
    for (std::uint32_t i = 0; i < parent.size(); ++i) parent[i] = i;
    std::function<std::uint32_t(std::uint32_t)> find = [&](std::uint32_t x) { return parent[x] == x ? x : parent[x] = find(parent[x]); };
    std::set<std::uint32_t> roots;
    std::vector<std::uint32_t> crossing;
    for (const auto& t : m.triangles) {
        const double y0 = m.positions[t[0]].y - level, y1 = m.positions[t[1]].y - level, y2 = m.positions[t[2]].y - level;
        const double lo = std::min({y0, y1, y2}), hi = std::max({y0, y1, y2});
        if (lo < 0.0 && hi > 0.0) {
            parent[find(t[1])] = find(t[0]);
            parent[find(t[2])] = find(t[0]);
            crossing.push_back(t[0]);
        }
    }
    for (std::uint32_t v : crossing) roots.insert(find(v));
    return roots.size();
}

void test_voxel_remesh_sphere() {
    Mesh soup;
    add_sphere(soup, {0.123, -0.045, 0.31}, 0.3, 64, 32);  // off-lattice centre and radius
    const IndexedMesh src = weld(soup);
    const IndexedMesh before = src;
    VoxelRemeshOptions o;
    o.voxel_size_m = 0.01;
    o.smooth_iterations = 0;
    o.threads = 4;
    const VoxelRemeshResult r = voxel_remesh(src, o);
    check(src.positions.size() == before.positions.size() && src.triangles == before.triangles, "remesh leaves the source untouched");
    const ValidationReport v = validate(r.mesh);
    check(closed_manifold(v) && v.components.size() == 1, "sphere remesh is one closed manifold component (boundary " +
                                                            std::to_string(v.boundary_edges) + ", non-manifold " + std::to_string(v.non_manifold_edges) + ")");
    check(r.fill_rule == FillRule::non_zero && r.disputed_corners == 0 && r.surface_cells > 0 && !r.decimated,
          "closed consistently wound sphere: non-zero rule, no disputed corner, undecimated");
    const double expected_area = 4.0 * kPi * 0.3 * 0.3, expected_volume = 4.0 / 3.0 * kPi * 0.3 * 0.3 * 0.3;
    const double area_ratio = v.surface_area_m2 / expected_area, volume_ratio = signed_volume(r.mesh) / expected_volume;
    check(std::abs(area_ratio - 1.0) < 0.03 && std::abs(volume_ratio - 1.0) < 0.03,
          "sphere area and volume within 3 % of the analytic (ratios " + std::to_string(area_ratio) + ", " + std::to_string(volume_ratio) + ")");
    check(volume_ratio > 0.0, "outward winding: positive signed volume");
    const SurfaceDistance d = surface_distance(src, r.mesh, 20000);
    check(d.max_m < o.voxel_size_m, "sphere two-sided maximum distance below the voxel (" + std::to_string(d.max_m) + " m)");
    o.threads = 1;
    const VoxelRemeshResult single = voxel_remesh(src, o);
    check(same_mesh(single.mesh, r.mesh) && single.inside_corners == r.inside_corners, "remesh is identical for 1 and 4 threads");
    // Finer lattice: smaller error (convergence); coarser: larger.
    VoxelRemeshOptions fine = o, coarse = o;
    fine.voxel_size_m = 0.005;
    coarse.voxel_size_m = 0.02;
    const double d_fine = surface_distance(src, voxel_remesh(src, fine).mesh, 20000).max_m;
    const double d_coarse = surface_distance(src, voxel_remesh(src, coarse).mesh, 20000).max_m;
    check(d_fine < d.max_m && d.max_m < d_coarse && d_fine < 0.005 && d_coarse < 0.02,
          "error shrinks with the voxel (5 mm " + std::to_string(d_fine) + ", 10 mm " + std::to_string(d.max_m) + ", 20 mm " + std::to_string(d_coarse) + ")");
    // The Blender route: smooth, decimate to the target; projection to the source removes the smoothing shrinkage.
    VoxelRemeshOptions route = o;
    route.threads = 4;
    route.smooth_iterations = 2;
    route.target_triangles = 2000;
    const VoxelRemeshResult dec = voxel_remesh(src, route);
    const ValidationReport dv = validate(dec.mesh);
    check(dec.decimated && dec.target_met && dec.mesh.triangles.size() <= 2000 && closed_manifold(dv) && dv.components.size() == 1,
          "smoothed and decimated sphere meets 2000 triangles and stays closed");
    const double d_dec = surface_distance(src, dec.mesh, 20000).max_m;
    route.project_to_source = true;
    const double d_proj = surface_distance(src, voxel_remesh(src, route).mesh, 20000).max_m;
    check(d_dec < o.voxel_size_m && d_proj < o.voxel_size_m, "decimated and projected results stay within the voxel");
    std::cout << "voxel sphere 10 mm: " << r.extracted_triangles << " tris, cells " << r.cells[0] << "x" << r.cells[1] << "x" << r.cells[2]
              << ", surface cells " << r.surface_cells << ", area ratio " << area_ratio << ", volume ratio " << volume_ratio << ", max "
              << d.max_m << " m (5 mm " << d_fine << ", 20 mm " << d_coarse << "), decimated 2000: max " << d_dec << ", projected " << d_proj
              << ", " << r.seconds << " s\n";
}

void test_voxel_remesh_components_and_thin_features() {
    // Two spheres 6 mm apart: 2 mm voxels keep two components; 10 mm voxels merge them (the gap is below the cell),
    // which the component count shows while the bridge stays within the voxel distance.
    Mesh pair;
    add_sphere(pair, {0.0, 0.0, 0.0}, 0.1, 32, 16);
    add_sphere(pair, {0.206, 0.0, 0.0}, 0.1, 32, 16);
    const IndexedMesh two = weld(pair);
    VoxelRemeshOptions o;
    o.smooth_iterations = 0;
    o.threads = 4;
    o.voxel_size_m = 0.002;
    const VoxelRemeshResult apart = voxel_remesh(two, o);
    check(validate(apart.mesh).components.size() == 2 && closed_manifold(validate(apart.mesh)), "two spheres 6 mm apart stay two components at 2 mm voxels");
    o.voxel_size_m = 0.01;
    const VoxelRemeshResult merged = voxel_remesh(two, o);
    const SurfaceDistance bridge = surface_distance(two, merged.mesh, 20000);
    // The bridge of a merge has no guaranteed distance bound (measured 4.8 mm with the boundary-crossing field, 13.9 mm
    // with the nearest-triangle field): the component count reports the merge; the production count gates digits.
    check(validate(merged.mesh).components.size() == 1 && closed_manifold(validate(merged.mesh)) && bridge.b_to_a.max_m > 0.0,
          "at 10 mm voxels the spheres merge into one closed component (bridge " + std::to_string(bridge.b_to_a.max_m) + " m from the source)");
    // A thin plate (1 mm) on a 5 cm cube, as two overlapping boxes: the union is the solid and the overlapping faces
    // are buried, so the distances are measured against the explicit exterior of the union (the soup's buried caps
    // are 1.1 mm from that exterior and would be measured otherwise). 0.5 mm voxels keep the plate within the
    // voxel in both directions; 5 mm voxels lose it, and the exterior-to-result distance (the plate's 3 cm reach)
    // exceeds the voxel, which fails the gate.
    Mesh plated;
    add_box(plated, {0, 0, 0}, {0.05, 0.05, 0.05});
    add_box(plated, {0.049, 0.02, 0.02}, {0.079, 0.021, 0.04});
    const IndexedMesh plate = weld(plated), plate_exterior = plate_union_exterior();
    const ValidationReport pe = validate(plate_exterior);
    check(closed_manifold(pe) && pe.components.size() == 1 && std::abs(signed_volume(plate_exterior) - (0.000125 + 0.03 * 0.001 * 0.02 - 0.001 * 0.001 * 0.02)) < 1e-12,
          "plate union exterior fixture is closed with the union's volume");
    check(validate(plate).non_manifold_edges == 0 && validate(plate).components.size() == 2, "plate soup is two overlapping closed boxes");
    o.voxel_size_m = 0.0005;
    const VoxelRemeshResult kept = voxel_remesh(plate, o);
    const SurfaceDistance d_kept = surface_distance(plate_exterior, kept.mesh, 20000);
    check(closed_manifold(validate(kept.mesh)) && validate(kept.mesh).components.size() == 1 && d_kept.max_m < o.voxel_size_m,
          "0.5 mm voxels keep the 1 mm plate within the voxel of the union exterior (exterior to result " + std::to_string(d_kept.a_to_b.max_m) +
              " m, result to exterior " + std::to_string(d_kept.b_to_a.max_m) + " m)");
    check(std::abs(signed_volume(kept.mesh) / signed_volume(plate_exterior) - 1.0) < 0.02, "the kept plate union holds the union's volume within 2 %");
    o.voxel_size_m = 0.005;
    const VoxelRemeshResult lost = voxel_remesh(plate, o);
    const SurfaceDistance d_lost = surface_distance(plate_exterior, lost.mesh, 20000);
    check(closed_manifold(validate(lost.mesh)) && d_lost.a_to_b.max_m > o.voxel_size_m && d_lost.a_to_b.max_m > 0.02,
          "5 mm voxels lose the plate and the exterior-to-result distance reports it (" + std::to_string(d_lost.a_to_b.max_m) + " m)");
    std::cout << "voxel components: apart " << validate(apart.mesh).components.size() << ", merged " << validate(merged.mesh).components.size()
              << " (bridge " << bridge.b_to_a.max_m << " m); plate kept max " << d_kept.max_m << " m, lost max " << d_lost.a_to_b.max_m << " m\n";
}

void test_voxel_remesh_non_manifold_and_fingers() {
    // A closed box with a floating back-to-back fin, a duplicated triangle and an open flap: the fin and the duplicate
    // cancel under the non-zero rule, the flap is outvoted (disputed corners), and the result is the closed box.
    Mesh soup;
    add_box(soup, {0, 0, 0}, {0.1, 0.1, 0.1});
    const Vec3 fa{0.03, 0.03, 0.03}, fb{0.07, 0.03, 0.03}, fc{0.05, 0.07, 0.05};
    for (const auto& tri : {std::array{fa, fb, fc}, std::array{fa, fc, fb}}) {
        Triangle t;
        t.positions = {tri[0], tri[1], tri[2]};
        soup.triangles.push_back(t);
    }
    soup.triangles.push_back(soup.triangles[3]);  // duplicate of a box triangle
    Triangle flap;
    flap.positions = {Vec3{0.15, 0.0, 0.0}, Vec3{0.25, 0.0, 0.0}, Vec3{0.2, 0.1, 0.1}};
    soup.triangles.push_back(flap);
    const IndexedMesh src = weld(soup);
    const ValidationReport sv = validate(src);
    check(sv.non_manifold_edges > 0 && sv.boundary_edges > 0, "fixture is non-manifold with open edges");
    VoxelRemeshOptions o;
    o.voxel_size_m = 0.004;
    o.smooth_iterations = 0;
    o.threads = 4;
    const VoxelRemeshResult r = voxel_remesh(src, o);
    const ValidationReport v = validate(r.mesh);
    check(closed_manifold(v) && v.components.size() == 1, "fin, duplicate and flap: the result is one closed manifold component");
    check(r.disputed_corners > 0, "the open flap shows up as disputed corners (" + std::to_string(r.disputed_corners) + ")");
    check(std::abs(v.surface_area_m2 / 0.06 - 1.0) < 0.05 && std::abs(signed_volume(r.mesh) / 0.001 - 1.0) < 0.05,
          "box area and volume within 5 % (area " + std::to_string(v.surface_area_m2) + ", volume " + std::to_string(signed_volume(r.mesh)) + ")");
    ValidationOptions so;
    so.self_intersections = true;
    const ValidationReport sx = validate(r.mesh, so);
    check(sx.self_intersecting_pairs == 0 && !sx.self_intersections_incomplete, "the remeshed box does not self-intersect");

    // Fingers: a palm with four 20 mm fingers 5 mm apart (overlapping the palm by 2 mm). 2 mm voxels keep four loops in
    // a slice through the fingers within the voxel distance; 8 mm voxels merge the first three (no lattice plane
    // falls in those two gaps at this lattice, one does in the third): the slice count shows it, as the production
    // count will, and the distance reports the bridge.
    Mesh hand;
    add_box(hand, {0, 0, 0}, {0.1, 0.03, 0.02});
    for (int f = 0; f < 4; ++f) {
        const double x0 = 0.004 + f * 0.025;
        add_box(hand, {x0, 0.028, 0.004}, {x0 + 0.02, 0.09, 0.016});
    }
    const IndexedMesh palm = weld(hand), hand_exterior = fingers_union_exterior();
    const ValidationReport he = validate(hand_exterior);
    check(closed_manifold(he) && he.components.size() == 1 && slice_loops(hand_exterior, 0.06) == 4 &&
              std::abs(signed_volume(hand_exterior) - (0.1 * 0.03 * 0.02 + 4 * 0.02 * 0.06 * 0.012)) < 1e-12,
          "hand union exterior fixture is closed, four loops, the union's volume");
    o.voxel_size_m = 0.002;
    const VoxelRemeshResult fine = voxel_remesh(palm, o);
    const SurfaceDistance d_fine = surface_distance(hand_exterior, fine.mesh, 20000);
    check(closed_manifold(validate(fine.mesh)) && slice_loops(fine.mesh, 0.06) == 4, "2 mm voxels keep four finger loops in the slice");
    check(d_fine.max_m < o.voxel_size_m, "fingers within the voxel distance of the union exterior at 2 mm (exterior to result " +
                                             std::to_string(d_fine.a_to_b.max_m) + " m, result to exterior " + std::to_string(d_fine.b_to_a.max_m) + " m)");
    o.voxel_size_m = 0.008;
    const VoxelRemeshResult coarse = voxel_remesh(palm, o);
    const std::size_t loops = slice_loops(coarse.mesh, 0.06);
    const SurfaceDistance bridge = surface_distance(hand_exterior, coarse.mesh, 20000);
    check(loops == 2, "8 mm voxels merge the first three fingers: " + std::to_string(loops) + " loops in the slice");
    std::cout << "voxel fingers: 2 mm loops " << slice_loops(fine.mesh, 0.06) << " (max " << d_fine.max_m << " m), 8 mm loops " << loops
              << " (max distance " << bridge.max_m << " m, voxel 0.008: " << (bridge.max_m > 0.008 ? "beyond, the distance gate fails" : "within, only the count catches it")
              << ")\n";
}

void test_voxel_remesh_refusals() {
    Mesh soup;
    add_sphere(soup, {0, 0, 0}, 0.3, 16, 8);
    const IndexedMesh src = weld(soup);
    auto refused = [&](const VoxelRemeshOptions& o, const std::string& needle) {
        try {
            voxel_remesh(src, o);
        } catch (const std::invalid_argument& e) {
            return std::string(e.what()).find(needle) != std::string::npos;
        }
        return false;
    };
    VoxelRemeshOptions o;
    o.voxel_size_m = 0.0001;
    check(refused(o, "max_cells"), "a lattice beyond max_cells is refused by name");
    o = {};
    check(refused(o, "voxel_size_m"), "zero voxel refused");
    o.voxel_size_m = 0.01;
    o.smooth_factor = 2.0;
    check(refused(o, "smooth_factor"), "smooth factor above 1 refused");
    o = {};
    o.voxel_size_m = 0.01;
    bool empty_refused = false;
    try {
        voxel_remesh(IndexedMesh{}, o);
    } catch (const std::invalid_argument&) {
        empty_refused = true;
    }
    check(empty_refused, "empty mesh refused");
    // An open sheet is not a solid: the majority classifies nothing inside and no surface is extracted.
    const VoxelRemeshResult sheet = voxel_remesh(grid(8, Split::None, flat, false), o);
    check(sheet.extracted_triangles == 0 && sheet.mesh.triangles.empty() && sheet.disputed_corners > 0,
          "an open sheet yields no closed volume and shows disputed corners (" + std::to_string(sheet.disputed_corners) + ")");
}

// Closed polyhedron from float32 vertices (as a GLB holds them) and a face list, welded like the operations' loader.
IndexedMesh polyhedron(const std::vector<double>& p, const std::vector<std::uint32_t>& faces) {
    Mesh soup;
    for (std::size_t f = 0; f + 2 < faces.size(); f += 3) {
        Triangle t;
        for (std::size_t k = 0; k < 3; ++k) t.positions[k] = {p[faces[f + k] * 3], p[faces[f + k] * 3 + 1], p[faces[f + k] * 3 + 2]};
        soup.triangles.push_back(t);
    }
    return weld(soup);
}

// Regression (root seq 2065): without smoothing, the extracted vertices of a planar face that lie on one lattice plane are
// collinear, the decimation keeps some of those triangles (meshoptimizer's float32 flip test lets them through) and the
// degenerate-triangle post-pass collapsed them without a link-condition check. Inputs found with the UNFIXED executable
// (search_polyhedra2.py in the lane's memprobe folder; GLB float32 vertices rebuilt exactly here): a rotated tetrahedron
// at 4 mm / 3,000 triangles (74,224 extracted, 14 collapsed, 1 non-manifold edge) and a rotated box at 4 mm / 1,500
// (101,744 extracted, 14 collapsed, 4 non-manifold edges). 19 of 80 such inputs ended non-manifold before the fix.
void test_voxel_remesh_degenerate_collapse_regression() {
    struct Case {
        const char* name;
        std::vector<double> p;
        std::vector<std::uint32_t> faces;
        double voxel_m;
        std::size_t target, extracted, unfixed_non_manifold;
    };
    const std::vector<Case> cases = {
        {"rotated tetrahedron",
         {0.14647218585014343, 0.08728047460317612, 0.030463365837931633, 0.0014596758410334587, -0.060361381620168686,
          -0.16234029829502106, -0.13561756908893585, 0.10565448552370071, 0.021095141768455505, -0.012314295396208763,
          -0.13257357478141785, 0.11078178882598877},
         {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2},
         0.004, 3000, 74224, 1},
        {"rotated box",
         {-0.09399500489234924, -0.11968953907489777, 0.04288768768310547, 0.05701422691345215, -0.06111862137913704,
          -0.134215846657753, 0.01916886866092682, 0.11302632838487625, -0.10889262706041336, -0.13184036314487457,
          0.054455410689115524, 0.0682109072804451, -0.01916886866092682, -0.11302632838487625, 0.10889262706041336,
          0.13184036314487457, -0.054455410689115524, -0.0682109072804451, 0.09399500489234924, 0.11968953907489777,
          -0.04288768768310547, -0.05701422691345215, 0.06111862137913704, 0.134215846657753},
         {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7},
         0.004, 1500, 101744, 4},
    };
    for (const Case& c : cases) {
        VoxelRemeshOptions o;
        o.voxel_size_m = c.voxel_m;
        o.target_triangles = c.target;
        o.smooth_iterations = 0;
        o.threads = 4;
        const VoxelRemeshResult r = voxel_remesh(polyhedron(c.p, c.faces), o);
        const ValidationReport v = validate(r.mesh);
        const std::string at = std::string(c.name) + ": ";
        check(r.extracted_triangles == c.extracted, at + "the same input as the CLI run (" + std::to_string(r.extracted_triangles) + " extracted)");
        check(r.decimated && r.degenerate_triangles_collapsed > 0, at + "the degenerate post-pass ran (" +
                                                                       std::to_string(r.degenerate_triangles_collapsed) + " triangles collapsed)");
        check(v.non_manifold_edges == 0 && v.boundary_edges == 0 && v.inconsistent_winding_edges == 0 && v.repeated_index_triangles == 0,
              at + "no non-manifold, boundary or inconsistent edge after the post-pass (unfixed: " + std::to_string(c.unfixed_non_manifold) +
                  " non-manifold; now " + std::to_string(v.non_manifold_edges) + ")");
        check(v.zero_area_triangles == r.degenerate_triangles_kept,
              at + "every zero-area triangle left is a refused one and is reported (" + std::to_string(r.degenerate_triangles_kept) + ")");
        std::cout << "degenerate regression " << c.name << ": extracted " << r.extracted_triangles << ", result " << r.mesh.triangles.size()
                  << ", collapsed " << r.degenerate_triangles_collapsed << ", kept " << r.degenerate_triangles_kept << ", non-manifold "
                  << v.non_manifold_edges << ", zero-area " << v.zero_area_triangles << '\n';
    }
}

// Octahedron of radius r (vertices +x, -x, +y, -y, +z, -z), outward counter-clockwise faces.
IndexedMesh octahedron_mesh(double r) {
    IndexedMesh m;
    m.positions = {{r, 0, 0}, {-r, 0, 0}, {0, r, 0}, {0, -r, 0}, {0, 0, r}, {0, 0, -r}};
    m.triangles = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4}, {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

// Splits edge (a, b) at point `at`: every triangle on the edge becomes two, around the new vertex.
IndexedMesh split_edge(IndexedMesh m, std::uint32_t a, std::uint32_t b, Vec3 at) {
    const auto mid = static_cast<std::uint32_t>(m.positions.size());
    m.positions.push_back(at);
    std::vector<std::array<std::uint32_t, 3>> triangles;
    for (const auto& t : m.triangles) {
        int k = -1;
        for (int e = 0; e < 3; ++e)
            if ((t[e] == a && t[(e + 1) % 3] == b) || (t[e] == b && t[(e + 1) % 3] == a)) k = e;
        if (k < 0) {
            triangles.push_back(t);
            continue;
        }
        const std::uint32_t x = t[k], y = t[(k + 1) % 3], c = t[(k + 2) % 3];
        triangles.push_back({x, mid, c});
        triangles.push_back({mid, y, c});
    }
    m.triangles = std::move(triangles);
    m.material_domain.assign(m.triangles.size(), 0);
    return m;
}

bool closed_and_manifold(const IndexedMesh& m) {
    const ValidationReport v = validate(m);
    return v.boundary_edges == 0 && v.non_manifold_edges == 0 && v.inconsistent_winding_edges == 0 && v.repeated_index_triangles == 0;
}

// The degenerate-triangle post-pass on hand-built closed meshes: a safe needle is collapsed; a collapse that breaks the
// link condition (vertex part: an extra common neighbour; edge part: the tetrahedron) is refused and its zero-area
// triangles stay and are counted; the naive merge the unfixed post-pass applied makes the bipyramid non-manifold.
void test_collapse_degenerate_triangles() {
    // Safe: octahedron edge (+x, +y) split 1.4e-14 m from +x: two needles; one collapse restores the octahedron.
    IndexedMesh needle = split_edge(octahedron_mesh(0.1), 0, 2, Vec3{0.1 - 1e-13, 1e-13, 0.0});
    check(closed_and_manifold(needle) && validate(needle).zero_area_triangles == 2, "needle fixture is closed, manifold, two zero-area triangles");
    const DegenerateCollapseReport safe = collapse_degenerate_triangles(needle, 1e-14);
    check(safe.collapses == 1 && safe.collapsed_triangles == 2 && safe.kept_zero_area == 0 && safe.rounds == 1,
          "safe needle: one collapse removes both needles (" + std::to_string(safe.collapses) + " collapses, " +
              std::to_string(safe.collapsed_triangles) + " triangles)");
    check(closed_and_manifold(needle) && needle.triangles.size() == 8 && needle.positions.size() == 6 && validate(needle).zero_area_triangles == 0,
          "safe needle: the octahedron is restored, closed and manifold");

    // Refused, vertex part: a triangular bipyramid whose equator vertices e0 and e1 are 1e-13 m apart. The edge (e0, e1)
    // has apexes {n, s} but e0 and e1 also share e2: collapsing it would glue the two caps into fins.
    IndexedMesh bipyramid;
    bipyramid.positions = {{0, 0, 0}, {1e-13, 0, 0}, {0.1, 0.05, 0}, {0.03, 0.02, 0.1}, {0.03, 0.02, -0.1}};  // e0 e1 e2 n s
    bipyramid.triangles = {{3, 0, 1}, {3, 1, 2}, {3, 2, 0}, {4, 1, 0}, {4, 2, 1}, {4, 0, 2}};
    bipyramid.material_domain.assign(6, 0);
    const IndexedMesh bipyramid_before = bipyramid;
    check(closed_and_manifold(bipyramid) && validate(bipyramid).zero_area_triangles == 2, "bipyramid fixture is closed, manifold, two zero-area triangles");
    IndexedMesh naive = bipyramid;  // what the unfixed post-pass did: merge e1 into e0, drop the triangles that collapse
    std::vector<std::array<std::uint32_t, 3>> merged;
    for (auto t : naive.triangles) {
        for (auto& i : t) i = i == 1 ? 0u : i;
        if (t[0] != t[1] && t[1] != t[2] && t[0] != t[2]) merged.push_back(t);
    }
    naive.triangles = merged;
    naive.material_domain.assign(merged.size(), 0);
    check(validate(naive).non_manifold_edges > 0, "the naive merge of the bipyramid's equator edge is non-manifold (" +
                                                      std::to_string(validate(naive).non_manifold_edges) + " edges)");
    const DegenerateCollapseReport refused = collapse_degenerate_triangles(bipyramid, 1e-14);
    check(refused.collapses == 0 && refused.collapsed_triangles == 0 && refused.kept_zero_area == 2 && refused.rounds == 0,
          "bipyramid: the unsafe collapse is refused, both zero-area triangles are kept and counted");
    check(bipyramid.triangles == bipyramid_before.triangles && bipyramid.positions.size() == bipyramid_before.positions.size() &&
              closed_and_manifold(bipyramid),
          "bipyramid: the mesh is unchanged and stays closed and manifold");

    // Refused, edge part: a tetrahedron whose edge (u, v) is 1e-13 m long; u and v share only the apexes a and b, but
    // a and b form triangles with both u and v.
    IndexedMesh tetra;
    tetra.positions = {{0, 0, 0}, {1e-13, 0, 0}, {0, 0.1, 0}, {0, 0, 0.1}};
    tetra.triangles = {{0, 2, 1}, {0, 1, 3}, {0, 3, 2}, {1, 2, 3}};
    tetra.material_domain.assign(4, 0);
    check(closed_and_manifold(tetra) && validate(tetra).zero_area_triangles == 2, "tetrahedron fixture is closed, manifold, two zero-area triangles");
    const DegenerateCollapseReport tet = collapse_degenerate_triangles(tetra, 1e-14);
    check(tet.collapses == 0 && tet.kept_zero_area == 2 && tetra.triangles.size() == 4 && closed_and_manifold(tetra),
          "tetrahedron: the edge-link case is refused and the mesh is unchanged");

    bool threw = false;
    try {
        collapse_degenerate_triangles(tetra, -1.0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "negative epsilon refused");
    std::cout << "degenerate collapse: needle " << safe.collapses << " collapse / " << safe.collapsed_triangles << " triangles; bipyramid kept "
              << refused.kept_zero_area << " (naive merge non-manifold " << validate(naive).non_manifold_edges << "); tetrahedron kept "
              << tet.kept_zero_area << '\n';
}

void test_thin_neck_stays_connected() {
    const IndexedMesh src = bridged_slab(12, 0.002);
    const auto before = validate(src);
    check(before.components.size() == 1 && before.non_manifold_edges == 0 && before.boundary_edges == 0,
          "bridged slab fixture is one closed manifold component");
    for (const double ratio : {0.2, 0.08, 0.03}) {
        SimplifyOptions o;
        o.target_ratio = ratio;
        o.lock_borders = false;
        const auto s = simplify(src, o);
        check(validate(s.mesh).components.size() == 1, "ratio " + std::to_string(ratio) + ": the plates stay one component");
    }
}

// A UV sphere like Blender's primitive_uv_sphere_add (the frozen LOD fixture of the root review 2026-11-03): `segments`
// meridians and `rings` bands, one UV chart over [0,1]^2 with its seam meridian at u = 0 / 1 and one pole UV per fan
// triangle (the mid u of its segment), scaled to an ellipsoid. Pole and seam positions are exact, so weld closes it.
IndexedMesh uv_sphere(int segments, int rings, const Vec3& scale) {
    Mesh soup;
    const auto point = [&](int i, int j) {
        if (j == 0) return Vec3{0.0, 0.0, scale.z};
        if (j == rings) return Vec3{0.0, 0.0, -scale.z};
        const double phi = kPi * j / rings, theta = 2.0 * kPi * (i % segments) / segments;
        return Vec3{scale.x * std::sin(phi) * std::cos(theta), scale.y * std::sin(phi) * std::sin(theta), scale.z * std::cos(phi)};
    };
    const auto uv = [&](double i, int j) { return Vec2{i / segments, 1.0 - static_cast<double>(j) / rings}; };
    const auto add = [&](const std::array<Vec3, 3>& p, const std::array<Vec2, 3>& t) {
        Triangle tri;
        tri.positions = p;
        tri.uv = t;
        soup.triangles.push_back(tri);
    };
    for (int j = 0; j < rings; ++j)
        for (int i = 0; i < segments; ++i) {
            if (j == 0) {
                add({point(i, 0), point(i, 1), point(i + 1, 1)}, {uv(i + 0.5, 0), uv(i, 1), uv(i + 1, 1)});
            } else if (j == rings - 1) {
                add({point(i, j), point(i, rings), point(i + 1, j)}, {uv(i, j), uv(i + 0.5, rings), uv(i + 1, j)});
            } else {
                add({point(i, j), point(i, j + 1), point(i + 1, j + 1)}, {uv(i, j), uv(i, j + 1), uv(i + 1, j + 1)});
                add({point(i, j), point(i + 1, j + 1), point(i + 1, j)}, {uv(i, j), uv(i + 1, j + 1), uv(i + 1, j)});
            }
        }
    return weld(soup);
}

// Triangles uv.islands flags at 4096 px and 1 px/cm whose UV area is still above its epsilon: near-zero positive area.
std::size_t near_zero_uv_triangles(const IndexedMesh& m) {
    UvIslandOptions o;
    o.density_floor_px_cm = 1.0;
    std::size_t n = 0;
    for (const UvTriangleDiagnostic& d : analyze_uv_islands(m, o).triangles) n += d.under_floor && !d.degenerate_uv;
    return n;
}

// True when every corner UV of m is a corner UV the source has at the same position (UVs are copied, never invented).
bool corner_uvs_from(const IndexedMesh& source, const IndexedMesh& m) {
    std::map<std::tuple<double, double, double>, std::set<std::pair<double, double>>> uvs;
    for (std::size_t t = 0; t < source.triangles.size(); ++t)
        for (std::size_t k = 0; k < 3; ++k) {
            const Vec3& p = source.positions[source.triangles[t][k]];
            uvs[{p.x, p.y, p.z}].insert({(*source.corner_uv)[t][k].x, (*source.corner_uv)[t][k].y});
        }
    for (std::size_t t = 0; t < m.triangles.size(); ++t)
        for (std::size_t k = 0; k < 3; ++k) {
            const Vec3& p = m.positions[m.triangles[t][k]];
            const auto it = uvs.find({p.x, p.y, p.z});
            if (it == uvs.end() || !it->second.count({(*m.corner_uv)[t][k].x, (*m.corner_uv)[t][k].y})) return false;
        }
    return true;
}

// A triangle fan around one free centre: `ring` (position, UV) counterclockwise, every ring vertex on the open border,
// so with locked borders the centre is the only vertex the simplifier can collapse (onto its cheapest ring vertex).
void add_fan(Mesh& soup, const Vec3& centre, const Vec2& centre_uv, const std::vector<std::pair<Vec3, Vec2>>& ring) {
    for (std::size_t k = 0; k < ring.size(); ++k) {
        Triangle t;
        t.positions = {centre, ring[k].first, ring[(k + 1) % ring.size()].first};
        t.uv = std::array<Vec2, 3>{centre_uv, ring[k].second, ring[(k + 1) % ring.size()].second};
        soup.triangles.push_back(t);
    }
}

// LOD UV legality (root review 2026-11-03, seq 2122/2141/2142): meshoptimizer weighs UVs only in its error, so its
// collapses can rebuild triangles whose unchanged source corners lie almost on one UV line (zero or near-zero UV area,
// a density far under the floor) or turn against their chart. The guard locks the corners and the source 1-ring of
// every rebuilt triangle that loses its chart orientation, its UV area or the uv.islands density floor and reruns from
// the original: none survives, every corner UV is a source corner UV of the same position, the loop ends, and a target
// the locks or the error bound prevent is reported unmet, never relaxed. The frozen Blender-sphere fixture of the root
// review runs through the CLI (ops_geometry_tests.ps1); here the cases are built so the collapse is forced.
void test_uv_legality_guard() {
    // A Blender-like polar UV sphere at the pipeline's LOD calls (engine_export_stage.py lod_levels: --ratio R
    // --uv-weight 10 --max-error E, seams collapse along, borders locked; E = 1, 2 and 4 % of the 1.2 m height): its
    // unguarded levels are legal, so the guard must leave them exactly as they are.
    const IndexedMesh src = uv_sphere(64, 32, {0.15, 0.1, 0.6});
    const UvDefectCounts source = uv_defect_counts(src);
    check(src.triangles.size() == 3968 && source.checked && source.flipped == 0 && source.folded == 0 && source.degenerate == 0 &&
              source.under_floor == 0 && source.overlap_pairs == 0 && source.overlap_complete,
          "the polar UV sphere fixture is clean at 4096 px and 1 px/cm");
    for (const auto& [ratio, bound] : {std::pair{0.5, 0.012}, std::pair{0.25, 0.024}, std::pair{0.125, 0.048}}) {
        SimplifyOptions o;
        o.target_ratio = ratio;
        o.uv_weight = 10.0;
        o.max_error_m = bound;
        const SimplifyResult off = simplify(src, o);
        const UvDefectCounts off_uv = uv_defect_counts(off.mesh);
        o.uv_texture_px = 4096;
        const SimplifyResult on = simplify(src, o);
        const UvDefectCounts on_uv = uv_defect_counts(on.mesh);
        const std::string level = "ratio " + std::to_string(ratio) + ": ";
        check(on_uv.flipped == 0 && on_uv.folded == 0 && on_uv.degenerate == 0 && on_uv.under_floor == 0 && on_uv.overlap_pairs == 0 &&
                  on_uv.overlap_complete && on.uv_illegal_in_result == 0 && corner_uvs_from(src, on.mesh),
              level + "the guarded LOD is UV-clean and copies source corner UVs");
        check(on.target_met == (on.result_triangles <= on.target_triangles) && on.passes >= 1 && on.passes <= src.positions.size() + 1,
              level + "target_met is the plain count and the relock loop ends");
        if (off_uv.flipped + off_uv.folded + off_uv.degenerate + off_uv.under_floor == 0)
            check(on.uv_illegal_candidates == 0 && on.passes == off.passes && on.mesh.triangles == off.mesh.triangles &&
                      same_uv(on.mesh, off.mesh),
                  level + "a legal unguarded level is left exactly as it is");
        std::cout << "uv guard polar " << level << "off " << off.result_triangles << "/" << off.target_triangles << " tris (flipped "
                  << off_uv.flipped << ", degenerate " << off_uv.degenerate << ", under floor " << off_uv.under_floor << "); on "
                  << on.result_triangles << " tris, rejected " << on.uv_illegal_candidates << ", passes " << on.passes << '\n';
    }

    // Near-zero positive UV area (the frozen fixture's LOD2 triangle 676): three corners on a curved line whose UVs differ
    // by 1e-7 in u. The free centre sits next to the top one in 3D, so the cheapest collapse rebuilds the line-only
    // triangle: UV area 2.5e-8 (above the 1e-12 epsilon, not degenerate) at a density far under 1 px/cm.
    Mesh line_soup;
    add_fan(line_soup, {0.03, 0.95, 0.1}, {0.3, 0.7},
            {{{0.0, 0.0, 0.0}, {0.25 + 2e-7, 0.25}}, {{0.5, 0.0, 0.0}, {0.75, 0.25}}, {{0.5, 1.0, 0.0}, {0.75, 0.75}},
             {{0.0, 1.0, 0.1}, {0.25 + 2e-7, 0.75}}, {{-0.05, 0.5, 0.0}, {0.25 + 1e-7, 0.5}}});
    const IndexedMesh line = weld(line_soup);
    const UvDefectCounts line_source = uv_defect_counts(line);
    check(line.triangles.size() == 5 && line_source.flipped == 0 && line_source.degenerate == 0 && line_source.under_floor == 0,
          "the near-line fan is clean at 4096 px and 1 px/cm");
    SimplifyOptions fan;
    fan.target_triangles = 3;
    fan.uv_weight = 0.0;
    const SimplifyResult line_off = simplify(line, fan);
    check(line_off.result_triangles == 3 && near_zero_uv_triangles(line_off.mesh) == 1 && uv_defect_counts(line_off.mesh).degenerate == 0,
          "without the guard the collapse rebuilds one near-zero positive UV triangle (above the epsilon, under the floor)");
    fan.uv_texture_px = 4096;
    const SimplifyResult line_on = simplify(line, fan);
    check(!line_on.target_met && line_on.result_triangles == 5 && line_on.uv_illegal_candidates == 1 && line_on.uv_illegal_in_result == 0 &&
              line_on.passes == 2 && near_zero_uv_triangles(line_on.mesh) == 0 && corner_uvs_from(line, line_on.mesh),
          "the guard refuses it: the collapse is locked away, the source stays and the unmet target is explicit");

    // Touching mirrored charts (seq 2141): the right fan (mirrored UVs, clockwise) and one large left triangle
    // (counterclockwise) share the mirror edge c0-c1 with identical UVs, so c0 and c1 are one render vertex each with
    // incident triangles of both signs. Collapsing the free centre onto its 3D neighbour t turns the right-chart triangle
    // (t, p2, c1) counterclockwise. Summed signed areas would let the large left triangle at c1 outvote t and p2 and wave
    // it through; c1 has no orientation and never votes, so the oriented corners t and p2 refuse it.
    Mesh mirror_soup;
    const Vec3 c0{0.0, -0.1, 0.0}, c1{0.0, 0.1, 0.0};
    const Vec2 c0_uv{0.5, 0.25}, c1_uv{0.5, 0.75};
    add_fan(mirror_soup, {0.05, 0.0, 0.01}, {0.375, 0.5},
            {{c0, c0_uv}, {{0.1, -0.1, 0.0}, {0.25, 0.25}}, {{0.055, 0.0, 0.01}, {0.25, 0.625}}, {{0.1, 0.1, 0.0}, {0.425, 0.625}}, {c1, c1_uv}});
    Triangle left;
    left.positions = {c0, c1, Vec3{-0.1, 0.0, 0.0}};
    left.uv = std::array<Vec2, 3>{c0_uv, c1_uv, Vec2{0.0, 0.5}};
    mirror_soup.triangles.push_back(left);
    const IndexedMesh mirror = weld(mirror_soup);
    const auto against_chart = [](const IndexedMesh& m) {  // right chart (x >= 0) turns clockwise, the left one counterclockwise
        std::size_t n = 0;
        for (std::size_t t = 0; t < m.triangles.size(); ++t) {
            bool right = true;
            for (const std::uint32_t i : m.triangles[t]) right = right && m.positions[i].x >= 0.0;
            const auto& q = (*m.corner_uv)[t];
            const double s = (q[1].x - q[0].x) * (q[2].y - q[0].y) - (q[1].y - q[0].y) * (q[2].x - q[0].x);
            n += right ? s >= 0.0 : s <= 0.0;
        }
        return n;
    };
    const UvDefectCounts mirror_source = uv_defect_counts(mirror);
    check(mirror.triangles.size() == 6 && against_chart(mirror) == 0 && mirror_source.degenerate == 0 && mirror_source.under_floor == 0,
          "the touching mirrored fixture keeps each chart's turn and the density floor");
    SimplifyOptions mirrored;
    mirrored.target_triangles = 4;
    mirrored.uv_weight = 0.0;
    const SimplifyResult mirror_off = simplify(mirror, mirrored);
    check(mirror_off.result_triangles == 4 && against_chart(mirror_off.mesh) == 1,
          "without the guard the collapse turns one right-chart triangle against its chart at the shared vertex");
    mirrored.uv_texture_px = 4096;
    const SimplifyResult mirror_on = simplify(mirror, mirrored);
    check(mirror_on.uv_unoriented_vertices == 2 && against_chart(mirror_on.mesh) == 0 && mirror_on.uv_illegal_candidates == 1 &&
              mirror_on.uv_illegal_in_result == 0 && !mirror_on.target_met && mirror_on.result_triangles == 6 &&
              corner_uvs_from(mirror, mirror_on.mesh),
          "the shared vertices never vote: the oriented corners refuse the turned triangle and the unmet target is explicit");
    std::cout << "uv guard fans: near-line off " << near_zero_uv_triangles(line_off.mesh) << " near-zero, on " << line_on.result_triangles
              << " tris in " << line_on.passes << " passes; mirrored off " << against_chart(mirror_off.mesh) << " against its chart, on "
              << mirror_on.result_triangles << " tris, unoriented " << mirror_on.uv_unoriented_vertices << '\n';

    // Termination and an explicit refusal: at an unreachable floor every rebuilt triangle is illegal, so the locks grow
    // pass after pass until no collapse is left; the result keeps only source triangles and reports the target unmet.
    SimplifyOptions strict;
    strict.target_ratio = 0.25;
    strict.uv_weight = 10.0;
    strict.max_error_m = 0.024;
    strict.uv_texture_px = 4096;
    strict.uv_density_floor_px_cm = 1e6;
    const SimplifyResult locked = simplify(src, strict);
    const bool only_source = std::all_of(locked.mesh.source_triangle.begin(), locked.mesh.source_triangle.end(),
                                         [](std::uint32_t s) { return s != kNoSourceTriangle; });
    check(!locked.target_met && locked.result_triangles > locked.target_triangles && locked.uv_illegal_candidates > 0 &&
              locked.uv_illegal_in_result == 0 && only_source && locked.passes >= 2 && locked.passes <= src.positions.size() + 1,
          "an unreachable floor locks until no rebuilt triangle is left: the loop ends and the unmet target is explicit");
    std::cout << "uv guard at an unreachable floor: " << locked.result_triangles << "/" << locked.target_triangles << " tris, rejected "
              << locked.uv_illegal_candidates << ", locked " << locked.locked_positions << " of " << src.positions.size() << ", passes "
              << locked.passes << '\n';
}

// The scenes of surface_probe_tests.ps1: two boxes of 1 x 1 x 0.2 m, 0.5 m apart, in one mesh; a square 3 m up; and two
// squares of 0.1 m with a UV and a material each, the second one mirrored in the UV.
void write_probe_scenes(const std::filesystem::path& folder) {
    const auto write = [&](const char* name, const std::vector<std::array<double, 3>>& positions, const std::vector<std::array<int, 4>>& faces) {
        fbx::Scene scene;
        scene.name = "Probe";
        fbx::Mesh mesh;
        mesh.name = mesh.node = "Probe";
        mesh.positions = positions;
        mesh.face_offsets.assign(1, 0);
        for (const auto& f : faces) {
            mesh.corners.insert(mesh.corners.end(), f.begin(), f.end());
            mesh.face_offsets.push_back(static_cast<std::uint32_t>(mesh.corners.size()));
        }
        scene.meshes.push_back(std::move(mesh));
        std::ofstream(folder / name, std::ios::binary) << fbx::serialize_scene(scene);
    };
    std::vector<std::array<double, 3>> positions;
    std::vector<std::array<int, 4>> faces;
    for (const double z : {0.0, 0.7}) {
        const int b = static_cast<int>(positions.size());
        for (const double h : {z, z + 0.2})
            for (const auto& c : {std::array{0.0, 0.0}, std::array{1.0, 0.0}, std::array{1.0, 1.0}, std::array{0.0, 1.0}}) positions.push_back({c[0], c[1], h});
        for (const auto& f : {std::array{0, 3, 2, 1}, std::array{4, 5, 6, 7}, std::array{0, 1, 5, 4}, std::array{1, 2, 6, 5}, std::array{2, 3, 7, 6}, std::array{3, 0, 4, 7}})
            faces.push_back({b + f[0], b + f[1], b + f[2], b + f[3]});
    }
    write("boxes.uzsource", positions, faces);
    write("square.uzsource", {{0.0, 0.0, 3.0}, {1.0, 0.0, 3.0}, {1.0, 2.0, 3.0}, {0.0, 1.0, 3.0}}, {{0, 1, 2, 3}});

    fbx::Scene scene;
    scene.name = "Sheets";
    scene.materials.resize(3);
    scene.materials[0].name = "Skin";
    scene.materials[1].name = "Horn";
    scene.materials[2].name = "Unused";
    fbx::Mesh mesh;
    mesh.name = mesh.node = "Sheets_Low";
    mesh.materials = {1, 0};  // the slots are in another order than the document
    mesh.face_materials = {1, 1, 0, 0};
    mesh.face_offsets = {0, 3, 6, 9, 12};
    mesh.uv_layers.push_back({"UVMap", {}});
    const std::array<fbx::Double2, 4> square{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    for (const std::uint32_t k : {0u, 1u}) {
        for (const auto& c : square) mesh.positions.push_back({k + c[0] / 10, c[1] / 10, 0});
        for (const std::uint32_t c : {0u, 1u, 2u, 0u, 2u, 3u}) {
            mesh.corners.push_back(k * 4 + c);
            mesh.uv_layers[0].values.push_back({0.125 + 0.5 * k + 0.25 * (k ? 1 - square[c][0] : square[c][0]), 0.125 + 0.25 * square[c][1]});
        }
    }
    scene.meshes.push_back(std::move(mesh));
    std::ofstream(folder / "sheets.uzsource", std::ios::binary) << fbx::serialize_scene(scene);
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--scene") {
            write_probe_scenes(argv[2]);
            return 0;
        }
        test_validation_known_answer();
        test_self_intersections();
        test_uv_seam_kept();
        test_material_boundary_kept();
        test_small_components_survive();
        test_lod_chain();
        test_disconnected_bones();
        test_degenerate_input();
        test_stale_lod_invalidated();
        test_source_fin_kept();
        test_thin_layers_stay_manifold();
        test_thin_neck_stays_connected();
        test_uv_legality_guard();
        test_defect_comparisons();
        test_voxel_remesh_sphere();
        test_voxel_remesh_components_and_thin_features();
        test_voxel_remesh_non_manifold_and_fingers();
        test_voxel_remesh_refusals();
        test_voxel_remesh_degenerate_collapse_regression();
        test_collapse_degenerate_triangles();
        test_invalid_options();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
        return 1;
    }
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "geometry_tests passed\n";
    return 0;
}
