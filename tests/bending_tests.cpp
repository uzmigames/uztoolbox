// Smoothing by a length: what it takes away, what it leaves, and that the density of the mesh does not matter. The solver under it, by itself.
#include "uzasset/bending.hpp"
#include "uzasset/sparse_cholesky.hpp"
#include "uzasset/surface_edit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

using namespace uzasset;

namespace {

constexpr double kTurn = 2 * std::numbers::pi;
int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}
bool close_to(double a, double b, double room) { return std::abs(a - b) <= room; }

// A net of nx by ny cells, each point by `at` from 0..1 and 0..1. `round`: the first column is also the last one. `cut`: triangles, else four-sided.
fbx::Mesh net(int nx, int ny, const std::function<fbx::Double3(double, double)>& at, bool cut, bool round = false) {
    fbx::Mesh mesh;
    mesh.name = mesh.node = "Net";
    const int columns = round ? nx : nx + 1;
    for (int y = 0; y <= ny; ++y)
        for (int x = 0; x < columns; ++x) mesh.positions.push_back(at(static_cast<double>(x) / nx, static_cast<double>(y) / ny));
    mesh.face_offsets.assign(1, 0);
    const auto face = [&](std::initializer_list<std::uint32_t> corners) {
        mesh.corners.insert(mesh.corners.end(), corners);
        mesh.face_offsets.push_back(static_cast<std::uint32_t>(mesh.corners.size()));
    };
    for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) {
            const auto point = [&](int i, int j) { return static_cast<std::uint32_t>(j * columns + i % columns); };
            const std::uint32_t a = point(x, y), b = point(x + 1, y), c = point(x + 1, y + 1), d = point(x, y + 1);
            if (!cut) face({a, b, c, d});
            else face({a, b, c}), face({a, c, d});
        }
    return mesh;
}

EditReport smooth(fbx::Mesh& mesh, const SmoothOptions& options, std::vector<double> shares = {}) {
    if (shares.empty()) shares.assign(mesh.positions.size(), 1);
    return smooth_region(mesh, join_places(mesh), shares, options);
}
SmoothOptions by(double length) {
    SmoothOptions o;
    o.length = length;
    return o;
}

// How much of a wave along x stays in the middle of a sheet of 0.4 x 0.2 m.
double kept(double wave, double length, int nx, int ny, bool cut) {
    constexpr double high = 1e-4;
    fbx::Mesh mesh = net(nx, ny, [&](double u, double v) { return fbx::Double3{0.4 * u, 0.2 * v, high * std::cos(kTurn * (0.4 * u - 0.2) / wave)}; }, cut);
    smooth(mesh, by(length));
    double both = 0, whole = 0;
    for (const fbx::Double3& p : mesh.positions)
        if (close_to(p[0], 0.2, 0.05) && close_to(p[1], 0.1, 0.03)) {
            const double c = std::cos(kTurn * (p[0] - 0.2) / wave);
            both += p[2] * c, whole += high * c * c;
        }
    return both / whole;
}

void test_solver() {
    // A net of 40 x 30 whose points pull at their neighbours by uneven springs.
    constexpr int nx = 40, ny = 30;
    SparseSymmetric m;
    std::vector<std::array<double, 3>> places, want;
    m.start.assign(1, 0);
    const auto spring = [](int a, int b) { return 1 + 0.5 * std::sin(1.7 * (a + b) + 0.3 * std::abs(a - b)); };
    for (int y = 0; y < ny; ++y)
        for (int x = 0; x < nx; ++x) {
            const int i = y * nx + x;
            std::map<std::uint32_t, double> row;
            double sum = 0.01;
            for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
                if (x + dx < 0 || x + dx >= nx || y + dy < 0 || y + dy >= ny) continue;
                const int j = i + dx + dy * nx;
                row[static_cast<std::uint32_t>(j)] = -spring(i, j), sum += spring(i, j);
            }
            row[static_cast<std::uint32_t>(i)] = sum;
            for (const auto& [j, value] : row) m.column.push_back(j), m.value.push_back(value);
            m.start.push_back(m.column.size());
            places.push_back({static_cast<double>(x), static_cast<double>(y), 0.0});
            want.push_back({std::sin(0.1 * i), 1.0 * x, 1.0});
        }
    std::vector<std::array<double, 3>> x(want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        for (std::size_t k = m.start[i]; k < m.start[i + 1]; ++k)
            for (std::size_t c = 0; c < 3; ++c) x[i][c] += m.value[k] * want[m.column[k]][c];
    const SparseCholesky factor(m, places, std::size_t{1} << 30);
    factor.solve(x);
    double off = 0;
    for (std::size_t i = 0; i < want.size(); ++i)
        for (std::size_t c = 0; c < 3; ++c) off = std::max(off, std::abs(x[i][c] - want[i][c]));
    check(off < 1e-9, "the solver finds the answer, off by " + std::to_string(off));
    bool refused = false;
    try {
        const SparseCholesky small(m, places, 1000);
    } catch (const std::exception&) {
        refused = true;
    }
    check(refused, "a factor beyond the memory is refused before it is made");
}

void test_waves() {
    for (const bool cut : {false, true}) {
        const std::string with = cut ? " (triangles)" : " (four-sided)";
        const double same = kept(0.05, 0.05, 160, 80, cut), half = kept(0.025, 0.05, 160, 80, cut), twice = kept(0.1, 0.05, 160, 80, cut);
        check(close_to(same, 0.5, 0.02), "a wave of the length keeps a half: " + std::to_string(same) + with);
        check(close_to(half, 0.05, 0.015), "one of half the length 1/20: " + std::to_string(half) + with);
        check(close_to(twice, 0.983, 0.01), "one of twice the length stays: " + std::to_string(twice) + with);
    }
    check(close_to(kept(0.05, 0.05, 160, 30, true), 0.5, 0.02), "long thin triangles do the same");
}

void test_density() {
    const auto form = [](double u, double v) {
        return fbx::Double3{0.4 * u, 0.2 * v, 0.004 * std::sin(kTurn * 3 * u) * std::cos(kTurn * v) + 0.001 * std::cos(kTurn * 11 * u + 2 * v)};
    };
    fbx::Mesh coarse = net(80, 40, form, true), fine = net(240, 120, form, true);
    const fbx::Mesh old = coarse;
    smooth(coarse, by(0.05)), smooth(fine, by(0.05));
    double apart = 0, way = 0;
    for (int y = 0; y <= 40; ++y)
        for (int x = 0; x <= 80; ++x) {
            const std::size_t c = static_cast<std::size_t>(y * 81 + x), f = static_cast<std::size_t>(3 * y * 241 + 3 * x);
            apart = std::max(apart, std::abs(coarse.positions[c][2] - fine.positions[f][2]));
            way = std::max(way, std::abs(coarse.positions[c][2] - old.positions[c][2]));
        }
    check(way > 0.0007 && apart < 0.06 * way, "three times the points a side, the same form: apart " + std::to_string(apart * 1000) + " mm of a way of " + std::to_string(way * 1000) + " mm");
}

void test_cylinder() {
    const auto tube = [](double rough) {
        return [rough](double u, double v) {
            const double r = 0.05 + rough * std::sin(kTurn * 30 * u) * std::sin(kTurn * 15 * v);
            return fbx::Double3{r * std::cos(kTurn * u), r * std::sin(kTurn * u), 0.3 * v};
        };
    };
    for (const double rough : {0.0, 0.0005}) {
        fbx::Mesh mesh = net(120, 120, tube(rough), true, true);
        smooth(mesh, by(0.03));
        double least = 1, most = 0;
        for (const fbx::Double3& p : mesh.positions)
            if (close_to(p[2], 0.15, 0.1)) least = std::min(least, std::hypot(p[0], p[1])), most = std::max(most, std::hypot(p[0], p[1]));
        check(least > 0.0499 && most < 0.0501, "a tube of 50 mm stays one: " + std::to_string(least * 1000) + " to " + std::to_string(most * 1000) + " mm");
    }
}

void test_held() {
    const auto rough = [](double u, double v) { return fbx::Double3{0.2 * u, 0.2 * v, 0.001 * std::sin(40 * u + 3) * std::cos(37 * v)}; };
    const auto at = [](int x, int y) { return static_cast<std::size_t>(y * 41 + x); };
    const fbx::Mesh old = net(40, 40, rough, true);

    fbx::Mesh rim = old;
    const EditReport r = smooth(rim, by(0.05));
    bool stays = true;
    for (int k = 0; k <= 40; ++k)
        for (const std::size_t v : {at(k, 0), at(k, 40), at(0, k), at(40, k)}) stays = stays && rim.positions[v] == old.positions[v];
    check(stays, "an open rim stays bit for bit");
    check(r.length.rim_edges == 160 && r.length.held == 160 && r.length.sharp_edges == 0 && r.length.seam_edges == 0 && r.moved == 39 * 39, "the rim is counted, and all else moves");

    // A seam down the middle: other UV on the right half; then another material.
    fbx::Mesh seam = old;
    fbx::UvLayer uv;
    uv.name = "UVMap";
    for (std::size_t c = 0; c < seam.corners.size(); ++c) {
        const fbx::Double3& p = seam.positions[seam.corners[c]];
        uv.values.push_back({p[0] + ((c / 6) % 40 >= 20 ? 1 : 0), p[1]});
    }
    seam.uv_layers.push_back(uv);
    fbx::Mesh material = old;
    for (std::size_t f = 0; f < material.face_count(); ++f) material.face_materials.push_back((f / 2) % 40 >= 20 ? 1u : 0u);
    for (const fbx::Mesh* with : {&seam, &material}) {
        fbx::Mesh held = *with, free = *with;
        SmoothOptions o = by(0.05);
        const EditReport h = smooth(held, o);
        o.free_seams = true;
        const EditReport f = smooth(free, o);
        bool still = true, gone = false;
        for (int y = 1; y < 40; ++y) still = still && held.positions[at(20, y)] == old.positions[at(20, y)], gone = gone || free.positions[at(20, y)] != old.positions[at(20, y)];
        check(still && h.length.seam_edges == 40, "a seam stays bit for bit");
        check(gone && f.length.seam_edges == 0 && free.positions == rim.positions, "and moves like the skin when it may");
    }

    // Outside the region, and the limit.
    std::vector<double> shares(old.positions.size());
    for (int y = 0; y <= 40; ++y)
        for (int x = 10; x <= 30; ++x) shares[at(x, y)] = 1;
    fbx::Mesh part = old;
    SmoothOptions o = by(0.05);
    o.limit = 0.0002;
    const EditReport p = smooth(part, o, shares);
    bool outside = true;
    for (std::size_t v = 0; v < shares.size(); ++v) outside = outside && (shares[v] > 0 || part.positions[v] == old.positions[v]);
    check(outside && p.moved > 0, "outside the region nothing moves");
    check(*std::max_element(p.way.begin(), p.way.end()) < 0.0002 + 1e-12, "no point goes beyond the limit");

    // A piece no longer than the length would melt: it stays whole. Its diagonal is 57 mm.
    for (const double length : {0.05, 0.06}) {
        const auto bent = [](double u, double v) { return fbx::Double3{0.04 * u, 0.04 * v, 0.001 * std::sin(10 * u + 1) * std::cos(9 * v)}; };
        fbx::Mesh little = net(20, 20, bent, true);
        const EditReport l = smooth(little, by(length));
        check(length > 0.057 ? l.length.small_pieces == 1 && l.moved == 0 : l.length.small_pieces == 0 && l.moved == 19 * 19, "a piece shorter than the length is held");
    }
}

void test_box() {
    // 0.2 m wide, 40 cells an edge, every face with a wave of 20 mm; only the edges of the box are sharp.
    fbx::Mesh mesh;
    mesh.name = mesh.node = "Box";
    mesh.face_offsets.assign(1, 0);
    constexpr int cells = 40;
    std::vector<std::uint8_t> edge;
    std::vector<std::size_t> axes;
    for (int face = 0; face < 6; ++face) {
        const auto axis = static_cast<std::size_t>(face / 2), one = (axis + 1) % 3, two = (axis + 2) % 3;
        const auto base = static_cast<std::uint32_t>(mesh.positions.size());
        for (int y = 0; y <= cells; ++y)
            for (int x = 0; x <= cells; ++x) {
                fbx::Double3 p{};
                const double inside = std::sin(std::numbers::pi * x / cells) * std::sin(std::numbers::pi * y / cells);
                const bool on = x == 0 || y == 0 || x == cells || y == cells;
                p[axis] = (face % 2 ? 0.2 : 0.0) + (on ? 0 : 0.0005 * inside * std::cos(kTurn * 10 * x / cells));
                p[one] = 0.2 * x / cells, p[two] = 0.2 * y / cells;
                mesh.positions.push_back(p), edge.push_back(on), axes.push_back(axis);
            }
        for (int y = 0; y < cells; ++y)
            for (int x = 0; x < cells; ++x) {
                const auto a = base + static_cast<std::uint32_t>(y * (cells + 1) + x), up = static_cast<std::uint32_t>(cells + 1);
                const std::array<std::uint32_t, 4> around = face % 2 ? std::array<std::uint32_t, 4>{a, a + 1, a + up + 1, a + up} : std::array<std::uint32_t, 4>{a, a + up, a + up + 1, a + 1};
                mesh.corners.insert(mesh.corners.end(), around.begin(), around.end());
                mesh.face_offsets.push_back(static_cast<std::uint32_t>(mesh.corners.size()));
            }
    }
    const fbx::Mesh old = mesh;
    const EditReport r = smooth(mesh, by(0.05));
    bool stays = true;
    double rough = 0;
    for (std::size_t v = 0; v < edge.size(); ++v) {
        if (edge[v]) stays = stays && mesh.positions[v] == old.positions[v];
        const double c = mesh.positions[v][axes[v]];
        rough = std::max(rough, std::min(std::abs(c), std::abs(c - 0.2)));
    }
    check(stays && r.length.sharp_edges == 12 * cells && r.length.rim_edges == 0, "the edges of a box stay bit for bit: " + std::to_string(r.length.sharp_edges));
    check(rough < 0.00005, "and its faces get flat: " + std::to_string(rough * 1000) + " mm");

    SmoothOptions o = by(0.05);
    o.keep_angle = 180;
    fbx::Mesh soft = old;
    check(smooth(soft, o).length.sharp_edges == 0 && soft.positions[0] != old.positions[0], "without the angle they go too");
}

void test_bad_mesh() {
    // Two points at one place, a triangle without an area, and a third triangle at one edge: no failure, and no number that is none.
    fbx::Mesh mesh = net(20, 20, [](double u, double v) { return fbx::Double3{0.2 * u, 0.2 * v, 0.002 * std::sin(50 * u)}; }, true);
    mesh.positions[21 * 10 + 10] = mesh.positions[21 * 10 + 11];
    for (std::size_t c = 0; c < 3; ++c) mesh.positions[21 * 5 + 5][c] = (mesh.positions[21 * 5 + 4][c] + mesh.positions[21 * 5 + 6][c]) / 2;
    mesh.positions[21 * 6 + 6] = mesh.positions[21 * 5 + 5];
    mesh.positions[21 * 6 + 6][0] += 1e-13;
    mesh.positions.push_back({0.1, 0.1, 0.1});
    mesh.corners.insert(mesh.corners.end(), {21u * 15 + 3, 21u * 15 + 4, static_cast<std::uint32_t>(mesh.positions.size() - 1)});
    mesh.face_offsets.push_back(static_cast<std::uint32_t>(mesh.corners.size()));
    const EditReport r = smooth(mesh, by(0.05));
    double far = 0;
    for (const double way : r.way) far = std::max(far, way);
    check(r.length.branching_edges == 1 && r.moved > 0 && far < 0.02, "a mesh with faults is smoothed too: " + std::to_string(far));
    bool refused = false;
    SmoothOptions o = by(0.05);
    o.plate = true;
    try {
        smooth(mesh, o);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    check(refused, "a length and a plate together are refused");
}

} // namespace

int main() {
    try {
        test_solver();
        test_waves();
        test_density();
        test_cylinder();
        test_held();
        test_box();
        test_bad_mesh();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "bending_tests passed\n";
    return 0;
}
