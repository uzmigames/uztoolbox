#include "uzasset/blend_normals.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace uzasset::blend {
namespace {

using V3 = std::array<double, 3>;
constexpr double turn = 2 * std::numbers::pi, degree = std::numbers::pi / 180, steps = 32767;

V3 operator+(V3 a, V3 b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V3 operator*(V3 a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(V3 a, V3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V3 cross(V3 a, V3 b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double length(V3 a) { return std::sqrt(dot(a, a)); }
V3 unit(V3 a) {
    double n = length(a);
    return n > 0 ? a * (1 / n) : a;
}
double between(V3 a, V3 b) { return std::atan2(length(cross(a, b)), dot(a, b)); }

// The corners round a point that no parting edge separates, counter-clockwise, and the frame their pairs are measured in.
struct Fan {
    std::vector<std::int32_t> corners;
    bool closed = false;
    V3 axis{}, first{}, side{};
    double polar = 0, azimuth = turn;  // Of the edges: their mean angle to the axis, and where the last one lies
    double doubt = 0;                  // How far the axis may be off because the faces nearly cancel each other, in degrees
};

class Fans {
public:
    explicit Fans(const NormalSurface& s) : s_(s), face_(s.corner_vertex.size()), previous_(face_.size()), next_(face_.size()), users_(s.edges, {-1, -1}), count_(s.edges) {
        for (std::int32_t f = 0; f + 1 < static_cast<std::int32_t>(s.face_offsets.size()); ++f) {
            std::int32_t from = s.face_offsets[f], to = s.face_offsets[f + 1];
            for (std::int32_t c = from; c < to; ++c) {
                face_[c] = f;
                previous_[c] = c == from ? to - 1 : c - 1;
                next_[c] = c + 1 == to ? from : c + 1;
                std::int32_t e = s.corner_edge[c];
                if (count_[e] < 2) users_[e][count_[e]] = c;
                ++count_[e];
            }
            V3 exact{}, area = rounded_normal(from, to);
            for (std::int32_t c = from; c < to; ++c) exact = exact + cross(minus(point(c), point(from)), minus(point(next_[c]), point(from)));
            normals_.push_back(area);
            normal_doubt_.push_back(between(area, unit(exact)));
        }
    }

    bool pair_of_faces(std::size_t e) const { return count_[e] == 2 && s_.corner_vertex[users_[e][0]] != s_.corner_vertex[users_[e][1]]; }
    const std::array<std::int32_t, 2>& users(std::size_t e) const { return users_[e]; }
    std::int32_t next(std::int32_t c) const { return next_[c]; }
    std::int32_t edge_before(std::int32_t c) const { return s_.corner_edge[previous_[c]]; }

    std::vector<Fan> all(std::span<const std::uint8_t> sharp) const {
        std::vector<std::uint8_t> parts(s_.edges), seen(face_.size());
        for (std::size_t e = 0; e < s_.edges; ++e) parts[e] = sharp[e] || !pair_of_faces(e) || flat(users_[e][0]) || flat(users_[e][1]);
        auto after = [&](std::int32_t c) {
            std::int32_t p = previous_[c], e = s_.corner_edge[p];
            return parts[e] ? -1 : users_[e][0] == p ? users_[e][1] : users_[e][0];
        };
        auto before = [&](std::int32_t c) {
            std::int32_t e = s_.corner_edge[c];
            return parts[e] ? -1 : next_[users_[e][0] == c ? users_[e][1] : users_[e][0]];
        };
        std::vector<Fan> out;
        for (std::int32_t c = 0; c < static_cast<std::int32_t>(face_.size()); ++c) {
            if (seen[c]) continue;
            Fan fan;
            std::int32_t first = c;  // The lowest corner of its fan, so a closed one starts here
            for (std::int32_t b = before(c); b >= 0; b = before(b)) {
                if (b == c) {
                    fan.closed = true;
                    first = c;
                    break;
                }
                first = b;
            }
            for (std::int32_t at = first; at >= 0 && !seen[at]; at = after(at)) {
                seen[at] = 1;
                fan.corners.push_back(at);
            }
            // One parting edge alone does not open the ring; it only says where the ring starts.
            std::int32_t e = s_.corner_edge[first];
            if (!fan.closed && fan.corners.size() > 1 && count_[e] == 2 && edge_before(fan.corners.back()) == e) fan.closed = true;
            measure(fan);
            out.push_back(std::move(fan));
        }
        return out;
    }

private:
    V3 point(std::int32_t c) const {
        const auto& p = s_.points[s_.corner_vertex[c]];
        return {p[0], p[1], p[2]};
    }
    static V3 minus(V3 a, V3 b) { return a + b * -1; }
    bool flat(std::int32_t c) const { return !s_.flat.empty() && s_.flat[face_[c]]; }

    // Blender works with 32 bits and with the coordinates themselves, which shows on faces below a millimetre; so does this.
    V3 rounded_normal(std::int32_t from, std::int32_t to) const {
        float x = 0, y = 0, z = 0;
        const auto* a = &s_.points[s_.corner_vertex[to - 1]];
        for (std::int32_t c = from; c < to; ++c) {
            const auto* b = &s_.points[s_.corner_vertex[c]];
            x += ((*a)[1] - (*b)[1]) * ((*a)[2] + (*b)[2]);
            y += ((*a)[2] - (*b)[2]) * ((*a)[0] + (*b)[0]);
            z += ((*a)[0] - (*b)[0]) * ((*a)[1] + (*b)[1]);
            a = b;
        }
        return unit({x, y, z});
    }

    void measure(Fan& fan) const {
        V3 sum{}, at = point(fan.corners.front()), last{};
        std::vector<V3> edges;
        double doubt = 0;
        for (std::int32_t c : fan.corners) {
            V3 out = unit(minus(point(next_[c]), at));
            last = unit(minus(point(previous_[c]), at));
            double angle = between(out, last);
            sum = sum + normals_[face_[c]] * angle;
            // An angle found from its cosine in 32 bits is the less sure the nearer it is to 0 or 180 degrees.
            doubt += angle * (normal_doubt_[face_[c]] + 2e-7) + 1.2e-7 / std::max(std::sin(angle), 3e-4);
            edges.push_back(out);
        }
        if (!fan.closed) edges.push_back(last);
        fan.axis = unit(sum);
        fan.doubt = length(sum) > 0 ? doubt / length(sum) / degree : 180;
        for (V3 e : edges) fan.polar += between(fan.axis, e) / static_cast<double>(edges.size());
        fan.first = unit(minus(edges.front(), fan.axis * dot(edges.front(), fan.axis)));
        fan.side = cross(fan.axis, fan.first);
        if (fan.closed) return;
        fan.azimuth = round_axis(fan, edges.back());
        // Observed: when the last edge lies within 0.81 degrees of the first one, seen along the axis, the whole circle is the reach.
        double near = std::cos(fan.azimuth) - 0.9999;
        if (near > 0) fan.azimuth = turn;
        if (std::abs(near) < 3e-7) fan.doubt = 180;
    }

public:
    static double round_axis(const Fan& fan, V3 d) {
        double a = std::atan2(dot(d, fan.side), dot(d, fan.first));
        return a < 0 ? a + turn : a;
    }

private:
    const NormalSurface& s_;
    std::vector<std::int32_t> face_, previous_, next_;
    std::vector<std::array<std::int32_t, 2>> users_;
    std::vector<int> count_;
    std::vector<V3> normals_;
    std::vector<double> normal_doubt_;
};

// Up to the reach a number counts forwards in steps of the reach, beyond it backwards in steps of the rest of the circle.
std::int16_t packed(double angle, double reach) {
    if (angle <= reach) return static_cast<std::int16_t>(reach > 0 ? std::lround(angle / reach * steps) : 0);
    return static_cast<std::int16_t>(-std::lround((turn - angle) / (turn - reach) * steps));
}
double unpacked(std::int16_t v, double reach) { return v / steps * (v > 0 ? reach : turn - reach); }

V3 direction(const Fan& fan, std::array<std::int16_t, 2> pair) {
    double polar = unpacked(pair[0], fan.polar), azimuth = unpacked(pair[1], fan.azimuth);
    return fan.axis * std::cos(polar) + (fan.first * std::cos(azimuth) + fan.side * std::sin(azimuth)) * std::sin(polar);
}

}  // namespace

constexpr double most_doubt = 1;  // Degrees

PackedNormals pack_normals(const NormalSurface& surface, std::span<const std::array<double, 3>> corner_normals) {
    Fans fans(surface);
    PackedNormals out;
    out.pairs.resize(surface.corner_vertex.size());
    out.sharp.resize(surface.edges);
    auto part = [&](std::int32_t a, std::int32_t b) { return between(corner_normals[a], corner_normals[b]) > 0.001 * degree; };
    for (std::size_t e = 0; e < surface.edges; ++e) {
        if (!fans.pair_of_faces(e)) continue;
        auto [a, b] = fans.users(e);
        out.sharp[e] = part(a, fans.next(b)) || part(fans.next(a), b);
    }
    // Where the faces round a point nearly cancel each other the axis is the rest of a rounding, and Blender's may point elsewhere.
    // There every corner gets the frame of its own face. That opens fans at the other ends of the edges, so look again.
    // Only where a whole degree is in doubt: an edge marked sharp also parts the tangents of the normal map on both its sides,
    // and that shows far more than a normal a few hundredths of a degree off.
    std::vector<Fan> all;
    for (bool again = true; again;) {
        again = false;
        all = fans.all(out.sharp);
        for (const Fan& fan : all) {
            if (fan.corners.size() < 2 || fan.doubt < most_doubt) continue;
            for (std::int32_t c : fan.corners) out.sharp[surface.corner_edge[c]] = out.sharp[fans.edge_before(c)] = 1;
            ++out.split;
            again = true;
        }
    }
    for (const Fan& fan : all) {
        if (fan.corners.size() > 1 && fan.doubt > 0.01) ++out.unsure;
        V3 want{};
        for (std::int32_t c : fan.corners) want = want + unit(corner_normals[c]);
        want = unit(want);
        std::array<std::int16_t, 2> pair{packed(between(fan.axis, want), fan.polar), packed(Fans::round_axis(fan, want), fan.azimuth)};
        if (pair[0] == 0) pair[1] = 0;
        V3 have = direction(fan, pair);
        for (std::int32_t c : fan.corners) {
            out.pairs[c] = pair;
            out.largest = std::max(out.largest, between(have, corner_normals[c]) / degree);
        }
    }
    return out;
}

std::vector<std::array<double, 3>> unpack_normals(const NormalSurface& surface, std::span<const std::uint8_t> sharp, std::span<const std::array<std::int16_t, 2>> pairs) {
    std::vector<V3> out(pairs.size());
    for (const Fan& fan : Fans(surface).all(sharp))
        for (std::int32_t c : fan.corners) out[c] = direction(fan, pairs[fan.corners.front()]);
    return out;
}

}  // namespace uzasset::blend
