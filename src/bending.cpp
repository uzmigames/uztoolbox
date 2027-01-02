#include "uzasset/bending.hpp"

#include "uzasset/sparse_cholesky.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <queue>
#include <stdexcept>
#include <utility>

namespace uzasset {
namespace {

using D3 = fbx::Double3;
using Place = std::uint32_t;

constexpr double kNeedle = 60;                       // cotangent of one degree: beyond it the bending of a point counts less
constexpr std::size_t kMostBytes = std::size_t{6} << 30;  // of the factor
constexpr double kMostError = 1e-4;                   // that the solver may leave, in the mean, as a part of the length
constexpr double kBlind = 1e-3;                      // twice the area by the longest side squared: below it the normal of a triangle means nothing
constexpr std::size_t kBlindReach = 64;              // blind triangles that are looked through from one of them
constexpr double kThin = 1.7;                        // lengths: a round stretch of that girth loses a twentieth of its radius, one of a length the half
constexpr double kTaper = 0.3;                       // sine of the slope of the walls along a stretch: beyond it is a bump or a dent, which has to go
constexpr double kShort = 0.25;                      // girths: a stretch that is shorter is the wall of a bump or a fold, no cord and no finger
constexpr double kSpread = 0.3;                      // girths: how far the hold runs on from a thin place; a round tip is a quarter away
constexpr int kCuts = 8;                             // directions in which the girth is looked for
constexpr std::uint32_t kNone = ~std::uint32_t{0};

D3 sub(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }

struct Triangle {
    std::array<Place, 3> at;
    std::array<std::uint32_t, 3> corner;
    std::uint32_t face;
    D3 normal{};  // of length 1, or nothing for a triangle without an area
    bool blind{};  // so thin that its normal may be any
};
struct Side {  // of a triangle, from place a to b with a < b
    Place a, b;
    std::uint32_t triangle;
    std::uint8_t first;  // the corner of the triangle where the side begins
    bool back;           // the triangle goes from b to a
    double weight;       // half the cotangent of the angle that looks at it
};

class Sheet {
public:
    Sheet(const fbx::Mesh& mesh, const JoinedPlaces& skin, const SmoothOptions& options, LengthReport& report)
        : mesh_(mesh), skin_(skin), options_(options), report_(report), area_(skin.size()), steepest_(skin.size()), flat_(skin.size()), held_(skin.size()), kink_(skin.size()) {
        triangles();
        sides();
    }

    std::vector<D3> ways(const std::vector<std::uint8_t>& free) {
        thin_places(free);
        for (const std::uint8_t h : held_) report_.held += h;
        std::vector<D3> out(skin_.size(), D3{});
        std::vector<std::int64_t> row(skin_.size(), -1);
        std::vector<Place> moving;
        for (Place p = 0; p < skin_.size(); ++p)
            if (free[p] && !held_[p] && area_[p] > 0) row[p] = static_cast<std::int64_t>(moving.size()), moving.push_back(p);
        report_.solved = moving.size();
        if (moving.empty()) return out;

        // t with which a wave of the length keeps a half after both passes: q / (1 + q) = 1 / sqrt(2), q = t (2 pi / length)^4.
        const double strength = (1 + std::numbers::sqrt2) * std::pow(options_.length / (2 * std::numbers::pi), 4);
        std::vector<double> stiff(skin_.size());  // of the bending at each place
        for (Place p = 0; p < skin_.size(); ++p) {
            if (kink_[p] || flat_[p] || !(area_[p] > 0)) continue;
            const double less = steepest_[p] > kNeedle ? kNeedle / steepest_[p] : 1;
            report_.needles += less < 1;
            stiff[p] = strength * less * less / area_[p];
        }

        SparseSymmetric matrix;
        matrix.start.assign(1, 0);
        std::vector<D3> places(moving.size()), right(moving.size());
        std::vector<double> mass(moving.size()), sum(moving.size());
        std::vector<std::uint32_t> touched;
        std::vector<std::uint8_t> seen(moving.size());
        std::vector<D3> bend(skin_.size(), D3{});  // the Laplacian of the old form
        for (Place p = 0; p < skin_.size(); ++p)
            for (std::size_t k = start_[p]; k < start_[p + 1]; ++k) {
                const D3 to = sub(point(next_[k]), point(p));
                for (std::size_t c = 0; c < 3; ++c) bend[p][c] += weight_[k] * to[c];
            }
        for (std::size_t i = 0; i < moving.size(); ++i) {
            const Place a = moving[i];
            places[i] = point(a);
            mass[i] = area_[a];
            const auto put = [&](Place b, double value) {
                if (row[b] < 0) return;
                const auto j = static_cast<std::uint32_t>(row[b]);
                if (!seen[j]) seen[j] = 1, touched.push_back(j);
                sum[j] += value;
            };
            put(a, mass[i]);
            // Every place whose Laplacian holds a: a itself and its neighbours.
            const auto from = [&](Place p, double of_a) {
                if (!(stiff[p] > 0)) return;
                const double by = stiff[p] * of_a;
                put(p, -by * whole_[p]);
                for (std::size_t k = start_[p]; k < start_[p + 1]; ++k) put(next_[k], by * weight_[k]);
                for (std::size_t c = 0; c < 3; ++c) right[i][c] -= by * bend[p][c];
            };
            from(a, -whole_[a]);
            for (std::size_t k = start_[a]; k < start_[a + 1]; ++k) from(next_[k], weight_[k]);
            std::sort(touched.begin(), touched.end());
            for (const std::uint32_t j : touched) {
                matrix.column.push_back(j), matrix.value.push_back(sum[j]);
                sum[j] = 0, seen[j] = 0;
            }
            touched.clear();
            matrix.start.push_back(matrix.column.size());
        }

        const SparseCholesky factor(matrix, places, kMostBytes);
        report_.factor_bytes = factor.bytes();
        const auto solved = [&](const std::vector<D3>& b) { return solve_checked(factor, matrix, mass, b, kMostError * options_.length, report_.error); };
        const std::vector<D3> first = solved(right);
        std::vector<D3> gone(first.size());
        for (std::size_t i = 0; i < gone.size(); ++i)
            for (std::size_t c = 0; c < 3; ++c) gone[i][c] = -mass[i] * first[i][c];
        const std::vector<D3> back = solved(gone);
        for (std::size_t i = 0; i < moving.size(); ++i)
            for (std::size_t c = 0; c < 3; ++c) out[moving[i]][c] = first[i][c] + back[i][c];
        return out;
    }

private:
    const D3& point(Place p) const { return mesh_.positions[skin_.vertex[p]]; }

    void triangles() {
        for (std::uint32_t f = 0; f < mesh_.face_count(); ++f)
            for (std::uint32_t first = mesh_.face_offsets[f], c = first + 2; c < mesh_.face_offsets[f + 1]; ++c) {
                Triangle t{{}, {first, c - 1, c}, f, {}};
                for (std::size_t k = 0; k < 3; ++k) t.at[k] = skin_.place[mesh_.corners[t.corner[k]]];
                if (t.at[0] == t.at[1] || t.at[1] == t.at[2] || t.at[2] == t.at[0]) continue;
                std::array<D3, 3> edge;  // edge k begins at corner k
                std::array<double, 3> square;
                for (std::size_t k = 0; k < 3; ++k) edge[k] = sub(point(t.at[(k + 1) % 3]), point(t.at[k])), square[k] = dot(edge[k], edge[k]);
                const D3 n = cross(edge[0], edge[1]);
                const double twice = std::sqrt(dot(n, n));
                std::array<double, 3> cot{};
                if (twice > 1e-9 * std::max({square[0], square[1], square[2]})) {
                    t.normal = {n[0] / twice, n[1] / twice, n[2] / twice};
                    for (std::size_t k = 0; k < 3; ++k) cot[k] = -dot(edge[k], edge[(k + 2) % 3]) / twice;
                    const auto blunt = static_cast<std::size_t>(std::min_element(cot.begin(), cot.end()) - cot.begin());
                    for (std::size_t k = 0; k < 3; ++k) {  // the part of the triangle nearest to each corner
                        const std::size_t after = (k + 1) % 3, before = (k + 2) % 3;
                        area_[t.at[k]] += cot[blunt] < 0 ? twice / (k == blunt ? 4 : 8) : (square[before] * cot[after] + square[k] * cot[before]) / 8;
                        steepest_[t.at[k]] = std::max({steepest_[t.at[k]], std::abs(cot[0]), std::abs(cot[1]), std::abs(cot[2])});
                    }
                } else for (const Place p : t.at) flat_[p] = 1;
                t.blind = !(twice > kBlind * std::max({square[0], square[1], square[2]}));
                const auto index = static_cast<std::uint32_t>(triangles_.size());
                for (std::uint8_t k = 0; k < 3; ++k) {
                    const Place a = t.at[k], b = t.at[(k + 1u) % 3];
                    sides_.push_back({std::min(a, b), std::max(a, b), index, k, a > b, cot[(k + 2u) % 3] / 2});
                }
                triangles_.push_back(t);
            }
        for (const std::uint8_t f : flat_) report_.needles += f;
    }

    void hold(const Side& side, bool kink, std::size_t& count) {
        ++count;
        for (const Place p : {side.a, side.b}) held_[p] = 1, kink_[p] = static_cast<std::uint8_t>(kink_[p] | (kink ? 1 : 0));
    }

    // The UV or the material is another one on the other side of the edge.
    bool seam(const Side& one, const Side& two) const {
        const Triangle &s = triangles_[one.triangle], &t = triangles_[two.triangle];
        if (!mesh_.face_materials.empty() && mesh_.face_materials[s.face] != mesh_.face_materials[t.face]) return true;
        const auto corner = [](const Triangle& of, const Side& side, bool at_b) { return of.corner[(side.first + (side.back != at_b ? 1u : 0u)) % 3]; };
        for (const fbx::UvLayer& layer : mesh_.uv_layers)
            for (const bool at_b : {false, true})
                if (layer.values[corner(s, one, at_b)] != layer.values[corner(t, two, at_b)]) return true;
        return false;
    }

    void sides() {
        std::sort(sides_.begin(), sides_.end(), [](const Side& x, const Side& y) { return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.triangle < y.triangle; });
        const double sharp = std::cos(options_.keep_angle * std::numbers::pi / 180);
        std::vector<Side> edges;  // one for both triangles, with the weight of both
        beside_.assign(triangles_.size() * 3, kNone);
        for (std::size_t i = 0, end = 0; i < sides_.size(); i = end) {
            for (end = i + 1; end < sides_.size() && sides_[end].a == sides_[i].a && sides_[end].b == sides_[i].b;) ++end;
            edges.push_back(sides_[i]);
            for (std::size_t k = i + 1; k < end; ++k) edges.back().weight += sides_[k].weight;
            if (end - i == 1) hold(sides_[i], true, report_.rim_edges);
            else if (end - i > 2) hold(sides_[i], true, report_.branching_edges);
            else {
                const Side &one = sides_[i], &two = sides_[i + 1];
                const Triangle &s = triangles_[one.triangle], &t = triangles_[two.triangle];
                beside_[3 * one.triangle + one.first] = 3 * two.triangle + two.first, beside_[3 * two.triangle + two.first] = 3 * one.triangle + one.first;
                if (s.face == t.face) continue;
                const bool flat = dot(s.normal, s.normal) > 0 && dot(t.normal, t.normal) > 0;
                const double turn = dot(s.normal, t.normal) * (one.back == two.back ? -1 : 1);
                if (flat && options_.keep_angle < 180 && turn < sharp) hold(one, true, report_.sharp_edges);
                else if (!options_.free_seams && seam(one, two)) hold(one, false, report_.seam_edges);
            }
        }
        sides_ = {};
        if (options_.keep_angle < 180) blind_edges(sharp);
        start_.assign(skin_.size() + 1, 0);
        for (const Side& e : edges) ++start_[e.a + 1], ++start_[e.b + 1];
        for (std::size_t p = 0; p < skin_.size(); ++p) start_[p + 1] += start_[p];
        std::vector<std::size_t> at(start_.begin(), start_.end() - 1);
        next_.resize(edges.size() * 2), weight_.resize(edges.size() * 2), whole_.assign(skin_.size(), 0);
        for (const Side& e : edges)
            for (const auto& [p, q] : {std::pair{e.a, e.b}, std::pair{e.b, e.a}}) {
                next_[at[p]] = q, weight_[at[p]++] = e.weight;
                whole_[p] += e.weight;
            }
        small_pieces();
    }

    // The polygons on both sides of triangles without a usable normal are compared as if those were not there; if they turn sharply, their edges are held.
    void blind_edges(double sharp) {
        struct Real {
            std::uint32_t side;  // three times the triangle and the corner where the side begins
            double sign;         // of its normal, seen from the blind triangle
        };
        const auto ends = [&](std::uint32_t side) { return std::pair{triangles_[side / 3].at[side % 3], triangles_[side / 3].at[(side % 3 + 1) % 3]}; };
        const auto to_side = [&](Place p, const std::pair<Place, Place>& side) {
            const D3 way = sub(point(side.second), point(side.first)), from = sub(point(p), point(side.first));
            const double part = std::clamp(dot(from, way) / std::max(dot(way, way), 1e-300), 0.0, 1.0);
            const D3 off = {from[0] - part * way[0], from[1] - part * way[1], from[2] - part * way[2]};
            return dot(off, off);
        };
        std::vector<std::pair<std::uint32_t, double>> walk;
        std::vector<Real> real;
        for (std::uint32_t first = 0; first < triangles_.size(); ++first) {
            if (!triangles_[first].blind) continue;
            walk.assign(1, {first, 1.0}), real.clear();
            for (std::size_t i = 0; i < walk.size(); ++i)
                for (std::uint32_t k = 0; k < 3; ++k) {
                    const auto [t, sign] = walk[i];
                    const std::uint32_t twin = beside_[3 * t + k];
                    if (twin == kNone) continue;
                    const double there = ends(twin).first == ends(3 * t + k).first ? -sign : sign;  // both go the same way: one of them is turned over
                    if (!triangles_[twin / 3].blind) real.push_back({twin, there});
                    else if (walk.size() < kBlindReach && std::none_of(walk.begin(), walk.end(), [&](const auto& w) { return w.first == twin / 3; })) walk.push_back({twin / 3, there});
                }
            for (std::size_t i = 0; i < real.size(); ++i)
                for (std::size_t j = i + 1; j < real.size(); ++j) {
                    const Triangle &s = triangles_[real[i].side / 3], &t = triangles_[real[j].side / 3];
                    if (s.face == t.face || dot(s.normal, t.normal) * real[i].sign * real[j].sign >= sharp) continue;
                    const auto one = ends(real[i].side), two = ends(real[j].side);
                    // Only where the two lie at each other: one blind triangle can be as long as the piece.
                    const D3 a = sub(point(one.second), point(one.first)), b = sub(point(two.second), point(two.first));
                    const double near = 1e-4 * std::min(dot(a, a), dot(b, b));
                    if (std::min({to_side(one.first, two), to_side(one.second, two), to_side(two.first, one), to_side(two.second, one)}) > near) continue;
                    ++report_.sharp_edges;
                    for (const Place p : {one.first, one.second, two.first, two.second}) held_[p] = kink_[p] = 1;
                }
        }
    }

    // The least way round the surface through a place, in a plane that holds its normal; endless where no cut closes within `most`, or where the walls
    // along it lean so much that it goes round a bump or a dent and not round something long.
    double girth(Place p, const D3& normal, const D3& along, double most) const {
        constexpr double endless = std::numeric_limits<double>::infinity();
        const D3 o = point(p), plane = cross(normal, along);
        const auto side = [&](Place q) { return q == p ? 0.0 : dot(sub(point(q), o), plane); };
        const auto crossing = [&](Place a, Place b) {
            const double fa = side(a), fb = side(b), part = fa / (fa - fb);
            const D3 &pa = point(a), &pb = point(b);
            return D3{pa[0] + part * (pb[0] - pa[0]), pa[1] + part * (pb[1] - pa[1]), pa[2] + part * (pb[2] - pa[2])};
        };
        std::uint32_t out = kNone;  // the side through which the cut leaves a triangle
        D3 at = o;
        double best = 0;
        for (std::size_t k = fan_start_[p]; k < fan_start_[p + 1]; ++k) {
            const std::uint32_t t = fan_[k] / 3, c = fan_[k] % 3;
            const Place a = triangles_[t].at[(c + 1) % 3], b = triangles_[t].at[(c + 2) % 3];
            if ((side(a) >= 0) == (side(b) >= 0)) continue;
            const D3 x = crossing(a, b);
            if (const double s = dot(sub(x, o), along); s > best) best = s, at = x, out = 3 * t + (c + 1) % 3;
        }
        if (out == kNone) return endless;
        double length = 0, lean = 0;
        const auto step = [&](const Triangle& t, const D3& from, const D3& to) {
            const D3 way = sub(to, from);
            const double long_ = std::sqrt(dot(way, way));
            length += long_;
            lean += long_ * std::copysign(dot(t.normal, plane), dot(t.normal, plane) * dot(t.normal, cross(way, plane)));
        };
        step(triangles_[out / 3], o, at);
        while (true) {
            const std::uint32_t twin = beside_[out];
            if (twin == kNone) return endless;
            const Triangle& t = triangles_[twin / 3];
            const std::uint32_t k = twin % 3;
            const Place u = t.at[k], v = t.at[(k + 1) % 3], c = t.at[(k + 2) % 3];
            if (c == p) {
                step(t, at, o);
                return length <= most && std::abs(lean) <= kTaper * length ? length : endless;
            }
            const bool to_u = (side(c) >= 0) != (side(u) >= 0);
            const D3 x = to_u ? crossing(c, u) : crossing(v, c);
            step(t, at, x);
            at = x, out = twin - k + (to_u ? (k + 2) % 3 : (k + 1) % 3);
            const D3 home = sub(o, at);
            if (!(length + std::sqrt(dot(home, home)) <= most)) return endless;
        }
    }

    // A long thing that is thin all along - a cord, a finger, the tip of a tail - melts as a small piece does, so it is looked for place by place.
    void thin_places(const std::vector<std::uint8_t>& free) {
        const double most = kThin * options_.length;
        std::vector<D3> normals(skin_.size(), D3{});
        fan_start_.assign(skin_.size() + 1, 0);
        for (const Triangle& t : triangles_)
            for (const Place p : t.at) ++fan_start_[p + 1];
        for (std::size_t p = 0; p < skin_.size(); ++p) fan_start_[p + 1] += fan_start_[p];
        std::vector<std::size_t> next(fan_start_.begin(), fan_start_.end() - 1);
        fan_.resize(triangles_.size() * 3);
        for (std::uint32_t t = 0; t < triangles_.size(); ++t) {
            const auto& at = triangles_[t].at;
            const D3 n = cross(sub(point(at[1]), point(at[0])), sub(point(at[2]), point(at[0])));
            for (std::uint32_t k = 0; k < 3; ++k) {
                fan_[next[at[k]]++] = 3 * t + k;
                for (std::size_t c = 0; c < 3; ++c) normals[at[k]][c] += n[c];
            }
        }
        std::vector<double> least(skin_.size(), std::numeric_limits<double>::infinity()), left(skin_.size(), -1);
        std::priority_queue<std::pair<double, Place>> queue;  // how far the hold still runs on, the farthest first
        for (Place p = 0; p < skin_.size(); ++p) {
            if (!free[p] || held_[p] || !(area_[p] > 0)) continue;
            const double size = std::sqrt(dot(normals[p], normals[p]));
            if (!(size > 0)) continue;
            const D3 n = {normals[p][0] / size, normals[p][1] / size, normals[p][2] / size};
            const auto axis = static_cast<std::size_t>(std::min_element(n.begin(), n.end(), [](double a, double b) { return std::abs(a) < std::abs(b); }) - n.begin());
            D3 one{}, e{};
            e[axis] = 1, one = cross(n, e);
            const double scale = 1 / std::sqrt(dot(one, one));
            for (double& c : one) c *= scale;
            const D3 two = cross(n, one);
            for (int k = 0; k < kCuts; ++k) {
                const double c = std::cos(k * std::numbers::pi / kCuts), s = std::sin(k * std::numbers::pi / kCuts);
                least[p] = std::min(least[p], girth(p, n, {c * one[0] + s * two[0], c * one[1] + s * two[1], c * one[2] + s * two[2]}, std::min(most, least[p])));
            }
        }
        std::vector<std::uint8_t> seen(skin_.size());
        std::vector<Place> stretch;
        for (Place first = 0; first < skin_.size(); ++first) {
            if (seen[first] || !(least[first] <= most)) continue;
            stretch.assign(1, first), seen[first] = 1;
            double area = 0, round = most;
            for (std::size_t i = 0; i < stretch.size(); ++i) {
                area += area_[stretch[i]], round = std::min(round, least[stretch[i]]);
                for (std::size_t k = start_[stretch[i]]; k < start_[stretch[i] + 1]; ++k)
                    if (!seen[next_[k]] && least[next_[k]] <= most) seen[next_[k]] = 1, stretch.push_back(next_[k]);
            }
            if (area >= kShort * round * round)
                for (const Place p : stretch) queue.push({left[p] = kSpread * least[p], p});
        }
        std::vector<Place> thin;
        while (!queue.empty()) {
            const auto [far, p] = queue.top();
            queue.pop();
            if (far < left[p]) continue;
            thin.push_back(p);
            for (std::size_t k = start_[p]; k < start_[p + 1]; ++k) {
                const D3 way = sub(point(next_[k]), point(p));
                const double there = far - std::sqrt(dot(way, way));
                if (free[next_[k]] && there >= 0 && there > left[next_[k]]) queue.push({left[next_[k]] = there, next_[k]});
            }
        }
        std::sort(thin.begin(), thin.end());
        report_.thin_places = thin.size();
        seen.assign(skin_.size(), 0);
        for (const Place first : thin) {
            held_[first] = 1;
            if (seen[first]) continue;
            stretch.assign(1, first), seen[first] = 1;
            Place thinnest = first;
            for (std::size_t i = 0; i < stretch.size(); ++i) {
                if (least[stretch[i]] < least[thinnest]) thinnest = stretch[i];
                for (std::size_t k = start_[stretch[i]]; k < start_[stretch[i] + 1]; ++k)
                    if (!seen[next_[k]] && left[next_[k]] >= 0) seen[next_[k]] = 1, stretch.push_back(next_[k]);
            }
            report_.thin.push_back({point(thinnest), least[thinnest], stretch.size()});
        }
        std::stable_sort(report_.thin.begin(), report_.thin.end(), [](const auto& a, const auto& b) { return a.places > b.places; });
    }

    // A piece that hangs together and is no longer than the length has nothing but what the length takes away.
    void small_pieces() {
        std::vector<std::uint8_t> seen(skin_.size());
        std::vector<Place> piece;
        for (Place first = 0; first < skin_.size(); ++first) {
            if (seen[first] || start_[first] == start_[first + 1]) continue;
            piece.assign(1, first), seen[first] = 1;
            D3 low = point(first), high = low;
            for (std::size_t i = 0; i < piece.size(); ++i) {
                const D3& at = point(piece[i]);
                for (int k = 0; k < 3; ++k) low[k] = std::min(low[k], at[k]), high[k] = std::max(high[k], at[k]);
                for (std::size_t e = start_[piece[i]]; e < start_[piece[i] + 1]; ++e)
                    if (!seen[next_[e]]) seen[next_[e]] = 1, piece.push_back(next_[e]);
            }
            const D3 size = sub(high, low);
            if (dot(size, size) >= options_.length * options_.length) continue;
            ++report_.small_pieces;
            for (const Place p : piece) held_[p] = 1;
        }
    }

    const fbx::Mesh& mesh_;
    const JoinedPlaces& skin_;
    const SmoothOptions& options_;
    LengthReport& report_;
    std::vector<double> area_, steepest_;            // per place: its share of the surface, the greatest cotangent at it
    std::vector<std::uint8_t> flat_, held_, kink_;   // touches a triangle without an area; does not move; has no bending of its own
    std::vector<Triangle> triangles_;
    std::vector<Side> sides_;
    std::vector<std::uint32_t> beside_;              // for each side of each triangle, three times the other triangle at it and the corner where it begins there
    std::vector<std::size_t> fan_start_;             // the triangles round each place, three times each and its corner there
    std::vector<std::uint32_t> fan_;
    std::vector<std::size_t> start_;                 // the neighbours of each place, with the weight of the edge
    std::vector<Place> next_;
    std::vector<double> weight_, whole_;
};

} // namespace

std::vector<D3> bending_ways(const fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<std::uint8_t>& free, const SmoothOptions& options, LengthReport& report) {
    if (!(options.length > 0) || !std::isfinite(options.length)) throw std::invalid_argument("the length must be more than 0");
    if (free.size() != skin.size()) throw std::invalid_argument("every place has to be free or not");
    return Sheet(mesh, skin, options, report).ways(free);
}

} // namespace uzasset
