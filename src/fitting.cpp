#include "uzasset/fitting.hpp"

#include <algorithm>
#include <cmath>
#include <future>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace uzasset::fitting {
namespace {

Vec operator+(const Vec& a, const Vec& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec operator-(const Vec& a, const Vec& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec operator*(const Vec& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
void add(Vec& a, const Vec& b) { a[0] += b[0], a[1] += b[1], a[2] += b[2]; }
double dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec cross(const Vec& a, const Vec& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double length(const Vec& a) { return std::sqrt(dot(a, a)); }
Vec unit(const Vec& a) { return a * (1 / std::max(length(a), 1e-12)); }
Vec times(const Mat& m, const Vec& v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

// fn(first, last) over 0..n in equal parts, one for each thread.
template <class Function>
void split(unsigned threads, std::size_t n, const Function& fn) {
    const std::size_t parts = std::clamp<std::size_t>(threads, 1, std::max<std::size_t>(n / 256, 1));
    std::vector<std::future<void>> running;
    for (std::size_t p = 1; p < parts; ++p) running.push_back(std::async(std::launch::async, [&fn, n, p, parts] { fn(n * p / parts, n * (p + 1) / parts); }));
    fn(std::size_t{0}, n / parts);
    for (auto& r : running) r.get();
}

std::vector<Vec> normals(const std::vector<Vec>& points, const std::vector<Triangle>& triangles) {
    std::vector<Vec> out(points.size(), Vec{});
    for (const Triangle& t : triangles) {
        const Vec c = cross(points[t[1]] - points[t[0]], points[t[2]] - points[t[0]]);
        for (const std::uint32_t v : t) add(out[v], c);
    }
    for (Vec& n : out) n = unit(n);
    return out;
}

// The points each point shares an edge with.
struct Around {
    std::vector<std::uint32_t> first, other;

    Around(const std::vector<Triangle>& triangles, std::size_t n) : first(n + 1) {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
        edges.reserve(triangles.size() * 6);
        for (const Triangle& t : triangles)
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t a = t[k], b = t[(k + 1) % 3];
                if (a != b) edges.emplace_back(a, b), edges.emplace_back(b, a);
            }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        for (const auto& e : edges) ++first[e.first + 1], other.push_back(e.second);
        std::partial_sum(first.begin(), first.end(), first.begin());
    }

    // values - weight * (values - the mean of those around)
    template <std::size_t N>
    void calm(std::vector<std::array<double, N>>& values, double weight) const {
        std::vector<std::array<double, N>> next(values);
        for (std::size_t v = 0; v + 1 < first.size(); ++v) {
            std::array<double, N> mean{};
            for (std::uint32_t e = first[v]; e < first[v + 1]; ++e)
                for (std::size_t c = 0; c < N; ++c) mean[c] += values[other[e]][c];
            const double share = 1. / std::max(first[v + 1] - first[v], 1u);
            for (std::size_t c = 0; c < N; ++c) next[v][c] = values[v][c] - weight * (values[v][c] - mean[c] * share);
        }
        values.swap(next);
    }
};

Mat inverse(const Mat& m) {
    const Vec a{m[0], m[1], m[2]}, b{m[3], m[4], m[5]}, c{m[6], m[7], m[8]}, x = cross(b, c), y = cross(c, a), z = cross(a, b);
    const double d = 1 / dot(a, x);
    return {x[0] * d, y[0] * d, z[0] * d, x[1] * d, y[1] * d, z[1] * d, x[2] * d, y[2] * d, z[2] * d};
}

Mat product(const Mat& a, const Mat& b) {
    Mat out{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k) out[r * 3 + c] += a[r * 3 + k] * b[k * 3 + c];
    return out;
}

// For each point of the fitting body what turns and stretches its neighbourhood from one body to the other; outwards nothing is stretched.
std::vector<Mat> frames(const std::vector<Vec>& from, const std::vector<Vec>& to, const std::vector<Triangle>& triangles) {
    const std::vector<Vec> nf = normals(from, triangles), nt = normals(to, triangles);
    const Around around(triangles, from.size());
    double wide = 0;
    for (const Triangle& t : triangles)
        for (int c = 0; c < 3; ++c) {
            const auto [least, most] = std::minmax({from[t[0]][c], from[t[1]][c], from[t[2]][c]});
            wide += most - least;
        }
    wide /= 3. * static_cast<double>(triangles.size());
    std::vector<Mat> out(from.size());
    for (std::size_t v = 0; v < from.size(); ++v) {
        Mat p{}, q{};
        const auto put = [&](Mat& m, const Vec& a, const Vec& b, double s) {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) m[r * 3 + c] += a[r] * b[c] * s;
        };
        for (std::uint32_t e = around.first[v]; e < around.first[v + 1]; ++e) {
            Vec a = from[around.other[e]] - from[v], b = to[around.other[e]] - to[v];
            a = a - nf[v] * dot(a, nf[v]), b = b - nt[v] * dot(b, nt[v]);
            put(p, a, a, 1), put(q, b, a, 1);
        }
        put(p, nf[v], nf[v], wide * wide), put(q, nt[v], nf[v], wide * wide);
        p[0] += 1e-9, p[4] += 1e-9, p[8] += 1e-9;
        out[v] = product(q, inverse(p));
    }
    for (int k = 0; k < 12; ++k) around.calm(out, .5);
    return out;
}

// The place of the triangle nearest to p, as shares of its corners.
Vec shares_of_nearest(const Vec& p, const Vec& a, const Vec& b, const Vec& c) {
    const Vec ab = b - a, ac = c - a;
    const double d1 = dot(ab, p - a), d2 = dot(ac, p - a), d3 = dot(ab, p - b), d4 = dot(ac, p - b), d5 = dot(ab, p - c), d6 = dot(ac, p - c);
    const double va = d3 * d6 - d5 * d4, vb = d5 * d2 - d1 * d6, vc = d1 * d4 - d3 * d2, e = 1e-30;
    double u, v;
    if (d1 <= 0 && d2 <= 0) u = 0, v = 0;
    else if (d3 >= 0 && d4 <= d3) u = 1, v = 0;
    else if (d6 >= 0 && d5 <= d6) u = 0, v = 1;
    else if (vc <= 0 && d1 >= 0 && d3 <= 0) u = d1 / (d1 - d3 + e), v = 0;
    else if (vb <= 0 && d2 >= 0 && d6 <= 0) u = 0, v = d2 / (d2 - d6 + e);
    else if (va <= 0 && d4 >= d3 && d5 >= d6) v = (d4 - d3) / (d4 - d3 + d5 - d6 + e), u = 1 - v;
    else u = vb / (va + vb + vc + e), v = vc / (va + vb + vc + e);
    return {1 - u - v, u, v};
}

// What each point is too near, and the way out of it.
struct Want {
    std::vector<double> much;
    std::vector<Vec> way;
    double share(double above) const {
        return static_cast<double>(std::count_if(much.begin(), much.end(), [&](double w) { return w > above; })) / static_cast<double>(much.size());
    }
};
using Layers = std::vector<std::pair<const Surface*, double>>;

Want too_near(const std::vector<Vec>& at, const Layers& layers, unsigned threads) {
    Want out{std::vector<double>(at.size()), std::vector<Vec>(at.size(), Vec{})};
    split(threads, at.size(), [&](std::size_t first, std::size_t last) {
        for (const auto& [surface, clear] : layers)
            for (std::size_t i = first; i < last; ++i) {
                const Place p = surface->nearest(at[i]);
                const double w = p.distance > -.09 ? std::max(clear - p.distance, 0.) : 0;  // deeper: the other side of a limb, not a way out
                if (w > out.much[i]) out.much[i] = w, out.way[i] = p.normal;
            }
    });
    return out;
}

std::vector<Vec> picked(const std::vector<Vec>& from, const std::vector<std::uint32_t>& which) {
    std::vector<Vec> out;
    out.reserve(which.size());
    for (const std::uint32_t i : which) out.push_back(from[i]);
    return out;
}

} // namespace

std::vector<Mat> turns(const std::vector<Vec>& from, const std::vector<Vec>& to, const std::vector<Triangle>& triangles) {
    const std::vector<Vec> a = normals(from, triangles), b = normals(to, triangles);
    std::vector<Mat> out(from.size(), Mat{1, 0, 0, 0, 1, 0, 0, 0, 1});
    for (std::size_t v = 0; v < from.size(); ++v) {
        const double c = dot(a[v], b[v]);
        if (!(dot(a[v], a[v]) > .5) || !(dot(b[v], b[v]) > .5) || c < -.999) continue;
        const Vec w = cross(a[v], b[v]);
        const double k = 1 / (1 + c);
        out[v] = {c + k * w[0] * w[0], k * w[0] * w[1] - w[2], k * w[0] * w[2] + w[1], k * w[1] * w[0] + w[2], c + k * w[1] * w[1],
                  k * w[1] * w[2] - w[0], k * w[2] * w[0] - w[1], k * w[2] * w[1] + w[0], c + k * w[2] * w[2]};
    }
    return out;
}

Points::Points(std::vector<Vec> points) : points_(std::move(points)), order_(points_.size()) {
    if (points_.empty()) throw std::invalid_argument("fitting: no points to look among");
    std::iota(order_.begin(), order_.end(), 0u);
    build(0, static_cast<std::uint32_t>(order_.size()));
}

std::uint32_t Points::build(std::uint32_t first, std::uint32_t last) {
    const auto me = static_cast<std::uint32_t>(nodes_.size());
    nodes_.push_back({first, last, 0, 0, 0});
    if (last - first <= 12) return me;
    Vec low = points_[order_[first]], high = low;
    for (std::uint32_t i = first; i < last; ++i)
        for (int c = 0; c < 3; ++c) low[c] = std::min(low[c], points_[order_[i]][c]), high[c] = std::max(high[c], points_[order_[i]][c]);
    int axis = 0;
    for (int c = 1; c < 3; ++c)
        if (high[c] - low[c] > high[axis] - low[axis]) axis = c;
    if (!(high[axis] > low[axis])) return me;
    const std::uint32_t middle = (first + last) / 2;
    std::nth_element(order_.begin() + first, order_.begin() + middle, order_.begin() + last, [&](std::uint32_t a, std::uint32_t b) { return points_[a][axis] < points_[b][axis]; });
    nodes_[me].axis = axis, nodes_[me].cut = points_[order_[middle]][axis];
    build(first, middle);
    const std::uint32_t right = build(middle, last);
    nodes_[me].right = right;
    return me;
}

void Points::nearest(const Vec& at, std::size_t k, std::vector<std::uint32_t>& index, std::vector<double>& distance) const {
    k = std::min(k, points_.size());
    std::vector<std::pair<double, std::uint32_t>> best;  // a heap, the farthest on top
    best.reserve(k + 1);
    std::vector<std::pair<std::uint32_t, double>> open{{0, 0.}};
    while (!open.empty()) {
        const auto [n, least] = open.back();
        open.pop_back();
        if (best.size() == k && least > best.front().first) continue;
        const Node& node = nodes_[n];
        if (!node.right) {
            for (std::uint32_t i = node.first; i < node.last; ++i) {
                const Vec way = points_[order_[i]] - at;
                const std::pair<double, std::uint32_t> one{dot(way, way), order_[i]};
                if (best.size() == k && !(one < best.front())) continue;
                best.push_back(one), std::push_heap(best.begin(), best.end());
                if (best.size() > k) std::pop_heap(best.begin(), best.end()), best.pop_back();
            }
            continue;
        }
        const double off = at[node.axis] - node.cut, far = std::max(least, off * off);
        open.emplace_back(off < 0 ? node.right : n + 1, far), open.emplace_back(off < 0 ? n + 1 : node.right, least);
    }
    std::sort_heap(best.begin(), best.end());
    index.resize(k), distance.resize(k);
    for (std::size_t i = 0; i < k; ++i) index[i] = best[i].second, distance[i] = std::sqrt(best[i].first);
}

namespace {
std::vector<Vec> middles_of(const std::vector<Vec>& points, const std::vector<Triangle>& triangles) {
    std::vector<Vec> out;
    out.reserve(triangles.size());
    for (const Triangle& t : triangles) {
        for (const std::uint32_t v : t)
            if (v >= points.size()) throw std::invalid_argument("fitting: a triangle names a point that is not there");
        out.push_back((points[t[0]] + points[t[1]] + points[t[2]]) * (1. / 3));
    }
    return out;
}

// Without the triangles that share their three corners with one that faces the other way.
std::vector<Triangle> without_flaps(const std::vector<Triangle>& triangles) {
    std::map<Triangle, std::pair<bool, bool>> facing;  // sorted corners: seen the one way, the other way
    const auto sorted = [](const Triangle& t, bool& odd) {
        Triangle s = t;
        odd = false;
        for (const auto& [a, b] : {std::pair{0, 1}, std::pair{1, 2}, std::pair{0, 1}})
            if (s[a] > s[b]) std::swap(s[a], s[b]), odd = !odd;
        return s;
    };
    bool odd = false;
    for (const Triangle& t : triangles) {
        auto& seen = facing[sorted(t, odd)];
        (odd ? seen.second : seen.first) = true;
    }
    std::vector<Triangle> out;
    out.reserve(triangles.size());
    for (const Triangle& t : triangles)
        if (const auto& seen = facing[sorted(t, odd)]; !(seen.first && seen.second)) out.push_back(t);
    if (out.empty() && !triangles.empty()) throw std::invalid_argument("fitting: every triangle of a surface has its twin facing the other way, so it has no outside");
    return out;
}
} // namespace

Surface::Surface(std::vector<Vec> points, std::vector<Triangle> triangles)
    : points_(std::move(points)), triangles_(without_flaps(triangles)), middles_(middles_of(points_, triangles_)) {
    left_out_ = triangles.size() - triangles_.size();
    normals_ = normals(points_, triangles_);
}

Place Surface::nearest(const Vec& at) const {
    thread_local std::vector<std::uint32_t> index;
    thread_local std::vector<double> distance;
    middles_.nearest(at, 24, index, distance);
    double least = std::numeric_limits<double>::infinity();
    Vec shares{};
    const Triangle* on = nullptr;
    for (const std::uint32_t i : index) {
        const Triangle& t = triangles_[i];
        const Vec s = shares_of_nearest(at, points_[t[0]], points_[t[1]], points_[t[2]]);
        const double d = length(at - (points_[t[0]] * s[0] + points_[t[1]] * s[1] + points_[t[2]] * s[2]));
        if (d < least) least = d, shares = s, on = &t;
    }
    if (!on) throw std::invalid_argument("fitting: a point is not a number");
    Place out;
    for (int k = 0; k < 3; ++k) add(out.at, points_[(*on)[k]] * shares[k]), add(out.normal, normals_[(*on)[k]] * shares[k]);
    out.normal = unit(out.normal);
    out.distance = dot(at - out.at, out.normal) < 0 ? -least : least;
    return out;
}

int Piece::groups() const {
    if (points.empty() || group.size() != points.size() || stiffness.size() != points.size()) throw std::invalid_argument("fitting: a piece needs one group and one stiffness for each point");
    const int n = *std::max_element(group.begin(), group.end()) + 1;
    std::vector<std::size_t> count(static_cast<std::size_t>(n));
    for (const int g : group) {
        if (g < -1) throw std::invalid_argument("fitting: a group is below -1");
        if (g >= 0) ++count[static_cast<std::size_t>(g)];
    }
    for (std::size_t g = 0; g < count.size(); ++g)
        if (count[g] < 3) throw std::invalid_argument("fitting: stiff group " + std::to_string(g) + " has fewer than three points");
    for (const double s : stiffness)
        if (!(s >= 0 && s <= 1)) throw std::invalid_argument("fitting: a stiffness is outside 0 to 1");
    return n;
}

Ties tie(const std::vector<Vec>& piece, const std::vector<Vec>& body, const std::vector<Triangle>& triangles, const std::vector<std::uint8_t>& allowed, std::uint32_t near, unsigned threads) {
    if (!allowed.empty() && allowed.size() != body.size()) throw std::invalid_argument("fitting: allowed must name every point of the fitting body");
    const std::vector<Vec> outwards = normals(body, triangles);
    std::vector<double> area(body.size());
    for (const Triangle& t : triangles) {
        const double a = length(cross(body[t[1]] - body[t[0]], body[t[2]] - body[t[0]]));
        for (const std::uint32_t v : t) area[v] += a;
    }
    std::vector<std::uint32_t> of;
    for (std::uint32_t i = 0; i < body.size(); ++i)
        if (allowed.empty() || allowed[i]) of.push_back(i);
    if (of.size() < near || near == 0) throw std::invalid_argument("fitting: the fitting body has fewer points to hold on to than each point of the piece needs");
    const Points tree(picked(body, of));
    Ties out{near, std::vector<std::uint32_t>(piece.size() * near), std::vector<double>(piece.size() * near)};
    split(threads, piece.size(), [&](std::size_t first, std::size_t last) {
        std::vector<std::uint32_t> index;
        std::vector<double> d;
        for (std::size_t p = first; p < last; ++p) {
            tree.nearest(piece[p], near, index, d);
            const double wide = .35 * d[0] + .012;
            double sum = 0;
            for (std::uint32_t k = 0; k < near; ++k) {
                const std::uint32_t i = of[index[k]];
                const double face = dot(piece[p] - body[i], outwards[i]) / std::max(d[k], 1e-6), off = (d[k] - d[0]) / wide;
                const double share = std::exp(-off * off) * std::clamp(face + .15, .02, 1.) * area[i];
                out.places[p * near + k] = i, out.shares[p * near + k] = share, sum += share;
            }
            if (!(sum > 0)) throw std::invalid_argument("fitting: a point of the piece finds no hold on the fitting body");
            for (std::uint32_t k = 0; k < near; ++k) out.shares[p * near + k] /= sum;
        }
    });
    return out;
}

Vec Similar::operator()(const Vec& p) const { return times(turn, p) + move; }

// The turn that fits best is the eigenvector of the greatest eigenvalue of a symmetric 4 x 4 matrix (Horn 1987), found by Jacobi rotations.
Similar similar(const std::vector<Vec>& a, const std::vector<Vec>& b, bool scale) {
    if (a.size() != b.size() || a.empty()) throw std::invalid_argument("fitting: two clouds of the same points are needed");
    Vec ma{}, mb{};
    for (std::size_t i = 0; i < a.size(); ++i) add(ma, a[i]), add(mb, b[i]);
    ma = ma * (1. / static_cast<double>(a.size())), mb = mb * (1. / static_cast<double>(a.size()));
    double s[3][3]{}, spread = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const Vec x = a[i] - ma, y = b[i] - mb;
        spread += dot(x, x);
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) s[r][c] += x[r] * y[c];
    }
    if (!(spread > 0)) throw std::invalid_argument("fitting: a stiff part has all its points in one place");
    double n[4][4] = {{s[0][0] + s[1][1] + s[2][2], s[1][2] - s[2][1], s[2][0] - s[0][2], s[0][1] - s[1][0]},
                      {0, s[0][0] - s[1][1] - s[2][2], s[0][1] + s[1][0], s[2][0] + s[0][2]},
                      {0, 0, -s[0][0] + s[1][1] - s[2][2], s[1][2] + s[2][1]},
                      {0, 0, 0, -s[0][0] - s[1][1] + s[2][2]}};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < r; ++c) n[r][c] = n[c][r];
    double v[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    for (int round = 0; round < 64; ++round) {
        double off = 0, all = 0;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) all += n[r][c] * n[r][c], off += r == c ? 0 : n[r][c] * n[r][c];
        if (off <= all * 1e-32) break;
        for (int p = 0; p < 3; ++p)
            for (int q = p + 1; q < 4; ++q) {
                if (n[p][q] == 0) continue;
                const double half = (n[q][q] - n[p][p]) / (2 * n[p][q]), t = (half < 0 ? -1 : 1) / (std::abs(half) + std::sqrt(half * half + 1)), c = 1 / std::sqrt(t * t + 1), d = t * c;
                for (int k = 0; k < 4; ++k) {
                    const double x = n[k][p], y = n[k][q];
                    n[k][p] = c * x - d * y, n[k][q] = d * x + c * y;
                }
                for (int k = 0; k < 4; ++k) {
                    const double x = n[p][k], y = n[q][k];
                    n[p][k] = c * x - d * y, n[q][k] = d * x + c * y;
                    const double e = v[k][p], f = v[k][q];
                    v[k][p] = c * e - d * f, v[k][q] = d * e + c * f;
                }
            }
    }
    int best = 0;
    for (int k = 1; k < 4; ++k)
        if (n[k][k] > n[best][best]) best = k;
    const double w = v[0][best], x = v[1][best], y = v[2][best], z = v[3][best];
    Similar out;
    out.scale = scale ? n[best][best] / spread : 1;
    out.turn = {w * w + x * x - y * y - z * z, 2 * (x * y - w * z), 2 * (x * z + w * y), 2 * (x * y + w * z), w * w - x * x + y * y - z * z, 2 * (y * z - w * x), 2 * (x * z - w * y), 2 * (y * z + w * x), w * w - x * x - y * y + z * z};
    for (double& m : out.turn) m *= out.scale;
    out.move = mb - times(out.turn, ma);
    return out;
}

Shape shape(const Piece& piece, const Ties& ties, const std::vector<Vec>& made, const std::vector<Vec>& wanted, const std::vector<Triangle>& triangles, const Surface& skin, const Surface* under, const ShapeOptions& options) {
    const auto groups = static_cast<std::size_t>(piece.groups());
    const std::size_t count = piece.points.size(), near = ties.near;
    if (ties.places.size() != count * near || ties.shares.size() != count * near) throw std::invalid_argument("fitting: the ties belong to another piece");
    if (made.size() != wanted.size()) throw std::invalid_argument("fitting: the two fitting bodies have different points");
    for (const std::uint32_t p : ties.places)
        if (p >= made.size()) throw std::invalid_argument("fitting: the ties belong to another fitting body");
    const std::vector<Mat> turn = frames(made, wanted, triangles);
    Shape out;
    out.points.assign(count, Vec{});
    out.mix.resize(count);
    split(options.threads, count, [&](std::size_t first, std::size_t last) {
        for (std::size_t p = first; p < last; ++p)
            for (std::size_t k = p * near; k < (p + 1) * near; ++k)
                add(out.points[p], (wanted[ties.places[k]] + times(turn[ties.places[k]], piece.points[p] - made[ties.places[k]])) * ties.shares[k]);
    });
    Layers stiff_layers{{&skin, options.clear}}, soft_layers = stiff_layers;
    if (under) stiff_layers.emplace_back(under, options.over), soft_layers.emplace_back(under, options.over_soft);

    if (groups) {
        std::vector<std::vector<std::uint32_t>> of(groups);
        for (std::uint32_t i = 0; i < count; ++i)
            if (piece.group[i] >= 0) of[static_cast<std::size_t>(piece.group[i])].push_back(i);
        std::vector<Similar> moves(groups);
        for (std::size_t g = 0; g < groups; ++g) {
            const std::vector<Vec> from = picked(piece.points, of[g]);
            const Similar fit = similar(from, picked(out.points, of[g]));
            GroupFit row{fit.scale, fit.scale, 0, false};
            std::vector<Vec> at;
            for (const Vec& p : from) at.push_back(fit(p));
            // Out of the way as one, along the mean way out, and wider when it is too narrow (a small part, a buckle, keeps its size).
            for (int round = 0; round < 12; ++round) {
                const Want want = too_near(at, stiff_layers, options.threads);
                if (want.share(1e-4) < .002) {
                    row.clear = true;
                    break;
                }
                std::vector<Vec> a = at, b = at;
                for (std::size_t i = 0; i < at.size(); ++i)
                    if (want.much[i] > 1e-4) a.push_back(at[i]), b.push_back(at[i] + want.way[i] * (want.much[i] * 3));
                const Similar step = similar(a, b, at.size() > 900);
                for (Vec& p : at) p = step(p);
                row.scale *= step.scale;
            }
            if (!row.clear) row.clear = too_near(at, stiff_layers, options.threads).share(1e-4) < .002;
            moves[g] = similar(from, at);
            for (std::size_t i = 0; i < at.size(); ++i) {
                out.points[of[g][i]] = at[i];
                row.bend = std::max(row.bend, length(moves[g](from[i]) - at[i]));
            }
            out.groups.push_back(row);
        }
        // A strap lies between its ends: each point follows the parts it touches, by distance.
        std::vector<std::uint32_t> stiff, owner;
        for (std::size_t g = 0; g < groups; ++g)
            for (const std::uint32_t i : of[g]) stiff.push_back(i), owner.push_back(static_cast<std::uint32_t>(g));
        const Points tree(picked(piece.points, stiff));
        std::vector<std::uint32_t> index;
        std::vector<double> d;
        for (std::size_t p = 0; p < count; ++p) {
            if (piece.group[p] >= 0 || piece.stiffness[p] <= 0) continue;
            tree.nearest(piece.points[p], 60, index, d);
            std::vector<double> share(groups);
            double sum = 0;
            for (std::size_t k = 0; k < index.size(); ++k) {
                const double w = 1 / ((d[k] + .003) * (d[k] + .003));
                share[owner[index[k]]] += w, sum += w;
            }
            Vec at{};
            for (std::size_t g = 0; g < groups; ++g)
                if ((share[g] /= sum) > 0) add(at, moves[g](piece.points[p]) * share[g]);
            out.points[p] = at * piece.stiffness[p] + out.points[p] * (1 - piece.stiffness[p]);
            out.mix[p] = std::move(share);
        }
    }

    std::vector<std::uint32_t> free;
    std::vector<std::uint32_t> back(count, 0xffffffffu);
    for (std::uint32_t i = 0; i < count; ++i)
        if (piece.group[i] < 0) back[i] = static_cast<std::uint32_t>(free.size()), free.push_back(i);
    if (!free.empty()) {
        std::vector<Triangle> own;
        for (const Triangle& t : piece.triangles)
            if (back[t[0]] != 0xffffffffu && back[t[1]] != 0xffffffffu && back[t[2]] != 0xffffffffu) own.push_back({back[t[0]], back[t[1]], back[t[2]]});
        const Around around(own, free.size());
        const std::vector<Vec> start = picked(out.points, free);
        std::vector<Vec> move(free.size(), Vec{}), at(free.size());
        for (int round = 0; round < 8; ++round) {
            for (std::size_t i = 0; i < at.size(); ++i) at[i] = start[i] + move[i];
            const Want want = too_near(at, soft_layers, options.threads);
            if (want.share(5e-4) < .001) break;
            std::vector<Vec> step(free.size());
            for (std::size_t i = 0; i < at.size(); ++i) step[i] = want.way[i] * want.much[i];
            for (int k = 0; k < 5; ++k) {
                around.calm(step, .5);
                for (std::size_t i = 0; i < at.size(); ++i) step[i] = want.way[i] * (want.much[i] * .5) + step[i] * .5;
            }
            for (std::size_t i = 0; i < at.size(); ++i) add(move[i], step[i] * 1.6);
            for (int k = 0; k < 3; ++k) around.calm(move, .4);
        }
        for (std::size_t i = 0; i < at.size(); ++i) out.points[free[i]] = start[i] + move[i];
    }

    const auto distances = [&](const Surface& surface) {
        std::vector<double> d(count);
        split(options.threads, count, [&](std::size_t first, std::size_t last) {
            for (std::size_t i = first; i < last; ++i) d[i] = surface.nearest(out.points[i]).distance;
        });
        return d;
    };
    out.skin = distances(skin);
    if (under) out.under = distances(*under);
    const Around around(piece.triangles, count);
    for (std::uint32_t v = 0; v < count; ++v)
        for (std::uint32_t e = around.first[v]; e < around.first[v + 1]; ++e) {
            const std::uint32_t o = around.other[e];
            const double was = length(piece.points[v] - piece.points[o]);
            if (v < o && was > 1e-6) out.stretch.push_back(length(out.points[v] - out.points[o]) / was);
        }
    return out;
}

} // namespace uzasset::fitting
