#include "garment.hpp"

#include <xmmintrin.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>

namespace catalog {
namespace {

constexpr float kFastest = 12;       // metres a second
constexpr float kSettle = 1.2f;      // seconds on the first pose, before it is seen
constexpr float kAtOnce = .1f;       // seconds: a longer halt is not worked out
constexpr float kBeside = .025f;     // metres: farther to the side there is nothing of the layer under it
constexpr float kOuterGives = .7f;   // of two layers that meet: what the outer one does of the way
constexpr float kLongest = 1.03f;     // of its length: woven cloth gives no more
constexpr float kAtMost = .003f;      // metres a step: what is too deep is led out, not shot out
constexpr float kClose = .012f;      // metres: who is this near a limb is looked at again at the end of the step
constexpr float kFar = .8f;          // metres: a reach beyond this binds nothing
constexpr float kUnder = .015f;      // metres: what is covered is drawn this far beneath what covers it; the folds that are seen stand off the net by less
constexpr float kRim = .02f, kRimEnds = .05f;    // metres past the edge of what covers it: there it is covered still, there no more
constexpr float kOut = .07f, kOutEnds = .11f;    // metres outside of what covers it: there it is laid beneath, there it is another fold
constexpr float kNear = .05f;        // metres round a limb in which its points are looked at, for one picture

}  // namespace

void GarmentNet::check() const {
    const auto n = points.size();
    const auto wrong = [](const char* what) { throw std::runtime_error(std::string("the net of a cloth: ") + what); };
    if (n < 4 || hangs.size() != n || hangs_by.size() != n || reach.size() != n || margin.size() != n) wrong("every point needs its reach, its margin and what it hangs on");
    if (triangles.empty() || triangles.size() % 3) wrong("it has no triangles");
    for (const auto t : triangles) if (t >= n) wrong("a triangle names a point that is not there");
    for (const auto* l : {&stretch, &shear, &bend}) for (const auto& [a, b] : *l) if (a < 0 || b < 0 || a == b || std::max(a, b) >= static_cast<int>(n)) wrong("a link names a point that is not there");
    for (const int h : hangs) if (h >= static_cast<int>(n)) wrong("a point hangs on one that is not there");
    for (const auto& o : over) if (o.point < 0 || o.point >= static_cast<int>(n) || o.triangle < 0 || o.triangle * std::size_t{3} >= triangles.size()) wrong("a layer lies over one that is not there");
    if (std::ranges::none_of(reach, [](float r) { return r <= 0; })) wrong("it is held nowhere");
}

Garment::Garment(std::shared_ptr<const GarmentNet> net) : net_(std::move(net)) {
    const auto& o = *net_;
    o.check();
    const auto n = o.points.size();
    x_.resize(n + 1), v_.resize(n + 1);   // one more, which fills up fours
    for (std::size_t i = 0; i < n; ++i) x_[i] = {o.points[i].x, o.points[i].y, o.points[i].z, o.reach[i] > 0 ? 1.f : 0.f};
    p_ = x_;
    link(o.bend, o.bend_share), link(o.shear, o.shear_share), link(o.stretch, o.stretch_share);

    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    beside_.assign(o.triangles.size() / 3, {-1, -1, -1});
    for (std::size_t t = 0; t < beside_.size(); ++t) for (int k = 0; k < 3; ++k) {
        const auto a = o.triangles[t * 3 + k], b = o.triangles[t * 3 + (k + 1) % 3];
        const auto [it, fresh] = edges.try_emplace({std::min(a, b), std::max(a, b)}, static_cast<int>(t * 3) + k);
        if (!fresh) beside_[t][k] = it->second / 3, beside_[it->second / 3][it->second % 3] = static_cast<int>(t);
    }
    for (const auto& over : o.over) over_.push_back(over.triangle);
    toward_.assign(n, -1);
    for (const auto& [a, b] : o.stretch) for (const auto& [i, j] : {std::pair{a, b}, std::pair{b, a}}) {
        const auto steep = [&](int k) { return std::abs(o.points[k].y - o.points[i].y); };
        if (toward_[i] < 0 || steep(j) > steep(toward_[i])) toward_[i] = j;
    }
    drawn_.assign(n, Vec3{}), middle_.resize(o.triangles.size() / 3);
    if (!o.over.empty()) {                         // the sheets that lie over another, and the points of that one
        std::vector<std::uint32_t> sheet(n);
        std::iota(sheet.begin(), sheet.end(), 0u);
        const auto of = [&](std::uint32_t i) { while (sheet[i] != i) i = sheet[i] = sheet[sheet[i]]; return i; };
        for (std::size_t t = 0; t < o.triangles.size(); t += 3) for (int k = 1; k < 3; ++k) sheet[of(o.triangles[t + k])] = of(o.triangles[t]);
        std::vector<char> covers(n), covered(n);
        for (const auto& over : o.over) covers[of(static_cast<std::uint32_t>(over.point))] = 1, covered[of(o.triangles[over.triangle * std::size_t{3}])] = 1;
        for (std::uint32_t t = 0; t < o.triangles.size() / 3; ++t) if (covers[of(o.triangles[t * 3])]) covers_.push_back(t);
        std::vector<int> place(n, -1);
        for (std::uint32_t i = 0; i < n; ++i) if (covered[of(i)] && !covers[of(i)]) {
            float best = 1e9f;
            Tuck to{i, 0, {~0u, ~0u}};
            for (const auto t : covers_) {
                const Vec3 d = (o.points[o.triangles[t * 3]] + o.points[o.triangles[t * 3 + 1]] + o.points[o.triangles[t * 3 + 2]]) * (1 / 3.f) - o.points[i];
                if (const float f = dot(d, d); f < best) best = f, to.triangle = t;
            }
            place[i] = static_cast<int>(tucked_.size());
            tucked_.push_back(to);
        }
        for (const auto& [a, b] : o.stretch) if (place[a] >= 0 && place[b] >= 0) for (const auto& [i, j] : {std::pair{a, b}, std::pair{b, a}}) {
            auto& beside = tucked_[place[i]].beside;
            beside[beside[0] == ~0u ? 0 : 1] = static_cast<std::uint32_t>(place[j]);
        }
    }
    n_.resize(n), t_.resize(n);
    turn();
    rest_n_ = n_, rest_t_ = t_, out_ = n_;
    for (const auto& [a, b] : o.stretch) if (x_[a].w + x_[b].w > 0) limits_.push_back({a, b, length(o.points[a] - o.points[b]) * kLongest});
}

void Garment::link(const std::vector<std::pair<int, int>>& pairs, float share) {
    if (share <= 0) return;
    const auto none = static_cast<std::uint32_t>(x_.size() - 1);
    const auto base = links_.size();
    std::vector<std::vector<int>> used(x_.size());   // in which fours a point is
    std::vector<int> full;
    std::size_t open = base;
    for (const auto& [a, b] : pairs) {
        if (x_[a].w + x_[b].w <= 0) continue;
        const float rest = length(net_->points[a] - net_->points[b]);
        std::size_t to = open;
        const auto has = [&](std::size_t f) { const int k = static_cast<int>(f - base); return std::ranges::find(used[a], k) != used[a].end() || std::ranges::find(used[b], k) != used[b].end(); };
        while (to < links_.size() && (full[to - base] == 4 || has(to))) ++to;
        if (to == links_.size()) {
            links_.push_back({{0, 0, 0, 0}, share, {none, none, none, none}, {none, none, none, none}});
            full.push_back(0);
        }
        int& k = full[to - base];
        links_[to].rest[k] = rest, links_[to].a[k] = static_cast<std::uint32_t>(a), links_[to].b[k] = static_cast<std::uint32_t>(b);
        ++k;
        used[a].push_back(static_cast<int>(to - base)), used[b].push_back(static_cast<int>(to - base));
        while (open < links_.size() && full[open - base] == 4) ++open;
    }
}

void Garment::turn() {
    const auto& tri = net_->triangles;
    std::ranges::fill(n_, Vec3{});
    for (std::size_t t = 0; t < tri.size(); t += 3) {
        const Vec3 a = at(tri[t]), c = cross(at(tri[t + 1]) - a, at(tri[t + 2]) - a);
        for (int k = 0; k < 3; ++k) n_[tri[t + k]] = n_[tri[t + k]] + c;
    }
    for (std::size_t i = 0; i < count(); ++i) {
        n_[i] = unit(n_[i]);
        const Vec3 way = toward_[i] < 0 ? Vec3{0, -1, 0} : at(toward_[i]) - at(i);
        t_[i] = unit(way - n_[i] * dot(way, n_[i]));
    }
}

// What lies under another layer is drawn beneath it: between its points the net does not know how the two lie, and a flap that has slid off what it lay on is held by nothing. How the cloth falls stays as it is.
void Garment::tuck() {
    if (tucked_.empty()) return;
    const auto& tri = net_->triangles;
    for (const auto t : covers_) middle_[t] = (at(tri[t * 3]) + at(tri[t * 3 + 1]) + at(tri[t * 3 + 2])) * (1 / 3.f);
    const auto fades = [](float x, float from, float to) { const float s = std::clamp((to - x) / (to - from), 0.f, 1.f); return s * s * (3 - 2 * s); };
    for (auto& u : tucked_) {
        const Vec3 p = at(u.point);
        const auto far = [&](std::uint32_t t) { const Vec3 d = middle_[t] - p; return dot(d, d); };
        float best = far(u.triangle);
        const auto see = [&](std::uint32_t t) { const float f = far(t); if (f >= best) return false; best = f, u.triangle = t; return true; };
        for (const auto b : u.beside) if (b != ~0u) see(tucked_[b].triangle);   // this way it also gets across a slit
        for (bool on = true; on;) {
            on = false;
            for (const int t : beside_[u.triangle]) if (t >= 0 && see(static_cast<std::uint32_t>(t))) { on = true; break; }
        }
        drawn_[u.point] = {};
        const auto* t = &tri[u.triangle * std::size_t{3}];
        const Vec3 a = at(t[0]), ab = at(t[1]) - a, ac = at(t[2]) - a, flat = cross(ab, ac), d = p - a;
        const float area = dot(flat, flat);
        if (area < 1e-14f) continue;
        float v = std::max(dot(cross(d, ac), flat) / area, 0.f), w = std::max(dot(cross(ab, d), flat) / area, 0.f);   // where on the triangle it is, or on its edge, near enough
        if (const float s = v + w; s > 1) v /= s, w /= s;
        const Vec3 way = unit(n_[t[0]] * (1 - v - w) + n_[t[1]] * v + n_[t[2]] * w), off = d - ab * v - ac * w;
        const float above = dot(off, way), aside = length(off - way * above);
        if (above <= -kUnder || above >= kOutEnds || aside >= kRimEnds) continue;
        drawn_[u.point] = way * (-(above + kUnder) * fades(aside, kRim, kRimEnds) * fades(above, kOut, kOutEnds) * fades(-dot(way, n_[u.point]), -.3f, 0));
    }
}

void Garment::matrices(Matrix34* to) const {
    for (std::size_t i = 0; i < count(); ++i) {
        const Vec3 n = n_[i], t = t_[i], s = cross(n, t), rn = rest_n_[i], rt = rest_t_[i], rs = cross(rn, rt), r = net_->points[i];
        const float own[3][3] = {{n.x, t.x, s.x}, {n.y, t.y, s.y}, {n.z, t.z, s.z}}, place[3] = {x_[i].x + drawn_[i].x, x_[i].y + drawn_[i].y, x_[i].z + drawn_[i].z};
        for (int k = 0; k < 3; ++k) {
            const Vec3 row = rn * own[k][0] + rt * own[k][1] + rs * own[k][2];
            to[i].m[k][0] = row.x, to[i].m[k][1] = row.y, to[i].m[k][2] = row.z, to[i].m[k][3] = place[k] - dot(row, r);
        }
    }
}

float Garment::longest() const {
    float most = 0;
    for (const auto& [a, b] : net_->stretch) most = std::max(most, length(at(a) - at(b)) / length(net_->points[a] - net_->points[b]));
    return most;
}

void Garment::blow(const Vec3& wind, float h) {   // each triangle is a plate in the air; implicit, so that a strong wind does not throw it about
    const auto& tri = net_->triangles;
    const float resist = .5f * 1.2f * net_->air / net_->mass;
    std::vector<Vec3>& push = t_;                  // told anew before it is read
    std::ranges::fill(push, Vec3{});
    std::vector<Vec3>& much = n_;
    std::ranges::fill(much, Vec3{});
    const auto speed = [&](std::uint32_t i) { return Vec3{v_[i].x, v_[i].y, v_[i].z}; };
    for (std::size_t t = 0; t < tri.size(); t += 3) {
        const auto a = tri[t], b = tri[t + 1], c = tri[t + 2];
        const Vec3 across = cross(at(b) - at(a), at(c) - at(a));
        const float area = length(across);
        if (area < 1e-9f) continue;
        const Vec3 n = across * (1 / area);
        const float into = dot(wind - (speed(a) + speed(b) + speed(c)) * (1 / 3.f), n);
        const float k = resist * std::abs(into) * h;
        for (const auto i : {a, b, c}) push[i] = push[i] + n * (into * k / (1 + k) * area), much[i].x += area;
    }
    for (std::size_t i = 0; i < count(); ++i) if (x_[i].w > 0 && much[i].x > 0) {
        const Vec3 d = push[i] * (1 / much[i].x);
        v_[i].x += d.x, v_[i].y += d.y, v_[i].z += d.z;
    }
}

void Garment::meet(const Frame& now) {
    touch_.clear();
    for (std::uint32_t r = 0; r < now.rounds.size(); ++r) {
        const Round &a = last_.rounds[r], &b = now.rounds[r];
        const float round = std::max(b.radius, b.radius_to) + kNear + std::max(length(b.from - a.from), length(b.to - a.to));
        const Vec3 way = b.to - b.from;
        const float back = 1 / std::max(dot(way, way), 1e-9f);
        for (std::uint32_t i = 0; i < count(); ++i) {
            if (x_[i].w <= 0) continue;
            const Vec3 d = at(i) - b.from, off = d - way * std::clamp(dot(d, way) * back, 0.f, 1.f);
            if (dot(off, off) < round * round) touch_.push_back({i, r});
        }
    }
    const auto& tri = net_->triangles;
    for (std::size_t k = 0; k < over_.size(); ++k) {   // the cloth slides over the one under it
        const Vec3 p = at(net_->over[k].point);
        const auto far = [&](int t) { const Vec3 d = (at(tri[t * 3]) + at(tri[t * 3 + 1]) + at(tri[t * 3 + 2])) * (1 / 3.f) - p; return dot(d, d); };
        float best = far(over_[k]);
        for (bool on = true; on;) {
            on = false;
            for (const int t : beside_[over_[k]]) if (t >= 0) if (const float f = far(t); f < best) { best = f, over_[k] = t, on = true; break; }
        }
    }
}

void Garment::step(const Frame& now, float from, float to, float h, float floor) {
    const auto n = count();
    const __m128 fall = _mm_setr_ps(0, -9.81f * h * h, 0, 0), time = _mm_set1_ps(h);
    for (std::size_t i = 0; i < n; ++i) {
        const __m128 x = _mm_load_ps(&x_[i].x);
        if (x_[i].w > 0) _mm_store_ps(&p_[i].x, _mm_add_ps(x, _mm_add_ps(_mm_mul_ps(_mm_load_ps(&v_[i].x), time), fall)));
        else {
            const Vec3 a = mix(last_.pose[i], now.pose[i], to);
            p_[i] = {a.x, a.y, a.z, 0};
        }
    }
    const __m128 tiny = _mm_set1_ps(1e-9f);
    const float even = h * 300;
    float given = -1, share = 0;
    for (const auto& l : links_) {
        if (l.give != given) given = l.give, share = 1 - std::pow(1 - std::min(given, .9999f), even);
        __m128 a[4], b[4];
        for (int k = 0; k < 4; ++k) a[k] = _mm_load_ps(&p_[l.a[k]].x), b[k] = _mm_load_ps(&p_[l.b[k]].x);
        __m128 ax = a[0], ay = a[1], az = a[2], aw = a[3], bx = b[0], by = b[1], bz = b[2], bw = b[3];
        _MM_TRANSPOSE4_PS(ax, ay, az, aw);
        _MM_TRANSPOSE4_PS(bx, by, bz, bw);
        __m128 dx = _mm_sub_ps(bx, ax), dy = _mm_sub_ps(by, ay), dz = _mm_sub_ps(bz, az);
        const __m128 far = _mm_sqrt_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz)));
        const __m128 by_ = _mm_div_ps(_mm_mul_ps(_mm_sub_ps(far, _mm_loadu_ps(l.rest)), _mm_set1_ps(share)), _mm_add_ps(_mm_mul_ps(far, _mm_add_ps(aw, bw)), tiny));
        dx = _mm_mul_ps(dx, by_), dy = _mm_mul_ps(dy, by_), dz = _mm_mul_ps(dz, by_);
        __m128 dw = _mm_setzero_ps();
        _MM_TRANSPOSE4_PS(dx, dy, dz, dw);
        const __m128 d[4] = {dx, dy, dz, dw};
        for (int k = 0; k < 4; ++k) {
            _mm_store_ps(&p_[l.a[k]].x, _mm_add_ps(a[k], _mm_mul_ps(d[k], _mm_shuffle_ps(a[k], a[k], 0xFF))));
            _mm_store_ps(&p_[l.b[k]].x, _mm_sub_ps(b[k], _mm_mul_ps(d[k], _mm_shuffle_ps(b[k], b[k], 0xFF))));
        }
    }
    const auto get = [&](std::size_t i) { return Vec3{p_[i].x, p_[i].y, p_[i].z}; };
    const auto put = [&](std::size_t i, const Vec3& to) { p_[i].x = to.x, p_[i].y = to.y, p_[i].z = to.z; };
    for (std::size_t i = 0; i < n; ++i) {   // no longer than the cloth it hangs on, and no farther from the clip than it may go
        if (x_[i].w <= 0) continue;
        Vec3 p = get(i);
        if (const int on = net_->hangs[i]; on >= 0) {
            const Vec3 top = get(on), d = p - top;
            if (const float far2 = dot(d, d), most = net_->hangs_by[i] * 1.01f; far2 > most * most) p = top + d * (most / std::sqrt(far2));
        }
        if (const float may = net_->reach[i] * leashed_; may < kFar) {
            const Vec3 pose = mix(last_.pose[i], now.pose[i], to), d = p - pose;
            if (const float far2 = dot(d, d); far2 > may * may) p = pose + d * (may / std::sqrt(far2));
        }
        put(i, p);
    }
    const auto& tri = net_->triangles;
    for (std::size_t k = 0; k < over_.size(); ++k) {
        const auto& over = net_->over[k];
        const auto* t = &tri[over_[k] * std::size_t{3}];
        const Vec3 a = get(t[0]), b = get(t[1]), c = get(t[2]), p = get(over.point), way = unit(cross(b - a, c - a)), d = p - (a + b + c) * (1 / 3.f);
        const float above = dot(d, way);
        if (above >= over.gap || above < -kBeside || length(d - way * above) > kBeside || dot(way, out_[over.point]) < .2f) continue;
        const float deep = std::min(over.gap - above, kAtMost);
        put(over.point, p + way * (deep * kOuterGives));
        for (int j = 0; j < 3; ++j) if (p_[t[j]].w > 0) put(t[j], get(t[j]) - way * (deep * (1 - kOuterGives)));
    }
    const float rub = friction >= 0 ? friction : net_->friction;
    const auto hold = [&](std::size_t i, const Vec3& p, const Vec3& out, float deep, const Vec3& carried) {   // put out, and held back along the surface by what presses it on
        const Vec3 moved = p + out * deep, slid = moved - at(i) - carried, flat = slid - out * dot(slid, out);
        const float much = length(flat);
        put(i, much > 1e-7f ? moved - flat * std::min(1.f, rub * deep / much) : moved);
    };
    close_.clear();
    const auto apart = [&](const std::vector<Touch>& touch, bool first) {   // the cloth and the limbs
        for (std::size_t k = 0; k < touch.size();) {
            const auto r = touch[k].round;
            const Round &a = last_.rounds[r], &b = now.rounds[r];
            const Vec3 one = mix(a.from, b.from, to), two = mix(a.to, b.to, to), way = two - one, goes = one - mix(a.from, b.from, from), goes2 = two - mix(a.to, b.to, from);
            const float back = 1 / std::max(dot(way, way), 1e-9f);
            for (; k < touch.size() && touch[k].round == r; ++k) {
                const auto i = touch[k].point;
                const Vec3 p = get(i), d = p - one;
                const float t = std::clamp(dot(d, way) * back, 0.f, 1.f), round = b.radius + (b.radius_to - b.radius) * t + net_->margin[i];
                const Vec3 off = d - way * t;
                const float far2 = dot(off, off);
                if (first && round > 0 && far2 < (round + kClose) * (round + kClose)) close_.push_back(touch[k]);
                if (round <= 0 || far2 >= round * round) continue;
                const Vec3 out = far2 > 1e-10f ? off * (1 / std::sqrt(far2)) : out_[i];
                const float deep = round - std::sqrt(far2);
                const Vec3 carried = mix(goes, goes2, t);
                hold(i, p, out, std::min(deep, kAtMost + std::max(0.f, dot(carried, out))), carried);
            }
        }
    };
    apart(touch_, true);
    for (const auto& l : limits_) {   // what has been pushed stays as long as the cloth is
        const Vec3 a = get(l.a), b = get(l.b), d = b - a;
        const float far2 = dot(d, d);
        if (far2 <= l.most * l.most) continue;
        const float far = std::sqrt(far2), wa = p_[l.a].w, wb = p_[l.b].w;
        const Vec3 by = d * ((far - l.most) / (far * (wa + wb)));
        put(l.a, a + by * wa), put(l.b, b - by * wb);
    }
    apart(close_, false);
    const float fade = std::exp(-net_->damping * h) / h;
    for (std::size_t i = 0; i < n; ++i) {
        if (x_[i].w > 0) {
            if (const Vec3 p = get(i); p.y < floor + net_->margin[i]) hold(i, p, {0, 1, 0}, floor + net_->margin[i] - p.y, {});
            Vec3 v = (get(i) - at(i)) * fade;
            if (const float far = length(v); far > kFastest) v = v * (kFastest / far);
            v_[i] = {v.x, v.y, v.z, 0};
        }
        x_[i] = p_[i];
    }
}

void Garment::fall(const Frame& now, float seconds, const Vec3& wind, float floor) {
    const auto n = count();
    if (fresh_) {
        for (std::size_t i = 0; i < n; ++i) x_[i] = {now.pose[i].x, now.pose[i].y, now.pose[i].z, x_[i].w}, v_[i] = {};
        last_ = now, fresh_ = false, set_down_ = false;
        for (float t = 0; t < kSettle; t += 1 / 60.f) fall(now, 1 / 60.f, wind, floor);
        return;
    }
    if (set_down_ || last_.rounds.size() != now.rounds.size()) last_.rounds = now.rounds, set_down_ = false;
    const Quat turned = now.turn * back(last_.turn);
    const Vec3 way = now.hip - last_.hip;
    const auto along = [&](float went, float turns) {
        for (std::size_t i = 0; i < n; ++i) {
            if (x_[i].w <= 0) continue;
            const Vec3 from = at(i) - last_.hip, by = way * went + (turned * from - from) * turns;
            x_[i].x += by.x, x_[i].y += by.y, x_[i].z += by.z;
        }
    };
    const bool jumped = length(way) > std::max(.4f, 25 * seconds) || length(as_vector(turned)) > 1.2f;
    if (jumped || seconds > kAtOnce) {   // set down in another place, or a long halt: everything goes with it
        along(1, 1);
        for (auto& v : v_) { const Vec3 to = turned * Vec3{v.x, v.y, v.z}; v = {to.x, to.y, to.z, 0}; }
        last_ = now;
        seconds = std::min(seconds, 1 / 60.f);
    }
    if (seconds > 1e-5f) {
        leashed_ += (leash - leashed_) * (1 - std::exp(-seconds * 8));
        blow(wind, seconds);
        meet(now);
        for (std::size_t i = 0; i < n; ++i) out_[i] = now.turn * rest_n_[i];
        const int steps = std::max(1, static_cast<int>(std::ceil(seconds * net_->steps - .01f)));
        const float part = 1.f / steps, h = seconds * part;
        const bool goes = !jumped && (net_->along > 0 || net_->turns_along > 0);
        for (int k = 0; k < steps; ++k) {
            if (goes) along(net_->along * part, net_->turns_along * part);
            step(now, k * part, (k + 1) * part, h, floor);
        }
    } else for (std::size_t i = 0; i < n; ++i) if (x_[i].w <= 0) x_[i] = {now.pose[i].x, now.pose[i].y, now.pose[i].z, 0};
    last_ = now;
    turn();
    tuck();
}

}  // namespace catalog
