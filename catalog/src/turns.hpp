// Vectors, turns and springs of the animations. Metres, Y up; a body looks to +Z and has its left at +X. A look is an angle about Y, to the left when it grows.
#pragma once
#include <algorithm>
#include <cmath>

namespace catalog {
namespace turns {   // of their own: the operators must not stand before those of DirectX

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3& operator+=(const Vec3& o) { return *this = *this + o; }
};
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline Vec3 unit(const Vec3& a) { return a * (1 / std::max(length(a), 1e-8f)); }
inline Vec3 mix(const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }

struct Quat { float x = 0, y = 0, z = 0, w = 1; };
inline Quat operator*(const Quat& a, const Quat& b) {   // first b, then a
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Quat back(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat unit(const Quat& q) {
    const float s = 1 / std::max(std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w), 1e-8f);
    return {q.x * s, q.y * s, q.z * s, q.w * s};
}
inline Quat near_side(const Quat& q) { return q.w < 0 ? Quat{-q.x, -q.y, -q.z, -q.w} : q; }   // the short way round
inline Vec3 operator*(const Quat& q, const Vec3& v) {
    const Vec3 u{q.x, q.y, q.z}, t = cross(u, v) * 2;
    return v + t * q.w + cross(u, t);
}
inline Quat mix(const Quat& a, Quat b, float t) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) b = {-b.x, -b.y, -b.z, -b.w};
    return unit(Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
}
inline Quat about(const Vec3& axis, float angle) {
    const float s = std::sin(angle / 2);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle / 2)};
}
inline Quat looking(float look) { return about({0, 1, 0}, look); }
inline Vec3 ahead(float look) { return {std::sin(look), 0, std::cos(look)}; }
inline Quat between(const Vec3& from, const Vec3& to) {   // the shortest turn
    const Vec3 a = unit(from), b = unit(to), c = cross(a, b);
    return unit(Quat{c.x, c.y, c.z, std::max(1e-6f, 1 + dot(a, b))});
}
inline Vec3 as_vector(const Quat& turn) {   // axis times angle
    const Quat q = near_side(turn);
    const float s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    const float k = s < 1e-6f ? 2 : 2 * std::atan2(s, q.w) / s;
    return {q.x * k, q.y * k, q.z * k};
}
inline Quat from_vector(const Vec3& v) {
    const float a = length(v);
    return a < 1e-7f ? unit(Quat{v.x / 2, v.y / 2, v.z / 2, 1}) : about(v * (1 / a), a);
}
inline float roll_about(const Quat& turn, const Vec3& axis) {   // how far it goes round this axis
    const Quat q = near_side(turn);
    return 2 * std::atan2(q.x * axis.x + q.y * axis.y + q.z * axis.z, q.w);
}
inline float wrapped(float a) { return std::remainder(a, 6.28318531f); }   // -pi to pi

// Critically damped springs, exact for every length of a step. halflife: seconds until half of the way is left.
inline float damping(float halflife) { return 2 * .69314718f / std::max(halflife, 1e-4f); }
template <class T> void fade(T& x, T& v, float halflife, float dt) {   // to nothing
    const float y = damping(halflife), e = std::exp(-y * dt);
    const T j = v + x * y;
    x = (x + j * dt) * e;
    v = (v - j * (y * dt)) * e;
}
inline void follow(float& x, float& v, float goal, float halflife, float dt) {
    x -= goal;
    fade(x, v, halflife, dt);
    x += goal;
}
inline void gain_speed(float& x, float& v, float& a, float goal, float halflife, float dt) {   // x moves on while its speed v goes to the goal
    const float y = damping(halflife), e = std::exp(-y * dt), j0 = v - goal, j1 = a + j0 * y;
    x += e * (-j1 / (y * y) + (-j0 - j1 * dt) / y) + j1 / (y * y) + j0 / y + goal * dt;
    v = e * (j0 + j1 * dt) + goal;
    a = e * (a - j1 * y * dt);
}

}  // namespace turns

using turns::Vec3, turns::Quat;
using turns::about, turns::ahead, turns::as_vector, turns::back, turns::between, turns::cross, turns::damping, turns::dot, turns::fade, turns::follow, turns::from_vector,
    turns::gain_speed, turns::length, turns::looking, turns::mix, turns::near_side, turns::roll_about, turns::unit, turns::wrapped;

}  // namespace catalog
