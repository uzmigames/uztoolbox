#include "cloth.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <execution>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <utility>

using namespace DirectX;

namespace catalog {
namespace {

constexpr float kFar = 1e3f;                 // metres: a point so far from its place, or one that is no number any more, has failed
constexpr float kFastest = 30;               // metres a second
constexpr float kTiny = 1e-9f;
constexpr float kRound = .05f;               // metres: a clip whose end lies so near its start goes round
constexpr float kJump = .25f, kNudge = .1f;  // seconds of a clip: more in one picture is a jump, while it plays and by hand
constexpr float kSlow = .008f;               // metres a second: it hardly moves
constexpr int kSettle = 30;                  // steps on the pose after a jump, before it is seen
constexpr std::size_t kBlock = 2048;         // vertices one thread dresses at a time

// How stiff a link is, in newtons a metre, for a number between 0 (gives way) and 1 (does not give): at one half, and growing without end towards 1.
constexpr float kStretch = 5000, kShear = 200, kBend = 100;
float give_of(float stiffness, float scale) {   // metres a newton; below 0: there is no such link
    if (stiffness <= .001f) return -1;
    return stiffness >= .999f ? 0 : (1 - stiffness) / (scale * stiffness * stiffness);
}

XMVECTOR load(const Mass& m) { return _mm_load_ps(&m.x); }
void save(Mass& m, FXMVECTOR v) { _mm_store_ps(&m.x, v); }

struct Four { __m128 x, y, z, w; };          // four points side by side
Four take(const Mass* p, const std::uint32_t* i) {
    Four f{_mm_load_ps(&p[i[0]].x), _mm_load_ps(&p[i[1]].x), _mm_load_ps(&p[i[2]].x), _mm_load_ps(&p[i[3]].x)};
    _MM_TRANSPOSE4_PS(f.x, f.y, f.z, f.w);
    return f;
}
Four take(const Mass* p) {
    Four f{_mm_load_ps(&p[0].x), _mm_load_ps(&p[1].x), _mm_load_ps(&p[2].x), _mm_load_ps(&p[3].x)};
    _MM_TRANSPOSE4_PS(f.x, f.y, f.z, f.w);
    return f;
}
void put(Mass* p, const std::uint32_t* i, Four f) {
    _MM_TRANSPOSE4_PS(f.x, f.y, f.z, f.w);
    _mm_store_ps(&p[i[0]].x, f.x); _mm_store_ps(&p[i[1]].x, f.y); _mm_store_ps(&p[i[2]].x, f.z); _mm_store_ps(&p[i[3]].x, f.w);
}
void put(Mass* p, Four f) {
    _MM_TRANSPOSE4_PS(f.x, f.y, f.z, f.w);
    _mm_store_ps(&p[0].x, f.x); _mm_store_ps(&p[1].x, f.y); _mm_store_ps(&p[2].x, f.z); _mm_store_ps(&p[3].x, f.w);
}
__m128 dot(const Four& a, const Four& b) { return _mm_add_ps(_mm_add_ps(_mm_mul_ps(a.x, b.x), _mm_mul_ps(a.y, b.y)), _mm_mul_ps(a.z, b.z)); }
Four less(const Four& a, const Four& b) { return {_mm_sub_ps(a.x, b.x), _mm_sub_ps(a.y, b.y), _mm_sub_ps(a.z, b.z), a.w}; }
Four more(const Four& a, const Four& b, __m128 by) {   // a + b * by; keeps the w of a
    return {_mm_add_ps(a.x, _mm_mul_ps(b.x, by)), _mm_add_ps(a.y, _mm_mul_ps(b.y, by)), _mm_add_ps(a.z, _mm_mul_ps(b.z, by)), a.w};
}
__m128 pick(__m128 mask, __m128 yes, __m128 no) { return _mm_or_ps(_mm_and_ps(mask, yes), _mm_andnot_ps(mask, no)); }
Four all(FXMVECTOR v) { return {XMVectorSplatX(v), XMVectorSplatY(v), XMVectorSplatZ(v), _mm_setzero_ps()}; }

std::size_t rows(std::size_t count) { return (count + 3) / 4 * 4; }

double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct Clock {   // adds the time it lives
    double& to;
    double from = now_ms();
    ~Clock() { to += now_ms() - from; }
};

// Every one of them, on as many threads as are free; the calling one works along. None may need what another one makes.
template <class T, class Do> void side_by_side(std::vector<T>& all, Do&& each) {
    std::for_each(std::execution::par, all.begin(), all.end(), [&](T& one) { each(one, static_cast<std::size_t>(&one - all.data())); });
}

}  // namespace

// ---- one sheet

Cloth::Cloth(const Sheet& s)
    : friction(s.friction), count_(s.points.size()), substeps_(s.substeps), iterations_(s.iterations), step_(1.f / s.rate), damping_(s.damping), thickness_(s.thickness),
      resist_(.5f * 1.225f * s.drag / s.mass), gravity_(s.gravity), triangles_(s.triangles) {
    const std::size_t padded = rows(count_), corners = triangles_.size();
    const auto spot = [&](std::uint32_t i) { return XMLoadFloat3(&s.points[i]); };

    // what each point weighs, and the share each triangle has in it
    std::vector<float> around(count_);
    share_.resize(corners);
    for (std::size_t t = 0; t < corners; t += 3) {
        const XMVECTOR a = spot(triangles_[t]);
        const float area = XMVectorGetX(XMVector3Length(XMVector3Cross(spot(triangles_[t + 1]) - a, spot(triangles_[t + 2]) - a))) / 2;
        for (int k = 0; k < 3; ++k) { share_[t + k] = area; around[triangles_[t + k]] += area; }
    }
    for (std::size_t c = 0; c < corners; ++c) share_[c] /= std::max(around[triangles_[c]], 1e-12f);
    at_.resize(padded + 8);
    for (std::size_t i = 0; i < count_; ++i) at_[i] = {s.points[i].x, s.points[i].y, s.points[i].z, s.max_distance[i] > 0 && around[i] > 0 ? 3 / (s.mass * around[i]) : 0};
    for (std::size_t i = count_; i < at_.size(); ++i) at_[i] = {static_cast<float>(i - count_), -900, 0, 0};
    before_ = at_;
    speeds_.resize(at_.size());
    off_.resize(padded);
    off_before_.resize(padded);

    // its links: along every edge, and over every edge from one triangle to the next, which is what resists a fold
    struct Side { std::uint32_t across[2]{}; int faces = 0; float narrow = 0; };
    std::map<std::pair<std::uint32_t, std::uint32_t>, Side> sides;
    for (std::size_t t = 0; t < corners; t += 3)
        for (int k = 0; k < 3; ++k) {
            const auto a = triangles_[t + k], b = triangles_[t + (k + 1) % 3], c = triangles_[t + (k + 2) % 3];
            auto& side = sides[std::minmax(a, b)];
            if (side.faces < 2) side.across[side.faces] = c;
            ++side.faces;
            side.narrow += XMVectorGetX(XMVector3Dot(XMVector3Normalize(spot(a) - spot(c)), XMVector3Normalize(spot(b) - spot(c))));
        }
    struct Link { std::uint32_t a, b; float rest, give, from; };
    std::vector<Link> all_links;
    std::vector<std::vector<std::pair<std::uint32_t, float>>> next(count_);
    const auto length = [&](std::uint32_t a, std::uint32_t b) { return XMVectorGetX(XMVector3Length(spot(a) - spot(b))); };
    const float stretch = give_of(s.stretch, kStretch), shear = give_of(s.shear, kShear), bend = give_of(s.bend, kBend);
    const auto link = [&](std::uint32_t a, std::uint32_t b, float give) {
        if (give >= 0 && a != b && at_[a].w + at_[b].w > 0) all_links.push_back({a, b, length(a, b), give, 0});
    };
    for (const auto& [ends, side] : sides) {
        const auto [a, b] = ends;
        next[a].push_back({b, length(a, b)});
        next[b].push_back({a, length(a, b)});
        const bool diagonal = side.narrow / side.faces < .2f;   // it lies across from a right angle: this is what a pull askew makes longer
        link(a, b, diagonal ? shear : stretch);
        if (side.faces == 2) link(side.across[0], side.across[1], bend);
    }

    // how far each point lies from where the cloth is sewn on: it can go no further from there than the cloth is long
    std::vector<float> way(count_, 1e9f);
    held_by_.assign(padded, static_cast<std::uint32_t>(padded));
    leash_.assign(padded, 1e9f);
    using Stop = std::pair<float, std::uint32_t>;
    std::priority_queue<Stop, std::vector<Stop>, std::greater<>> open;
    for (std::uint32_t i = 0; i < count_; ++i) if (at_[i].w == 0) { way[i] = 0; held_by_[i] = i; open.push({0.f, i}); }
    while (!open.empty()) {
        const auto [far, i] = open.top();
        open.pop();
        if (far > way[i]) continue;
        for (const auto& [n, on] : next[i]) if (far + on < way[n]) { way[n] = far + on; held_by_[n] = held_by_[i]; open.push({way[n], n}); }
    }
    for (std::uint32_t i = 0; i < count_; ++i) if (at_[i].w > 0 && way[i] < 1e9f) leash_[i] = std::max(length(i, held_by_[i]) * 1.005f, way[i] * .97f);   // the way goes along the edges, a little longer than the cloth is
    for (auto& l : all_links) l.from = std::min(way[l.a], way[l.b]);
    std::stable_sort(all_links.begin(), all_links.end(), [](const Link& a, const Link& b) { return a.from < b.from; });   // from where it hangs downwards

    // four at a time, that share no point
    std::vector<int> filled;
    const auto spare = static_cast<std::uint32_t>(padded);
    std::size_t first_open = 0;
    for (const auto& l : all_links) {
        std::size_t to = first_open;
        for (; to < links_.size(); ++to) {
            if (filled[to] == 4) continue;
            const auto& row = links_[to];
            bool free = true;
            for (int k = 0; k < filled[to]; ++k) free = free && row.a[k] != l.a && row.a[k] != l.b && row.b[k] != l.a && row.b[k] != l.b;
            if (free) break;
        }
        if (to == links_.size()) {
            Links row{};
            for (std::uint32_t k = 0; k < 4; ++k) { row.a[k] = spare + k; row.b[k] = spare + 4 + k; row.rest[k] = 4; }
            links_.push_back(row);
            filled.push_back(0);
        }
        auto& row = links_[to];
        const int k = filled[to]++;
        row.a[k] = l.a; row.b[k] = l.b; row.rest[k] = l.rest; row.give[k] = l.give;
        while (first_open < links_.size() && (filled[first_open] == 4 || links_.size() - first_open > 64)) ++first_open;
    }
    pull_.resize(links_.size());

    reach_.assign(padded, 0);
    stop_middle_.assign(padded, 0);
    stop_.assign(padded, 0);
    for (std::size_t i = 0; i < count_; ++i) {
        reach_[i] = std::max(0.f, s.max_distance[i]);
        stop_[i] = std::max(0.f, s.backstop_radius[i]);
        stop_middle_[i] = s.backstop_distance[i] + stop_[i];
    }
    for (const auto& c : s.capsules) radius_.push_back(c.radius);
    near_.resize(radius_.size());

    // which way each point looks at rest: what is drawn turns with it
    std::vector<XMVECTOR> normal(count_, XMVectorZero()), tangent(count_, XMVectorZero());
    for (std::size_t t = 0; t < corners; t += 3) {
        const XMVECTOR a = spot(triangles_[t]), n = XMVector3Cross(spot(triangles_[t + 1]) - a, spot(triangles_[t + 2]) - a);
        for (int k = 0; k < 3; ++k) {
            normal[triangles_[t + k]] += n;
            if (XMVectorGetX(XMVector3LengthSq(tangent[triangles_[t + k]])) == 0) tangent[triangles_[t + k]] = spot(triangles_[t + (k + 1) % 3]) - spot(triangles_[t + k]);
        }
    }
    rest_.resize(count_);
    for (std::size_t i = 0; i < count_; ++i) {
        const XMVECTOR n = XMVector3Normalize(normal[i]), t = XMVector3Normalize(tangent[i] - n * XMVector3Dot(n, tangent[i]));
        XMStoreFloat3(&rest_[i].normal, n);
        XMStoreFloat3(&rest_[i].tangent, t);
        XMStoreFloat3(&rest_[i].across, XMVector3Cross(n, t));
    }
    along_.resize(corners);
    for (std::size_t t = 0; t < corners; t += 3) {
        const XMVECTOR a = spot(triangles_[t]), e = spot(triangles_[t + 1]) - a, f = spot(triangles_[t + 2]) - a;
        const auto by = [](FXMVECTOR p, FXMVECTOR q) { return XMVectorGetX(XMVector3Dot(p, q)); };
        const float ee = by(e, e), ef = by(e, f), ff = by(f, f), whole = ee * ff - ef * ef;
        for (int k = 0; k < 3; ++k) {
            const XMVECTOR to = XMLoadFloat3(&rest_[triangles_[t + k]].tangent);
            const float te = by(to, e), tf = by(to, f);
            along_[t + k] = whole > 1e-14f ? Along{(te * ff - tf * ef) / std::sqrt(whole), (tf * ee - te * ef) / std::sqrt(whole)} : Along{0, 0};   // a large triangle says more than a small one
        }
    }
    bind_.resize(s.bind.size());
    for (std::size_t i = 0; i < bind_.size(); ++i) {
        const auto& on = s.bind[i];
        const XMVECTOR a = spot(on[0]), e = XMVector3Normalize(spot(on[1]) - a), n = XMVector3Normalize(XMVector3Cross(spot(on[1]) - a, spot(on[2]) - a));
        const auto &w = s.bind_weight[i], &o = s.bind_off[i];
        bind_[i] = {{on[0], on[1], on[2]}, {w.x, w.y, w.z}, {}};
        XMStoreFloat3(&bind_[i].off, e * o.x + XMVector3Cross(n, e) * o.y + n * o.z);
    }
}

void Cloth::pose(const Sheet& s, const Model& model, const std::vector<XMFLOAT4X4>& world, Pose& out) const {
    const auto& skin = model.skins[model.draws[s.draw].skin];
    std::vector<XMMATRIX> bones(skin.joints.size());
    for (std::size_t i = 0; i < bones.size(); ++i) bones[i] = XMLoadFloat4x4(&skin.inverse_bind[i]) * XMLoadFloat4x4(&world[skin.joints[i]]);
    out.at.resize(rows(count_));
    for (std::size_t i = 0; i < count_; ++i) {
        const XMVECTOR p = XMLoadFloat3(&s.points[i]);
        const float* w = &s.weights[i].x;
        XMVECTOR sum = XMVectorZero();
        for (int k = 0; k < 4; ++k) if (w[k] > 0) sum += XMVector3Transform(p, bones[s.joints[i][k]]) * w[k];
        save(out.at[i], XMVectorSetW(sum, 0));
    }
    out.from.resize(s.capsules.size());
    out.to.resize(s.capsules.size());
    for (std::size_t i = 0; i < s.capsules.size(); ++i) {
        const auto& c = s.capsules[i];
        XMStoreFloat3(&out.from[i], XMVector3Transform(XMLoadFloat3(&c.from), bones[c.joint]));
        XMStoreFloat3(&out.to[i], XMVector3Transform(XMLoadFloat3(&c.to), bones[c.joint]));
    }
    posed(out);
}

void Cloth::posed(Pose& pose) const {
    const std::size_t padded = rows(count_);
    pose.at.resize(padded);
    for (std::size_t i = count_; i < padded; ++i) pose.at[i] = {at_[i].x, at_[i].y, at_[i].z, 0};
    pose.normal.assign(padded, {});
    for (std::size_t t = 0; t < triangles_.size(); t += 3) {
        const auto *i = &triangles_[t];
        const XMVECTOR a = load(pose.at[i[0]]), n = XMVector3Cross(load(pose.at[i[1]]) - a, load(pose.at[i[2]]) - a);
        for (int k = 0; k < 3; ++k) save(pose.normal[i[k]], load(pose.normal[i[k]]) + n);
    }
    for (auto& n : pose.normal) save(n, XMVector3Normalize(load(n)));
}

void Cloth::reset(const Pose& pose) {
    for (std::size_t i = 0; i < pose.at.size(); ++i) save(at_[i], XMVectorSelect(load(at_[i]), load(pose.at[i]), g_XMSelect1110));   // its mass stays
    before_ = at_;
    std::fill(speeds_.begin(), speeds_.end(), Mass{});
    std::fill(off_.begin(), off_.end(), Mass{});
    std::fill(off_before_.begin(), off_before_.end(), Mass{});
    speed_ = 0;
}

void XM_CALLCONV Cloth::carry(FXMMATRIX by, Pose& pose) {
    for (std::size_t i = 0; i < count_; ++i) {
        save(at_[i], XMVectorSelect(load(at_[i]), XMVector3Transform(load(at_[i]), by), g_XMSelect1110));
        save(pose.at[i], XMVectorSetW(XMVector3Transform(load(pose.at[i]), by), 0));
        for (auto* v : {&speeds_[i], &off_[i], &off_before_[i], &pose.normal[i]}) save(*v, XMVectorSetW(XMVector3TransformNormal(load(*v), by), 0));
    }
    for (auto* ends : {&pose.from, &pose.to}) for (auto& p : *ends) XMStoreFloat3(&p, XMVector3Transform(XMLoadFloat3(&p), by));
}

// The air on every triangle, along its normal: what moves in it is slowed, what a wind meets is pushed. Worked out so that it never pushes further than the air itself goes.
void Cloth::blow(XMFLOAT3 wind, float gusts, float clock, float h) {
    if (resist_ <= 0) return;
    const XMVECTOR steady = XMLoadFloat3(&wind), side = XMVectorSet(-wind.z, 0, wind.x, 0);
    for (std::size_t t = 0; t < triangles_.size(); t += 3) {
        const auto* i = &triangles_[t];
        const XMVECTOR a = load(at_[i[0]]), n = XMVector3Normalize(XMVector3Cross(load(at_[i[1]]) - a, load(at_[i[2]]) - a));
        XMVECTOR air = steady;
        if (gusts > 0) {
            const float x = XMVectorGetX(a), y = XMVectorGetY(a), z = XMVectorGetZ(a);
            air = steady * (1 + gusts * (.6f * std::sin(clock * 1.9f + x * 1.3f - z * .9f) + .4f * std::sin(clock * 5.3f - x * 2.1f + y * 3.7f + z * 2.9f))) + side * (gusts * .5f * std::sin(clock * 2.7f + y * 2.3f + x * 1.7f));
        }
        const XMVECTOR meets = air - (load(speeds_[i[0]]) + load(speeds_[i[1]]) + load(speeds_[i[2]])) / 3;
        const float into = XMVectorGetX(XMVector3Dot(meets, n)), k = resist_ * std::abs(into) * h;
        const XMVECTOR gains = XMVectorSetW(n * (into * k / (1 + k)), 0);
        for (int c = 0; c < 3; ++c) save(speeds_[i[c]], load(speeds_[i[c]]) + gains * share_[t + c]);
    }
}

void Cloth::solve(float h) {
    const __m128 soft = _mm_set1_ps(1 / (h * h)), tiny = _mm_set1_ps(kTiny);
    for (std::size_t r = 0; r < links_.size(); ++r) {
        const auto& l = links_[r];
        Four a = take(at_.data(), l.a), b = take(at_.data(), l.b);
        const Four d = less(a, b);
        const __m128 far = _mm_sqrt_ps(_mm_add_ps(dot(d, d), tiny)), give = _mm_mul_ps(_mm_load_ps(l.give), soft), before = _mm_load_ps(&pull_[r].x);
        const __m128 pull = _mm_div_ps(_mm_sub_ps(_mm_sub_ps(_mm_load_ps(l.rest), far), _mm_mul_ps(give, before)), _mm_add_ps(_mm_add_ps(_mm_add_ps(a.w, b.w), give), tiny));
        _mm_store_ps(&pull_[r].x, _mm_add_ps(before, pull));
        const __m128 by = _mm_div_ps(pull, far);
        put(at_.data(), l.a, more(a, d, _mm_mul_ps(by, a.w)));
        put(at_.data(), l.b, more(b, d, _mm_sub_ps(_mm_setzero_ps(), _mm_mul_ps(by, b.w))));
    }
    for (std::size_t i = 0; i < off_.size(); i += 4) {   // no further from where it is sewn on than the cloth is long
        const Four p = take(&at_[i]), from = take(at_.data(), &held_by_[i]), d = less(p, from);
        const __m128 far = _mm_sqrt_ps(_mm_add_ps(dot(d, d), tiny)), most = _mm_loadu_ps(&leash_[i]), over = _mm_cmpgt_ps(far, most);
        if (_mm_movemask_ps(over)) put(&at_[i], more(p, d, _mm_and_ps(over, _mm_sub_ps(_mm_div_ps(most, far), _mm_set1_ps(1)))));
    }
}

void Cloth::collide(const Pose& from, const Pose& to, float before, float now) {
    const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1), tiny = _mm_set1_ps(kTiny), rub = _mm_set1_ps(friction);
    for (std::size_t c = 0; c < radius_.size(); ++c) {
        if (near_[c].empty()) continue;
        const auto end = [&](const std::vector<XMFLOAT3>& a, const std::vector<XMFLOAT3>& b, float t) { return XMVectorLerp(XMLoadFloat3(&a[c]), XMLoadFloat3(&b[c]), t); };
        const XMVECTOR head = end(from.from, to.from, now), axis = end(from.to, to.to, now) - head, head0 = end(from.from, to.from, before), axis0 = end(from.to, to.to, before) - head0;
        const Four h = all(head), a = all(axis), moved = all(head - head0), turned = all(axis - axis0);
        const __m128 per = _mm_set1_ps(1 / std::max(XMVectorGetX(XMVector3LengthSq(axis)), 1e-10f)), size = _mm_set1_ps(radius_[c] + thickness_);
        for (std::size_t i = 0; i < near_[c].size(); i += 4) {
            const auto* which = &near_[c][i];
            const Four p = take(at_.data(), which), r = less(p, h);
            const __m128 t = _mm_min_ps(one, _mm_max_ps(zero, _mm_mul_ps(dot(r, a), per)));
            const Four d = more(r, a, _mm_sub_ps(zero, t));
            const __m128 far = _mm_sqrt_ps(_mm_add_ps(dot(d, d), tiny)), in = _mm_cmplt_ps(far, size);
            if (!_mm_movemask_ps(in)) continue;
            const __m128 deep = _mm_and_ps(in, _mm_sub_ps(size, far)), inv = _mm_div_ps(one, far);
            const Four n{_mm_mul_ps(d.x, inv), _mm_mul_ps(d.y, inv), _mm_mul_ps(d.z, inv), zero};
            Four out = more(p, n, deep);
            // what lies on it goes along with it
            const Four slid = less(less(less(out, take(before_.data(), which)), moved), {_mm_mul_ps(turned.x, t), _mm_mul_ps(turned.y, t), _mm_mul_ps(turned.z, t), zero});
            const Four flat = more(slid, n, _mm_sub_ps(zero, dot(slid, n)));
            const __m128 slides = _mm_sqrt_ps(_mm_add_ps(dot(flat, flat), tiny)), holds = _mm_min_ps(one, _mm_div_ps(_mm_mul_ps(rub, deep), slides));
            out = more(out, flat, _mm_sub_ps(zero, holds));
            put(at_.data(), which, out);
        }
    }
}

void Cloth::motion(const std::vector<float>& reach, const std::vector<float>& inward, float ball, float outward, const std::vector<float>& drive, const std::vector<float>& damping) {
    const float h = step_ / substeps_;
    if (!drive.empty()) drive_.assign(off_.size(), 0);
    if (!damping.empty()) keep_.assign(off_.size(), std::pow(1 - std::min(damping_, .9999f), h));
    for (std::size_t i = 0; i < count_; ++i) {
        if (i < reach.size()) reach_[i] = std::max(0.f, reach[i]);
        if (i < inward.size()) stop_[i] = inward[i] < 0 ? 0 : ball, stop_middle_[i] = outward * (std::max(0.f, inward[i]) + ball);
        if (i < drive.size()) drive_[i] = 1 - std::pow(1 - std::clamp(drive[i], 0.f, 1.f), h * 60);
        if (i < damping.size() && damping[i] >= 0) keep_[i] = std::exp(-damping[i] * h);
    }
}

void Cloth::limit(const Pose& from, const Pose& to, float now) {
    const __m128 t = _mm_set1_ps(now), one = _mm_set1_ps(1), tiny = _mm_set1_ps(kTiny), ground = _mm_set1_ps(floor + thickness_), lost = _mm_set1_ps(kFar);
    for (std::size_t i = 0; i < off_.size(); i += 4) {
        Four p = take(&at_[i]);
        const Four start = take(&from.at[i]), goal = more(start, less(take(&to.at[i]), start), t);
        const __m128 ball = _mm_loadu_ps(&stop_[i]);
        if (backstop && _mm_movemask_ps(_mm_cmpgt_ps(ball, _mm_setzero_ps()))) {
            const Four middle = more(goal, take(&to.normal[i]), _mm_sub_ps(_mm_setzero_ps(), _mm_loadu_ps(&stop_middle_[i]))), d = less(p, middle);
            const __m128 far = _mm_sqrt_ps(_mm_add_ps(dot(d, d), tiny)), in = _mm_cmplt_ps(far, ball);
            p = more(p, d, _mm_and_ps(in, _mm_sub_ps(_mm_div_ps(ball, far), one)));
        }
        p.y = _mm_max_ps(p.y, ground);
        const Four d = less(p, goal);
        const __m128 far = _mm_sqrt_ps(_mm_add_ps(dot(d, d), tiny)), most = _mm_loadu_ps(&reach_[i]);
        p = more(p, d, _mm_and_ps(_mm_cmpgt_ps(far, most), _mm_sub_ps(_mm_div_ps(most, far), one)));
        if (const __m128 under = _mm_cmplt_ps(p.y, ground); _mm_movemask_ps(under)) {   // the clip carries it under the ground (a body that lies down): on the ground, as far as its limit lets it
            const __m128 up = _mm_min_ps(_mm_sub_ps(ground, goal.y), most), side = _mm_sqrt_ps(_mm_max_ps(_mm_setzero_ps(), _mm_sub_ps(_mm_mul_ps(most, most), _mm_mul_ps(up, up))));
            const __m128 x = _mm_sub_ps(p.x, goal.x), z = _mm_sub_ps(p.z, goal.z), flat = _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(x, x), _mm_mul_ps(z, z)), tiny)), back = _mm_min_ps(one, _mm_div_ps(side, flat));
            p.x = pick(under, _mm_add_ps(goal.x, _mm_mul_ps(x, back)), p.x);
            p.y = pick(under, _mm_add_ps(goal.y, up), p.y);
            p.z = pick(under, _mm_add_ps(goal.z, _mm_mul_ps(z, back)), p.z);
        }
        const __m128 sound = _mm_and_ps(_mm_cmplt_ps(far, lost), _mm_cmpgt_ps(most, _mm_setzero_ps()));   // false for what is no number any more
        put(&at_[i], {pick(sound, p.x, goal.x), pick(sound, p.y, goal.y), pick(sound, p.z, goal.z), p.w});
    }
}

void Cloth::step(const Pose& from, const Pose& to, XMFLOAT3 wind, float gusts, float clock, float calm) {
    const std::size_t padded = off_.size();
    // which points may touch which capsule before this step is over
    for (std::size_t c = 0; c < radius_.size(); ++c) {
        const XMVECTOR head0 = XMLoadFloat3(&from.from[c]), tail0 = XMLoadFloat3(&from.to[c]), head = XMLoadFloat3(&to.from[c]), tail = XMLoadFloat3(&to.to[c]);
        const float goes = std::max(XMVectorGetX(XMVector3Length(head - head0)), XMVectorGetX(XMVector3Length(tail - tail0)));
        const float margin = radius_[c] + thickness_ + goes + std::min(speed_, kFastest) * step_ * 1.5f + .02f;
        const Four h = all(head0), a = all(tail0 - head0);
        const __m128 per = _mm_set1_ps(1 / std::max(XMVectorGetX(XMVector3LengthSq(tail0 - head0)), 1e-10f)), within = _mm_set1_ps(margin * margin), zero = _mm_setzero_ps();
        auto& list = near_[c];
        list.clear();
        for (std::size_t i = 0; i < padded; i += 4) {
            const Four p = take(&at_[i]), r = less(p, h), d = more(r, a, _mm_sub_ps(zero, _mm_min_ps(_mm_set1_ps(1), _mm_max_ps(zero, _mm_mul_ps(dot(r, a), per)))));
            const int hit = _mm_movemask_ps(_mm_and_ps(_mm_cmplt_ps(dot(d, d), within), _mm_cmpgt_ps(p.w, zero)));
            for (int k = 0; k < 4; ++k) if (hit >> k & 1) list.push_back(static_cast<std::uint32_t>(i + k));
        }
        for (std::uint32_t k = 0; list.size() % 4; ++k) list.push_back(static_cast<std::uint32_t>(padded) + k);
    }
    blow(wind, gusts, clock, step_);
    const float h = step_ / substeps_, keep = std::pow(1 - std::min(damping_, .9999f), h) * (1 - calm);
    const XMVECTOR falls = XMLoadFloat3(&gravity_) * h;
    __m128 fastest = _mm_setzero_ps();
    along_by_.resize(padded);
    const XMVECTOR share = XMVectorReplicate(1.f / substeps_);
    for (int part = 0; part < substeps_; ++part) {
        const float before = static_cast<float>(part) / substeps_, now = static_cast<float>(part + 1) / substeps_;
        for (std::size_t i = 0; i < padded; ++i) save(at_[i], load(at_[i]) + load(along_by_[i]) * share);
        before_ = at_;
        const bool pulled = driven && !drive_.empty();
        for (std::size_t i = 0; i < padded; ++i) {
            const XMVECTOR p = load(at_[i]), goal = XMVectorSetW(XMVectorLerp(load(from.at[i]), load(to.at[i]), now), 0);
            if (at_[i].w <= 0) { save(at_[i], goal); continue; }
            XMVECTOR next = p + XMVectorSetW((load(speeds_[i]) + falls) * (keep_.empty() ? keep : keep_[i] * (1 - calm)) * h, 0);
            if (pulled && drive_[i] > 0) next = XMVectorSelect(p, XMVectorLerp(next, goal, drive_[i]), g_XMSelect1110);   // back to where the clip has it, softly: its mass stays
            save(at_[i], next);
        }
        std::fill(pull_.begin(), pull_.end(), Mass{});
        for (int i = 0; i < iterations_; ++i) {
            solve(h);
            if (i % 2 || i + 1 == iterations_) collide(from, to, before, now);
            limit(from, to, now);
        }
        fastest = _mm_setzero_ps();
        const __m128 per = _mm_set1_ps(1 / h), most = _mm_set1_ps(kFastest);
        for (std::size_t i = 0; i < padded; ++i) {
            const XMVECTOR v = XMVectorSetW((load(at_[i]) - load(before_[i])) * per, 0), fast = XMVector3Length(v);
            save(speeds_[i], v * _mm_min_ps(_mm_set1_ps(1), _mm_div_ps(most, _mm_max_ps(fast, _mm_set1_ps(kTiny)))));
            fastest = _mm_max_ps(fastest, fast);
        }
    }
    speed_ = std::min(XMVectorGetX(fastest), kFastest);
    along_by_.clear();
    off_.swap(off_before_);
    for (std::size_t i = 0; i < padded; ++i) save(off_[i], XMVectorSetW(load(at_[i]) - load(to.at[i]), 0));
}

void Cloth::shown(const Pose& now, float between, std::vector<Mass>& points) const {
    points.resize(off_.size());
    for (std::size_t i = 0; i < points.size(); ++i) save(points[i], load(now.at[i]) + XMVectorLerp(load(off_before_[i]), load(off_[i]), between));
}

void Cloth::dress(const std::vector<Mass>& points, const Vertex* rest, Vertex* out) const {
    std::vector<Turned> turned;
    turn(points, turned);
    dress(turned, rest, out, 0, bind_.size());
}

void Cloth::turn(const std::vector<Mass>& points, std::vector<Turned>& out) const {
    std::vector<XMVECTOR> normal(count_, XMVectorZero()), tangent(count_, XMVectorZero());
    for (std::size_t t = 0; t < triangles_.size(); t += 3) {
        const auto* i = &triangles_[t];
        const XMVECTOR a = load(points[i[0]]), e = load(points[i[1]]) - a, f = load(points[i[2]]) - a, n = XMVector3Cross(e, f);
        for (int k = 0; k < 3; ++k) {
            normal[i[k]] += n;
            tangent[i[k]] += e * along_[t + k].a + f * along_[t + k].b;
        }
    }
    out.resize(count_);
    for (std::size_t i = 0; i < count_; ++i) {
        const auto& r = rest_[i];
        const XMVECTOR n = XMVector3Normalize(normal[i]), t = XMVector3Normalize(tangent[i] - n * XMVector3Dot(n, tangent[i])), b = XMVector3Cross(n, t);
        out[i].at = points[i];
        save(out[i].x, t * r.tangent.x + n * r.normal.x + b * r.across.x);
        save(out[i].y, t * r.tangent.y + n * r.normal.y + b * r.across.y);
        save(out[i].z, t * r.tangent.z + n * r.normal.z + b * r.across.z);
    }
}

void Cloth::dress(const std::vector<Turned>& turned, const Vertex* rest, Vertex* out, std::size_t from, std::size_t to) const {
    // Threads hang off the sheet by up to a hand. What would go into the ground is pressed into the last millimetres above it; the deeper, the lower, so that folds that lie on each other stay in their order.
    const float low = floor + thickness_, give = .05f;
    for (std::size_t i = from; i < to; ++i) {
        const auto& on = bind_[i];
        XMVECTOR p = XMVectorZero(), x = p, y = p, z = p;
        for (int k = 0; k < 3; ++k) {
            const auto& m = turned[on.point[k]];
            const XMVECTOR w = XMVectorReplicate(on.weight[k]);
            p += load(m.at) * w;
            x += load(m.x) * w; y += load(m.y) * w; z += load(m.z) * w;
        }
        const auto goes = [&](const float* v) { return x * v[0] + y * v[1] + z * v[2]; };
        Vertex v = rest[i];
        XMStoreFloat3(&v.position, p + goes(&on.off.x));
        if (const float deep = low - v.position.y; deep > 0) v.position.y = floor + thickness_ * give / (give + deep);
        XMStoreFloat3(&v.normal, XMVector3Normalize(goes(&rest[i].normal.x)));
        XMStoreFloat4(&v.tangent, XMVectorSetW(XMVector3Normalize(goes(&rest[i].tangent.x)), rest[i].tangent.w));
        v.joints = {};
        v.weights = {65535, 0, 0, 0};
        out[i] = v;
    }
}

// ---- all of them, and the clip

Wardrobe::Wardrobe(const Model& model) : model_(model), first_{0}, pose_(model.sheets.size()), next_(pose_), shown_(pose_), points_(pose_.size()), turned_(pose_.size()) {
    int rate = 0;
    for (const auto& s : model.sheets) rate = std::max(rate, s.rate);   // all of them at one pace
    for (const auto& s : model.sheets) {
        Sheet same = s;
        same.rate = rate;
        cloths_.emplace_back(same).floor = model.box.lo.y;
        first_.push_back(first_.back() + s.bind.size());
        for (std::size_t from = 0; from < s.bind.size(); from += kBlock) blocks_.push_back({cloths_.size() - 1, from, std::min(from + kBlock, s.bind.size())});
        teleport_ = std::min(teleport_, s.teleport);
    }
    if (rate) step_ = 1.f / rate;
    if (model.sheets.empty()) return;
    const auto& joints = model.skins[model.draws[model.sheets.front().draw].skin].joints;
    root_ = *std::min_element(joints.begin(), joints.end());   // parents stand before their children
}

std::size_t Wardrobe::points() const {
    std::size_t n = 0;
    for (const auto& c : cloths_) n += c.count();
    return n;
}

void Wardrobe::pose(int clip, float time, std::vector<Cloth::Pose>& out) {
    pose_nodes(model_, clip, time, world_);
    side_by_side(cloths_, [&](Cloth& c, std::size_t i) { c.pose(model_.sheets[i], model_, world_, out[i]); });
}

float Wardrobe::apart(const std::vector<Cloth::Pose>& a, const std::vector<Cloth::Pose>& b, bool middle) const {
    float most = 0, sum = 0;
    for (std::size_t s = 0; s < cloths_.size(); ++s)
        for (std::size_t i = 0; i < cloths_[s].count(); ++i) {
            const float far = XMVectorGetX(XMVector3Length(load(a[s].at[i]) - load(b[s].at[i])));
            most = std::max(most, far);
            sum += far;
        }
    return middle ? sum / static_cast<float>(points()) : most;
}

XMMATRIX Wardrobe::home(int clip) {
    pose_nodes(model_, clip, model_.clips[clip].duration, world_);
    const XMMATRIX end = XMLoadFloat4x4(&world_[root_]);
    pose_nodes(model_, clip, 0, world_);
    return XMMatrixInverse(nullptr, end) * XMLoadFloat4x4(&world_[root_]);
}

float Wardrobe::around(float time) const {
    const float length = clip_ >= 0 ? model_.clips[clip_].duration : 0;
    if (length <= 0) return time;
    if (!loops_) return std::clamp(time, 0.f, length);
    const float t = std::fmod(time, length);
    return t < 0 ? t + length : t;
}

void Wardrobe::reset(int clip, float time) {
    if (clip != clip_) {   // does its end lie where it starts, seen from the body?
        clip_ = clip;
        loops_ = false;
        if (const float length = clip >= 0 ? model_.clips[clip].duration : 0; length > 0) {
            XMStoreFloat4x4(&home_, home(clip));
            pose(clip, length, pose_);
            pose(clip, 0, next_);
            for (std::size_t i = 0; i < cloths_.size(); ++i) cloths_[i].carry(XMLoadFloat4x4(&home_), pose_[i]);
            loops_ = apart(pose_, next_, false) < kRound;
        }
    }
    time_ = made_ = time;
    lead_ = 0;
    clock_ = 0;
    still_ = slow_ = 0;
    rests_ = false;
    pose(clip, time, pose_);
    for (std::size_t i = 0; i < cloths_.size(); ++i) cloths_[i].reset(pose_[i]);
}

void Wardrobe::advance(bool stands, float calm) {   // the cloths from pose_ to next_, or on pose_
    side_by_side(cloths_, [&](Cloth& c, std::size_t i) {
        const auto& s = model_.sheets[i];
        const XMFLOAT3 wind{s.wind.x + kWind.x * wind_, s.wind.y + kWind.y * wind_, s.wind.z + kWind.z * wind_};
        c.step(pose_[i], stands ? pose_[i] : next_[i], wind, wind_ > 0 ? .8f : 0, static_cast<float>(clock_) * step_, calm);
    });
    ++clock_;
    ++steps_;
}

void Wardrobe::settle(int steps, float calm) {
    const Clock clock{spent_};
    for (int i = 0; i < steps; ++i) advance(true, calm);
}

void Wardrobe::step(float time) {
    auto clock = std::make_unique<Clock>(spent_);
    if (time == made_) {   // it stands: calmer from second to second, so that it comes to rest
        const float stood = static_cast<float>(++still_) * step_;
        advance(true, std::clamp((stood - 1) * .04f, 0.f, .2f));
        float fastest = 0;
        for (const auto& c : cloths_) fastest = std::max(fastest, c.speed());
        slow_ = fastest < kSlow ? slow_ + 1 : 0;
        rests_ = wind_ == 0 && (slow_ >= 10 || stood > 8);
        return;
    }
    still_ = slow_ = 0;
    if (loops_ && std::abs(time - made_) > model_.clips[clip_].duration / 2) {   // round again, or back over the seam
        const XMMATRIX by = XMLoadFloat4x4(&home_);
        for (std::size_t i = 0; i < cloths_.size(); ++i) cloths_[i].carry(time < made_ ? by : XMMatrixInverse(nullptr, by), pose_[i]);
    }
    made_ = time;
    pose(clip_, time, next_);
    const bool torn = apart(pose_, next_, true) > teleport_;
    if (!torn) advance(false, 0);
    std::swap(pose_, next_);
    if (!torn) return;
    clock.reset();   // settle() has its own
    for (std::size_t i = 0; i < cloths_.size(); ++i) cloths_[i].reset(pose_[i]);
    settle(kSettle, .05f);
}

bool Wardrobe::follow(int clip, float time, float seconds, float rate, float wind) {
    if (cloths_.empty()) return false;
    const float length = clip >= 0 ? model_.clips[clip].duration : 0;
    const bool plays = rate > 0 && length > 0;
    float way = time - time_;
    const bool again = plays && way < 0;
    if (again) way += length;
    if (clip != clip_ || (again && !loops_) || way > (plays ? kJump : kNudge) || way < -kNudge) {
        wind_ = wind;
        reset(clip, time);
        settle(kSettle, .05f);
        ++state_;
        return true;
    }
    if (way != 0 || wind != wind_) { rests_ = false; still_ = slow_ = 0; }
    wind_ = wind;
    if (way == 0 && (plays || rests_ || seconds <= 0)) return !rests_;   // no time went by
    time_ = time;
    lead_ -= plays ? way : std::min(seconds, kNudge);
    while (lead_ < 0 && !(rests_ && !plays)) {
        lead_ += step_;
        step(plays ? around(time + lead_) : time);
    }
    lead_ = std::max(lead_, 0.f);
    ++state_;
    return !rests_;
}

void Wardrobe::begin(int clip, float time, float wind) {
    if (cloths_.empty()) return;
    const float length = clip >= 0 ? model_.clips[clip].duration : 0;
    wind_ = wind;
    reset(clip, length > 0 ? 0 : time);
    settle(static_cast<int>(1 / step_), .05f);
    if (length > 0) {
        const float whole = (loops_ ? length : 0) + std::clamp(time, 0.f, length);
        const int count = static_cast<int>(std::ceil(whole / step_ - 1e-4f));
        for (int i = 1; i <= count; ++i) step(around(static_cast<float>(i) * step_));
        lead_ = std::max(0.f, static_cast<float>(count) * step_ - whole);
    }
    time_ = time;
    ++state_;
}

void Wardrobe::dress(Vertex* out) {
    if (cloths_.empty()) return;
    const Clock clock{dress_spent_};
    pose(clip_, time_, shown_);
    side_by_side(cloths_, [&](Cloth& c, std::size_t i) {
        c.shown(shown_[i], std::clamp(1 - lead_ / step_, 0.f, 1.f), points_[i]);
        c.turn(points_[i], turned_[i]);
    });
    side_by_side(blocks_, [&](const Block& b, std::size_t) {
        cloths_[b.sheet].dress(turned_[b.sheet], &model_.vertices[model_.draws[model_.sheets[b.sheet].draw].base_vertex], out + first_[b.sheet], b.from, b.to);
    });
    ++dressed_;
}

}  // namespace catalog
