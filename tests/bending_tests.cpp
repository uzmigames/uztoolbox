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

void test_residual() {
    // The factor of another matrix, as one that rounding has spoiled: the answer is refused, not handed on.
    SparseSymmetric good, other;
    good.start.assign(1, 0), other.start.assign(1, 0);
    std::vector<std::array<double, 3>> places, right;
    for (std::uint32_t i = 0; i < 200; ++i) {
        for (const std::uint32_t j : {i - 1, i, i + 1}) {
            if (j >= 200) continue;
            good.column.push_back(j), good.value.push_back(j == i ? 3 : -1);
            other.column.push_back(j), other.value.push_back(j == i ? 30 : -1);
        }
        good.start.push_back(good.column.size()), other.start.push_back(other.column.size());
        places.push_back({1.0 * i, 0, 0}), right.push_back({1, std::sin(0.1 * i), 0});
    }
    const std::vector<double> mass(200, 1);
    double error = 0;
    solve_checked(SparseCholesky(good, places, std::size_t{1} << 30), good, mass, right, 1e-9, error);
    check(error > 0 && error < 1e-12, "a good factor leaves nothing: " + std::to_string(error));
    bool refused = false;
    try {
        solve_checked(SparseCholesky(other, places, std::size_t{1} << 30), good, mass, right, 1e-3, error);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    check(refused, "an answer that does not solve the equations is refused");
}

// A skin turned round the z axis by its outline of radius and height, 48 cells round; an end with radius 0 is closed.
fbx::Mesh turned(const std::vector<std::pair<double, double>>& outline) {
    const int rings = static_cast<int>(outline.size()) - 1;
    return net(48, rings, [&](double u, double v) {
        const auto& [r, z] = outline[static_cast<std::size_t>(std::lround(v * rings))];
        return r > 0 ? fbx::Double3{r * std::cos(kTurn * u), r * std::sin(kTurn * u), z} : fbx::Double3{0, 0, z};
    }, true, true);
}
double round_at(const fbx::Mesh& mesh, const std::vector<std::size_t>& places) {
    double least = 1e9;
    for (const std::size_t p : places) least = std::min(least, std::hypot(mesh.positions[p][0], mesh.positions[p][1]));
    return least;
}

void test_thin() {
    // A cord of 3 mm, closed and open at both ends, 0.3 m long, by 30 mm: far longer than the length, and far thinner.
    for (const bool closed : {true, false}) {
        std::vector<std::pair<double, double>> outline;
        if (closed) outline.push_back({0, 0});
        for (int k = 0; k <= 300; ++k) outline.push_back({0.003, 0.001 * k});
        if (closed) outline.push_back({0, 0.3});
        fbx::Mesh cord = turned(outline);
        const EditReport r = smooth(cord, by(0.03));
        double least = 1;
        for (const fbx::Double3& p : cord.positions)
            if (close_to(p[2], 0.15, 0.1)) least = std::min(least, std::hypot(p[0], p[1]));
        const std::string what = closed ? "a closed cord" : "a cord open at both ends";
        check(least > 0.00299, what + " of 3 mm keeps its radius by 30 mm: " + std::to_string(least * 1000) + " mm");
        check(r.length.thin.size() == 1 && r.length.thin_places > 48 * 290 && close_to(r.length.thin.empty() ? 0 : r.length.thin[0].girth, kTurn * 0.003, 0.0005), what + " is named as one thin place");
    }

    // A finger of 10 mm on a ball of 60 mm, with a hollow round its foot, by 60 mm. The ball has a wave of 15 mm on it that has to go.
    std::vector<std::pair<double, double>> outline{{0, -0.06}};
    const double foot = std::acos(0.016 / 0.06);  // the height on the ball, as an angle, where the hollow begins
    for (int k = 1; k <= 100; ++k) {
        const double a = -std::numbers::pi / 2 + (foot + std::numbers::pi / 2) * k / 100;
        const double r = 0.06 + 0.0003 * std::sin(kTurn * 0.06 * a / 0.015) * std::pow(std::cos(a / foot * std::numbers::pi / 2), 2) * (a > -foot);
        outline.push_back({r * std::cos(a), r * std::sin(a)});
    }
    const double base = outline.back().second;
    for (int k = 1; k <= 6; ++k) outline.push_back({0.016 - 0.006 * std::sin(k * std::numbers::pi / 12), base + 0.006 * (1 - std::cos(k * std::numbers::pi / 12))});
    const double from = base + 0.006, to = from + 0.05;
    const std::size_t first = outline.size();
    for (int k = 1; k <= 50; ++k) outline.push_back({0.01, from + 0.001 * k});
    const std::size_t last = outline.size();
    for (int k = 1; k < 12; ++k) outline.push_back({0.01 * std::cos(k * std::numbers::pi / 24), to + 0.01 * std::sin(k * std::numbers::pi / 24)});
    outline.push_back({0, to + 0.01});
    fbx::Mesh hand = turned(outline);
    const fbx::Mesh old = hand;
    const EditReport h = smooth(hand, by(0.06));
    std::vector<std::size_t> shaft;
    for (std::size_t p = (first + 8) * 48; p < last * 48; ++p) shaft.push_back(p);
    check(round_at(hand, shaft) > 0.0099, "a finger of 10 mm keeps its radius by 60 mm: " + std::to_string(round_at(hand, shaft) * 1000) + " mm");
    const double tip = hand.positions.back()[2];
    check(close_to(tip, to + 0.01, 0.0002), "and its length: the tip went " + std::to_string((to + 0.01 - tip) * 1000) + " mm");
    double rough = 0, was = 0;
    for (std::size_t p = 48 * 30; p < 48 * 70; ++p) {
        const auto off = [](const fbx::Double3& at) { return std::abs(std::sqrt(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]) - 0.06); };
        was = std::max(was, off(old.positions[p])), rough = std::max(rough, off(hand.positions[p]));
    }
    check(was > 0.0002 && rough < 0.00006, "while the hand gets smooth: " + std::to_string(was * 1000) + " to " + std::to_string(rough * 1000) + " mm");
    check(h.length.thin.size() == 1 && h.length.thin[0].at[2] > from - 0.005, "the finger alone is named");

    // A tail from 40 mm to 1.5 mm over 0.8 m, by 60 mm: thin from about 16 mm on, where a round stretch would begin to lose more than a twentieth.
    outline.assign(1, {0, 0});
    for (int k = 0; k <= 400; ++k) outline.push_back({0.04 - 0.0385 * k / 400, 0.002 * k});
    outline.push_back({0, 0.8});
    fbx::Mesh tail = turned(outline);
    const EditReport t = smooth(tail, by(0.06));
    double worst = 0;
    for (std::size_t k = 50; k <= 400; ++k) {
        const double r = outline[k + 1].first;
        for (std::size_t c = 0; c < 48; ++c) {
            const fbx::Double3& p = tail.positions[(k + 1) * 48 + c];
            worst = std::max(worst, 1 - std::hypot(p[0], p[1]) / r);
        }
    }
    check(worst < 0.06, "a tail keeps its girth down to the tip: it loses " + std::to_string(worst * 100) + " %");
    check(t.length.thin.size() == 1 && t.length.solved > 48 * 200, "and its thick half moves");
}

void test_blind_edge() {
    // A wavy roof with a ridge of 90 degrees along y. Each edge of the ridge has one point more on the one side, and a triangle without an area closes the gap,
    // so that nowhere do two real triangles meet at it.
    fbx::Mesh roof = net(40, 40, [](double u, double v) { return fbx::Double3{0.2 * u, 0.2 * v, 0.1 - std::abs(0.2 * u - 0.1) + 0.0005 * std::sin(8 * kTurn * v)}; }, true);
    std::vector<std::uint32_t> ridge;
    for (std::uint32_t y = 0; y < 40; ++y) {
        const std::uint32_t low = y * 41 + 20, high = low + 41, more = static_cast<std::uint32_t>(roof.positions.size());
        const fbx::Double3 a = roof.positions[low], b = roof.positions[high];
        roof.positions.push_back({0.1, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2});
        ridge.insert(ridge.end(), {low, high, more});
        bool found = false;
        for (std::size_t f = 0; !found && f < roof.face_count(); ++f)
            for (std::size_t k = 0; !found && k < 3; ++k)
                if (roof.corners[3 * f + k] == low && roof.corners[3 * f + (k + 1) % 3] == high) {
                    const std::uint32_t third = roof.corners[3 * f + (k + 2) % 3];
                    roof.corners[3 * f + (k + 1) % 3] = more;
                    roof.corners.insert(roof.corners.end(), {more, high, third, low, high, more});
                    for (int i = 0; i < 2; ++i) roof.face_offsets.push_back(roof.face_offsets.back() + 3);
                    found = true;
                }
    }
    check(roof.face_count() == 3280, "the roof has its blind triangles");
    for (const double off : {0.0, 1e-9}) {  // without an area, and with one whose normal means nothing
        fbx::Mesh mesh = roof;
        for (std::size_t p = 41 * 41; p < mesh.positions.size(); ++p) mesh.positions[p][0] += off;
        const fbx::Mesh old = mesh;
        const EditReport r = smooth(mesh, by(0.05));
        double far = 0;
        for (const std::uint32_t p : ridge)
            for (std::size_t c = 0; c < 3; ++c) far = std::max(far, std::abs(mesh.positions[p][c] - old.positions[p][c]));
        check(far == 0, "a ridge stays where triangles without an area lie on it, off by " + std::to_string(off * 1e9) + " nm: it went " + std::to_string(far * 1000) + " mm");
        check(r.moved > 1000, "and the roof beside it gets smooth");
    }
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
        test_residual();
        test_thin();
        test_blind_edge();
        test_bad_mesh();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "bending_tests passed\n";
    return 0;
}
