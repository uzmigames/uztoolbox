#include "uzasset/eye_fit.hpp"

#include "uzasset/fbx_write.hpp"
#include "uzasset/triangle_tree.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>

namespace uzasset::eye {
namespace {

using fbx::Double2;
using fbx::Double3;
using fbx::Double4;
using fbx::Mesh;
using fbx::Scene;

constexpr double kPi = std::numbers::pi, kTurn = 2 * kPi, kDegree = kPi / 180;
constexpr double kLimit = 1.12, kTight = 1.3, kRim = 0.985;  // Warp of UzPainter's src/eyes/shape.cpp
constexpr double kNear = 0.42;        // how far off the ball a lid may lie, in radii
constexpr double kFlesh = 0.07;       // the highest a lid stands over the ball at its edge, in radii
constexpr double kOpenShare = 0.04;   // of the way round that may be without a lid
constexpr std::size_t kAround = 180;  // directions in which the lid is looked for

// What one level gets. The outline of the iris is in the picture, so few triangles keep it round; the rings beside it carry the cornea.
struct Detail {
    std::size_t around;
    std::vector<double> cap;    // rings round the look, in angles of the iris
    std::vector<double> white;  // rings that follow the lid: 0 the last one of the cap, 1 the lid
    double under;               // one more ring so many degrees under the lid; 0: none
    std::size_t edge, edge_rows, knob;
};

const std::vector<Detail>& details() {
    static const std::vector<Detail> list{{36, {0.35, 0.65, 0.88, 1.02, 1.22}, {0.4, 0.75, 1}, 9, 60, 4, 8},
                                          {24, {0.6, 0.9, 1.22}, {0.6, 1}, 9, 36, 3, 4},
                                          {16, {0.7, 1.2}, {1}, 0, 0, 0, 0},
                                          {12, {1.15}, {1}, 0, 0, 0, 0}};
    return list;
}

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

Double3 operator+(const Double3& a, const Double3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Double3 operator-(const Double3& a, const Double3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Double3 operator*(const Double3& a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(const Double3& a, const Double3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const Double3& a) { return std::sqrt(dot(a, a)); }
Double3 cross(const Double3& a, const Double3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
Double3 unit(const Double3& a) { return a * (1 / std::max(length(a), 1e-300)); }
Vec3 vec(const Double3& a) { return {a[0], a[1], a[2]}; }
double smooth(double x, double a, double b) {
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

std::uint32_t slot_of(const Mesh& m, std::size_t face) { return m.face_materials.empty() ? 0 : m.face_materials[face]; }
std::string text(double v, int digits) {
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%.*f", digits, v);
    return buffer;
}

// ---- the picture on the ball

// The angle from the look -> the distance from the middle of the picture, in half widths of the iris.
double on_picture(const Picture& picture, double angle) {
    const double seam = std::asin(std::min(kLimit * picture.iris, 0.98));
    if (angle <= seam) return std::sin(angle) / picture.iris;
    const double room = kRim / picture.share - kLimit, span = (picture.reach * kDegree - seam) / picture.iris;
    return kLimit + room * (1 - std::exp(-kTight * std::clamp((angle - seam) / picture.iris / span, 0.0, 1.0))) / (1 - std::exp(-kTight));
}

struct Frame {
    Double3 middle, axis, side, up;  // side: to the right of the one who looks at the eye; all turned by half a turn with the picture
    double radius, iris, bulge;      // metres
    double sign;                     // -1: turned

    Frame(const Ball& ball, const Options& options)
        : middle(ball.middle), axis(unit(ball.look)), radius(ball.radius), iris(options.picture.iris * ball.radius), bulge(options.bulge * iris), sign(ball.half_turn ? -1 : 1) {
        side = unit(cross({0, 0, 1}, axis)) * sign;
        up = cross(axis, side);
    }
    Double3 out(double around) const { return side * std::cos(around) + up * std::sin(around); }
    Double3 direction(double around, double angle) const { return axis * std::cos(angle) + out(around) * std::sin(angle); }
    double lift(double angle) const { return bulge * (0.5 + 0.5 * std::cos(kPi * std::clamp(std::sin(std::min(angle, kPi / 2)) * radius / iris / kLimit, 0.0, 1.0))); }
    // Radius and height of the profile, and its normal.
    Double2 profile(double angle) const { return {radius * std::sin(angle), radius * std::cos(angle) + lift(angle)}; }
    Double3 point(double around, double angle) const {
        const Double2 p = profile(angle);
        return middle + out(around) * p[0] + axis * p[1];
    }
    Double3 normal(double around, double angle) const {
        if (angle < 1e-3) return axis;
        const Double2 a = profile(angle + 1e-4), b = profile(angle - 1e-4);
        return unit(out(around) * (b[1] - a[1]) + axis * (a[0] - b[0]));
    }
};

// ---- the head round one ball

struct Head {
    struct Corner {
        std::size_t mesh;
        std::array<std::uint32_t, 3> vertices;
    };
    Double3 middle;
    std::vector<float> points;  // from the middle, so that 32 bits are enough
    std::vector<Corner> from;
    std::optional<TriangleTree> tree;

    Head(const Scene& scene, const std::vector<std::vector<bool>>& removed, const Double3& at, double reach) : middle(at) {
        std::vector<TriangleTree::Triangle> triangles;
        for (std::size_t m = 0; m < scene.meshes.size(); ++m) {
            const Mesh& mesh = scene.meshes[m];
            for (std::size_t f = 0; f < mesh.face_count(); ++f) {
                if (removed[m][f]) continue;
                for (std::uint32_t c = mesh.face_offsets[f] + 1; c + 1 < mesh.face_offsets[f + 1]; ++c) {
                    const std::array<std::uint32_t, 3> v{mesh.corners[mesh.face_offsets[f]], mesh.corners[c], mesh.corners[c + 1]};
                    const Double3 centre = (mesh.positions[v[0]] + mesh.positions[v[1]] + mesh.positions[v[2]]) * (1.0 / 3) - at;
                    if (std::max({std::abs(centre[0]), std::abs(centre[1]), std::abs(centre[2])}) > reach) continue;
                    const auto n = static_cast<std::uint32_t>(points.size() / 3);
                    for (const std::uint32_t i : v)
                        for (std::size_t k = 0; k < 3; ++k) points.push_back(static_cast<float>(mesh.positions[i][k] - at[k]));
                    triangles.push_back({n, n + 1, n + 2});
                    from.push_back({m, v});
                }
            }
        }
        if (!triangles.empty()) tree.emplace(std::move(triangles), points.data());
    }
    Head(const Head&) = delete;
    Head& operator=(const Head&) = delete;

    double first(const Double3& p, const Double3& d, double far) const {
        if (!tree) return far;
        const auto hit = tree->first(vec(p - middle), vec(d), far);
        return hit.triangle == SIZE_MAX ? far : hit.t;
    }
    // How much of the sky a point sees past the head.
    double sky(const Double3& p, const Double3& n, double radius, int rays) const {
        const Double3 t = unit(cross(n, std::abs(n[0]) < 0.8 ? Double3{1, 0, 0} : Double3{0, 0, 1})), b = cross(n, t), start = p + n * (radius * 0.012);
        int free = 0;
        for (int k = 0; k < rays; ++k) {
            const double a = kPi * (1 + std::sqrt(5.0)) * (k + 0.5), r2 = (k + 0.5) / rays, r = std::sqrt(r2);
            free += first(start, t * (r * std::cos(a)) + b * (r * std::sin(a)) + n * std::sqrt(1 - r2), radius * 9) >= radius * 9;
        }
        return double(free) / rays;
    }
};

// ---- where the lids begin

// Values all the way round, read between two of them.
struct Around {
    std::vector<double> v;
    double at(double angle) const {
        const double x = std::fmod(std::fmod(angle, kTurn) + kTurn, kTurn) / kTurn * double(v.size()), i = std::floor(x);
        const std::size_t a = std::size_t(i) % v.size();
        return v[a] + (v[(a + 1) % v.size()] - v[a]) * (x - i);
    }
    // The middle one of 2 * half + 1 neighbours.
    Around median(int half) const {
        Around out = *this;
        const int n = int(v.size());
        for (int i = 0; i < n; ++i) {
            std::vector<double> w;
            for (int k = -half; k <= half; ++k) w.push_back(v[std::size_t((i + k + n) % n)]);
            std::nth_element(w.begin(), w.begin() + half, w.end());
            out.v[std::size_t(i)] = w[std::size_t(half)];
        }
        return out;
    }
    Around blurred(double sigma) const {
        Around out = *this;
        const int n = int(v.size()), reach = int(4 * sigma + 0.5);
        for (int i = 0; i < n; ++i) {
            double sum = 0, all = 0;
            for (int k = -reach; k <= reach; ++k) {
                const double w = std::exp(-0.5 * k * k / (sigma * sigma));
                sum += w * v[std::size_t((i + k + n) % n)], all += w;
            }
            out.v[std::size_t(i)] = sum / all;
        }
        return out;
    }
};

struct Opening {
    Around lid, high;  // the angle from the look at which the lid begins, and how high it stands over the ball there
};

Opening opening(const Head& head, const Frame& frame, const std::string& at) {
    constexpr double kFirst = 4, kLast = 112, kStep = 0.4;
    constexpr std::size_t kHold = 9, kCount = std::size_t((kLast - kFirst) / kStep + 0.5);
    const double R = frame.radius, off = R * kFlesh, far = R * (kNear + kFlesh);
    Opening found{{std::vector<double>(kAround)}, {std::vector<double>(kAround)}};
    std::vector<std::vector<double>> heights(kAround, std::vector<double>(kCount));
    std::size_t open = 0;
    double open_at = 0;
    for (std::size_t j = 0; j < kAround; ++j) {
        const double around = double(j) * kTurn / kAround;
        std::size_t held = 0, first = kCount;
        for (std::size_t i = 0; i < kCount; ++i) {
            const Double3 d = frame.direction(around, (kFirst + kStep * double(i)) * kDegree);
            heights[j][i] = head.first(frame.middle + d * (R - off), d, far) - off;
            held = heights[j][i] < R * kNear * 0.999 ? held + 1 : 0;
            if (held == kHold && first == kCount) first = i + 1 - kHold;
        }
        if (first == kCount) {
            ++open, open_at = around;
            first = kCount - kHold;
        }
        found.lid.v[j] = (kFirst + kStep * double(first)) * kDegree;
    }
    if (double(open) > kOpenShare * double(kAround))
        refuse(at + ": the lids do not close round the ball: in " + std::to_string(open) + " of " + std::to_string(kAround) + " directions there is no lid within " + text(R * kNear * 1000, 1) +
               " mm of it, one of them " + text(open_at / kDegree, 0) + " degrees round the look. Middle, radius or look do not fit this head, or the head is open there");
    const Around middle = found.lid.median(4);
    for (std::size_t j = 0; j < kAround; ++j)
        if (std::abs(found.lid.v[j] - middle.v[j]) > 7 * kDegree) found.lid.v[j] = middle.v[j];
    found.lid = found.lid.blurred(1.6);
    for (std::size_t j = 0; j < kAround; ++j) {
        const auto i = std::size_t(std::max(std::ceil((found.lid.v[j] / kDegree - kFirst) / kStep), 0.0)) + 3;
        found.high.v[j] = std::clamp(heights[j][std::min(i, kCount - 1)], 0.0, R * kFlesh);
    }
    found.high = found.high.median(3).blurred(2);
    return found;
}

// `count` directions round the opening, closer together where its line bends: the corners of an eye need them.
std::vector<double> round_the_lid(const Frame& frame, const Around& lid, std::size_t count) {
    const std::size_t n = kAround;
    const auto direction = [&](std::size_t i) { return frame.direction(double(i % n) * kTurn / double(n), lid.v[i % n]); };
    std::vector<double> way(n + 1);
    for (std::size_t i = 0; i < n; ++i) {
        const Double3 a = direction(i), b = direction(i + 1), before = unit(a - direction(i + n - 1)), after = unit(direction(i + 2) - b);
        way[i + 1] = way[i] + length(b - a) + 0.25 * std::acos(std::clamp(dot(before, after), -1.0, 1.0));
    }
    std::vector<double> out;
    for (std::size_t k = 0, i = 0; k < count; ++k) {
        const double want = way[n] * double(k) / double(count);
        while (way[i + 1] < want) ++i;
        out.push_back((double(i) + (want - way[i]) / (way[i + 1] - way[i])) * kTurn / double(n));
    }
    return out;
}

// ---- the pieces

using Weights = std::vector<fbx::SkinWeight>;

struct Piece {
    std::string what, material;
    std::vector<Double3> points, normals;
    std::vector<double> shade;
    std::vector<Weights> weights;  // empty: the mesh has none
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<std::array<Double2, 3>> uv;  // V from the bottom
};

Piece make_ball(const Frame& frame, const Options& options, const Detail& detail, const Head& head, const Opening& opening) {
    Piece piece{"ball", options.ball_material, {}, {}, {}, {}, {}, {}};
    const double iris = std::asin(std::min(options.picture.iris, 0.95)), cap = iris * detail.cap.back();
    const double end = std::clamp(*std::max_element(opening.lid.v.begin(), opening.lid.v.end()) / kDegree + 35, 95.0, 115.0) * kDegree;
    std::vector<Double2> uv;
    const auto add = [&](double around, double angle) {
        const double s = on_picture(options.picture, angle) * options.picture.share / 2;
        piece.points.push_back(frame.point(around, angle));
        piece.normals.push_back(frame.normal(around, angle));
        uv.push_back({0.5 + s * std::cos(around), 0.5 + s * std::sin(around)});
        // The shade: the sky past the head, and a dark line right under the lid, wider and stronger under the upper one.
        const double height = std::sin(around) * frame.sign, reach = (6 + 9 * smooth(height, -0.2, 0.8)) * kDegree;
        const double lash = options.lash * (0.55 + 0.45 * smooth(height, -0.3, 0.5));
        const double free = std::pow(head.sky(piece.points.back(), piece.normals.back(), frame.radius, 220), 1.15);
        piece.shade.push_back(std::clamp(free * (1 - lash * std::exp(-std::max(opening.lid.at(around) - angle, 0.0) / reach)), 0.02, 1.0));
    };
    add(0, 0);
    const std::size_t n = detail.around, rings = detail.cap.size() + detail.white.size() + (detail.under > 0 ? 2 : 1);
    for (std::size_t r = 0; r < rings; ++r)
        for (std::size_t j = 0; j < n; ++j) {
            const double around = double(j) * kTurn / double(n), lid = std::max(opening.lid.at(around), cap + 3 * kDegree);
            double angle = end;
            if (r < detail.cap.size()) angle = iris * detail.cap[r];
            else if (r < detail.cap.size() + detail.white.size()) angle = std::min(cap + (lid - cap) * detail.white[r - detail.cap.size()], end - 2 * kDegree);
            else if (r + 1 < rings) angle = std::min(lid + detail.under * kDegree, end - 1 * kDegree);
            add(around, angle);
        }
    const auto face = [&](std::size_t a, std::size_t b, std::size_t c) {
        piece.triangles.push_back({std::uint32_t(a), std::uint32_t(b), std::uint32_t(c)});
        piece.uv.push_back({uv[a], uv[b], uv[c]});
    };
    for (std::size_t j = 0; j < n; ++j) face(0, 1 + j, 1 + (j + 1) % n);
    for (std::size_t r = 0; r + 1 < rings; ++r)
        for (std::size_t j = 0; j < n; ++j) {
            const std::size_t a = 1 + r * n + j, b = 1 + r * n + (j + 1) % n;
            face(a, a + n, b + n);
            face(a, b + n, b);
        }
    return piece;
}

// The normal of a surface p(u, v) that looks away from `middle`.
Double3 normal_at(const std::function<Double3(double, double)>& p, double u, double v, double du, double dv, const Double3& middle) {
    const Double3 n = unit(cross(p(u + du, v) - p(u - du, v), p(u, v + dv) - p(u, v - dv)));
    return dot(n, p(u, v) - middle) < 0 ? n * -1 : n;
}

// The wet edge: from under the lid down to the ball. U: 0 at the lid, 1 at the ball (also where no lid is near: nothing is seen there). V: round.
Piece make_edge(const Frame& frame, const Options& options, const Detail& detail, const Head& head, const Opening& opening) {
    Piece piece{"edge", options.edge_material, {}, {}, {}, {}, {}, {}};
    const double R = frame.radius;
    const std::function<Double3(double, double)> surface = [&](double around, double x) {
        const double wide = options.edge_degrees * kDegree * (1 - 0.55 * smooth(std::sin(around) * frame.sign, 0.1, 0.7));
        const double angle = opening.lid.at(around) + 1.4 * kDegree * (1 - x) - wide * x;
        const double stand = std::max(opening.high.at(around), R * 0.012) * 0.92 * std::pow(std::max(1 - x, 0.0), 2.2) + R * 0.0035 + frame.lift(angle);
        return frame.middle + frame.direction(around, angle) * (R + stand);
    };
    const std::vector<double> columns = round_the_lid(frame, opening.lid, detail.edge);
    const std::size_t n = columns.size(), rows = detail.edge_rows;
    std::vector<double> u;
    for (std::size_t r = 0; r < rows; ++r)
        for (const double around : columns) {
            const double x = double(r) / double(rows - 1), gone = smooth(opening.high.at(around), R * 0.045, R * 0.066);
            piece.points.push_back(surface(around, x));
            piece.normals.push_back(normal_at(surface, around, std::clamp(x, 0.02, 0.98), 1 * kDegree, 0.02, frame.middle));
            piece.shade.push_back(std::clamp(head.sky(piece.points.back(), piece.normals.back(), R, 80) * 0.9 + 0.08, 0.0, 1.0));
            u.push_back(std::max(x, gone));
        }
    for (std::size_t r = 0; r + 1 < rows; ++r)
        for (std::size_t j = 0; j < n; ++j) {
            const std::size_t a = r * n + j, b = r * n + (j + 1) % n;
            const double v = columns[j] / kTurn, w = j + 1 == n ? 1 + columns[0] / kTurn : columns[j + 1] / kTurn;
            piece.triangles.push_back({std::uint32_t(a), std::uint32_t(b), std::uint32_t(b + n)});
            piece.uv.push_back({Double2{u[a], v}, {u[b], w}, {u[b + n], w}});
            piece.triangles.push_back({std::uint32_t(a), std::uint32_t(b + n), std::uint32_t(a + n)});
            piece.uv.push_back({Double2{u[a], v}, {u[b + n], w}, {u[a + n], v}});
        }
    return piece;
}

// The knob of flesh and the fold beside it, in the inner corner. Its picture lies round (0.5, 0.5) and ends at 0.24 from there.
Piece make_knob(const Frame& frame, const Options& options, const Detail& detail, const Head& head, const Opening& opening) {
    Piece piece{"knob", options.knob_material, {}, {}, {}, {}, {}, {}};
    const double R = frame.radius;
    const Double3 inner{frame.middle[0] > 0 ? -1.0 : frame.middle[0] < 0 ? 1.0 : 0.0, -1, 0};  // towards the nose, for eyes ahead and at the side
    const double turn = dot(frame.side, inner) > 0 ? 0 : kPi, step = kTurn / kAround;
    double around = turn, widest = 0;
    for (std::size_t j = 0; j < kAround; ++j)
        if (std::abs(std::remainder(double(j) * step - turn, kTurn)) < 0.9 && opening.lid.v[j] > widest) widest = opening.lid.v[j], around = double(j) * step;
    const double angle = widest - options.knob_size[0] * 0.30;
    const Double3 mid = frame.direction(around, angle), along = frame.out(around) * std::cos(angle) - frame.axis * std::sin(angle);
    const Double3 across = frame.up * std::cos(around) - frame.side * std::sin(around);
    // Some round lumps that melt together: middle, width, height.
    static constexpr double kLumps[9][4] = {{-0.37292, -0.21055, 0.59038, 0.21643}, {-0.36528, -0.05350, 0.49372, 0.13195}, {0.21112, -0.30906, 0.46737, 0.20335},
                                            {-0.06243, 0.06944, 0.57135, 0.29125},  {-0.19422, 0.11884, 0.55886, 0.15854},  {-0.44866, 0.37877, 0.43952, 0.16280},
                                            {0.35254, 0.06813, 0.49139, 0.25466},   {-0.42269, 0.16557, 0.46227, 0.11817},  {0.14445, 0.34517, 0.41216, 0.22602}};
    const std::function<Double3(double, double)> surface = [&](double u, double v) {
        const double x = u * std::sqrt(1 - v * v / 2), y = v * std::sqrt(1 - u * u / 2), r2 = x * x + y * y;  // a square drawn into a disc
        double high = 0;
        for (const auto& l : kLumps) high += std::exp(-((x - l[0]) * (x - l[0]) + (y - l[1]) * (y - l[1])) / (l[2] * l[2]) * 2.2) * l[3];
        const double bend = (x + 0.80 - 0.22 * y * y) / 0.20;
        high = high * std::pow(std::clamp(1 - r2, 0.0, 1.0), 0.8) + 0.16 * std::exp(-bend * bend) * std::sqrt(std::clamp(1 - y * y, 0.0, 1.0)) - 0.10 * r2 * r2 * r2;
        return frame.middle + unit(mid + along * (x * options.knob_size[0]) + across * (y * options.knob_size[1])) * (R * (1 + high * options.knob_size[2]));
    };
    const std::size_t n = detail.knob + 1;
    std::vector<Double2> uv;
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t j = 0; j < n; ++j) {
            const double u = 2 * double(j) / double(n - 1) - 1, v = 2 * double(i) / double(n - 1) - 1;
            piece.points.push_back(surface(u, v));
            piece.normals.push_back(normal_at(surface, u * 0.97, v * 0.97, 0.03, 0.03, frame.middle));
            piece.shade.push_back(std::clamp(std::pow(head.sky(piece.points.back(), piece.normals.back(), R, 120), 0.8), 0.05, 1.0));
            uv.push_back({0.5 + 0.24 * u, 0.5 - 0.24 * v});
        }
    const auto face = [&](std::size_t a, std::size_t b, std::size_t c) {
        piece.triangles.push_back({std::uint32_t(a), std::uint32_t(b), std::uint32_t(c)});
        piece.uv.push_back({uv[a], uv[b], uv[c]});
    };
    for (std::size_t i = 0; i + 1 < n; ++i)
        for (std::size_t j = 0; j + 1 < n; ++j) {
            const std::size_t a = i * n + j;
            face(a, a + 1, a + n + 1);
            face(a, a + n + 1, a + n);
        }
    return piece;
}

// ---- the old ball

struct Sphere {
    Double3 middle{};
    double radius{}, worst{};
};

// Through the points, by least squares; the points are taken from their own mean.
Sphere sphere_through(const std::vector<Double3>& points) {
    Double3 mean{};
    for (const Double3& p : points) mean = mean + p * (1 / double(points.size()));
    std::array<std::array<double, 5>, 4> a{};
    for (const Double3& q : points) {
        const Double3 p = q - mean;
        const std::array<double, 5> row{2 * p[0], 2 * p[1], 2 * p[2], 1, dot(p, p)};
        for (std::size_t i = 0; i < 4; ++i)
            for (std::size_t j = 0; j < 5; ++j) a[i][j] += row[i] * row[j];
    }
    for (std::size_t i = 0; i < 4; ++i) {
        std::size_t best = i;
        for (std::size_t k = i + 1; k < 4; ++k)
            if (std::abs(a[k][i]) > std::abs(a[best][i])) best = k;
        std::swap(a[i], a[best]);
        if (std::abs(a[i][i]) < 1e-14 * double(points.size())) return {mean, 0, HUGE_VAL};  // flat
        for (std::size_t k = 0; k < 4; ++k)
            if (k != i)
                for (std::size_t j = 5; j-- > i;) a[k][j] -= a[i][j] * a[k][i] / a[i][i];
    }
    const Double3 c{a[0][4] / a[0][0], a[1][4] / a[1][1], a[2][4] / a[2][2]};
    Sphere s{mean + c, std::sqrt(std::max(a[3][4] / a[3][3] + dot(c, c), 0.0)), 0};
    for (const Double3& p : points) s.worst = std::max(s.worst, std::abs(length(p - s.middle) - s.radius));
    return s;
}

struct Component {
    std::size_t mesh{};
    std::vector<std::size_t> faces;
    std::vector<Double3> points;  // each place once
};

// The faces that hang together, over points at the same place too. Only those near a ball are kept.
std::vector<Component> components(const Scene& scene, const std::vector<Ball>& balls) {
    std::vector<Component> out;
    for (std::size_t m = 0; m < scene.meshes.size(); ++m) {
        const Mesh& mesh = scene.meshes[m];
        std::map<std::array<long long, 3>, std::uint32_t> places;
        std::vector<std::uint32_t> place(mesh.positions.size());
        for (std::size_t v = 0; v < mesh.positions.size(); ++v) {
            const Double3& p = mesh.positions[v];
            place[v] = places.try_emplace({std::llround(p[0] * 1e6), std::llround(p[1] * 1e6), std::llround(p[2] * 1e6)}, std::uint32_t(places.size())).first->second;
        }
        std::vector<std::uint32_t> root(places.size());
        std::iota(root.begin(), root.end(), 0u);
        const auto find = [&](std::uint32_t i) {
            while (root[i] != i) i = root[i] = root[root[i]];
            return i;
        };
        for (std::size_t f = 0; f < mesh.face_count(); ++f)
            for (std::uint32_t c = mesh.face_offsets[f] + 1; c < mesh.face_offsets[f + 1]; ++c) root[find(place[mesh.corners[c]])] = find(place[mesh.corners[c - 1]]);
        std::map<std::uint32_t, Component> parts;
        for (std::size_t f = 0; f < mesh.face_count(); ++f) parts[find(place[mesh.corners[mesh.face_offsets[f]]])].faces.push_back(f);
        for (auto& [r, part] : parts) {
            std::set<std::uint32_t> seen;
            Double3 low{HUGE_VAL, HUGE_VAL, HUGE_VAL}, high{-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
            for (const std::size_t f : part.faces)
                for (std::uint32_t c = mesh.face_offsets[f]; c < mesh.face_offsets[f + 1]; ++c)
                    if (seen.insert(place[mesh.corners[c]]).second) {
                        const Double3& p = mesh.positions[mesh.corners[c]];
                        part.points.push_back(p);
                        for (std::size_t k = 0; k < 3; ++k) low[k] = std::min(low[k], p[k]), high[k] = std::max(high[k], p[k]);
                    }
            const Double3 mid = (low + high) * 0.5;
            if (std::none_of(balls.begin(), balls.end(), [&](const Ball& b) { return length(mid - b.middle) < b.radius * 2; })) continue;
            part.mesh = m;
            out.push_back(std::move(part));
        }
    }
    return out;
}

// Whether a part of the head is a ball at this place: round, of about this size, in this middle.
bool is_ball(const Component& part, const Ball& ball) {
    Double3 low{HUGE_VAL, HUGE_VAL, HUGE_VAL}, high{-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
    for (const Double3& p : part.points)
        for (std::size_t k = 0; k < 3; ++k) low[k] = std::min(low[k], p[k]), high[k] = std::max(high[k], p[k]);
    const Double3 size = high - low, mid = (low + high) * 0.5;
    const auto [least, most] = std::minmax_element(size.begin(), size.end());
    const double R = ball.radius;
    if (length(mid - ball.middle) > R * 0.15 || *most < 1.5 * R || *most > 2.5 * R || *most > 1.6 * *least) return false;
    const Sphere s = sphere_through(part.points);
    return s.worst < R * 0.1 && std::abs(s.radius - R) < R * 0.25;
}

// ---- the scene without the old balls, with the new pieces

struct Built {
    std::size_t mesh{};
    std::vector<Piece> pieces;
    std::string eye;
};

std::uint32_t material_slot(Scene& scene, Mesh& mesh, const std::string& name, const Double3& color, double roughness, const std::string& maps) {
    std::size_t at = 0;
    while (at < scene.materials.size() && scene.materials[at].name != name) ++at;
    if (at == scene.materials.size()) {
        fbx::Material material;
        material.name = name, material.base_color = color, material.roughness = roughness;
        if (!maps.empty()) material.base_color_map = maps + "_BaseColor.png", material.normal_map = maps + "_Normal.png";
        scene.materials.push_back(std::move(material));
    }
    const auto slot = std::find(mesh.materials.begin(), mesh.materials.end(), std::uint32_t(at));
    if (slot != mesh.materials.end()) return std::uint32_t(slot - mesh.materials.begin());
    mesh.materials.push_back(std::uint32_t(at));
    return std::uint32_t(mesh.materials.size() - 1);
}

Mesh without(const Mesh& m, const std::vector<bool>& removed) {
    if (std::none_of(removed.begin(), removed.end(), [](bool b) { return b; })) return m;
    Mesh out = m;
    std::vector<bool> only_old(m.positions.size());  // points that only the old ball used; others stay, used or not
    std::vector<bool> kept_point(m.positions.size());
    for (std::size_t f = 0; f < m.face_count(); ++f)
        for (std::uint32_t c = m.face_offsets[f]; c < m.face_offsets[f + 1]; ++c) (removed[f] ? only_old : kept_point)[m.corners[c]] = true;
    std::vector<std::uint32_t> place(m.positions.size());
    out.positions.clear(), out.vertex_normals.clear();
    if (m.skin) out.skin = fbx::Skin{{0}, {}};
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        if (only_old[v] && !kept_point[v]) continue;
        place[v] = std::uint32_t(out.positions.size());
        out.positions.push_back(m.positions[v]);
        if (!m.vertex_normals.empty()) out.vertex_normals.push_back(m.vertex_normals[v]);
        if (!m.skin) continue;
        out.skin->weights.insert(out.skin->weights.end(), m.skin->weights.begin() + m.skin->offsets[v], m.skin->weights.begin() + m.skin->offsets[v + 1]);
        out.skin->offsets.push_back(std::uint32_t(out.skin->weights.size()));
    }
    out.face_offsets = {0};
    out.corners.clear(), out.corner_normals.clear(), out.corner_tangents.clear(), out.face_materials.clear(), out.face_smooth.clear();
    for (auto& layer : out.uv_layers) layer.values.clear();
    for (auto& layer : out.color_layers) layer.values.clear();
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        if (removed[f]) continue;
        for (std::uint32_t c = m.face_offsets[f]; c < m.face_offsets[f + 1]; ++c) {
            out.corners.push_back(place[m.corners[c]]);
            if (!m.corner_normals.empty()) out.corner_normals.push_back(m.corner_normals[c]);
            if (!m.corner_tangents.empty()) out.corner_tangents.push_back(m.corner_tangents[c]);
            for (std::size_t l = 0; l < m.uv_layers.size(); ++l) out.uv_layers[l].values.push_back(m.uv_layers[l].values[c]);
            for (std::size_t l = 0; l < m.color_layers.size(); ++l) out.color_layers[l].values.push_back(m.color_layers[l].values[c]);
        }
        out.face_offsets.push_back(std::uint32_t(out.corners.size()));
        if (!m.face_materials.empty()) out.face_materials.push_back(m.face_materials[f]);
        if (!m.face_smooth.empty()) out.face_smooth.push_back(m.face_smooth[f]);
    }
    return out;
}

// A slot that held only the old ball would be an empty draw call. Slots that were empty before stay.
void drop_empty_slots(Scene& scene, const Scene& source) {
    std::vector<bool> referenced(scene.materials.size()), dropped(scene.materials.size());
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        Mesh& m = scene.meshes[i];
        const Mesh& before = source.meshes[i];
        std::vector<bool> had(m.materials.size()), full(m.materials.size());
        for (std::size_t f = 0; f < before.face_count(); ++f) had[slot_of(before, f)] = true;
        for (std::size_t f = 0; f < m.face_count(); ++f) full[slot_of(m, f)] = true;
        std::vector<std::uint32_t> place(m.materials.size()), left;
        for (std::size_t s = 0; s < m.materials.size(); ++s) {
            const std::uint32_t material = m.materials[s];
            if (had[s] && !full[s]) dropped[material] = true;
            else place[s] = std::uint32_t(left.size()), left.push_back(material), referenced[material] = true;
        }
        m.materials = std::move(left);
        for (std::uint32_t& s : m.face_materials) s = place[s];
    }
    std::vector<std::uint32_t> place(scene.materials.size());
    std::vector<fbx::Material> left;
    for (std::size_t i = 0; i < scene.materials.size(); ++i)
        if (referenced[i] || !dropped[i]) place[i] = std::uint32_t(left.size()), left.push_back(std::move(scene.materials[i]));
    scene.materials = std::move(left);
    for (Mesh& m : scene.meshes)
        for (std::uint32_t& s : m.materials) s = place[s];
}

void append(Scene& scene, const Built& built, const Options& options, std::vector<Range>& ranges) {
    Mesh& m = scene.meshes[built.mesh];
    if (m.face_materials.empty()) m.face_materials.assign(m.face_count(), 0);
    const bool per_vertex = m.corner_normals.empty();
    if (m.color_layers.empty()) m.color_layers.push_back({kShadeLayer, std::vector<Double4>(m.corners.size(), {1, 1, 1, 1})});
    for (const Piece& piece : built.pieces) {
        const bool ball = piece.what == "ball";
        const std::uint32_t slot = material_slot(scene, m, piece.material, ball ? Double3{1, 1, 1} : piece.what == "edge" ? options.edge_color : options.knob_color, ball ? 0.1 : 0.16,
                                                 ball ? piece.material : std::string());
        const auto first = std::uint32_t(m.positions.size());
        m.positions.insert(m.positions.end(), piece.points.begin(), piece.points.end());
        if (per_vertex) m.vertex_normals.insert(m.vertex_normals.end(), piece.normals.begin(), piece.normals.end());
        if (m.skin)
            for (const Weights& w : piece.weights) {
                m.skin->weights.insert(m.skin->weights.end(), w.begin(), w.end());
                m.skin->offsets.push_back(std::uint32_t(m.skin->weights.size()));
            }
        ranges.push_back({built.mesh, m.face_count(), piece.triangles.size(), built.eye, piece.what, piece.material});
        for (std::size_t t = 0; t < piece.triangles.size(); ++t) {
            for (std::size_t k = 0; k < 3; ++k) {
                const std::uint32_t v = piece.triangles[t][k];
                m.corners.push_back(first + v);
                if (!per_vertex) m.corner_normals.push_back(piece.normals[v]);
                for (auto& layer : m.uv_layers) layer.values.push_back(piece.uv[t][k]);
                for (auto& layer : m.color_layers) layer.values.push_back(&layer == &m.color_layers.front() ? Double4{piece.shade[v], piece.shade[v], piece.shade[v], 1} : Double4{1, 1, 1, 1});
            }
            m.face_offsets.push_back(std::uint32_t(m.corners.size()));
            m.face_materials.push_back(slot);
            if (!m.face_smooth.empty()) m.face_smooth.push_back(1);
        }
    }
    if (m.corner_tangents.empty()) return;
    // The file carries tangents: the new faces get theirs from the same rule, the others keep what they had.
    Scene copy;
    copy.materials = scene.materials, copy.bones = scene.bones, copy.meshes = {m};
    copy.meshes[0].corner_tangents.clear();
    fbx::add_tangents(copy);
    m.corner_tangents.insert(m.corner_tangents.end(), copy.meshes[0].corner_tangents.begin() + std::ptrdiff_t(m.corner_tangents.size()), copy.meshes[0].corner_tangents.end());
}

// ---- weights

Weights cut_to(std::map<std::uint32_t, double> sum, std::size_t most) {
    Weights list;
    for (const auto& [bone, weight] : sum)
        if (weight > 1e-6) list.push_back({bone, weight});
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.weight > b.weight; });
    if (list.size() > most) list.resize(most);
    double all = 0;
    for (const auto& w : list) all += w.weight;
    for (auto& w : list) w.weight /= all;
    return list;
}

std::size_t most_weights(const Mesh& m) {
    std::size_t most = 1;
    for (std::size_t v = 0; v + 1 < m.skin->offsets.size(); ++v) most = std::max(most, std::size_t(m.skin->offsets[v + 1] - m.skin->offsets[v]));
    return most;
}

// Of the skin nearest to a point.
Weights lid_weights(const Scene& scene, const Head& head, const Double3& p, double reach, std::size_t most, const std::string& at) {
    const auto near = head.tree->nearest(vec(p - head.middle), reach);
    if (near.triangle == SIZE_MAX) refuse(at + ": no lid near the wet edge");
    const Head::Corner& from = head.from[near.triangle];
    const Mesh& m = scene.meshes[from.mesh];
    if (!m.skin) refuse(at + ": the lids ('" + m.node + "') have no weights, and the old ball has");
    const Double3 a = m.positions[from.vertices[0]], u = m.positions[from.vertices[1]] - a, v = m.positions[from.vertices[2]] - a;
    const Double3 w = Double3{near.point.x, near.point.y, near.point.z} + head.middle - a;
    const double uu = dot(u, u), uv = dot(u, v), vv = dot(v, v), wu = dot(w, u), wv = dot(w, v), det = uu * vv - uv * uv;
    const double s = det > 0 ? std::clamp((vv * wu - uv * wv) / det, 0.0, 1.0) : 0, t = det > 0 ? std::clamp((uu * wv - uv * wu) / det, 0.0, 1 - s) : 0;
    const double part[3] = {1 - s - t, s, t};
    std::map<std::uint32_t, double> sum;
    for (std::size_t k = 0; k < 3; ++k)
        for (std::uint32_t i = m.skin->offsets[from.vertices[k]]; i < m.skin->offsets[from.vertices[k] + 1]; ++i) sum[m.skin->weights[i].bone] += part[k] * m.skin->weights[i].weight;
    if (sum.empty()) refuse(at + ": the lids have points without weights");
    return cut_to(std::move(sum), most);
}

void check_options(const std::vector<Scene>& levels, const std::vector<Ball>& balls, const Options& o) {
    if (levels.empty()) refuse("There is no level");
    if (balls.empty()) refuse("There is no eye");
    const auto inside = [](double v, double low, double high, const char* what) {
        if (!(v >= low && v <= high)) refuse(std::string(what) + " is " + text(v, 4) + " and can be " + text(low, 3) + " to " + text(high, 3));
    };
    inside(o.picture.share, 0.3, 0.8, "share");
    inside(o.picture.iris, 0.2, 0.95, "iris");
    inside(o.picture.reach, 80, 120, "reach");
    inside(o.bulge, 0, 0.4, "bulge");
    inside(o.edge_degrees, 0.5, 10, "The width of the wet edge");
    inside(o.lash, 0, 1, "lash");
    for (const double v : o.knob_size) inside(v, 0.01, 0.5, "The size of the knob");
    if (o.ball_material.empty() || o.edge_material.empty() || o.knob_material.empty()) refuse("The materials need names");
    if (o.ball_material == o.edge_material || o.ball_material == o.knob_material || o.edge_material == o.knob_material) refuse("Ball, edge and knob need materials of their own");
    for (const Ball& b : balls) {
        if (!(b.radius > 1e-4 && b.radius < 10)) refuse("Eye '" + b.id + "': the radius is " + text(b.radius, 5) + " m");
        if (!(length(b.look) > 1e-6)) refuse("Eye '" + b.id + "' looks nowhere");
        if (std::abs(unit(b.look)[2]) > 0.98) refuse("Eye '" + b.id + "' looks straight up or down: which way round its picture lies is then not known");
        for (const Ball& c : balls)
            if (&b != &c && (b.id == c.id || length(b.middle - c.middle) < b.radius)) refuse("The eyes '" + b.id + "' and '" + c.id + "' have the same name or lie in one place");
    }
    for (std::size_t l = 0; l < levels.size(); ++l)
        for (const Mesh& m : levels[l].meshes) {
            const std::string at = "Level " + std::to_string(l) + ", '" + m.node + "'";
            if (!m.morphs.empty()) refuse(at + " has blend shapes: the lids would move away from the new edge");
            if (!m.attributes.empty()) refuse(at + " has attributes, which are not carried over");
            if (m.corner_normals.empty() && m.vertex_normals.empty()) refuse(at + " has no normals");
            if (m.uv_layers.empty() || m.materials.empty()) refuse(at + " has no UV or no material");
        }
    for (const Scene& scene : levels)
        for (const fbx::Material& m : scene.materials)
            for (const std::string& name : {o.ball_material, o.edge_material, o.knob_material})
                if (m.name == name && !(o.find.by == Find::By::slot && o.find.name == name)) refuse("The head already has a material '" + name + "'");
}

} // namespace

Fitted fit(const std::vector<Scene>& levels, const std::vector<Ball>& balls, const Options& options) {
    check_options(levels, balls, options);
    Fitted out;
    out.balls = balls;
    for (std::size_t l = 0; l < levels.size(); ++l) {
        const Scene& source = levels[l];
        const Detail& detail = details()[std::min(l, details().size() - 1)];
        Level level;
        for (const Mesh& m : source.meshes) level.removed.emplace_back(m.face_count());

        // The old balls.
        const std::vector<Component> parts = components(source, out.balls);
        std::vector<std::vector<const Component*>> old(balls.size());
        for (const Component& part : parts) {
            const Mesh& m = source.meshes[part.mesh];
            if (options.find.by == Find::By::place) {
                for (std::size_t e = 0; e < balls.size(); ++e)
                    if (is_ball(part, out.balls[e])) old[e].push_back(&part);
                continue;
            }
            const bool named = options.find.by == Find::By::part ? m.node == options.find.name || m.name == options.find.name
                                                                 : std::all_of(part.faces.begin(), part.faces.end(), [&](std::size_t f) { return source.materials[m.materials[slot_of(m, f)]].name == options.find.name; });
            if (!named) continue;
            Double3 mean{};
            for (const Double3& q : part.points) mean = mean + q * (1 / double(part.points.size()));
            std::size_t best = 0;
            for (std::size_t e = 1; e < balls.size(); ++e)
                if (length(mean - out.balls[e].middle) < length(mean - out.balls[best].middle)) best = e;
            if (length(mean - out.balls[best].middle) < out.balls[best].radius * 1.2) old[best].push_back(&part);
        }
        for (std::size_t e = 0; e < balls.size(); ++e) {
            const std::string at = "Level " + std::to_string(l) + ", eye '" + balls[e].id + "'";
            if (old[e].empty())
                refuse(at + ": no old ball found " + (options.find.by == Find::By::place ? "at this place: a part of its own, round, with this middle and radius" : "with the name '" + options.find.name + "' near this place"));
            for (const Component* part : old[e]) {
                if (part->mesh != old[e].front()->mesh) refuse(at + ": the old ball lies in two mesh objects");
                for (const std::size_t f : part->faces) level.removed[part->mesh][f] = true;
            }
        }

        std::vector<Built> built;
        for (std::size_t e = 0; e < balls.size(); ++e) {
            const std::string at = "Level " + std::to_string(l) + ", eye '" + balls[e].id + "'";
            const Mesh& m = source.meshes[old[e].front()->mesh];
            EyeFacts facts;
            facts.eye = balls[e].id;
            std::vector<Double3> points;
            std::set<std::uint32_t> vertices;
            for (const Component* part : old[e]) {
                facts.old_triangles += part->faces.size();
                points.insert(points.end(), part->points.begin(), part->points.end());
                for (const std::size_t f : part->faces) vertices.insert(m.corners.begin() + m.face_offsets[f], m.corners.begin() + m.face_offsets[f + 1]);
            }
            const Sphere sphere = sphere_through(points);
            facts.old_middle = sphere.middle, facts.old_radius = sphere.radius, facts.old_worst = sphere.worst;
            if (l == 0 && options.fit_to_old_ball) {
                if (!(sphere.worst < sphere.radius * 0.1)) refuse(at + ": the old ball is not round (" + text(sphere.worst * 1000, 2) + " mm off a sphere), so middle and radius cannot be taken from it");
                out.balls[e].middle = sphere.middle, out.balls[e].radius = sphere.radius;
            }
            const Ball& ball = out.balls[e];
            const Frame frame(ball, options);
            const Head head(source, level.removed, ball.middle, ball.radius * 10);
            const Opening open = opening(head, frame, at);

            Built eye{old[e].front()->mesh, {}, ball.id};
            eye.pieces.push_back(make_ball(frame, options, detail, head, open));
            if (detail.edge != 0) eye.pieces.push_back(make_edge(frame, options, detail, head, open));
            if (options.knob && detail.knob != 0) eye.pieces.push_back(make_knob(frame, options, detail, head, open));

            if (m.skin) {
                const std::size_t most = most_weights(m);
                std::map<std::uint32_t, double> sum;
                std::optional<std::map<std::uint32_t, double>> one;
                for (const std::uint32_t v : vertices) {
                    std::map<std::uint32_t, double> of;
                    for (std::uint32_t i = m.skin->offsets[v]; i < m.skin->offsets[v + 1]; ++i) of[m.skin->weights[i].bone] += m.skin->weights[i].weight;
                    for (const auto& [bone, weight] : of) sum[bone] += weight / double(vertices.size());
                    if (!one) one = of;
                    for (const auto& list : {of, *one})
                        for (const auto& [bone, weight] : list) facts.old_rigid = facts.old_rigid && std::abs((of.count(bone) ? of[bone] : 0) - (one->count(bone) ? (*one)[bone] : 0)) < 1e-4;
                }
                if (sum.empty()) refuse(at + ": the old ball follows no bone");
                const Weights follows = cut_to(std::move(sum), most);
                for (const auto& w : follows) facts.bones[source.bones[w.bone].name] = w.weight;
                if (!facts.old_rigid) out.warnings.push_back(at + ": the points of the old ball followed different bones; the new ball is stiff and follows their mean");
                for (Piece& piece : eye.pieces) {
                    if (piece.what == "ball") piece.weights.assign(piece.points.size(), follows);
                    else if (piece.what == "knob") piece.weights.assign(piece.points.size(), lid_weights(source, head, piece.points[detail.knob * (detail.knob + 1) / 2 + detail.knob], ball.radius, most, at));
                    else  // each column goes with the lid at its outer end
                        for (std::size_t i = 0; i < piece.points.size(); ++i) piece.weights.push_back(i < detail.edge ? lid_weights(source, head, piece.points[i], ball.radius, most, at) : piece.weights[i % detail.edge]);
                    if (piece.what != "ball")
                        for (const Weights& list : piece.weights)
                            for (const auto& w : list) facts.edge_bones[source.bones[w.bone].name] = std::max(facts.edge_bones[source.bones[w.bone].name], w.weight);
                }
            }

            for (std::size_t k = 0; k < 4; ++k) facts.opening_deg[k] = open.lid.at((double(k) / 4 + (ball.half_turn ? 0.5 : 0)) * kTurn) / kDegree;
            facts.lid_gap_least = *std::min_element(open.high.v.begin(), open.high.v.end());
            facts.lid_gap_most = *std::max_element(open.high.v.begin(), open.high.v.end());
            // Beside the opening the ball has to lie under a lid.
            for (std::size_t j = 0; j < kAround; ++j)
                for (double beside = 2; beside <= 24; beside += 2) {
                    const double around = double(j) * kTurn / kAround, angle = open.lid.v[j] + beside * kDegree;
                    const Double3 p = frame.point(around, angle), d = unit(p - frame.middle);
                    ++facts.probes;
                    if (head.first(p, d, ball.radius * kNear) < ball.radius * kNear) continue;
                    const double low = head.first(frame.middle + d * (ball.radius * 0.8), d, ball.radius * kNear) + ball.radius * 0.8 - length(p - frame.middle);
                    if (low >= 0) continue;
                    ++facts.pokes;
                    facts.poke_deepest = std::max(facts.poke_deepest, -low);
                }
            level.eyes.push_back(std::move(facts));
            built.push_back(std::move(eye));
        }

        level.scene.name = source.name, level.scene.materials = source.materials, level.scene.bones = source.bones;
        for (std::size_t m = 0; m < source.meshes.size(); ++m) level.scene.meshes.push_back(without(source.meshes[m], level.removed[m]));
        for (const Built& eye : built) append(level.scene, eye, options, level.ranges);
        drop_empty_slots(level.scene, source);
        fbx::validate_scene(level.scene);
        out.levels.push_back(std::move(level));
    }
    return out;
}

std::vector<std::string> compare(const Scene& source, const Fitted& fitted, std::size_t level, const Scene& written) {
    const Level& of = fitted.levels.at(level);
    std::map<std::string, std::size_t> bad;
    std::vector<std::string> wrong;
    const auto weights = [](const Scene& scene, const Mesh& m, std::uint32_t v) {
        std::map<std::string, double> out;
        if (m.skin)
            for (std::uint32_t i = m.skin->offsets[v]; i < m.skin->offsets[v + 1]; ++i) out[scene.bones[m.skin->weights[i].bone].name] += m.skin->weights[i].weight;
        return out;
    };
    const auto normal = [](const Mesh& m, std::size_t c) { return unit(m.corner_normals.empty() ? m.vertex_normals[m.corners[c]] : m.corner_normals[c]); };
    if (source.bones.size() != written.bones.size()) wrong.push_back("the file has " + std::to_string(written.bones.size()) + " bones and the source " + std::to_string(source.bones.size()));
    for (const fbx::Bone& bone : source.bones) {
        const auto same = std::find_if(written.bones.begin(), written.bones.end(), [&](const fbx::Bone& b) { return b.name == bone.name; });
        if (same == written.bones.end()) {
            ++bad["bones are missing"];
            continue;
        }
        if ((bone.parent < 0 ? "" : source.bones[std::size_t(bone.parent)].name) != (same->parent < 0 ? "" : written.bones[std::size_t(same->parent)].name)) ++bad["bones have another parent"];
        for (std::size_t k = 0; k < 16; ++k)
            if (std::abs(bone.rest[k] - same->rest[k]) > 2e-6) {
                ++bad["bones stand in another place"];
                break;
            }
    }
    if (written.meshes.size() != source.meshes.size()) return {"the file has " + std::to_string(written.meshes.size()) + " meshes and the source " + std::to_string(source.meshes.size())};
    for (std::size_t i = 0; i < source.meshes.size(); ++i) {
        const Mesh& m = source.meshes[i];
        const auto it = std::find_if(written.meshes.begin(), written.meshes.end(), [&](const Mesh& w) { return w.node == m.node; });
        if (it == written.meshes.end()) {
            wrong.push_back("'" + m.node + "' is missing");
            continue;
        }
        const Mesh& w = *it;
        std::size_t next = 0;
        for (std::size_t f = 0; f < m.face_count(); ++f) {
            const std::uint32_t begin = m.face_offsets[f], count = m.face_offsets[f + 1] - begin;
            if (of.removed[i][f]) {
                for (std::uint32_t c = begin; c < begin + count; ++c)
                    if (std::none_of(fitted.balls.begin(), fitted.balls.end(), [&](const Ball& b) { return length(m.positions[m.corners[c]] - b.middle) < b.radius * 1.5; })) ++bad["corners that were taken out lay at no ball"];
                continue;
            }
            const std::size_t to = next++;
            if (to >= w.face_count() || w.face_offsets[to + 1] - w.face_offsets[to] != count) {
                ++bad["faces are missing"];
                continue;
            }
            if (source.materials[m.materials[slot_of(m, f)]].name != written.materials[w.materials[slot_of(w, to)]].name) ++bad["faces changed their material"];
            for (std::uint32_t k = 0; k < count; ++k) {
                const std::size_t a = begin + k, b = w.face_offsets[to] + k;
                if (length(m.positions[m.corners[a]] - w.positions[w.corners[b]]) > 1e-6) ++bad["corners moved"];
                if (length(normal(m, a) - normal(w, b)) > 2e-5) ++bad["normals turned"];
                if (w.uv_layers.size() != m.uv_layers.size()) ++bad["corners lost a UV layer"];
                else
                    for (std::size_t l = 0; l < m.uv_layers.size(); ++l)
                        if (std::hypot(m.uv_layers[l].values[a][0] - w.uv_layers[l].values[b][0], m.uv_layers[l].values[a][1] - w.uv_layers[l].values[b][1]) > 1e-9) ++bad["UVs changed"];
                for (std::size_t l = 0; l < std::max<std::size_t>(m.color_layers.size(), w.color_layers.empty() ? 0 : 1); ++l)
                    for (std::size_t n = 0; n < 4; ++n)  // a layer that was added is white here
                        if (l >= w.color_layers.size() || std::abs((l < m.color_layers.size() ? m.color_layers[l].values[a][n] : 1) - w.color_layers[l].values[b][n]) > 1e-9) ++bad["colours changed"];
                auto left = weights(source, m, m.corners[a]);
                for (const auto& [bone, weight] : weights(written, w, w.corners[b])) left[bone] -= weight;
                if (std::any_of(left.begin(), left.end(), [](const auto& x) { return std::abs(x.second) > 1e-9; })) ++bad["weights changed"];
            }
        }
        std::size_t added = 0;
        for (const Range& r : of.ranges) {
            if (r.mesh != i) continue;
            if (r.first != next + added) ++bad["ranges do not follow each other"];
            added += r.count;
            for (std::size_t f = r.first; f < std::min(r.first + r.count, w.face_count()); ++f)
                if (written.materials[w.materials[slot_of(w, f)]].name != r.material) ++bad["new faces have another material"];
        }
        if (next + added != w.face_count()) wrong.push_back("'" + m.node + "' has " + std::to_string(w.face_count()) + " faces instead of " + std::to_string(next + added));
    }
    for (const auto& [what, count] : bad) wrong.push_back(std::to_string(count) + " " + what);
    return wrong;
}

} // namespace uzasset::eye
