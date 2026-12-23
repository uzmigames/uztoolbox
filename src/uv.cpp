#include "uzasset/inspection.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <map>
#include <stdexcept>

namespace uzasset {
namespace {

bool finite(double v) { return std::isfinite(v); }

double checked(double value, const char* quantity) {
    if (!finite(value)) throw std::invalid_argument(std::string("non-finite derived ") + quantity);
    return value;
}

void require_positive(double v, const char* name) {
    if (!finite(v) || !(v > 0.0)) {
        throw std::invalid_argument(std::string("option must be positive and finite: ") + name);
    }
}

void validate(const Mesh& mesh, const InspectionOptions& o) {
    if (o.texture_width == 0) throw std::invalid_argument("option must be positive: texture_width");
    if (o.texture_height == 0) throw std::invalid_argument("option must be positive: texture_height");
    require_positive(o.density_floor_px_cm, "density_floor_px_cm");
    require_positive(o.uv_area_epsilon, "uv_area_epsilon");
    require_positive(o.geometry_area_epsilon_m2, "geometry_area_epsilon_m2");
    require_positive(o.tile_epsilon, "tile_epsilon");
    if (o.max_overlap_candidates == 0) {
        throw std::invalid_argument("option must be positive: max_overlap_candidates");
    }
    if (mesh.triangles.empty()) throw std::invalid_argument("mesh has no triangles");
    for (std::size_t i = 0; i < mesh.triangles.size(); ++i) {
        const Triangle& t = mesh.triangles[i];
        for (const Vec3& p : t.positions) {
            if (!finite(p.x) || !finite(p.y) || !finite(p.z)) {
                throw std::invalid_argument("non-finite position in triangle " + std::to_string(i));
            }
        }
        if (t.uv) {
            for (const Vec2& q : *t.uv) {
                if (!finite(q.x) || !finite(q.y)) {
                    throw std::invalid_argument("non-finite UV in triangle " + std::to_string(i));
                }
            }
        }
    }
}

double physical_area(const std::array<Vec3, 3>& p) {
    const double ax = p[1].x - p[0].x, ay = p[1].y - p[0].y, az = p[1].z - p[0].z;
    const double bx = p[2].x - p[0].x, by = p[2].y - p[0].y, bz = p[2].z - p[0].z;
    const double cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
    return std::hypot(cx, cy, cz) / 2.0;
}

double cross2(const Vec2& o, const Vec2& a, const Vec2& b) {
    return checked((a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x), "UV cross product");
}

double signed_area(const std::array<Vec2, 3>& uv) { return cross2(uv[0], uv[1], uv[2]) / 2.0; }

// Integer UDIM tile of the centroid, or nullopt when outside u 0..9, v >= 0 or beyond int range.
std::optional<int> tile_of(double cu, double cv, int& tu, int& tv) {
    checked(cu, "UV centroid");
    checked(cv, "UV centroid");
    const double fu = std::floor(cu), fv = std::floor(cv);
    constexpr double max_tv = static_cast<double>((INT_MAX - 1010) / 10);
    if (fu < 0.0 || fu > 9.0 || fv < 0.0 || fv > max_tv) return std::nullopt;
    tu = static_cast<int>(fu);
    tv = static_cast<int>(fv);
    return 1001 + tu + 10 * tv;
}

using Poly = std::vector<Vec2>;

double polygon_area(const Poly& poly) {
    double s = 0.0;
    for (std::size_t i = 0; i < poly.size(); ++i) {
        const Vec2& a = poly[i];
        const Vec2& b = poly[(i + 1) % poly.size()];
        s = checked(s + a.x * b.y - a.y * b.x, "intersection area sum");
    }
    return std::abs(s) / 2.0;
}

// Area of intersection of two non-degenerate triangles by Sutherland-Hodgman clipping.
// Both are reoriented counter-clockwise and translated to the first triangle's first vertex.
double intersection_area(const std::array<Vec2, 3>& a_in, const std::array<Vec2, 3>& b_in) {
    const Vec2 origin = a_in[0];
    auto local = [&](const std::array<Vec2, 3>& t) {
        std::array<Vec2, 3> r{};
        for (int k = 0; k < 3; ++k) r[k] = {t[k].x - origin.x, t[k].y - origin.y};
        if (cross2(r[0], r[1], r[2]) < 0.0) std::swap(r[1], r[2]);
        return r;
    };
    const std::array<Vec2, 3> a = local(a_in);
    const std::array<Vec2, 3> b = local(b_in);
    Poly poly(a.begin(), a.end());
    for (int e = 0; e < 3 && !poly.empty(); ++e) {
        const Vec2& e0 = b[e];
        const Vec2& e1 = b[(e + 1) % 3];
        Poly out;
        for (std::size_t i = 0; i < poly.size(); ++i) {
            const Vec2& p = poly[i];
            const Vec2& q = poly[(i + 1) % poly.size()];
            const double dp = cross2(e0, e1, p);
            const double dq = cross2(e0, e1, q);
            const bool p_in = dp >= 0.0, q_in = dq >= 0.0;
            if (p_in != q_in) {
                const double t = checked(dp / checked(dp - dq, "clip denominator"), "clip fraction");
                out.push_back({checked(p.x + (q.x - p.x) * t, "clip U"),
                               checked(p.y + (q.y - p.y) * t, "clip V")});
            }
            if (q_in) out.push_back(q);
        }
        poly = std::move(out);
    }
    return poly.size() < 3 ? 0.0 : polygon_area(poly);
}

struct Box {
    double min_u, max_u, min_v, max_v;
    std::size_t index;
};

} // namespace

InspectionReport inspect_uv(const Mesh& mesh, const InspectionOptions& options) {
    validate(mesh, options);
    InspectionReport report;
    report.faces.reserve(mesh.triangles.size());
    const double texels = static_cast<double>(options.texture_width) *
                          static_cast<double>(options.texture_height);
    std::map<std::uint32_t, std::vector<Box>> domains;

    for (std::size_t i = 0; i < mesh.triangles.size(); ++i) {
        const Triangle& t = mesh.triangles[i];
        FaceDiagnostic face;
        face.triangle = i;
        face.material_domain = t.material_domain;
        face.area_m2 = physical_area(t.positions);
        if (!finite(face.area_m2)) {
            throw std::invalid_argument("non-finite physical area in triangle " + std::to_string(i));
        }
        report.total_area_m2 = checked(report.total_area_m2 + face.area_m2, "total physical area");
        const bool geometry_ok = face.area_m2 > options.geometry_area_epsilon_m2;
        if (!geometry_ok) face.issues.emplace_back("degenerate_geometry");

        if (!t.uv) {
            face.issues.emplace_back("missing_uv");
            report.faces.push_back(std::move(face));
            continue;
        }
        const std::array<Vec2, 3>& uv = *t.uv;
        const double s = signed_area(uv);
        if (!finite(s)) throw std::invalid_argument("non-finite UV area in triangle " + std::to_string(i));
        face.signed_uv_area = s;
        const bool uv_ok = std::abs(s) > options.uv_area_epsilon;
        if (!uv_ok) {
            face.issues.emplace_back("degenerate_uv");
        } else if (s < -options.uv_area_epsilon) {
            face.issues.emplace_back("flipped_uv");
        }

        const double cu = uv[0].x / 3.0 + uv[1].x / 3.0 + uv[2].x / 3.0;
        const double cv = uv[0].y / 3.0 + uv[1].y / 3.0 + uv[2].y / 3.0;
        int tu = 0, tv = 0;
        face.udim = tile_of(cu, cv, tu, tv);
        if (!face.udim) {
            face.issues.emplace_back("invalid_tile");
        } else {
            const double e = options.tile_epsilon;
            bool inside = true;
            for (const Vec2& q : uv) {
                if (q.x < tu - e || q.x > tu + 1.0 + e || q.y < tv - e || q.y > tv + 1.0 + e) inside = false;
            }
            if (!inside) face.issues.emplace_back("tile_straddle");
        }

        if (geometry_ok && uv_ok) {
            // Factor square roots before multiplication to avoid overflowing UV area * texels.
            const double density = checked((std::sqrt(std::abs(s)) / std::sqrt(face.area_m2)) *
                                           (std::sqrt(texels) / 100.0), "texel density");
            face.density_px_cm = density;
            report.density_evaluated_area_m2 = checked(report.density_evaluated_area_m2 + face.area_m2,
                                                     "density evaluated area");
            if (density < options.density_floor_px_cm) {
                face.issues.emplace_back("under_density_floor");
                report.under_floor_area_m2 = checked(report.under_floor_area_m2 + face.area_m2,
                                                    "under-floor area");
            }
            if (!report.minimum_density_px_cm || density < *report.minimum_density_px_cm) {
                report.minimum_density_px_cm = density;
            }
        }
        if (uv_ok) {
            // Global UV space per material domain: tile-straddling faces still meet their neighbours.
            Box box{uv[0].x, uv[0].x, uv[0].y, uv[0].y, i};
            for (const Vec2& q : uv) {
                box.min_u = std::min(box.min_u, q.x);
                box.max_u = std::max(box.max_u, q.x);
                box.min_v = std::min(box.min_v, q.y);
                box.max_v = std::max(box.max_v, q.y);
            }
            domains[t.material_domain].push_back(box);
        }
        report.faces.push_back(std::move(face));
    }

    for (auto& [domain, boxes] : domains) {
        if (!report.overlap_complete) break;
        std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) {
            return a.min_u != b.min_u ? a.min_u < b.min_u : a.index < b.index;
        });
        for (std::size_t i = 0; i < boxes.size() && report.overlap_complete; ++i) {
            for (std::size_t j = i + 1; j < boxes.size() && boxes[j].min_u <= boxes[i].max_u; ++j) {
                if (report.overlap_candidates >= options.max_overlap_candidates) {
                    report.overlap_complete = false;
                    break;
                }
                ++report.overlap_candidates;
                if (boxes[j].min_v > boxes[i].max_v || boxes[j].max_v < boxes[i].min_v) continue;
                const std::size_t first = std::min(boxes[i].index, boxes[j].index);
                const std::size_t second = std::max(boxes[i].index, boxes[j].index);
                const double area = checked(intersection_area(*mesh.triangles[first].uv,
                                                             *mesh.triangles[second].uv), "overlap area");
                if (area > options.uv_area_epsilon) report.overlaps.push_back({first, second, area});
            }
        }
    }
    std::sort(report.overlaps.begin(), report.overlaps.end(), [](const Overlap& a, const Overlap& b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
    });
    return report;
}

} // namespace uzasset
