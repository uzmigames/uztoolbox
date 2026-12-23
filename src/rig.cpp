#include "uzasset/rig.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace uzasset::rig {
namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double norm(Vec3 a) { return std::sqrt(dot(a, a)); }
bool finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
bool same(Vec3 a, Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

Vec3 transform(const Mat4& m, Vec3 p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

double segment_distance(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 d = sub(b, a);
    const double dd = dot(d, d);
    const double t = dd > 0.0 ? std::clamp(dot(sub(p, a), d) / dd, 0.0, 1.0) : 0.0;
    return norm(sub(p, add(a, mul(d, t))));
}

// ---- skeleton ----

struct SideName {
    std::string partner;
    bool left{};
};

std::optional<SideName> side_of(const std::string& name) {
    if (name.size() < 3) return std::nullopt;
    const char sep = name[name.size() - 2];
    const char side = name.back();
    if (sep != '.' && sep != '_') return std::nullopt;
    char other = 0;
    switch (side) {
    case 'L': other = 'R'; break;
    case 'R': other = 'L'; break;
    case 'l': other = 'r'; break;
    case 'r': other = 'l'; break;
    default: return std::nullopt;
    }
    std::string partner = name;
    partner.back() = other;
    return SideName{partner, side == 'L' || side == 'l'};
}

std::string mirrored_name(const std::string& name) {
    const auto s = side_of(name);
    return s ? s->partner : name;
}

bool mat_finite(const Mat4& m) {
    return std::all_of(m.begin(), m.end(), [](double v) { return std::isfinite(v); });
}

std::string fmt(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.9g", v);
    return buf;
}

void check_bind(const Bone& b, int index, double tol, std::vector<SkeletonIssue>& out) {
    const Mat4& m = b.bind;
    if (std::abs(m[12]) > tol || std::abs(m[13]) > tol || std::abs(m[14]) > tol || std::abs(m[15] - 1.0) > tol) {
        out.push_back({"bind_not_affine", index, "last row must be 0 0 0 1"});
        return;
    }
    double worst = 0.0;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double cij = m[0 + i] * m[0 + j] + m[4 + i] * m[4 + j] + m[8 + i] * m[8 + j];
            worst = std::max(worst, std::abs(cij - (i == j ? 1.0 : 0.0)));
        }
    }
    const double det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) +
                       m[2] * (m[4] * m[9] - m[5] * m[8]);
    if (worst > tol || det < 0.0) out.push_back({"bind_not_rigid", index, "max |R^T R - I| " + fmt(worst) + ", det " + fmt(det)});
    const double dt = norm(sub(Vec3{m[3], m[7], m[11]}, b.head));
    if (dt > tol) out.push_back({"bind_translation_mismatch", index, "bind translation is " + fmt(dt) + " m from the head"});
}

// ---- graph ----

struct Graph {
    std::vector<std::size_t> offset;  // CSR
    std::vector<std::uint32_t> to;
    std::vector<double> length;
};

Graph build_graph(const IndexedMesh& mesh) {
    const std::size_t n = mesh.positions.size();
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    edges.reserve(mesh.triangles.size() * 3);
    for (const auto& t : mesh.triangles) {
        for (int k = 0; k < 3; ++k) {
            std::uint32_t a = t[k], b = t[(k + 1) % 3];
            if (a >= n || b >= n) throw std::invalid_argument("rig: triangle index out of range");
            if (a == b) continue;
            if (a > b) std::swap(a, b);
            edges.emplace_back(a, b);
        }
    }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    Graph g;
    g.offset.assign(n + 1, 0);
    for (const auto& [a, b] : edges) {
        ++g.offset[a + 1];
        ++g.offset[b + 1];
    }
    for (std::size_t i = 0; i < n; ++i) g.offset[i + 1] += g.offset[i];
    g.to.resize(edges.size() * 2);
    g.length.resize(edges.size() * 2);
    std::vector<std::size_t> fill(g.offset.begin(), g.offset.end() - 1);
    for (const auto& [a, b] : edges) {
        const double len = norm(sub(mesh.positions[a], mesh.positions[b]));
        g.to[fill[a]] = b;
        g.length[fill[a]++] = len;
        g.to[fill[b]] = a;
        g.length[fill[b]++] = len;
    }
    return g;
}

// Multi-source Dijkstra from (vertex, initial distance) sources, walking only vertices `allowed` accepts, stopping at
// `limit`. Returns +inf for unreached vertices.
std::vector<double> dijkstra(const Graph& g, const std::vector<std::pair<std::uint32_t, double>>& sources,
                             const std::function<bool(std::uint32_t)>& allowed, double limit = kInf) {
    std::vector<double> dist(g.offset.size() - 1, kInf);
    using Item = std::pair<double, std::uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> heap;
    for (const auto& [v, d] : sources) {
        if (d < dist[v]) {
            dist[v] = d;
            heap.emplace(d, v);
        }
    }
    while (!heap.empty()) {
        const auto [d, v] = heap.top();
        heap.pop();
        if (d > dist[v]) continue;
        if (d >= limit) break;
        for (std::size_t e = g.offset[v]; e < g.offset[v + 1]; ++e) {
            const std::uint32_t w = g.to[e];
            const double nd = d + g.length[e];
            if (nd < dist[w] && allowed(w)) {
                dist[w] = nd;
                heap.emplace(nd, w);
            }
        }
    }
    return dist;
}

bool region_allows(const WeightOptions& o, std::size_t bone, std::size_t vertex) {
    if (o.region.empty() || o.region[bone].empty()) return true;
    return o.region[bone][vertex] != 0;
}

void check_region_shape(const WeightOptions& o, std::size_t bones, std::optional<std::size_t> vertices) {
    if (o.region.empty()) return;
    if (o.region.size() != bones) throw std::invalid_argument("rig: region needs one entry per bone");
    if (!vertices) return;
    for (const auto& r : o.region) {
        if (!r.empty() && r.size() != *vertices) throw std::invalid_argument("rig: a bone region needs one flag per vertex");
    }
}

// ---- triangle distance ----

Vec3 closest_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c) {
    // Ericson, Real-Time Collision Detection 5.1.5
    const Vec3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const Vec3 bp = sub(p, b);
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return add(a, mul(ab, d1 / (d1 - d3)));
    const Vec3 cp = sub(p, c);
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return add(a, mul(ac, d2 / (d2 - d6)));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
    const double denom = va + vb + vc;
    if (denom == 0.0) {  // degenerate triangle: nearest of its edges
        const Vec3 cand[3] = {a, b, c};
        Vec3 best = a;
        double bd = kInf;
        for (int i = 0; i < 3; ++i) {
            const Vec3 s = cand[i], e = cand[(i + 1) % 3], d = sub(e, s);
            const double dd = dot(d, d);
            const double t = dd > 0 ? std::clamp(dot(sub(p, s), d) / dd, 0.0, 1.0) : 0.0;
            const Vec3 q = add(s, mul(d, t));
            const double dq = norm(sub(p, q));
            if (dq < bd) bd = dq, best = q;
        }
        return best;
    }
    const double v = vb / denom, w = vc / denom;
    return add(a, add(mul(ab, v), mul(ac, w)));
}

double segment_segment(Vec3 p1, Vec3 q1, Vec3 p2, Vec3 q2) {
    // Ericson 5.1.9
    const Vec3 d1 = sub(q1, p1), d2 = sub(q2, p2), r = sub(p1, p2);
    const double a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
    double s = 0, t = 0;
    if (a <= 1e-30 && e <= 1e-30) return norm(r);
    if (a <= 1e-30) {
        t = std::clamp(f / e, 0.0, 1.0);
    } else {
        const double c = dot(d1, r);
        if (e <= 1e-30) {
            s = std::clamp(-c / a, 0.0, 1.0);
        } else {
            const double b = dot(d1, d2), denom = a * e - b * b;
            s = denom > 0 ? std::clamp((b * f - c * e) / denom, 0.0, 1.0) : 0.0;
            t = (b * s + f) / e;
            if (t < 0) {
                t = 0;
                s = std::clamp(-c / a, 0.0, 1.0);
            } else if (t > 1) {
                t = 1;
                s = std::clamp((b - c) / a, 0.0, 1.0);
            }
        }
    }
    return norm(sub(add(p1, mul(d1, s)), add(p2, mul(d2, t))));
}

bool segment_crosses_triangle(Vec3 p, Vec3 q, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 d = sub(q, p), e1 = sub(b, a), e2 = sub(c, a);
    const Vec3 h = cross(d, e2);
    const double det = dot(e1, h);
    const double scale = norm(d) * norm(e1) * norm(e2);
    if (scale == 0.0 || std::abs(det) <= 1e-14 * scale) return false;  // parallel: covered by the distance terms
    const double inv = 1.0 / det;
    const Vec3 s = sub(p, a);
    const double u = dot(s, h) * inv;
    if (u < 0 || u > 1) return false;
    const Vec3 qv = cross(s, e1);
    const double v = dot(d, qv) * inv;
    if (v < 0 || u + v > 1) return false;
    const double t = dot(e2, qv) * inv;
    return t >= 0 && t <= 1;
}

struct Box {
    Vec3 lo, hi;
};

Box box_of(const std::array<Vec3, 3>& t, double pad) {
    Box b{t[0], t[0]};
    for (const auto& p : t) {
        b.lo = {std::min(b.lo.x, p.x), std::min(b.lo.y, p.y), std::min(b.lo.z, p.z)};
        b.hi = {std::max(b.hi.x, p.x), std::max(b.hi.y, p.y), std::max(b.hi.z, p.z)};
    }
    b.lo = sub(b.lo, Vec3{pad, pad, pad});
    b.hi = add(b.hi, Vec3{pad, pad, pad});
    return b;
}

} // namespace

// ---- skeleton API ----

bool operator==(const Bone& a, const Bone& b) {
    return a.name == b.name && a.parent == b.parent && same(a.head, b.head) && same(a.tail, b.tail) && a.bind == b.bind &&
           a.deform == b.deform;
}

bool operator==(const Skeleton& a, const Skeleton& b) { return a.bones == b.bones; }

std::vector<SkeletonIssue> validate_skeleton(const Skeleton& s, const SkeletonValidationOptions& o) {
    std::vector<SkeletonIssue> out;
    const int n = static_cast<int>(s.bones.size());
    std::unordered_map<std::string, int> by_name;
    int roots = 0;
    for (int i = 0; i < n; ++i) {
        const Bone& b = s.bones[i];
        if (b.name.empty()) out.push_back({"empty_name", i, ""});
        else if (!by_name.emplace(b.name, i).second) out.push_back({"duplicate_name", i, b.name});
        if (b.parent == -1) ++roots;
        else if (b.parent < -1 || b.parent >= n || b.parent == i)
            out.push_back({"bad_parent", i, "parent index " + std::to_string(b.parent)});
        if (!finite(b.head) || !finite(b.tail) || !mat_finite(b.bind)) {
            out.push_back({"nonfinite", i, b.name});
            continue;
        }
        const double len = norm(sub(b.tail, b.head));
        if (len < o.min_bone_length_m) out.push_back({"zero_length", i, "length " + fmt(len) + " m"});
        check_bind(b, i, o.bind_tolerance, out);
    }
    // cycles: a parent walk longer than the bone count never reaches a root
    for (int i = 0; i < n; ++i) {
        int cur = i, steps = 0;
        while (cur >= 0 && cur < n && steps <= n) {
            const int p = s.bones[cur].parent;
            if (p == cur) break;  // reported as bad_parent
            cur = p;
            ++steps;
        }
        if (steps > n) out.push_back({"cycle", i, s.bones[i].name});
    }
    if (n > 0 && roots == 0) out.push_back({"no_root", -1, ""});
    if (roots > 1) out.push_back({"multiple_roots", -1, std::to_string(roots) + " roots"});
    if (!o.check_mirror) return out;
    for (int i = 0; i < n; ++i) {
        const Bone& b = s.bones[i];
        const auto side = side_of(b.name);
        if (!side) continue;
        const auto it = by_name.find(side->partner);
        if (it == by_name.end()) {
            out.push_back({"mirror_partner_missing", i, b.name + " has no " + side->partner});
            continue;
        }
        if (!side->left) continue;  // each pair is checked once, from its left bone
        const Bone& r = s.bones[it->second];
        if (!finite(b.head) || !finite(b.tail) || !finite(r.head) || !finite(r.tail)) continue;
        const auto dev = [](Vec3 l, Vec3 rr) { return norm(Vec3{l.x + rr.x, l.y - rr.y, l.z - rr.z}); };
        const double worst = std::max(dev(b.head, r.head), dev(b.tail, r.tail));
        if (worst > o.mirror_tolerance_m)
            out.push_back({"mirror_asymmetric", i, b.name + " / " + r.name + " deviate " + fmt(worst) + " m from X = 0 mirror"});
        const auto parent_name = [&](const Bone& x) {
            return x.parent >= 0 && x.parent < n ? s.bones[x.parent].name : std::string{};
        };
        if (mirrored_name(parent_name(b)) != parent_name(r))
            out.push_back({"mirror_parent_mismatch", i, b.name + " parent " + parent_name(b) + ", " + r.name + " parent " + parent_name(r)});
    }
    return out;
}

std::string skeleton_to_json(const Skeleton& s) {
    nlohmann::ordered_json bones = nlohmann::ordered_json::array();
    for (const Bone& b : s.bones) {
        if (!finite(b.head) || !finite(b.tail) || !mat_finite(b.bind))
            throw std::invalid_argument("rig: nonfinite value in bone " + b.name);
        nlohmann::ordered_json j;
        j["name"] = b.name;
        j["parent"] = b.parent;
        j["head"] = {b.head.x, b.head.y, b.head.z};
        j["tail"] = {b.tail.x, b.tail.y, b.tail.z};
        j["bind"] = b.bind;
        j["deform"] = b.deform;
        bones.push_back(std::move(j));
    }
    nlohmann::ordered_json doc;
    doc["schema"] = "uzasset.skeleton/1";
    doc["units"] = "m";
    doc["matrix_layout"] = "row-major, column vectors";
    doc["bones"] = std::move(bones);
    return doc.dump(2);
}

Skeleton skeleton_from_json(std::string_view text) {
    nlohmann::json doc;
    try {
        doc = nlohmann::json::parse(text);
    } catch (const nlohmann::json::exception& e) {
        throw std::invalid_argument(std::string("rig: skeleton JSON parse error: ") + e.what());
    }
    const auto fail = [](const std::string& what) { throw std::invalid_argument("rig: skeleton JSON " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != "uzasset.skeleton/1") fail("schema must be uzasset.skeleton/1");
    if (!doc.contains("bones") || !doc["bones"].is_array()) fail("needs a bones array");
    const auto number = [&](const nlohmann::json& v, const std::string& where) {
        if (!v.is_number()) fail(where + " must be a number");
        return v.get<double>();
    };
    const auto vec3 = [&](const nlohmann::json& v, const std::string& where) {
        if (!v.is_array() || v.size() != 3) fail(where + " must be 3 numbers");
        return Vec3{number(v[0], where), number(v[1], where), number(v[2], where)};
    };
    Skeleton s;
    for (std::size_t i = 0; i < doc["bones"].size(); ++i) {
        const auto& j = doc["bones"][i];
        const std::string where = "bones[" + std::to_string(i) + "]";
        if (!j.is_object()) fail(where + " must be an object");
        Bone b;
        if (!j.contains("name") || !j["name"].is_string()) fail(where + ".name must be a string");
        b.name = j["name"].get<std::string>();
        if (!j.contains("parent") || !j["parent"].is_number_integer()) fail(where + ".parent must be an integer");
        b.parent = j["parent"].get<int>();
        if (!j.contains("head") || !j.contains("tail") || !j.contains("bind")) fail(where + " needs head, tail and bind");
        b.head = vec3(j["head"], where + ".head");
        b.tail = vec3(j["tail"], where + ".tail");
        if (!j["bind"].is_array() || j["bind"].size() != 16) fail(where + ".bind must be 16 numbers");
        for (std::size_t k = 0; k < 16; ++k) b.bind[k] = number(j["bind"][k], where + ".bind");
        if (j.contains("deform")) {
            if (!j["deform"].is_boolean()) fail(where + ".deform must be a boolean");
            b.deform = j["deform"].get<bool>();
        }
        s.bones.push_back(std::move(b));
    }
    return s;
}

// ---- weights ----

bool WeightDiagnostics::ok() const {
    return zero_weight.empty() && invalid_bone.empty() && invalid_weight.empty() && not_normalized.empty() &&
           too_many_influences.empty() && outside_region.empty() && unreachable.size() == fallback.size();
}

WeightDiagnostics diagnose_weights(const Skeleton& skeleton, const VertexWeights& weights, const WeightOptions& o) {
    check_region_shape(o, skeleton.bones.size(), weights.size());
    WeightDiagnostics d;
    const int nb = static_cast<int>(skeleton.bones.size());
    for (std::size_t v = 0; v < weights.size(); ++v) {
        const auto vi = static_cast<std::uint32_t>(v);
        double sum = 0.0;
        bool bad_bone = false, bad_weight = false, outside = false;
        for (const Influence& in : weights[v]) {
            if (in.bone < 0 || in.bone >= nb || !skeleton.bones[in.bone].deform) bad_bone = true;
            else if (in.weight > 0.0 && !region_allows(o, static_cast<std::size_t>(in.bone), v)) outside = true;
            if (!std::isfinite(in.weight) || in.weight < 0.0) bad_weight = true;
            else sum += in.weight;
        }
        if (bad_bone) d.invalid_bone.push_back(vi);
        if (bad_weight) d.invalid_weight.push_back(vi);
        if (outside) d.outside_region.push_back(vi);
        if (weights[v].empty() || sum == 0.0) d.zero_weight.push_back(vi);
        else if (std::abs(sum - 1.0) > 1e-9) d.not_normalized.push_back(vi);
        if (weights[v].size() > static_cast<std::size_t>(o.max_influences)) d.too_many_influences.push_back(vi);
    }
    return d;
}

SkinResult compute_skin_weights(const IndexedMesh& mesh, const Skeleton& skeleton, const WeightOptions& o) {
    SkeletonValidationOptions vo;
    vo.check_mirror = false;
    const auto issues = validate_skeleton(skeleton, vo);
    if (!issues.empty())
        throw std::invalid_argument("rig: invalid skeleton (" + issues.front().code + " " + issues.front().detail + ")");
    if (!(o.seed_radius_m > 0.0) || !std::isfinite(o.seed_radius_m) || !(o.blend_width_m >= 0.0) ||
        !std::isfinite(o.blend_width_m) || o.max_influences < 1 || o.max_influences > 8 || !(o.min_weight >= 0.0) ||
        !(o.min_weight < 0.5))
        throw std::invalid_argument("rig: invalid weight options");
    const std::size_t n = mesh.positions.size();
    const std::size_t nb = skeleton.bones.size();
    check_region_shape(o, nb, n);
    for (const Vec3& p : mesh.positions)
        if (!finite(p)) throw std::invalid_argument("rig: nonfinite vertex position");
    std::vector<std::size_t> deform;
    for (std::size_t b = 0; b < nb; ++b)
        if (skeleton.bones[b].deform) deform.push_back(b);
    if (deform.empty()) throw std::invalid_argument("rig: the skeleton has no deform bone");

    const Graph g = build_graph(mesh);
    const auto seg = [&](std::size_t v, std::size_t b) {
        return segment_distance(mesh.positions[v], skeleton.bones[b].head, skeleton.bones[b].tail);
    };

    // 1. seeds: the nearest deform bone, when close enough and allowed there
    std::vector<std::vector<std::pair<std::uint32_t, double>>> seeds(nb);
    for (std::size_t v = 0; v < n; ++v) {
        std::size_t best = deform.front();
        double bd = kInf;
        for (std::size_t b : deform) {
            const double d = seg(v, b);
            if (d < bd) bd = d, best = b;
        }
        if (bd <= o.seed_radius_m && region_allows(o, best, v)) seeds[best].emplace_back(static_cast<std::uint32_t>(v), 0.0);
    }

    // 2. labels: one Dijkstra per seeded bone inside its region
    SkinResult r;
    r.label.assign(n, -1);
    r.label_distance_m.assign(n, kInf);
    r.fallback.assign(n, 0);
    std::vector<std::vector<double>> dist(nb);
    for (std::size_t b : deform) {
        if (seeds[b].empty()) continue;
        dist[b] = dijkstra(g, seeds[b], [&](std::uint32_t v) { return region_allows(o, b, v); });
        for (std::size_t v = 0; v < n; ++v) {
            if (dist[b][v] < r.label_distance_m[v]) {
                r.label_distance_m[v] = dist[b][v];
                r.label[v] = static_cast<int>(b);
            }
        }
    }

    // 3. candidates: own label, then blended neighbours by geodesic distance to their interface
    std::vector<std::vector<Influence>> cand(n);
    for (std::size_t v = 0; v < n; ++v)
        if (r.label[v] >= 0) cand[v].push_back({r.label[v], 1.0});
    const double half = o.blend_width_m * 0.5;
    if (half > 0.0) {
        std::vector<std::vector<Influence>> others(n);
        for (std::size_t b : deform) {
            if (dist[b].empty()) continue;
            std::map<std::uint32_t, double> start;  // non-b vertex next to b's territory -> distance to the interface
            for (std::size_t u = 0; u < n; ++u) {
                const int a = r.label[u];
                if (a < 0 || a == static_cast<int>(b) || !region_allows(o, b, u)) continue;
                for (std::size_t e = g.offset[u]; e < g.offset[u + 1]; ++e) {
                    const std::uint32_t w = g.to[e];
                    if (r.label[w] != static_cast<int>(b)) continue;
                    const double gu = dist[b][u] - dist[a][u];
                    const double gw = dist[b][w] - (dist[a].empty() ? kInf : dist[a][w]);
                    double tau = 0.5;
                    if (std::isfinite(gu) && std::isfinite(gw) && gu - gw > 0.0) tau = std::clamp(gu / (gu - gw), 0.0, 1.0);
                    const double off = tau * g.length[e];
                    auto [it, inserted] = start.emplace(static_cast<std::uint32_t>(u), off);
                    if (!inserted) it->second = std::min(it->second, off);
                }
            }
            if (start.empty()) continue;
            std::vector<std::pair<std::uint32_t, double>> src(start.begin(), start.end());
            const auto field = dijkstra(
                g, src, [&](std::uint32_t v) { return r.label[v] != static_cast<int>(b) && region_allows(o, b, v); }, half);
            for (std::size_t v = 0; v < n; ++v) {
                if (field[v] < half && r.label[v] >= 0 && r.label[v] != static_cast<int>(b))
                    others[v].push_back({static_cast<int>(b), 0.5 - field[v] / o.blend_width_m});
            }
        }
        for (std::size_t v = 0; v < n; ++v) {
            if (others[v].empty()) continue;
            double sum = 0.0;
            for (const auto& in : others[v]) sum += in.weight;
            cand[v].front().weight = std::max(0.5, 1.0 - sum);
            cand[v].insert(cand[v].end(), others[v].begin(), others[v].end());
        }
    }

    // 4. Euclidean fallback for vertices no bone reached
    for (std::size_t v = 0; v < n; ++v) {
        if (r.label[v] >= 0) continue;
        r.diagnostics.unreachable.push_back(static_cast<std::uint32_t>(v));
        int best = -1;
        double bd = kInf;
        for (std::size_t b : deform) {
            if (!region_allows(o, b, v)) continue;
            const double d = seg(v, b);
            if (d < bd) bd = d, best = static_cast<int>(b);
        }
        if (best < 0) continue;
        cand[v].push_back({best, 1.0});
        r.fallback[v] = 1;
        r.diagnostics.fallback.push_back(static_cast<std::uint32_t>(v));
    }

    // 5. prune and normalise
    r.weights.resize(n);
    for (std::size_t v = 0; v < n; ++v) {
        auto& c = cand[v];
        if (c.empty()) continue;
        std::stable_sort(c.begin(), c.end(), [](const Influence& x, const Influence& y) { return x.weight > y.weight; });
        if (c.size() > static_cast<std::size_t>(o.max_influences)) {
            ++r.pruned_vertices;
            c.resize(static_cast<std::size_t>(o.max_influences));
        }
        double sum = 0.0;
        for (const auto& in : c) sum += in.weight;
        std::vector<Influence> kept;
        for (const auto& in : c)
            if (in.weight / sum >= o.min_weight) kept.push_back(in);
        sum = 0.0;
        for (const auto& in : kept) sum += in.weight;
        for (auto& in : kept) in.weight /= sum;
        r.weights[v] = std::move(kept);
    }
    WeightDiagnostics d = diagnose_weights(skeleton, r.weights, o);
    d.unreachable = std::move(r.diagnostics.unreachable);
    d.fallback = std::move(r.diagnostics.fallback);
    r.diagnostics = std::move(d);
    return r;
}

// ---- contacts ----

bool repeats_rest_contact(double rest_gap_m, const std::array<Vec3, 3>& rest_b, const std::array<Vec3, 3>& posed_b,
                          const Mat4& bone_a, double tol_m) {
    if (rest_gap_m >= tol_m) return false;
    double worst = 0.0;
    for (int i = 0; i < 3; ++i) worst = std::max(worst, norm(sub(transform(bone_a, rest_b[i]), posed_b[i])));
    return worst < tol_m;
}

double triangle_distance(const std::array<Vec3, 3>& a, const std::array<Vec3, 3>& b) {
    for (int i = 0; i < 3; ++i) {
        if (segment_crosses_triangle(a[i], a[(i + 1) % 3], b[0], b[1], b[2])) return 0.0;
        if (segment_crosses_triangle(b[i], b[(i + 1) % 3], a[0], a[1], a[2])) return 0.0;
    }
    double best = kInf;
    for (int i = 0; i < 3; ++i) {
        best = std::min(best, norm(sub(a[i], closest_on_triangle(a[i], b[0], b[1], b[2]))));
        best = std::min(best, norm(sub(b[i], closest_on_triangle(b[i], a[0], a[1], a[2]))));
        for (int j = 0; j < 3; ++j) best = std::min(best, segment_segment(a[i], a[(i + 1) % 3], b[j], b[(j + 1) % 3]));
    }
    return best;
}

ContactReport find_new_contacts(const std::vector<ContactPart>& parts, double tol_m) {
    if (!(tol_m > 0.0) || !std::isfinite(tol_m)) throw std::invalid_argument("rig: contact tolerance must be positive");
    struct Entry {
        std::size_t part, tri;
        Box box;
    };
    std::vector<Entry> entries;
    for (std::size_t p = 0; p < parts.size(); ++p) {
        const ContactPart& part = parts[p];
        if (part.rest.size() != part.posed.size()) throw std::invalid_argument("rig: part " + part.name + " rest/posed sizes differ");
        if (!mat_finite(part.rest_to_pose)) throw std::invalid_argument("rig: part " + part.name + " has a nonfinite matrix");
        for (std::size_t v = 0; v < part.rest.size(); ++v)
            if (!finite(part.rest[v]) || !finite(part.posed[v])) throw std::invalid_argument("rig: part " + part.name + " has nonfinite positions");
        for (std::size_t t = 0; t < part.triangles.size(); ++t) {
            const auto& tri = part.triangles[t];
            if (tri[0] >= part.rest.size() || tri[1] >= part.rest.size() || tri[2] >= part.rest.size())
                throw std::invalid_argument("rig: part " + part.name + " triangle index out of range");
            entries.push_back({p, t, box_of({part.posed[tri[0]], part.posed[tri[1]], part.posed[tri[2]]}, tol_m * 0.5)});
        }
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& x, const Entry& y) { return x.box.lo.x < y.box.lo.x; });
    const auto corners = [&](std::size_t p, std::size_t t, bool posed) {
        const auto& pts = posed ? parts[p].posed : parts[p].rest;
        const auto& tri = parts[p].triangles[t];
        return std::array<Vec3, 3>{pts[tri[0]], pts[tri[1]], pts[tri[2]]};
    };
    ContactReport report;
    std::vector<std::size_t> active;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const Entry& cur = entries[i];
        active.erase(std::remove_if(active.begin(), active.end(),
                                    [&](std::size_t k) { return entries[k].box.hi.x < cur.box.lo.x; }),
                     active.end());
        for (std::size_t k : active) {
            const Entry& other = entries[k];
            if (other.part == cur.part) continue;
            if (other.box.hi.y < cur.box.lo.y || cur.box.hi.y < other.box.lo.y || other.box.hi.z < cur.box.lo.z ||
                cur.box.hi.z < other.box.lo.z)
                continue;
            const Entry& ea = other.part < cur.part ? other : cur;
            const Entry& eb = other.part < cur.part ? cur : other;
            const double posed = triangle_distance(corners(ea.part, ea.tri, true), corners(eb.part, eb.tri, true));
            if (posed >= tol_m) continue;
            const double rest = triangle_distance(corners(ea.part, ea.tri, false), corners(eb.part, eb.tri, false));
            if (repeats_rest_contact(rest, corners(eb.part, eb.tri, false), corners(eb.part, eb.tri, true),
                                     parts[ea.part].rest_to_pose, tol_m)) {
                ++report.repeated_rest_contacts;
                continue;
            }
            report.new_contacts.push_back({ea.part, ea.tri, eb.part, eb.tri, posed, rest});
        }
        active.push_back(i);
    }
    std::sort(report.new_contacts.begin(), report.new_contacts.end(), [](const Contact& x, const Contact& y) {
        return std::tie(x.part_a, x.triangle_a, x.part_b, x.triangle_b) < std::tie(y.part_a, y.triangle_a, y.part_b, y.triangle_b);
    });
    return report;
}


// ---- closest-triangle search ----

TriangleSearch::TriangleSearch(const IndexedMesh& mesh, std::vector<std::uint32_t> triangles)
    : mesh_(&mesh), order_(std::move(triangles)) {
    if (!order_.empty()) build(0, static_cast<std::uint32_t>(order_.size()));
}

std::uint32_t TriangleSearch::build(std::uint32_t start, std::uint32_t count) {
    const auto corners = [&](std::uint32_t t) {
        const auto& tri = mesh_->triangles[t];
        return std::array<Vec3, 3>{mesh_->positions[tri[0]], mesh_->positions[tri[1]], mesh_->positions[tri[2]]};
    };
    const auto centre = [&](std::uint32_t t, int axis) {
        const auto c = corners(t);
        const Vec3 m = mul(add(add(c[0], c[1]), c[2]), 1.0 / 3.0);
        return axis == 0 ? m.x : (axis == 1 ? m.y : m.z);
    };
    const auto index = static_cast<std::uint32_t>(nodes_.size());
    nodes_.push_back({});
    Box b = box_of(corners(order_[start]), 0.0);
    for (std::uint32_t i = 1; i < count; ++i) {
        const Box t = box_of(corners(order_[start + i]), 0.0);
        b.lo = {std::min(b.lo.x, t.lo.x), std::min(b.lo.y, t.lo.y), std::min(b.lo.z, t.lo.z)};
        b.hi = {std::max(b.hi.x, t.hi.x), std::max(b.hi.y, t.hi.y), std::max(b.hi.z, t.hi.z)};
    }
    nodes_[index].lo = b.lo;
    nodes_[index].hi = b.hi;
    if (count <= 4) {
        nodes_[index].start = start;
        nodes_[index].count = count;
        return index;
    }
    const Vec3 e = sub(b.hi, b.lo);
    const int axis = e.x >= e.y && e.x >= e.z ? 0 : (e.y >= e.z ? 1 : 2);
    const std::uint32_t half = count / 2;
    std::nth_element(order_.begin() + start, order_.begin() + start + half, order_.begin() + start + count,
                     [&](std::uint32_t a, std::uint32_t c) {
                         const double ka = centre(a, axis), kc = centre(c, axis);
                         return ka < kc || (ka == kc && a < c);
                     });
    const std::uint32_t left = build(start, half);
    const std::uint32_t right = build(start + half, count - half);
    nodes_[index].left = left;
    nodes_[index].right = right;
    return index;
}

// A box is pruned only beyond the running best + tie, so every triangle in that window is visited whatever the
// traversal order and the choice is deterministic.
TriangleSearch::Hit TriangleSearch::closest(Vec3 p, double tie) const {
    Hit hit;
    if (order_.empty()) return hit;
    const auto box_distance = [&](const Node& n) {
        const double dx = std::max({n.lo.x - p.x, 0.0, p.x - n.hi.x});
        const double dy = std::max({n.lo.y - p.y, 0.0, p.y - n.hi.y});
        const double dz = std::max({n.lo.z - p.z, 0.0, p.z - n.hi.z});
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    struct Near {
        std::uint32_t t;
        double d;
        Vec3 q;
    };
    double best = kInf;
    std::vector<Near> near;
    std::vector<std::uint32_t> stack{0};
    while (!stack.empty()) {
        const Node& n = nodes_[stack.back()];
        stack.pop_back();
        if (box_distance(n) > best + tie) continue;
        if (n.count == 0) {
            stack.push_back(n.left);
            stack.push_back(n.right);
            continue;
        }
        for (std::uint32_t i = n.start; i < n.start + n.count; ++i) {
            const auto& tri = mesh_->triangles[order_[i]];
            const Vec3 q = closest_on_triangle(p, mesh_->positions[tri[0]], mesh_->positions[tri[1]], mesh_->positions[tri[2]]);
            const double d = norm(sub(p, q));
            if (d > best + tie) continue;
            best = std::min(best, d);
            near.push_back({order_[i], d, q});
        }
    }
    for (const Near& n : near)
        if (n.d <= best + tie && (hit.triangle < 0 || n.t < hit.triangle)) hit = {n.t, n.d, n.q};
    return hit;
}

// ---- closest-surface weight transfer ----

namespace {

// Barycentric coordinates of q (on the triangle) clamped to [0, 1] and renormalised (Ericson 3.4).
std::array<double, 3> barycentric(Vec3 q, Vec3 a, Vec3 b, Vec3 c) {
    const Vec3 v0 = sub(b, a), v1 = sub(c, a), v2 = sub(q, a);
    const double d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1), d20 = dot(v2, v0), d21 = dot(v2, v1);
    const double denom = d00 * d11 - d01 * d01;
    const double v = std::clamp((d11 * d20 - d01 * d21) / denom, 0.0, 1.0);
    const double w = std::clamp((d00 * d21 - d01 * d20) / denom, 0.0, 1.0);
    const double u = std::clamp(1.0 - v - w, 0.0, 1.0);
    const double sum = u + v + w;
    return {u / sum, v / sum, w / sum};
}

} // namespace

TransferResult transfer_weights(const IndexedMesh& source, const VertexWeights& source_weights, const IndexedMesh& target,
                                const Skeleton& skeleton, const TransferOptions& o) {
    SkeletonValidationOptions vo;
    vo.check_mirror = false;
    const auto issues = validate_skeleton(skeleton, vo);
    if (!issues.empty())
        throw std::invalid_argument("rig: invalid skeleton (" + issues.front().code + " " + issues.front().detail + ")");
    if (!(o.max_distance_m > 0.0) || !std::isfinite(o.max_distance_m) || !(o.tie_tolerance_m >= 0.0) ||
        !std::isfinite(o.tie_tolerance_m) || o.max_influences < 1 || o.max_influences > 8 || !(o.min_weight >= 0.0) ||
        !(o.min_weight < 0.5))
        throw std::invalid_argument("rig: invalid transfer options");
    const std::size_t ns = source.positions.size(), nt = target.positions.size();
    if (source.triangles.empty()) throw std::invalid_argument("rig: the transfer source has no triangles");
    if (source_weights.size() != ns) throw std::invalid_argument("rig: source weights need one entry per source vertex");
    const bool restricted = !o.source_triangle_region.empty() || !o.target_vertex_region.empty();
    if (restricted && (o.source_triangle_region.size() != source.triangles.size() || o.target_vertex_region.size() != nt))
        throw std::invalid_argument("rig: transfer regions need one label per source triangle and per target vertex");
    for (const auto* labels : {&o.source_triangle_region, &o.target_vertex_region})
        for (int label : *labels)
            if (label < -1) throw std::invalid_argument("rig: a transfer region label must be -1 or above");
    for (const auto* mesh : {&source, &target})
        for (const Vec3& p : mesh->positions)
            if (!finite(p)) throw std::invalid_argument("rig: nonfinite vertex position in the transfer input");
    std::vector<std::uint8_t> degenerate(source.triangles.size(), 0);
    std::vector<std::uint32_t> skipped;
    for (std::size_t t = 0; t < source.triangles.size(); ++t) {
        const auto& tri = source.triangles[t];
        if (tri[0] >= ns || tri[1] >= ns || tri[2] >= ns)
            throw std::invalid_argument("rig: source triangle " + std::to_string(t) + " has an index out of range");
        const Vec3 a = source.positions[tri[0]], b = source.positions[tri[1]], c = source.positions[tri[2]];
        const double scale = std::max({dot(sub(b, a), sub(b, a)), dot(sub(c, a), sub(c, a)), dot(sub(c, b), sub(c, b))});
        if (norm(cross(sub(b, a), sub(c, a))) > 1e-12 * scale) continue;
        if (!o.skip_degenerate_source)
            throw std::invalid_argument("rig: source triangle " + std::to_string(t) +
                                        " is degenerate (zero area); skip_degenerate_source excludes and lists such triangles");
        degenerate[t] = 1;
        skipped.push_back(static_cast<std::uint32_t>(t));
    }
    if (skipped.size() == source.triangles.size())
        throw std::invalid_argument("rig: every transfer source triangle is degenerate");
    WeightOptions so;
    so.max_influences = 8;
    const WeightDiagnostics sd = diagnose_weights(skeleton, source_weights, so);
    const auto refuse = [](const std::vector<std::uint32_t>& list, const char* what) {
        if (!list.empty())
            throw std::invalid_argument(std::string("rig: source weights ") + what + " (vertex " +
                                        std::to_string(list.front()) + ", " + std::to_string(list.size()) + " vertices)");
    };
    refuse(sd.invalid_bone, "name a missing or non-deform bone");
    refuse(sd.invalid_weight, "hold a negative or nonfinite weight");
    refuse(sd.zero_weight, "leave a vertex unweighted");
    refuse(sd.not_normalized, "do not sum to 1");
    refuse(sd.too_many_influences, "exceed 8 influences");

    std::map<int, std::vector<std::uint32_t>> by_label;  // allowed triangles per region label (0 when unrestricted)
    for (std::uint32_t t = 0; t < source.triangles.size(); ++t) {
        const int label = restricted ? o.source_triangle_region[t] : 0;
        if (label < 0 || degenerate[t]) continue;
        by_label[label].push_back(t);
    }
    std::map<int, TriangleSearch> bvh;  // one hierarchy per region label
    for (auto& [label, list] : by_label) bvh.emplace(label, TriangleSearch(source, std::move(list)));

    TransferResult r;
    r.skipped_degenerate_source = std::move(skipped);
    r.weights.assign(nt, {});
    r.source_triangle.assign(nt, -1);
    r.distance_m.assign(nt, kInf);
    for (std::size_t v = 0; v < nt; ++v) {
        const auto vi = static_cast<std::uint32_t>(v);
        const int label = restricted ? o.target_vertex_region[v] : 0;
        const auto tree = label < 0 ? bvh.end() : bvh.find(label);
        if (tree == bvh.end()) {
            r.unmapped.push_back(vi);
            continue;
        }
        const Vec3 p = target.positions[v];
        const TriangleSearch::Hit hit = tree->second.closest(p, o.tie_tolerance_m);
        const std::int64_t t = hit.triangle;
        const double d = hit.distance_m;
        r.source_triangle[v] = t;
        r.distance_m[v] = d;
        if (d > o.max_distance_m) {
            r.too_distant.push_back(vi);
            continue;
        }
        const auto& tri = source.triangles[static_cast<std::size_t>(t)];
        const Vec3 a = source.positions[tri[0]], b = source.positions[tri[1]], c = source.positions[tri[2]];
        const auto lambda = barycentric(closest_on_triangle(p, a, b, c), a, b, c);
        std::map<int, double> blend;  // by bone index
        for (int k = 0; k < 3; ++k)
            if (lambda[k] > 0.0)
                for (const Influence& in : source_weights[tri[k]]) blend[in.bone] += lambda[k] * in.weight;
        std::vector<Influence> list;
        for (const auto& [bone, weight] : blend) list.push_back({bone, weight});
        // Decreasing weight; equal weights keep the lower bone index first.
        std::stable_sort(list.begin(), list.end(), [](const Influence& x, const Influence& y) { return x.weight > y.weight; });
        if (list.size() > static_cast<std::size_t>(o.max_influences)) {
            ++r.pruned_vertices;
            list.resize(static_cast<std::size_t>(o.max_influences));
        }
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Influence& in) { return in.weight < o.min_weight; }),
                   list.end());
        double sum = 0.0;
        for (const Influence& in : list) sum += in.weight;
        if (list.empty() || !(sum > 0.0)) {
            r.invalid.push_back(vi);
            continue;
        }
        for (Influence& in : list) in.weight /= sum;
        r.weights[v] = std::move(list);
    }

    WeightOptions to;
    to.max_influences = o.max_influences;
    to.min_weight = o.min_weight;
    const WeightDiagnostics first = diagnose_weights(skeleton, r.weights, to);
    std::vector<std::uint8_t> bad(nt, 0);
    for (const auto* list : {&first.invalid_bone, &first.invalid_weight, &first.not_normalized, &first.too_many_influences})
        for (std::uint32_t v : *list) bad[v] = 1;
    for (std::size_t v = 0; v < nt; ++v)
        if (bad[v]) {
            r.weights[v].clear();
            r.invalid.push_back(static_cast<std::uint32_t>(v));
        }
    std::sort(r.invalid.begin(), r.invalid.end());
    r.invalid.erase(std::unique(r.invalid.begin(), r.invalid.end()), r.invalid.end());
    r.diagnostics = diagnose_weights(skeleton, r.weights, to);
    return r;
}

// ---- weights document ----

WeightsDocument parse_weights_document(std::string_view text, const Skeleton& skeleton) {
    using Json = nlohmann::json;
    const auto fail = [](const std::string& what) { throw std::invalid_argument("Weights JSON " + what); };
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::exception& e) {
        fail(std::string("parse error: ") + e.what());
    }
    if (!doc.is_object() || doc.value("schema", std::string{}) != kWeightsSchema)
        fail(std::string("schema must be ") + kWeightsSchema);
    for (const char* key : {"mesh_sha256", "mesh_frame"})
        if (!doc.contains(key) || !doc.at(key).is_string()) fail(std::string(key) + " must be a string");
    if (!doc.contains("vertex_count") || !doc.at("vertex_count").is_number_unsigned()) fail("vertex_count must be a count");
    if (!doc.contains("bones") || !doc.at("bones").is_array()) fail("needs a bones array");
    if (!doc.contains("influences") || !doc.at("influences").is_array()) fail("needs an influences array");
    std::map<std::string, int> by_name;
    for (std::size_t b = 0; b < skeleton.bones.size(); ++b) by_name.emplace(skeleton.bones[b].name, static_cast<int>(b));
    std::vector<int> bone_of;
    for (const Json& name : doc.at("bones")) {
        if (!name.is_string()) fail("bones must be names");
        const auto found = by_name.find(name.get<std::string>());
        if (found == by_name.end()) fail("names a bone missing from the skeleton: " + name.get<std::string>());
        bone_of.push_back(found->second);
    }
    WeightsDocument out;
    out.mesh_sha256 = doc.at("mesh_sha256").get<std::string>();
    out.mesh_frame = doc.at("mesh_frame").get<std::string>();
    const Json& influences = doc.at("influences");
    if (influences.size() != doc.at("vertex_count").get<std::uint64_t>()) fail("influences must list vertex_count vertices");
    out.weights.reserve(influences.size());
    for (const Json& vertex : influences) {
        if (!vertex.is_array()) fail("each vertex must be an array of influences");
        std::vector<Influence> list;
        for (const Json& pair : vertex) {
            if (!pair.is_array() || pair.size() != 2 || !pair[0].is_number_unsigned() || !pair[1].is_number())
                fail("each influence must be [bone index, weight]");
            const auto index = pair[0].get<std::uint64_t>();
            if (index >= bone_of.size()) fail("influence bone index out of range");
            list.push_back({bone_of[static_cast<std::size_t>(index)], pair[1].get<double>()});
        }
        out.weights.push_back(std::move(list));
    }
    return out;
}

std::string weights_document_json(const Skeleton& skeleton, const VertexWeights& weights, const std::string& mesh_sha256,
                                  const std::string& mesh_frame) {
    nlohmann::ordered_json bones = nlohmann::ordered_json::array();
    for (const Bone& b : skeleton.bones) bones.push_back(b.name);
    nlohmann::ordered_json influences = nlohmann::ordered_json::array();
    for (const auto& vertex : weights) {
        nlohmann::ordered_json list = nlohmann::ordered_json::array();
        for (const Influence& i : vertex) list.push_back({i.bone, i.weight});
        influences.push_back(std::move(list));
    }
    nlohmann::ordered_json doc;
    doc["schema"] = kWeightsSchema;
    doc["mesh_sha256"] = mesh_sha256;
    doc["mesh_frame"] = mesh_frame;
    doc["vertex_order"] = "welded positions of the mesh source as UzAsset3D loads it (exact weld, scene order)";
    doc["vertex_count"] = weights.size();
    doc["bones"] = std::move(bones);
    doc["influences_layout"] = "per vertex: [bone index into bones, weight], decreasing weight, sum 1";
    doc["influences"] = std::move(influences);
    return doc.dump(1) + '\n';
}

void require_weights_for(const WeightsDocument& document, const std::string& mesh_sha256, const std::string& mesh_frame,
                         std::size_t vertices, const std::string& subject, const std::string& mesh) {
    if (document.mesh_sha256 != mesh_sha256)
        throw std::invalid_argument(subject + " belong to another mesh (mesh_sha256 differs from " + mesh + ")");
    if (document.mesh_frame != mesh_frame)
        throw std::invalid_argument(subject + " were computed in the " + document.mesh_frame + " frame; z_up must match it");
    if (document.weights.size() != vertices)
        throw std::invalid_argument(subject + " list " + std::to_string(document.weights.size()) + " vertices; " + mesh +
                                    " has " + std::to_string(vertices));
}

} // namespace uzasset::rig
