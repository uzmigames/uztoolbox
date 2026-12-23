// Limb contacts on closed boxes whose answer is known. The comparison with recorded answers on random poses is in
// Assets3D, Pipeline/rig/tests/test_limb_contacts.py.
#include "uzasset/limb_contacts.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

using namespace uzasset::rig;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

using Point = std::array<double, 3>;

// A closed box with a grid of vertices on every face, facing out; its vertices are added after those of the mesh.
std::vector<std::int32_t> add_box(LimbContactsMesh& mesh, Point low, Point high, int part, int n = 6) {
    const std::int32_t first = mesh.vertices;
    std::map<std::array<int, 3>, std::int32_t> index;
    const auto vertex = [&](std::array<int, 3> c) {
        const auto [it, fresh] = index.try_emplace(c, mesh.vertices);
        if (fresh) {
            for (std::size_t k = 0; k < 3; ++k) mesh.rest.push_back(low[k] + (high[k] - low[k]) * c[k] / n);
            ++mesh.vertices;
        }
        return it->second;
    };
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const std::size_t u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (const int end : {0, n}) {
            for (int i = 0; i < n; ++i) {
                for (int j = 0; j < n; ++j) {
                    std::array<std::int32_t, 4> quad{};
                    const int corner[4][2] = {{i, j}, {i + 1, j}, {i + 1, j + 1}, {i, j + 1}};
                    for (std::size_t q = 0; q < 4; ++q) {
                        std::array<int, 3> c{};
                        c[axis] = end;
                        c[u] = corner[q][0];
                        c[v] = corner[q][1];
                        quad[q] = vertex(c);
                    }
                    if (!end) std::reverse(quad.begin(), quad.end());
                    for (const auto& t : {std::array{quad[0], quad[1], quad[2]}, std::array{quad[0], quad[2], quad[3]}}) {
                        mesh.triangles.insert(mesh.triangles.end(), t.begin(), t.end());
                        mesh.part.push_back(part);
                    }
                }
            }
        }
    }
    std::vector<std::int32_t> own;
    for (std::int32_t i = first; i < mesh.vertices; ++i) own.push_back(i);
    return own;
}

double length(const Point& p) { return std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]); }

}  // namespace

int main() {
    LimbContactsMesh mesh;
    const auto left = add_box(mesh, {0.4, -0.5, 0.0}, {0.5, -0.4, 0.9}, 1);
    const auto right = add_box(mesh, {-0.5, -0.5, 0.0}, {-0.4, -0.4, 0.9}, 2);
    mesh.solid = add_box(mesh, {-0.3, -0.6, 0.5}, {0.3, 0.6, 1.0}, 3, 12);
    mesh.limbs = {left, right};
    mesh.skin = 1e-4;
    mesh.cell = 0.015;
    LimbContacts contacts(mesh);
    check(contacts.limbs() == 2 && contacts.limb_vertices() == left.size() + right.size(), "sizes");
    check(contacts.depths(mesh.rest.data()).inside.empty(), "the rest pose has nothing inside");

    const auto moved = [&](const std::vector<std::int32_t>& own, Point by) {
        auto pose = mesh.rest;
        for (const auto i : own) {
            for (std::size_t k = 0; k < 3; ++k) pose[3 * static_cast<std::size_t>(i) + k] += by[k];
        }
        return pose;
    };
    const auto in_trunk = contacts.depths(moved(left, {-0.15, 0, 0}).data());  // 5 cm of the 10 cm thick arm are in
    double deepest = 0;
    for (const auto& d : in_trunk.inside) {
        check(d.limb == 1 && d.part == 3, "only the left arm is in the trunk");
        deepest = std::max(deepest, length(d.way));
    }
    check(std::abs(deepest - 0.05) < 1e-9, "the arm is 5 cm deep");

    const auto crossed = contacts.depths(moved(left, {-0.85, 0, -0.45}).data());
    check(!crossed.inside.empty(), "one arm is found in the other");
    for (const auto& d : crossed.inside) check(d.limb == 1 && d.part == 2, "the left arm is in the right one");

    const auto again = contacts.depths(moved(left, {-0.15, 0, 0}).data());
    bool same = again.inside.size() == in_trunk.inside.size();
    for (std::size_t i = 0; same && i < again.inside.size(); ++i) {
        same = again.inside[i].vertex == in_trunk.inside[i].vertex && again.inside[i].way == in_trunk.inside[i].way;
    }
    check(same, "a pose gives the same answer after another pose");

    const auto far = contacts.depths(moved(right, {-1e7, 0, 0}).data());  // a grid of the normal cells would not fit in memory
    check(far.inside.empty(), "a limb thrown far away is inside nothing");
    auto lost = mesh.rest;
    lost[4] = std::nan("");
    bool told = false;
    try {
        contacts.depths(lost.data());
    } catch (const std::invalid_argument&) {
        told = true;
    }
    check(told, "a pose with a coordinate that is no number is refused");

    auto broken = mesh;
    broken.triangles[0] = broken.vertices;
    bool refused = false;
    try {
        LimbContacts bad(broken);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    check(refused, "an index out of range is refused");
    if (!failures) std::cout << "limb contacts: ok\n";
    return failures ? 1 : 0;
}
