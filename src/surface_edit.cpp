#include "uzasset/surface_edit.hpp"

#include "uzasset/bending.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace uzasset {
namespace {

using D3 = fbx::Double3;
using Json = nlohmann::json;

D3 add(const D3& a, const D3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
D3 sub(const D3& a, const D3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
D3 mul(const D3& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const D3& a, const D3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
D3 cross(const D3& a, const D3& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double length(const D3& a) { return std::sqrt(dot(a, a)); }
D3 unit(const D3& a) {
    const double n = length(a);
    return n > 1e-300 ? mul(a, 1 / n) : D3{};
}
double ease(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument("region: " + what); }

double number(const Json& v, const std::string& what) {
    if (!v.is_number() || !std::isfinite(v.get<double>())) refuse(what + " must be a number");
    return v.get<double>();
}
D3 triple(const Json& v, const std::string& what) {
    if (!v.is_array() || v.size() != 3) refuse(what + " must be [x, y, z]");
    return {number(v[0], what), number(v[1], what), number(v[2], what)};
}
void only(const Json& v, std::initializer_list<const char*> keys, const std::string& what) {
    if (!v.is_object()) refuse(what + " must be an object");
    for (const auto& item : v.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return item.key() == k; })) refuse(what + " has the unknown key " + item.key());
}

RegionPlace parse_place(const Json& v, const std::string& what) {
    RegionPlace p;
    const auto soft = [&] {
        p.soft = v.contains("soft") ? number(v["soft"], what + ".soft") : 0.0;
        if (p.soft < 0) refuse(what + ".soft must not be below 0");
    };
    if (v.is_object() && v.contains("line")) {
        only(v, {"line", "radius", "soft"}, what);
        p.kind = RegionPlace::Kind::line;
        if (!v["line"].is_array() || v["line"].empty()) refuse(what + ".line must be a list of [x, y, z]");
        for (const Json& q : v["line"]) p.points.push_back(triple(q, what + ".line"));
        if (!v.contains("radius")) refuse(what + " has no radius");
        const Json& r = v["radius"];
        if (r.is_array()) {
            if (r.size() != p.points.size()) refuse(what + ".radius must be one number, or one for each point");
            for (const Json& q : r) p.radii.push_back(number(q, what + ".radius"));
        } else p.radii.assign(p.points.size(), number(r, what + ".radius"));
        if (std::any_of(p.radii.begin(), p.radii.end(), [](double q) { return q <= 0; })) refuse(what + ".radius must be above 0");
        soft();
    } else if (v.is_object() && v.contains("ellipsoid")) {
        only(v, {"ellipsoid", "radii", "soft"}, what);
        p.kind = RegionPlace::Kind::ellipsoid;
        if (!v.contains("radii")) refuse(what + " has no radii");
        p.points = {triple(v["ellipsoid"], what + ".ellipsoid"), triple(v["radii"], what + ".radii")};
        if (*std::min_element(p.points[1].begin(), p.points[1].end()) <= 0) refuse(what + ".radii must be above 0");
        soft();
        if (p.soft > 1) refuse(what + ".soft of an ellipsoid is a part of its radius, 0 to 1");
    } else if (v.is_object() && v.contains("box")) {
        only(v, {"box", "soft"}, what);
        p.kind = RegionPlace::Kind::box;
        if (!v["box"].is_array() || v["box"].size() != 2) refuse(what + ".box must be [low, high]");
        p.points = {triple(v["box"][0], what + ".box"), triple(v["box"][1], what + ".box")};
        for (int k = 0; k < 3; ++k)
            if (p.points[0][k] >= p.points[1][k]) refuse(what + ".box is empty");
        soft();
    } else if (v.is_object() && v.contains("attribute")) {
        only(v, {"attribute", "values"}, what);
        p.kind = RegionPlace::Kind::attribute;
        if (!v["attribute"].is_string()) refuse(what + ".attribute must be a name");
        p.attribute = v["attribute"].get<std::string>();
        if (v.contains("values")) {
            if (!v["values"].is_array() || v["values"].empty()) refuse(what + ".values must be a list of numbers");
            for (const Json& q : v["values"]) p.values.push_back(number(q, what + ".values"));
        }
    } else if (v.is_object() && v.contains("whole")) {
        only(v, {"whole"}, what);
        if (v["whole"] != true) refuse(what + ".whole can only be true");
        p.kind = RegionPlace::Kind::whole;
    } else refuse(what + " must have line, ellipsoid, box, attribute or whole");
    return p;
}

double share_at(const RegionPlace& p, const D3& at) {
    // Inside the edge by `in`: the share runs out over `soft`.
    const auto edge = [&](double in) { return in <= 0 ? 0.0 : p.soft > 0 ? ease(in / p.soft) : 1.0; };
    switch (p.kind) {
        case RegionPlace::Kind::line: {
            double in = p.radii[0] - length(sub(at, p.points[0]));
            for (std::size_t i = 0; i + 1 < p.points.size(); ++i) {
                const D3 way = sub(p.points[i + 1], p.points[i]);
                const double n = dot(way, way), t = n > 0 ? std::clamp(dot(sub(at, p.points[i]), way) / n, 0.0, 1.0) : 0.0;
                in = std::max(in, p.radii[i] + t * (p.radii[i + 1] - p.radii[i]) - length(sub(sub(at, p.points[i]), mul(way, t))));
            }
            return edge(in);
        }
        case RegionPlace::Kind::ellipsoid: {
            const D3 d = sub(at, p.points[0]);
            return edge(1 - length({d[0] / p.points[1][0], d[1] / p.points[1][1], d[2] / p.points[1][2]}));
        }
        case RegionPlace::Kind::box: {
            double in = std::numeric_limits<double>::infinity();
            for (int k = 0; k < 3; ++k) in = std::min({in, at[k] - p.points[0][k], p.points[1][k] - at[k]});
            return edge(in);
        }
        default: return 1.0;
    }
}

std::vector<double> shares_of(const fbx::Mesh& mesh, const JoinedPlaces& skin, const RegionPlace& p) {
    std::vector<double> out(skin.size());
    if (p.kind != RegionPlace::Kind::attribute) {
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = share_at(p, mesh.positions[skin.vertex[i]]);
        return out;
    }
    const auto found = std::find_if(mesh.attributes.begin(), mesh.attributes.end(), [&](const fbx::Attribute& a) { return a.name == p.attribute; });
    if (found == mesh.attributes.end()) refuse("the mesh " + mesh.name + " has no attribute " + p.attribute);
    const auto value = [&](double v) {
        if (p.values.empty()) return std::clamp(v, 0.0, 1.0);
        return std::find(p.values.begin(), p.values.end(), v) != p.values.end() ? 1.0 : 0.0;
    };
    // Least of what the vertices at a place, or the polygons round it, say: the border of a part does not belong to it.
    std::vector<std::uint8_t> asked(out.size());
    const auto say = [&](std::uint32_t place, double share) {
        out[place] = asked[place] ? std::min(out[place], share) : share;
        asked[place] = 1;
    };
    if (found->domain == fbx::Attribute::Domain::vertex)
        for (std::size_t v = 0; v < mesh.positions.size(); ++v) say(skin.place[v], value(found->values[v]));
    else
        for (std::size_t f = 0; f < mesh.face_count(); ++f)
            for (std::uint32_t c = mesh.face_offsets[f]; c < mesh.face_offsets[f + 1]; ++c) say(skin.place[mesh.corners[c]], value(found->values[f]));
    return out;
}

// Solves for the sheet of least bending: least squares of the difference between each point and the mean of its neighbours,
// over the free points and those beside them. One piece of the region after the other, by a Cholesky factor inside the
// envelope, the points ordered by reverse Cuthill-McKee.
class Plate {
public:
    Plate(const JoinedPlaces& skin, std::vector<D3>& at, const std::vector<std::uint8_t>& free) : skin_(skin), at_(at), free_(free) {}

    void lay() {
        local_.assign(skin_.size(), -1);
        std::vector<std::uint8_t> seen(skin_.size());
        for (std::uint32_t p = 0; p < skin_.size(); ++p) {
            if (!free_[p] || seen[p]) continue;
            // Two free points belong together when a mean holds both: over at most two edges.
            std::vector<std::uint32_t> piece{p};
            seen[p] = 1;
            for (std::size_t i = 0; i < piece.size(); ++i)
                each_near(piece[i], [&](std::uint32_t q) {
                    if (free_[q] && !seen[q]) seen[q] = 1, piece.push_back(q);
                });
            solve(piece);
        }
    }

private:
    template <class F> void each_near(std::uint32_t p, F&& f) const {
        for (std::uint32_t i = skin_.start[p]; i < skin_.start[p + 1]; ++i) {
            f(skin_.next[i]);
            for (std::uint32_t j = skin_.start[skin_.next[i]]; j < skin_.start[skin_.next[i] + 1]; ++j) f(skin_.next[j]);
        }
    }

    std::vector<std::uint32_t> ordered(const std::vector<std::uint32_t>& piece) {
        const auto wave = [&](std::uint32_t from) {
            std::vector<std::uint32_t> out{from};
            local_[from] = 0;
            for (std::size_t i = 0; i < out.size(); ++i) {
                const std::size_t first = out.size();
                each_near(out[i], [&](std::uint32_t q) {
                    if (free_[q] && local_[q] < 0) local_[q] = 0, out.push_back(q);
                });
                std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [&](std::uint32_t a, std::uint32_t b) {
                    const std::uint32_t da = skin_.start[a + 1] - skin_.start[a], db = skin_.start[b + 1] - skin_.start[b];
                    return da != db ? da < db : a < b;
                });
            }
            for (const std::uint32_t q : out) local_[q] = -1;
            return out;
        };
        std::uint32_t from = piece[0];
        for (int turn = 0; turn < 3; ++turn) from = wave(from).back();  // a point far out: a narrow envelope
        std::vector<std::uint32_t> out = wave(from);
        std::reverse(out.begin(), out.end());
        return out;
    }

    void solve(const std::vector<std::uint32_t>& piece) {
        const std::vector<std::uint32_t> order = ordered(piece);
        const std::size_t n = order.size();
        for (std::size_t i = 0; i < n; ++i) local_[order[i]] = static_cast<std::int32_t>(i);
        std::vector<std::size_t> first(n), row(n + 1);
        for (std::size_t i = 0; i < n; ++i) {
            first[i] = i;
            each_near(order[i], [&](std::uint32_t q) {
                if (local_[q] >= 0) first[i] = std::min(first[i], static_cast<std::size_t>(local_[q]));
            });
            row[i + 1] = row[i] + i - first[i] + 1;
        }
        if (row[n] > 120'000'000)
            throw std::invalid_argument("a piece of the region has " + std::to_string(n) + " points, too many to lay as one plate: take a smaller region, or rounds of the mean");
        std::vector<double> a(row[n]);
        std::vector<D3> b(n);
        const auto cell = [&](std::size_t i, std::size_t j) -> double& { return a[row[i] + j - first[i]]; };  // j <= i

        std::vector<std::uint32_t> rows;  // the points whose mean holds a free one
        for (const std::uint32_t p : order) {
            rows.push_back(p);
            for (std::uint32_t i = skin_.start[p]; i < skin_.start[p + 1]; ++i) rows.push_back(skin_.next[i]);
        }
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        if (rows.size() == n) throw std::invalid_argument("a piece of the region has no skin round it that stays: a plate needs an edge to run on from");
        std::vector<std::pair<std::uint32_t, double>> in;
        for (const std::uint32_t r : rows) {
            const std::uint32_t s = skin_.start[r], e = skin_.start[r + 1];
            in.clear();
            D3 held{};
            const auto take = [&](std::uint32_t q, double w) {
                if (local_[q] >= 0) in.push_back({static_cast<std::uint32_t>(local_[q]), w});
                else held = add(held, mul(at_[q], w));
            };
            take(r, 1.0);
            for (std::uint32_t i = s; i < e; ++i) take(skin_.next[i], -1.0 / (e - s));
            for (const auto& [i, wi] : in) {
                b[i] = sub(b[i], mul(held, wi));
                for (const auto& [j, wj] : in)
                    if (j <= i) cell(i, j) += wi * wj;
            }
        }
        double greatest = 0;
        for (std::size_t i = 0; i < n; ++i) greatest = std::max(greatest, cell(i, i));
        for (std::size_t i = 0; i < n; ++i) {
            double* ri = a.data() + row[i];
            for (std::size_t j = first[i]; j <= i; ++j) {
                const double* rj = a.data() + row[j];
                const std::size_t from = std::max(first[i], first[j]);
                const double *x = ri + (from - first[i]), *y = rj + (from - first[j]);
                const std::size_t count = j - from, fours = count / 4 * 4;
                double s0 = 0, s1 = 0, s2 = 0, s3 = 0;
                for (std::size_t k = 0; k < fours; k += 4) s0 += x[k] * y[k], s1 += x[k + 1] * y[k + 1], s2 += x[k + 2] * y[k + 2], s3 += x[k + 3] * y[k + 3];
                double sum = s0 + s1 + s2 + s3;
                for (std::size_t k = fours; k < count; ++k) sum += x[k] * y[k];
                double& c = ri[j - first[i]];
                if (j < i) c = (c - sum) / rj[j - first[j]];
                else {
                    c -= sum;
                    if (!(c > 1e-15 * greatest)) throw std::invalid_argument("a piece of the region cannot be laid as one plate: too little skin round it holds it");
                    c = std::sqrt(c);
                }
            }
            for (std::size_t j = first[i]; j < i; ++j) b[i] = sub(b[i], mul(b[j], ri[j - first[i]]));
            b[i] = mul(b[i], 1 / ri[i - first[i]]);
        }
        for (std::size_t i = n; i-- > 0;) {
            b[i] = mul(b[i], 1 / cell(i, i));
            for (std::size_t j = first[i]; j < i; ++j) b[j] = sub(b[j], mul(b[i], cell(i, j)));
        }
        for (std::size_t i = 0; i < n; ++i) at_[order[i]] = b[i], local_[order[i]] = -1;
    }

    const JoinedPlaces& skin_;
    std::vector<D3>& at_;
    const std::vector<std::uint8_t>& free_;
    std::vector<std::int32_t> local_;
};

// Turns v as the shortest way turns a into b (units).
D3 turned(const D3& v, const D3& a, const D3& b) {
    const D3 axis = cross(a, b);
    const double c = dot(a, b);
    if (c < -0.999999 || (a == D3{}) || (b == D3{})) return v;
    return add(add(mul(v, c), cross(axis, v)), mul(axis, dot(axis, v) / (1 + c)));
}

} // namespace

Region parse_region(const Json& d) {
    only(d, {"schema", "mesh", "places", "without", "facing"}, "the document");
    if (!d.contains("schema") || d["schema"] != "uzasset.region/1") refuse("schema must be uzasset.region/1");
    Region r;
    if (d.contains("mesh")) {
        if (!d["mesh"].is_string()) refuse("mesh must be a name");
        r.mesh = d["mesh"].get<std::string>();
    }
    const auto list = [&](const char* key, std::vector<RegionPlace>& to) {
        if (!d.contains(key)) return;
        if (!d[key].is_array()) refuse(std::string(key) + " must be a list");
        for (std::size_t i = 0; i < d[key].size(); ++i) to.push_back(parse_place(d[key][i], std::string(key) + "[" + std::to_string(i) + "]"));
    };
    list("places", r.places);
    list("without", r.without);
    if (r.places.empty()) refuse("places must name at least one place");
    if (d.contains("facing")) {
        const Json& f = d["facing"];
        only(f, {"direction", "from", "to", "rounds"}, "facing");
        if (!f.contains("direction") || !f.contains("from") || !f.contains("to")) refuse("facing needs direction, from and to");
        Region::Facing facing;
        facing.direction = unit(triple(f["direction"], "facing.direction"));
        facing.from = number(f["from"], "facing.from"), facing.to = number(f["to"], "facing.to");
        if (facing.direction == D3{} || !(facing.from <= facing.to)) refuse("facing needs a direction, and from not above to");
        if (f.contains("rounds")) {
            if (!f["rounds"].is_number_unsigned() || f["rounds"].get<std::uint64_t>() > 1000) refuse("facing.rounds must be a whole number up to 1000");
            facing.rounds = f["rounds"].get<std::uint32_t>();
        }
        r.facing = facing;
    }
    return r;
}

JoinedPlaces join_places(const fbx::Mesh& mesh) {
    JoinedPlaces s;
    const auto& points = mesh.positions;
    std::vector<std::uint32_t> order(points.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return points[a] != points[b] ? points[a] < points[b] : a < b; });
    s.place.resize(points.size());
    std::vector<std::uint32_t> lead(points.size());  // the first vertex at the place of each vertex
    for (std::size_t i = 0; i < order.size(); ++i) lead[order[i]] = i && points[order[i]] == points[order[i - 1]] ? lead[order[i - 1]] : order[i];
    for (std::uint32_t v = 0; v < points.size(); ++v) {
        if (lead[v] == v) s.place[v] = static_cast<std::uint32_t>(s.vertex.size()), s.vertex.push_back(v);
        else s.place[v] = s.place[lead[v]];
    }
    std::vector<std::uint64_t> edges;
    edges.reserve(mesh.corners.size() * 2);
    for (std::size_t f = 0; f < mesh.face_count(); ++f)
        for (std::uint32_t c = mesh.face_offsets[f], e = mesh.face_offsets[f + 1]; c < e; ++c) {
            const std::uint64_t a = s.place[mesh.corners[c]], b = s.place[mesh.corners[c + 1 < e ? c + 1 : mesh.face_offsets[f]]];
            if (a != b) edges.push_back(a << 32 | b), edges.push_back(b << 32 | a);
        }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    s.start.assign(s.size() + 1, 0);
    s.next.reserve(edges.size());
    for (const std::uint64_t e : edges) ++s.start[(e >> 32) + 1], s.next.push_back(static_cast<std::uint32_t>(e));
    std::partial_sum(s.start.begin(), s.start.end(), s.start.begin());
    return s;
}

std::vector<D3> smooth_normals(const fbx::Mesh& mesh, const JoinedPlaces& skin) {
    std::vector<D3> sum(skin.size());
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        const std::uint32_t first = mesh.face_offsets[f], end = mesh.face_offsets[f + 1];
        D3 normal{};
        for (std::uint32_t c = first + 2; c < end; ++c)
            normal = add(normal, cross(sub(mesh.positions[mesh.corners[c - 1]], mesh.positions[mesh.corners[first]]), sub(mesh.positions[mesh.corners[c]], mesh.positions[mesh.corners[first]])));
        normal = unit(normal);
        for (std::uint32_t c = first; c < end; ++c) {
            const D3& p = mesh.positions[mesh.corners[c]];
            const D3 a = unit(sub(mesh.positions[mesh.corners[c + 1 < end ? c + 1 : first]], p)), b = unit(sub(mesh.positions[mesh.corners[c > first ? c - 1 : end - 1]], p));
            D3& to = sum[skin.place[mesh.corners[c]]];
            to = add(to, mul(normal, std::acos(std::clamp(dot(a, b), -1.0, 1.0))));
        }
    }
    for (D3& n : sum) n = unit(n);
    return sum;
}

std::vector<double> region_shares(const fbx::Mesh& mesh, const JoinedPlaces& skin, const Region& region) {
    std::vector<double> at(skin.size());
    if (region.mesh.empty() || region.mesh == mesh.name) {
        for (const RegionPlace& p : region.places) {
            const std::vector<double> one = shares_of(mesh, skin, p);
            for (std::size_t i = 0; i < at.size(); ++i) at[i] = std::max(at[i], one[i]);
        }
        for (const RegionPlace& p : region.without) {
            const std::vector<double> one = shares_of(mesh, skin, p);
            for (std::size_t i = 0; i < at.size(); ++i) at[i] *= 1 - one[i];
        }
        if (region.facing) {
            std::vector<D3> n = smooth_normals(mesh, skin);
            for (std::uint32_t r = 0; r < region.facing->rounds; ++r) {
                std::vector<D3> even(n.size());
                for (std::size_t i = 0; i < n.size(); ++i) {
                    for (std::uint32_t k = skin.start[i]; k < skin.start[i + 1]; ++k) even[i] = add(even[i], n[skin.next[k]]);
                    even[i] = unit(even[i]);
                }
                n = std::move(even);
            }
            const Region::Facing& f = *region.facing;
            for (std::size_t i = 0; i < at.size(); ++i) {
                const double c = dot(n[i], f.direction);
                at[i] *= f.to > f.from ? ease((c - f.from) / (f.to - f.from)) : (c >= f.to ? 1.0 : 0.0);
            }
        }
    }
    std::vector<double> out(mesh.positions.size());
    for (std::size_t v = 0; v < out.size(); ++v) out[v] = at[skin.place[v]];
    return out;
}

double signed_volume(const fbx::Mesh& mesh) {
    double sum = 0;
    for (std::size_t f = 0; f < mesh.face_count(); ++f)
        for (std::uint32_t first = mesh.face_offsets[f], c = first + 2; c < mesh.face_offsets[f + 1]; ++c)
            sum += dot(mesh.positions[mesh.corners[first]], cross(mesh.positions[mesh.corners[c - 1]], mesh.positions[mesh.corners[c]]));
    return sum / 6;
}

std::size_t count_turned_faces(const fbx::Mesh& before, const fbx::Mesh& after) {
    std::size_t count = 0;
    const auto normal = [](const fbx::Mesh& m, std::size_t f) {
        D3 n{};
        const std::uint32_t first = m.face_offsets[f];
        for (std::uint32_t c = first + 2; c < m.face_offsets[f + 1]; ++c)
            n = add(n, cross(sub(m.positions[m.corners[c - 1]], m.positions[m.corners[first]]), sub(m.positions[m.corners[c]], m.positions[m.corners[first]])));
        return n;
    };
    for (std::size_t f = 0; f < before.face_count(); ++f) count += dot(normal(before, f), normal(after, f)) < 0;
    return count;
}

void turn_normals(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<D3>& old_normals) {
    if (mesh.vertex_normals.empty() && mesh.corner_normals.empty() && mesh.corner_tangents.empty()) return;
    const std::vector<D3> now = smooth_normals(mesh, skin);
    for (std::size_t v = 0; v < mesh.vertex_normals.size(); ++v)
        if (const std::uint32_t i = skin.place[v]; now[i] != old_normals[i]) mesh.vertex_normals[v] = turned(mesh.vertex_normals[v], old_normals[i], now[i]);
    for (std::size_t c = 0; c < mesh.corners.size(); ++c) {
        const std::uint32_t i = skin.place[mesh.corners[c]];
        if (now[i] == old_normals[i]) continue;
        if (!mesh.corner_normals.empty()) mesh.corner_normals[c] = turned(mesh.corner_normals[c], old_normals[i], now[i]);
        if (!mesh.corner_tangents.empty()) {
            fbx::Double4& t = mesh.corner_tangents[c];
            const D3 q = turned({t[0], t[1], t[2]}, old_normals[i], now[i]);
            t = {q[0], q[1], q[2], t[3]};
        }
    }
}

EditReport smooth_region(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<double>& shares, const SmoothOptions& o) {
    if (shares.size() != mesh.positions.size()) throw std::invalid_argument("a share is needed for every vertex");
    const fbx::Mesh before = mesh;
    EditReport report;
    std::vector<D3> at(skin.size());
    std::vector<std::uint8_t> free(skin.size());
    std::vector<double> share(skin.size(), 1);
    for (std::size_t v = 0; v < shares.size(); ++v) share[skin.place[v]] = std::min(share[skin.place[v]], shares[v]);
    std::vector<std::uint32_t> on;
    for (std::uint32_t i = 0; i < skin.size(); ++i) {
        at[i] = mesh.positions[skin.vertex[i]];
        if (share[i] > 0 && skin.start[i + 1] > skin.start[i]) free[i] = 1, on.push_back(i);
    }
    const std::vector<D3> old = at, old_normals = smooth_normals(mesh, skin);
    if (o.length > 0) {
        if (o.plate) throw std::invalid_argument("a length and a plate are two ways: give one of them");
        const std::vector<D3> ways = bending_ways(mesh, skin, free, o, report.length);
        for (const std::uint32_t i : on)
            if (ways[i] != D3{}) at[i] = add(old[i], mul(ways[i], share[i]));
    } else if (o.plate) {
        Plate(skin, at, free).lay();
        for (const std::uint32_t i : on)
            if (share[i] < 1) at[i] = add(old[i], mul(sub(at[i], old[i]), share[i]));
    } else {
        std::vector<D3> step(on.size());
        const auto go = [&](double factor) {
            for (std::size_t k = 0; k < on.size(); ++k) {
                const std::uint32_t i = on[k], s = skin.start[i], e = skin.start[i + 1];
                D3 mean{};
                for (std::uint32_t j = s; j < e; ++j) mean = add(mean, at[skin.next[j]]);
                step[k] = mul(sub(mul(mean, 1.0 / (e - s)), at[i]), factor * share[i]);
            }
            for (std::size_t k = 0; k < on.size(); ++k) at[on[k]] = add(at[on[k]], step[k]);
        };
        for (std::uint32_t r = 0; r < o.rounds; ++r) {
            go(o.factor);
            if (o.back > 0) go(-o.back);
        }
    }
    for (const std::uint32_t i : on) {
        D3 way = sub(at[i], old[i]);
        if (o.along_normal) way = mul(old_normals[i], dot(way, old_normals[i]));
        if (const double n = length(way); o.limit > 0 && n > o.limit) way = mul(way, o.limit / n);
        if (o.along_normal || o.limit > 0) at[i] = add(old[i], way);
        for (const double c : at[i])
            if (!std::isfinite(c)) throw std::invalid_argument("the rounds do not settle: a smaller factor, or a smaller way back");
    }
    for (std::size_t v = 0; v < mesh.positions.size(); ++v) {
        const std::uint32_t i = skin.place[v];
        if (!free[i]) continue;
        mesh.positions[v] = at[i];
        ++report.in_region;
        report.way.push_back(length(sub(at[i], old[i])));
        report.moved += at[i] != old[i];
    }
    if (report.moved) turn_normals(mesh, skin, old_normals);
    report.turned_faces = count_turned_faces(before, mesh);
    report.volume_before = signed_volume(before), report.volume_after = signed_volume(mesh);
    return report;
}

} // namespace uzasset
