#include "uzasset/limb_contacts.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>

namespace uzasset::rig {
namespace {

using Point = std::array<double, 3>;

constexpr int kLeaf = 16;
constexpr double kMostCells = 1 << 22;  // of the ray grid; a body blown apart gets larger cells, with the same answer

Point at(const double* data, std::int64_t i) { return {data[3 * i], data[3 * i + 1], data[3 * i + 2]}; }
Point minus(const Point& a, const Point& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const Point& a, const Point& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Point cross(const Point& a, const Point& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// The point of the triangle a, b, c nearest to p.
Point nearest_on_triangle(const Point& p, const Point& a, const Point& b, const Point& c) {
    const Point n = cross(minus(b, a), minus(c, a));
    const double length2 = std::max(dot(n, n), 1e-24);
    const double height = dot(minus(p, a), n) / length2;
    Point best{p[0] - n[0] * height, p[1] - n[1] * height, p[2] - n[2] * height};
    const Point* const edges[3][2] = {{&a, &b}, {&b, &c}, {&c, &a}};
    bool inside = true;
    for (const auto& edge : edges) {
        inside = inside && dot(cross(minus(*edge[1], *edge[0]), minus(best, *edge[0])), n) >= 0;
    }
    if (inside) return best;
    double far = std::numeric_limits<double>::infinity();
    for (const auto& edge : edges) {
        const Point& s = *edge[0];
        const Point along = minus(*edge[1], s);
        const double t = std::clamp(dot(minus(p, s), along) / std::max(dot(along, along), 1e-24), 0.0, 1.0);
        const Point q{s[0] + along[0] * t, s[1] + along[1] * t, s[2] + along[2] * t};
        const Point gap = minus(p, q);
        const double d = std::sqrt(dot(gap, gap));
        if (d < far) {
            best = q;
            far = d;
        }
    }
    return best;
}

}  // namespace

LimbContacts::LimbContacts(LimbContactsMesh mesh) : mesh_(std::move(mesh)) {
    const std::size_t faces = mesh_.triangles.size() / 3;
    const auto in_range = [&](const std::vector<std::int32_t>& list) {
        return std::all_of(list.begin(), list.end(), [&](std::int32_t v) { return v >= 0 && v < mesh_.vertices; });
    };
    bool good = mesh_.vertices > 0 && mesh_.rest.size() == static_cast<std::size_t>(mesh_.vertices) * 3 &&
                mesh_.triangles.size() % 3 == 0 && mesh_.part.size() == faces && in_range(mesh_.triangles) &&
                in_range(mesh_.solid) && mesh_.cell > 0 && std::isfinite(mesh_.cell) && std::isfinite(mesh_.skin);
    for (const auto& limb : mesh_.limbs) good = good && in_range(limb);
    good = good && std::all_of(mesh_.part.begin(), mesh_.part.end(), [](std::int32_t p) { return p >= 0; });
    if (!good) throw std::invalid_argument("limb contacts: an index out of range or a size that does not fit");

    kind_.resize(faces);
    trees_.resize(mesh_.limbs.size() + 1);
    for (std::size_t f = 0; f < faces; ++f) {
        kind_[f] = mesh_.part[f] <= limbs() ? mesh_.part[f] : 0;
        trees_[static_cast<std::size_t>(kind_[f])].faces.push_back(static_cast<std::int32_t>(f));
    }
    corner_start_.assign(static_cast<std::size_t>(mesh_.vertices) + 1, 0);
    for (const std::int32_t v : mesh_.triangles) ++corner_start_[static_cast<std::size_t>(v) + 1];
    for (std::size_t v = 1; v < corner_start_.size(); ++v) corner_start_[v] += corner_start_[v - 1];
    corners_.resize(mesh_.triangles.size());
    std::vector<std::int32_t> next(corner_start_.begin(), corner_start_.end() - 1);
    for (std::size_t i = 0; i < mesh_.triangles.size(); ++i) {
        corners_[static_cast<std::size_t>(next[static_cast<std::size_t>(mesh_.triangles[i])]++)] = static_cast<std::int32_t>(i / 3);
    }
    for (Tree& tree : trees_) build(tree);
    low_.resize(faces * 3);
    high_.resize(faces * 3);
}

std::size_t LimbContacts::limb_vertices() const {
    std::size_t sum = 0;
    for (const auto& limb : mesh_.limbs) sum += limb.size();
    return sum;
}

void LimbContacts::centres(Tree& tree, const double* pose) const {
    tree.centre.resize(tree.faces.size() * 3);
    for (std::size_t i = 0; i < tree.faces.size(); ++i) {
        const std::int32_t* t = &mesh_.triangles[static_cast<std::size_t>(tree.faces[i]) * 3];
        for (int k = 0; k < 3; ++k) {
            tree.centre[3 * i + static_cast<std::size_t>(k)] =
                (pose[3 * static_cast<std::int64_t>(t[0]) + k] + pose[3 * static_cast<std::int64_t>(t[1]) + k] +
                 pose[3 * static_cast<std::int64_t>(t[2]) + k]) / 3;
        }
    }
}

void LimbContacts::build(Tree& tree) const {
    const auto n = static_cast<std::int32_t>(tree.faces.size());
    if (!n) return;
    centres(tree, mesh_.rest.data());
    tree.order.resize(static_cast<std::size_t>(n));
    for (std::int32_t i = 0; i < n; ++i) tree.order[static_cast<std::size_t>(i)] = i;
    struct Span { std::int32_t first, count, parent; };
    std::vector<Span> todo{{0, n, -1}};
    while (!todo.empty()) {  // the left half is taken first, so it follows its parent
        const Span span = todo.back();
        todo.pop_back();
        const auto here = static_cast<std::int32_t>(tree.nodes.size());
        if (span.parent >= 0 && here != span.parent + 1) tree.nodes[static_cast<std::size_t>(span.parent)].right = here;
        Node node;
        node.first = span.first;
        node.count = span.count <= kLeaf ? span.count : 0;
        tree.nodes.push_back(node);
        if (node.count) continue;
        Point low, high;
        low.fill(std::numeric_limits<double>::infinity());
        high.fill(-std::numeric_limits<double>::infinity());
        const auto begin = tree.order.begin() + span.first;
        for (auto i = begin; i != begin + span.count; ++i) {
            for (std::size_t k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], tree.centre[3 * static_cast<std::size_t>(*i) + k]);
                high[k] = std::max(high[k], tree.centre[3 * static_cast<std::size_t>(*i) + k]);
            }
        }
        const Point wide = minus(high, low);
        const auto axis = static_cast<std::size_t>(std::max_element(wide.begin(), wide.end()) - wide.begin());
        const std::int32_t half = span.count / 2;
        std::nth_element(begin, begin + half, begin + span.count, [&](std::int32_t a, std::int32_t b) {
            const double x = tree.centre[3 * static_cast<std::size_t>(a) + axis];
            const double y = tree.centre[3 * static_cast<std::size_t>(b) + axis];
            return x != y ? x < y : a < b;
        });
        todo.push_back({span.first + half, span.count - half, here});
        todo.push_back({span.first, half, here});
    }
}

void LimbContacts::renew(Tree& tree) const {
    for (std::size_t i = tree.nodes.size(); i-- > 0;) {  // children come after their parent
        Node& node = tree.nodes[i];
        if (node.count) {
            node.low.fill(std::numeric_limits<double>::infinity());
            node.high.fill(-std::numeric_limits<double>::infinity());
            for (std::int32_t j = node.first; j < node.first + node.count; ++j) {
                const Point c = at(tree.centre.data(), tree.order[static_cast<std::size_t>(j)]);
                for (std::size_t k = 0; k < 3; ++k) {
                    node.low[k] = std::min(node.low[k], c[k]);
                    node.high[k] = std::max(node.high[k], c[k]);
                }
            }
        } else {
            const Node& a = tree.nodes[i + 1];
            const Node& b = tree.nodes[static_cast<std::size_t>(node.right)];
            for (std::size_t k = 0; k < 3; ++k) {
                node.low[k] = std::min(a.low[k], b.low[k]);
                node.high[k] = std::max(a.high[k], b.high[k]);
            }
        }
    }
}

// The up to eight face centres nearest to a point, nearest first.
int LimbContacts::nearest_faces(const Tree& tree, const double* point, std::array<std::int32_t, 8>& found) const {
    const Point p = at(point, 0);
    std::array<double, 8> far{};
    int n = 0;
    const auto reach = [&](const Node& node) {
        double sum = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            const double d = std::max({node.low[k] - p[k], 0.0, p[k] - node.high[k]});
            sum += d * d;
        }
        return sum;
    };
    std::array<std::pair<double, std::int32_t>, 64> stack;
    int top = 0;
    stack[0] = {reach(tree.nodes[0]), 0};
    top = 1;
    while (top) {
        const auto [least, index] = stack[static_cast<std::size_t>(--top)];
        if (n == 8 && least > far[7]) continue;
        const Node& node = tree.nodes[static_cast<std::size_t>(index)];
        if (!node.count) {
            std::pair<double, std::int32_t> a{reach(tree.nodes[static_cast<std::size_t>(index) + 1]), index + 1};
            std::pair<double, std::int32_t> b{reach(tree.nodes[static_cast<std::size_t>(node.right)]), node.right};
            if (a.first < b.first) std::swap(a, b);
            stack[static_cast<std::size_t>(top++)] = a;
            stack[static_cast<std::size_t>(top++)] = b;
            continue;
        }
        for (std::int32_t j = node.first; j < node.first + node.count; ++j) {
            const std::int32_t face = tree.order[static_cast<std::size_t>(j)];
            const Point gap = minus(at(tree.centre.data(), face), p);
            const double d = dot(gap, gap);
            const auto before = [&](int i) {
                return d < far[static_cast<std::size_t>(i)] || (d == far[static_cast<std::size_t>(i)] && face < found[static_cast<std::size_t>(i)]);
            };
            if (n == 8 && !before(7)) continue;
            int i = n < 8 ? n++ : 7;
            for (; i > 0 && before(i - 1); --i) {
                far[static_cast<std::size_t>(i)] = far[static_cast<std::size_t>(i) - 1];
                found[static_cast<std::size_t>(i)] = found[static_cast<std::size_t>(i) - 1];
            }
            far[static_cast<std::size_t>(i)] = d;
            found[static_cast<std::size_t>(i)] = face;
        }
    }
    return n;
}

// Signed crossings (points * kinds) of the ray from every point along +axis with the triangles of every kind. Summed over
// a closed surface: 1 inside it, 0 outside. A grid across the ray names the points a triangle can meet.
void LimbContacts::votes(int axis, const std::vector<double>& points, const double* pose, std::vector<std::int32_t>& out) const {
    const std::size_t n = points.size() / 3, kinds = trees_.size();
    out.assign(n * kinds, 0);
    const auto w_axis = static_cast<std::size_t>(axis);
    const std::size_t u = (w_axis + 1) % 3, v = (w_axis + 2) % 3;
    double low_u = points[u], high_u = low_u, low_v = points[v], high_v = low_v, least = points[w_axis];
    for (std::size_t i = 1; i < n; ++i) {
        low_u = std::min(low_u, points[3 * i + u]);
        high_u = std::max(high_u, points[3 * i + u]);
        low_v = std::min(low_v, points[3 * i + v]);
        high_v = std::max(high_v, points[3 * i + v]);
        least = std::min(least, points[3 * i + w_axis]);
    }
    double cell = mesh_.cell;
    while (((high_u - low_u) / cell + 1) * ((high_v - low_v) / cell + 1) > kMostCells) cell *= 2;
    const auto wide = static_cast<std::int64_t>(std::floor((high_u - low_u) / cell)) + 1;
    const auto tall = static_cast<std::int64_t>(std::floor((high_v - low_v) / cell)) + 1;
    const auto place = [cell](double x, double low, std::int64_t size) {
        return static_cast<std::int64_t>(std::clamp(std::floor((x - low) / cell), 0.0, static_cast<double>(size - 1)));
    };
    std::vector<std::int32_t> start(static_cast<std::size_t>(wide * tall) + 1, 0), mine(n), in_cell(n);
    for (std::size_t i = 0; i < n; ++i) {
        mine[i] = static_cast<std::int32_t>(place(points[3 * i + u], low_u, wide) * tall + place(points[3 * i + v], low_v, tall));
        ++start[static_cast<std::size_t>(mine[i]) + 1];
    }
    for (std::size_t c = 1; c < start.size(); ++c) start[c] += start[c - 1];
    std::vector<std::int32_t> next(start.begin(), start.end() - 1);
    for (std::size_t i = 0; i < n; ++i) in_cell[static_cast<std::size_t>(next[static_cast<std::size_t>(mine[i])]++)] = static_cast<std::int32_t>(i);

    const std::size_t faces = kind_.size();
    for (std::size_t f = 0; f < faces; ++f) {
        const double *low = &low_[3 * f], *high = &high_[3 * f];
        if (!(high[u] >= low_u && low[u] <= high_u && high[v] >= low_v && low[v] <= high_v && high[w_axis] >= least)) continue;
        const std::int64_t u0 = place(low[u], low_u, wide), u1 = place(high[u], low_u, wide);
        const std::int64_t v0 = place(low[v], low_v, tall), v1 = place(high[v], low_v, tall);
        double x[3], y[3], z[3];
        bool read = false;
        for (std::int64_t cu = u0; cu <= u1; ++cu) {
            const auto row = static_cast<std::size_t>(cu * tall);
            for (std::int32_t k = start[row + static_cast<std::size_t>(v0)]; k < start[row + static_cast<std::size_t>(v1) + 1]; ++k) {
                if (!read) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        const double* corner = &pose[3 * static_cast<std::int64_t>(mesh_.triangles[3 * f + c])];
                        x[c] = corner[u];
                        y[c] = corner[v];
                        z[c] = corner[w_axis];
                    }
                    read = true;
                }
                const auto i = static_cast<std::size_t>(in_cell[static_cast<std::size_t>(k)]);
                const double pu = points[3 * i + u], pv = points[3 * i + v];
                const double w0 = (x[2] - x[1]) * (pv - y[1]) - (y[2] - y[1]) * (pu - x[1]);
                const double w1 = (x[0] - x[2]) * (pv - y[2]) - (y[0] - y[2]) * (pu - x[2]);
                const double w2 = (x[1] - x[0]) * (pv - y[0]) - (y[1] - y[0]) * (pu - x[0]);
                const double total = w0 + w1 + w2;
                const bool hit = ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 < 0 && w1 < 0 && w2 < 0)) && std::abs(total) > 1e-18;
                if (hit && (w0 * z[0] + w1 * z[1] + w2 * z[2]) / total > points[3 * i + w_axis]) {
                    out[i * kinds + static_cast<std::size_t>(kind_[f])] += total > 0 ? 1 : -1;
                }
            }
        }
    }
}

LimbDepths LimbContacts::depths(const double* pose) {
    if (!std::all_of(pose, pose + 3 * static_cast<std::size_t>(mesh_.vertices), [](double x) { return std::isfinite(x) && std::abs(x) < 1e12; })) {
        throw std::invalid_argument("limb contacts: the pose has a coordinate that is no number");
    }
    LimbDepths result;
    struct Box { Point low, high; };
    const auto box_of = [&](const std::vector<std::int32_t>& own) {
        Box box;
        box.low.fill(std::numeric_limits<double>::infinity());
        box.high.fill(-std::numeric_limits<double>::infinity());
        for (const std::int32_t i : own) {
            for (std::size_t k = 0; k < 3; ++k) {
                box.low[k] = std::min(box.low[k], pose[3 * static_cast<std::size_t>(i) + k]);
                box.high[k] = std::max(box.high[k], pose[3 * static_cast<std::size_t>(i) + k]);
            }
        }
        return box;
    };
    std::vector<Box> boxes{box_of(mesh_.solid)};
    for (const auto& limb : mesh_.limbs) boxes.push_back(box_of(limb));
    for (std::size_t i = 1; i < boxes.size(); ++i) {  // near the body, or near a limb that comes after it
        for (const std::int32_t vertex : mesh_.limbs[i - 1]) {
            const Point p = at(pose, vertex);
            const auto in = [&](const Box& box) {
                return p[0] > box.low[0] && p[0] < box.high[0] && p[1] > box.low[1] && p[1] < box.high[1] && p[2] > box.low[2] && p[2] < box.high[2];
            };
            bool close = in(boxes[0]);
            for (std::size_t j = i + 1; !close && j < boxes.size(); ++j) close = in(boxes[j]);
            if (close) result.near_points.push_back({vertex, static_cast<std::int32_t>(i)});
        }
    }
    const std::size_t n = result.near_points.size();
    if (!n) return result;

    std::vector<double> points(n * 3);
    for (std::size_t i = 0; i < n; ++i) {
        const auto vertex = static_cast<std::size_t>(result.near_points[i].vertex);
        Point normal{0, 0, 0};
        for (std::int32_t c = corner_start_[vertex]; c < corner_start_[vertex + 1]; ++c) {
            const std::int32_t* t = &mesh_.triangles[static_cast<std::size_t>(corners_[static_cast<std::size_t>(c)]) * 3];
            const Point a = at(pose, t[0]);
            const Point face = cross(minus(at(pose, t[1]), a), minus(at(pose, t[2]), a));
            for (std::size_t k = 0; k < 3; ++k) normal[k] += face[k];
        }
        const double length = std::max(std::sqrt(dot(normal, normal)), 1e-15);
        for (std::size_t k = 0; k < 3; ++k) points[3 * i + k] = pose[3 * vertex + k] + mesh_.skin * normal[k] / length;
    }
    for (std::size_t f = 0; f < kind_.size(); ++f) {
        const std::int32_t* t = &mesh_.triangles[3 * f];
        for (std::size_t k = 0; k < 3; ++k) {
            const double a = pose[3 * static_cast<std::size_t>(t[0]) + k], b = pose[3 * static_cast<std::size_t>(t[1]) + k],
                         c = pose[3 * static_cast<std::size_t>(t[2]) + k];
            low_[3 * f + k] = std::min(std::min(a, b), c);
            high_[3 * f + k] = std::max(std::max(a, b), c);
        }
    }

    // The whole skin is closed, so its count is exact; the count of one kind alone has holes where it was cut, but tells a
    // limb that is inside the body from one that is folded into itself.
    const std::size_t kinds = trees_.size();
    std::vector<std::int32_t> rays, whole(n, 0), of_kind(n * kinds, 0);
    for (int axis = 0; axis < 3; ++axis) {
        votes(axis, points, pose, rays);
        for (std::size_t i = 0; i < n; ++i) {
            std::int32_t sum = 0;
            for (std::size_t j = 0; j < kinds; ++j) {
                sum += rays[i * kinds + j];
                of_kind[i * kinds + j] += rays[i * kinds + j] > 0;
            }
            whole[i] += sum > 0;
        }
    }
    for (std::size_t j = 0; j < kinds; ++j) {
        std::vector<std::size_t> into;
        for (std::size_t i = 0; i < n; ++i) {
            const auto limb = static_cast<std::size_t>(result.near_points[i].limb);
            if (whole[i] >= 2 && of_kind[i * kinds + j] >= 2 && (j == 0 || limb < j)) into.push_back(i);
        }
        Tree& tree = trees_[j];
        if (into.empty() || tree.faces.empty()) continue;
        centres(tree, pose);
        renew(tree);
        const std::size_t first = result.inside.size();
        for (const std::size_t i : into) {
            const Point p = at(pose, result.near_points[i].vertex);
            std::array<std::int32_t, 8> found{};
            const int count = nearest_faces(tree, p.data(), found);
            Point way{};
            double least = std::numeric_limits<double>::infinity();
            std::int32_t own = 0;
            for (int k = 0; k < count; ++k) {
                const auto face = static_cast<std::size_t>(tree.faces[static_cast<std::size_t>(found[static_cast<std::size_t>(k)])]);
                const std::int32_t* t = &mesh_.triangles[3 * face];
                const Point out = minus(nearest_on_triangle(p, at(pose, t[0]), at(pose, t[1]), at(pose, t[2])), p);
                const double d = std::sqrt(dot(out, out));
                if (d < least) {
                    least = d;
                    way = out;
                    own = mesh_.part[face];
                }
            }
            if (own > 0) result.inside.push_back({result.near_points[i].vertex, result.near_points[i].limb, own, way});  // else a fold of its own
        }
        std::stable_sort(result.inside.begin() + static_cast<std::ptrdiff_t>(first), result.inside.end(), [](const LimbDepth& a, const LimbDepth& b) {
            return a.limb != b.limb ? a.limb < b.limb : a.part < b.part;
        });
    }
    return result;
}

}  // namespace uzasset::rig
