// One piece of equipment on another body: a tube as the fitting body, and on it a soft sleeve, a stiff plate and a strap.
// --scene FOLDER writes the same three as source documents for tests/fit_tests.ps1. The comparison with the Python on real
// garments is in Assets3D, Races/Fitting/Project/toolbox_compare.py.
#include "uzasset/fbx_scene.hpp"
#include "uzasset/fitting.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>

using namespace uzasset;
using namespace uzasset::fitting;

namespace {

int failures = 0, checks = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) ++failures, std::cerr << "FAILED: " << what << '\n';
}

void refused(const std::function<void()>& run, const std::string& what, const std::string& says) {
    try {
        run();
    } catch (const std::invalid_argument& e) {
        check(std::string(e.what()).find(says) != std::string::npos, what + ": " + e.what());
        return;
    }
    check(false, what + " is not refused");
}

struct Sheet {
    std::vector<Vec> points;
    std::vector<Triangle> triangles;
};

// Part of a tube standing on z, seen from outside; a full turn closes it.
Sheet tube(double radius, double low, double high, int around, int up, double from = 0, double to = 2 * std::numbers::pi) {
    Sheet s;
    const bool closed = to - from > 6.28;
    const int columns = closed ? around : around + 1;
    for (int j = 0; j <= up; ++j)
        for (int i = 0; i < columns; ++i) {
            const double a = from + (to - from) * i / around;
            s.points.push_back({radius * std::cos(a), radius * std::sin(a), low + (high - low) * j / up});
        }
    for (int j = 0; j < up; ++j)
        for (int i = 0; i < around; ++i) {
            const auto at = [&](int c, int r) { return static_cast<std::uint32_t>(r * columns + c % columns); };
            s.triangles.push_back({at(i, j), at(i + 1, j), at(i + 1, j + 1)});
            s.triangles.push_back({at(i, j), at(i + 1, j + 1), at(i, j + 1)});
        }
    return s;
}

void add(Piece& piece, const Sheet& s, int group, double stiffness) {
    const auto first = static_cast<std::uint32_t>(piece.points.size());
    for (const Vec& p : s.points) piece.points.push_back(p), piece.group.push_back(group), piece.stiffness.push_back(stiffness);
    for (const Triangle& t : s.triangles) piece.triangles.push_back({t[0] + first, t[1] + first, t[2] + first});
}

Sheet body() { return tube(.15, 0, 1, 48, 60); }

// Wider, longer, leaning.
std::vector<Vec> wide(std::vector<Vec> points) {
    for (Vec& p : points) p = {p[0] * 1.3 + .1 * p[2], p[1] * 1.2, p[2] * 1.1};
    return points;
}

Piece gear() {
    Piece piece;
    add(piece, tube(.165, .3, .7, 48, 20), -1, 0);
    add(piece, tube(.18, .4, .6, 12, 10, -.6, .6), 0, 1);
    add(piece, tube(.17, .48, .52, 20, 2, .7, 2.4), -1, .5);
    return piece;
}

double apart(const std::vector<Vec>& a, const std::vector<Vec>& b) {
    double most = a.size() == b.size() ? 0 : 1e9;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        for (int c = 0; c < 3; ++c) most = std::max(most, std::abs(a[i][c] - b[i][c]));
    return most;
}

void core() {
    const Sheet on = body();
    const Piece piece = gear();
    const Ties ties = tie(piece.points, on.points, on.triangles, {}, 40, 2);
    check(ties.places.size() == piece.points.size() * 40 && ties.shares.size() == ties.places.size(), "40 places for each point");
    for (std::size_t v = 0; v < piece.points.size(); ++v) {
        double sum = 0;
        for (std::size_t k = v * 40; k < v * 40 + 40; ++k) sum += ties.shares[k];
        if (std::abs(sum - 1) > 1e-9) return check(false, "the shares of a point are 1 together");
    }
    std::vector<std::uint8_t> allowed(on.points.size(), 1);
    for (std::size_t v = 0; v < allowed.size(); ++v) allowed[v] = on.points[v][2] < .5;
    const Ties low = tie(piece.points, on.points, on.triangles, allowed, 40, 1);
    check(std::all_of(low.places.begin(), low.places.end(), [&](std::uint32_t p) { return allowed[p] != 0; }), "nothing is held by what may not carry");
    check(tie(piece.points, on.points, on.triangles, {}, 40, 1).shares == ties.shares, "one thread or two");

    ShapeOptions options;
    const Surface skin(on.points, on.triangles);
    const Shape same = shape(piece, ties, on.points, on.points, on.triangles, skin, nullptr, options);
    check(apart(same.points, piece.points) < 1e-6, "on the body it was made on the piece stays as made: " + std::to_string(apart(same.points, piece.points)));

    const std::vector<Vec> to = wide(on.points);
    const Surface large(to, on.triangles);
    const Shape made = shape(piece, ties, on.points, to, on.triangles, large, nullptr, options);
    check(made.groups.size() == 1 && made.groups[0].clear && made.groups[0].bend < 1e-9, "the plate is a stiff copy");
    std::vector<Vec> before, after;
    double least = 1;
    for (std::size_t v = 0; v < piece.points.size(); ++v) {
        least = std::min(least, large.nearest(made.points[v]).distance);
        if (piece.group[v] == 0) before.push_back(piece.points[v]), after.push_back(made.points[v]);
    }
    const Similar move = similar(before, after);
    double off = 0;
    for (std::size_t i = 0; i < before.size(); ++i) off = std::max(off, apart({move(before[i])}, {after[i]}));
    check(off < 1e-9 && std::abs(move.scale - made.groups[0].scale) < 1e-9 && move.scale > 1.05, "moved, turned and grown as one: " + std::to_string(move.scale));
    check(least > 0, "nothing in the skin: " + std::to_string(least * 1000) + " mm");
    check(made.mix[0].empty() && made.mix.back().size() == 1 && std::abs(made.mix.back()[0] - 1) < 1e-12, "a strap knows its stiff parts");
    options.threads = 1;
    check(shape(piece, ties, on.points, to, on.triangles, large, nullptr, options).points == made.points, "one thread or two, the same shape");

    // A layer below: what is over it stays over it.
    const Sheet shirt = tube(.158, .2, .8, 48, 30);
    const Surface under(wide(shirt.points), shirt.triangles);
    const Shape over = shape(piece, ties, on.points, to, on.triangles, large, &under, options);
    check(over.under.size() == piece.points.size() && *std::min_element(over.under.begin(), over.under.end()) > 0, "nothing in the layer below");

    const std::vector<Mat> turn = turns({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {{0, 1, 2}});  // its normal goes from z to x
    check(std::abs(turn[0][2] - 1) < 1e-12 && std::abs(turn[0][5]) < 1e-12 && std::abs(turn[0][8]) < 1e-12, "a normal turns with its triangle");

    Piece bad = piece;
    bad.group[0] = 7;
    refused([&] { bad.groups(); }, "a stiff part that leaves numbers out", "");
    refused([&] { tie(piece.points, on.points, on.triangles, std::vector<std::uint8_t>(on.points.size(), 0), 40, 1); }, "a body that carries nothing", "");
}

fbx::Mesh mesh(const std::string& name, const std::vector<Vec>& points, const std::vector<Triangle>& triangles) {
    fbx::Mesh m;
    m.name = m.node = name;
    m.positions = points;
    m.face_offsets.push_back(0);
    for (const Triangle& t : triangles) {
        m.corners.insert(m.corners.end(), t.begin(), t.end());
        m.face_offsets.push_back(static_cast<std::uint32_t>(m.corners.size()));
    }
    return m;
}

void scenes(const std::filesystem::path& folder) {
    const auto save = [&](const char* name, const fbx::Scene& scene) {
        const std::string bytes = fbx::serialize_scene(scene);
        std::ofstream(folder / name, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };
    const Piece piece = gear();
    fbx::Scene input;
    input.name = "Gear";
    input.meshes.push_back(mesh("Gear", piece.points, piece.triangles));
    input.meshes[0].vertex_normals.assign(piece.points.size(), {0, 0, 1});
    input.meshes[0].attributes.push_back({"group", fbx::Attribute::Domain::vertex, fbx::Attribute::Kind::whole, {piece.group.begin(), piece.group.end()}});
    input.meshes[0].attributes.push_back({"stiffness", fbx::Attribute::Domain::vertex, fbx::Attribute::Kind::real, piece.stiffness});
    save("gear.uzsource", input);

    const Sheet on = body();
    const auto carrier = [&](const char* name, const std::vector<Vec>& points, const std::vector<Triangle>& triangles, bool other_order) {
        fbx::Scene scene;
        scene.name = "Body";
        const auto bone = [&](const char* bone_name, int parent, double z) { scene.bones.push_back({bone_name, parent, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, z, 0, 0, 0, 1}}); };
        bone("pelvis", -1, 0);
        if (other_order) bone("head", 0, .8), bone("spine", 0, .5);
        else bone("spine", 0, .5), bone("head", 1, .8);
        const std::uint32_t spine = other_order ? 2 : 1, head = other_order ? 1 : 2;
        fbx::Mesh fit = mesh("fit", points, triangles), skin = mesh("skin", points, triangles);
        fbx::Skin weights;
        weights.offsets.push_back(0);
        for (const Vec& p : on.points) {
            const double up = std::clamp((p[2] - .3) / .4, 0., 1.);
            if (p[2] > .8) weights.weights.push_back({head, 1});
            else weights.weights.push_back({0, 1 - up}), weights.weights.push_back({spine, up});
            weights.offsets.push_back(static_cast<std::uint32_t>(weights.weights.size()));
        }
        fit.skin = weights;
        scene.meshes = {fit, skin};
        save(name, scene);
    };
    carrier("body.uzsource", on.points, on.triangles, false);
    carrier("wide.uzsource", wide(on.points), on.triangles, true);
    std::vector<Triangle> other = on.triangles;
    std::swap(other[0], other[1]);
    carrier("other.uzsource", on.points, other, false);
    const Sheet shirt = tube(.158, .2, .8, 48, 30);
    fbx::Scene layer;
    layer.name = "Shirt";
    layer.meshes.push_back(mesh("Shirt", wide(shirt.points), shirt.triangles));
    std::vector<double> outer(shirt.triangles.size(), 1);
    layer.meshes[0].attributes.push_back({"outer", fbx::Attribute::Domain::face, fbx::Attribute::Kind::flag, outer});
    save("shirt.uzsource", layer);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--scene") scenes(argv[2]);
        else core();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    if (checks) std::cout << "fit_tests: " << checks << " checks passed\n";
    return 0;
}
