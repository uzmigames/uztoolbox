#include "uzasset/rom.hpp"

#include <nlohmann/json.hpp>
#include <spng.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace uzasset::rig {
namespace {

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double norm(Vec3 a) { return std::sqrt(dot(a, a)); }
bool finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
bool finite(const Quat& q) { return std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z); }

Vec3 transform(const Mat4& m, Vec3 p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

Vec3 rotate(const Mat4& m, Vec3 p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z, m[4] * p.x + m[5] * p.y + m[6] * p.z, m[8] * p.x + m[9] * p.y + m[10] * p.z};
}

Mat4 matmul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += a[i * 4 + k] * b[k * 4 + j];
            r[i * 4 + j] = s;
        }
    return r;
}

Mat4 rigid_inverse(const Mat4& m) {
    Mat4 r = kIdentity;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[i * 4 + j] = m[j * 4 + i];
    const Vec3 t{m[3], m[7], m[11]};
    const Vec3 it = rotate(r, t);
    r[3] = -it.x;
    r[7] = -it.y;
    r[11] = -it.z;
    return r;
}

Mat4 translation(Vec3 t) {
    Mat4 m = kIdentity;
    m[3] = t.x;
    m[7] = t.y;
    m[11] = t.z;
    return m;
}

double quat_norm(const Quat& q) { return std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z); }

bool quat_is_identity(const Quat& q) { return (q.w == 1.0 || q.w == -1.0) && q.x == 0.0 && q.y == 0.0 && q.z == 0.0; }

Mat4 quat_matrix(Quat q) {
    const double n = quat_norm(q);
    q = {q.w / n, q.x / n, q.y / n, q.z / n};
    const double xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const double xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z, wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    return {1 - 2 * (yy + zz), 2 * (xy - wz),     2 * (xz + wy),     0,
            2 * (xy + wz),     1 - 2 * (xx + zz), 2 * (yz - wx),     0,
            2 * (xz - wy),     2 * (yz + wx),     1 - 2 * (xx + yy), 0,
            0,                 0,                 0,                 1};
}

const char* space_name(RotationSpace s) { return s == RotationSpace::local ? "local" : "armature"; }

void require_valid_skeleton(const Skeleton& skeleton) {
    SkeletonValidationOptions vo;
    vo.check_mirror = false;
    const auto issues = validate_skeleton(skeleton, vo);
    if (!issues.empty())
        throw std::invalid_argument("rom: invalid skeleton (" + issues.front().code + " " + issues.front().detail + ")");
}

void check_weights(const VertexWeights& weights, std::size_t vertices, std::size_t bones) {
    if (weights.size() != vertices) throw std::invalid_argument("rom: weights need one entry per vertex");
    for (std::size_t v = 0; v < weights.size(); ++v) {
        double sum = 0.0;
        for (const Influence& in : weights[v]) {
            if (in.bone < 0 || static_cast<std::size_t>(in.bone) >= bones)
                throw std::invalid_argument("rom: vertex " + std::to_string(v) + " names a missing bone");
            if (!std::isfinite(in.weight) || in.weight < 0.0)
                throw std::invalid_argument("rom: vertex " + std::to_string(v) + " has a negative or nonfinite weight");
            sum += in.weight;
        }
        if (std::abs(sum - 1.0) > 1e-6)
            throw std::invalid_argument("rom: vertex " + std::to_string(v) + " weights sum to " + std::to_string(sum));
    }
}

// Bone with the largest weight on a vertex (ties to the lower index).
int dominant_bone(const std::vector<Influence>& w) {
    int best = -1;
    double bw = -1.0;
    for (const Influence& in : w)
        if (in.weight > bw || (in.weight == bw && in.bone < best)) bw = in.weight, best = in.bone;
    return best;
}

// Bone with the largest summed weight over several vertices (ties to the lower index).
int combined_bone(const VertexWeights& weights, std::initializer_list<std::uint32_t> vertices) {
    std::map<int, double> sum;
    for (std::uint32_t v : vertices)
        for (const Influence& in : weights[v]) sum[in.bone] += in.weight;
    int best = -1;
    double bw = -1.0;
    for (const auto& [b, w] : sum)
        if (w > bw) bw = w, best = b;  // map order: ties keep the lower index
    return best;
}

double nearest_rank(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 1.0;
    const auto n = static_cast<double>(sorted.size());
    const auto k = static_cast<std::size_t>(std::clamp(std::ceil(p * n), 1.0, n)) - 1;
    return sorted[k];
}

struct Box {
    Vec3 lo, hi;
};

using Tri = std::array<Vec3, 3>;

} // namespace

// ---- quaternions ----

Quat quat_multiply(const Quat& a, const Quat& b) {
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

Quat quat_from_euler_xyz_deg(double x_deg, double y_deg, double z_deg) {
    constexpr double k = std::numbers::pi / 360.0;  // half angle in radians
    const Quat qx{std::cos(x_deg * k), std::sin(x_deg * k), 0.0, 0.0};
    const Quat qy{std::cos(y_deg * k), 0.0, std::sin(y_deg * k), 0.0};
    const Quat qz{std::cos(z_deg * k), 0.0, 0.0, std::sin(z_deg * k)};
    return quat_multiply(qz, quat_multiply(qy, qx));
}

bool operator==(const Quat& a, const Quat& b) { return a.w == b.w && a.x == b.x && a.y == b.y && a.z == b.z; }
bool operator==(const BoneRotation& a, const BoneRotation& b) {
    return a.bone == b.bone && a.space == b.space && a.rotation == b.rotation && a.euler_xyz_deg == b.euler_xyz_deg;
}
bool operator==(const Pose& a, const Pose& b) { return a.name == b.name && a.rotations == b.rotations; }
bool operator==(const PoseSet& a, const PoseSet& b) {
    return a.archetype == b.archetype && a.required == b.required && a.poses == b.poses;
}

// ---- JSON ----

std::string pose_set_to_json(const PoseSet& set) {
    nlohmann::ordered_json poses = nlohmann::ordered_json::array();
    for (const Pose& p : set.poses) {
        nlohmann::ordered_json rots = nlohmann::ordered_json::array();
        for (const BoneRotation& r : p.rotations) {
            nlohmann::ordered_json j;
            j["bone"] = r.bone;
            j["space"] = space_name(r.space);
            if (r.euler_xyz_deg) {
                const auto& e = *r.euler_xyz_deg;
                if (!std::isfinite(e[0]) || !std::isfinite(e[1]) || !std::isfinite(e[2]))
                    throw std::invalid_argument("rom: nonfinite Euler angles in pose " + p.name);
                j["euler_xyz_deg"] = e;
            } else {
                if (!finite(r.rotation)) throw std::invalid_argument("rom: nonfinite quaternion in pose " + p.name);
                j["quaternion"] = {r.rotation.w, r.rotation.x, r.rotation.y, r.rotation.z};
            }
            rots.push_back(std::move(j));
        }
        nlohmann::ordered_json jp;
        jp["name"] = p.name;
        jp["rotations"] = std::move(rots);
        poses.push_back(std::move(jp));
    }
    nlohmann::ordered_json doc;
    doc["schema"] = "uzasset.rom/1";
    doc["archetype"] = set.archetype;
    doc["euler_convention"] = "XYZ degrees, X applied first about fixed axes (R = Rz Ry Rx)";
    doc["quaternion_layout"] = "w x y z";
    doc["required"] = set.required;
    doc["poses"] = std::move(poses);
    return doc.dump(2);
}

PoseSet pose_set_from_json(std::string_view text) {
    nlohmann::json doc;
    try {
        doc = nlohmann::json::parse(text);
    } catch (const nlohmann::json::exception& e) {
        throw std::invalid_argument(std::string("rom: pose JSON parse error: ") + e.what());
    }
    const auto fail = [](const std::string& what) { throw std::invalid_argument("rom: pose JSON " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != "uzasset.rom/1") fail("schema must be uzasset.rom/1");
    const auto string_of = [&](const nlohmann::json& v, const std::string& where) {
        if (!v.is_string()) fail(where + " must be a string");
        return v.get<std::string>();
    };
    const auto numbers = [&](const nlohmann::json& v, std::size_t n, const std::string& where) {
        if (!v.is_array() || v.size() != n) fail(where + " must be " + std::to_string(n) + " numbers");
        std::vector<double> out;
        for (const auto& x : v) {
            if (!x.is_number()) fail(where + " must be numbers");
            out.push_back(x.get<double>());
        }
        return out;
    };
    PoseSet set;
    if (!doc.contains("archetype")) fail("needs an archetype");
    set.archetype = string_of(doc["archetype"], "archetype");
    if (!doc.contains("required") || !doc["required"].is_array()) fail("needs a required array");
    for (std::size_t i = 0; i < doc["required"].size(); ++i)
        set.required.push_back(string_of(doc["required"][i], "required[" + std::to_string(i) + "]"));
    if (!doc.contains("poses") || !doc["poses"].is_array()) fail("needs a poses array");
    for (std::size_t i = 0; i < doc["poses"].size(); ++i) {
        const auto& jp = doc["poses"][i];
        const std::string where = "poses[" + std::to_string(i) + "]";
        if (!jp.is_object() || !jp.contains("name") || !jp.contains("rotations") || !jp["rotations"].is_array())
            fail(where + " needs a name and a rotations array");
        Pose p;
        p.name = string_of(jp["name"], where + ".name");
        for (std::size_t k = 0; k < jp["rotations"].size(); ++k) {
            const auto& jr = jp["rotations"][k];
            const std::string w = where + ".rotations[" + std::to_string(k) + "]";
            if (!jr.is_object() || !jr.contains("bone") || !jr.contains("space")) fail(w + " needs bone and space");
            BoneRotation r;
            r.bone = string_of(jr["bone"], w + ".bone");
            const std::string space = string_of(jr["space"], w + ".space");
            if (space == "local") r.space = RotationSpace::local;
            else if (space == "armature") r.space = RotationSpace::armature;
            else fail(w + ".space must be local or armature");
            const bool has_euler = jr.contains("euler_xyz_deg"), has_quat = jr.contains("quaternion");
            if (has_euler == has_quat) fail(w + " needs exactly one of euler_xyz_deg and quaternion");
            if (has_euler) {
                const auto e = numbers(jr["euler_xyz_deg"], 3, w + ".euler_xyz_deg");
                r.euler_xyz_deg = std::array<double, 3>{e[0], e[1], e[2]};
                r.rotation = quat_from_euler_xyz_deg(e[0], e[1], e[2]);
            } else {
                const auto q = numbers(jr["quaternion"], 4, w + ".quaternion");
                r.rotation = {q[0], q[1], q[2], q[3]};
            }
            p.rotations.push_back(std::move(r));
        }
        set.poses.push_back(std::move(p));
    }
    return set;
}

// ---- inventory ----

PoseSet archetype_pose_set(std::string_view archetype) {
    if (archetype != "quadruped") throw std::invalid_argument("rom: no pose inventory for archetype " + std::string(archetype));
    // quadruped_rom_blender.py POSES: world-axis rotations about each bone's posed head, its 'X' axis being -X.
    const auto r = [](std::string bone, char axis, double deg) {
        BoneRotation b;
        b.bone = std::move(bone);
        b.space = RotationSpace::armature;
        std::array<double, 3> e{0.0, 0.0, 0.0};
        if (axis == 'X') e[0] = -deg;
        else if (axis == 'Y') e[1] = deg;
        else e[2] = deg;
        b.euler_xyz_deg = e;
        b.rotation = quat_from_euler_xyz_deg(e[0], e[1], e[2]);
        return b;
    };
    PoseSet s;
    s.archetype = "quadruped";
    const auto pose = [&](std::string name, std::vector<BoneRotation> rots) {
        s.required.push_back(name);
        s.poses.push_back({std::move(name), std::move(rots)});
    };
    pose("rest", {});
    pose("neck_down", {r("neck_02", 'X', -15), r("neck_03", 'X', -20), r("head", 'X', -20)});
    pose("head_turn", {r("neck_02", 'Z', 12), r("neck_03", 'Z', 12), r("head", 'Z', 12)});
    pose("jaw_ears", {r("jaw", 'X', -12), r("ear_l", 'Y', 20), r("ear_r", 'Y', -20)});
    pose("fore_step", {r("forearm_l", 'X', 25), r("cannon_front_l", 'X', -70), r("pastern_front_l", 'X', 20)});
    pose("fore_flex_both", {r("cannon_front_l", 'X', -80), r("cannon_front_r", 'X', -80)});
    pose("hind_step", {r("thigh_l", 'X', 20), r("cannon_back_l", 'X', 40), r("pastern_back_l", 'X', -25)});
    pose("rear", {r("pelvis", 'X', -15), r("forearm_l", 'X', 35), r("forearm_r", 'X', 35), r("cannon_front_l", 'X', -70),
                  r("cannon_front_r", 'X', -70)});
    // tail_01 turns 10 degrees about Z, then its 'X' -15 (+15 about +X): one composed quaternion
    BoneRotation tail01;
    tail01.bone = "tail_01";
    tail01.space = RotationSpace::armature;
    tail01.rotation = quat_multiply(quat_from_euler_xyz_deg(15, 0, 0), quat_from_euler_xyz_deg(0, 0, 10));
    pose("tail_swing", {tail01, r("tail_02", 'Z', 10), r("tail_03", 'Z', 10)});
    pose("gallop_reach", {r("forearm_l", 'X', 30), r("forearm_r", 'X', 30), r("thigh_l", 'X', -25), r("thigh_r", 'X', -25)});
    return s;
}

// ---- validation and skinning ----

std::vector<PoseIssue> validate_pose_set(const PoseSet& set, const Skeleton& skeleton, double unit_tolerance) {
    std::vector<PoseIssue> out;
    std::unordered_map<std::string, int> bones;
    for (std::size_t i = 0; i < skeleton.bones.size(); ++i) bones.emplace(skeleton.bones[i].name, static_cast<int>(i));
    std::set<std::string> seen;
    for (const Pose& p : set.poses) {
        if (p.name.empty()) out.push_back({p.name, "empty_pose_name", ""});
        else if (!seen.insert(p.name).second) out.push_back({p.name, "duplicate_pose", p.name});
        std::set<std::string> used;
        for (const BoneRotation& r : p.rotations) {
            if (!bones.contains(r.bone)) out.push_back({p.name, "unknown_bone", r.bone});
            if (!used.insert(r.bone).second) out.push_back({p.name, "duplicate_bone", r.bone});
            const bool euler_ok = !r.euler_xyz_deg || std::all_of(r.euler_xyz_deg->begin(), r.euler_xyz_deg->end(),
                                                                  [](double v) { return std::isfinite(v); });
            if (!finite(r.rotation) || !euler_ok) {
                out.push_back({p.name, "nonfinite", r.bone});
                continue;
            }
            const double n = quat_norm(r.rotation);
            if (std::abs(n - 1.0) > unit_tolerance)
                out.push_back({p.name, "nonunit_quaternion", r.bone + " |q| = " + std::to_string(n)});
        }
    }
    return out;
}

std::vector<Mat4> pose_skinning_matrices(const Skeleton& skeleton, const Pose& pose) {
    require_valid_skeleton(skeleton);
    const auto issues = validate_pose_set(PoseSet{"", {}, {pose}}, skeleton);
    if (!issues.empty()) throw std::invalid_argument("rom: pose " + pose.name + " has " + issues.front().code + " " + issues.front().detail);
    const std::size_t n = skeleton.bones.size();
    std::unordered_map<std::string, const BoneRotation*> rot;
    for (const BoneRotation& r : pose.rotations) rot.emplace(r.bone, &r);
    std::vector<std::size_t> depth(n, 0), order(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (int p = skeleton.bones[i].parent; p >= 0; p = skeleton.bones[static_cast<std::size_t>(p)].parent) ++depth[i];
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return depth[a] < depth[b]; });
    std::vector<Mat4> s(n, kIdentity);
    std::vector<bool> moved(n, false);
    for (std::size_t i : order) {
        const Bone& b = skeleton.bones[i];
        const bool parent_moved = b.parent >= 0 && moved[static_cast<std::size_t>(b.parent)];
        const Mat4& sp = b.parent >= 0 ? s[static_cast<std::size_t>(b.parent)] : kIdentity;
        const auto it = rot.find(b.name);
        if (it == rot.end() || quat_is_identity(it->second->rotation)) {
            s[i] = sp;  // follows the parent; exact identity while nothing above moved
            moved[i] = parent_moved;
            continue;
        }
        const Mat4 r = quat_matrix(it->second->rotation);
        if (it->second->space == RotationSpace::local) {
            const Mat4 c = matmul(matmul(b.bind, r), rigid_inverse(b.bind));  // the bone-frame rotation in armature space
            s[i] = parent_moved ? matmul(sp, c) : c;
        } else {
            const Vec3 h = parent_moved ? transform(sp, b.head) : b.head;
            const Mat4 a = matmul(matmul(translation(h), r), translation(mul(h, -1.0)));
            s[i] = parent_moved ? matmul(a, sp) : a;
        }
        moved[i] = true;
    }
    return s;
}

std::vector<Vec3> skin_positions(const std::vector<Vec3>& rest, const VertexWeights& weights, const std::vector<Mat4>& skinning) {
    check_weights(weights, rest.size(), skinning.size());
    std::vector<bool> identity(skinning.size());
    for (std::size_t b = 0; b < skinning.size(); ++b) identity[b] = skinning[b] == kIdentity;
    std::vector<Vec3> out(rest.size());
    for (std::size_t v = 0; v < rest.size(); ++v) {
        Vec3 d{};
        bool any = false;
        for (const Influence& in : weights[v]) {
            const auto b = static_cast<std::size_t>(in.bone);
            if (identity[b] || in.weight == 0.0) continue;
            d = add(d, mul(sub(transform(skinning[b], rest[v]), rest[v]), in.weight));
            any = true;
        }
        out[v] = any ? add(rest[v], d) : rest[v];
    }
    return out;
}

// ---- ROM run ----

RomReport run_rom(const IndexedMesh& mesh, const Skeleton& skeleton, const VertexWeights& weights,
                  const std::vector<std::string>& required, const PoseSet& set, const RomOptions& o) {
    require_valid_skeleton(skeleton);
    if (!(o.contact_tol_m > 0.0) || !std::isfinite(o.contact_tol_m) || !(o.joint_reach_m >= 0.0) ||
        !std::isfinite(o.joint_reach_m) || !(o.self_min_rest_gap_m >= 0.0) || !std::isfinite(o.self_min_rest_gap_m) ||
        !(o.inversion_angle_deg > 0.0 && o.inversion_angle_deg <= 180.0) || !(o.stretch_limit > 0.0) ||
        !std::isfinite(o.stretch_limit) || !(o.max_stretched_edge_fraction >= 0.0) || o.max_self_pair_tests == 0)
        throw std::invalid_argument("rom: invalid options");
    const std::size_t nv = mesh.positions.size(), nt = mesh.triangles.size(), nb = skeleton.bones.size();
    for (const Vec3& p : mesh.positions)
        if (!finite(p)) throw std::invalid_argument("rom: nonfinite vertex position");
    for (const auto& t : mesh.triangles)
        if (t[0] >= nv || t[1] >= nv || t[2] >= nv) throw std::invalid_argument("rom: triangle index out of range");
    check_weights(weights, nv, nb);

    RomReport rep;
    rep.archetype = set.archetype;
    for (const std::string& r : required)
        if (std::find(rep.required.begin(), rep.required.end(), r) == rep.required.end()) rep.required.push_back(r);
    rep.issues = validate_pose_set(set, skeleton);
    std::set<std::string> invalid;
    for (const PoseIssue& i : rep.issues) invalid.insert(i.pose);
    rep.invalid.assign(invalid.begin(), invalid.end());
    std::set<std::string> present;
    for (const Pose& p : set.poses) present.insert(p.name);
    for (const std::string& r : rep.required)
        if (!present.contains(r)) rep.missing.push_back(r);

    // ---- rest-pose data shared by every pose ----
    const auto& rest = mesh.positions;
    std::vector<int> dom(nv);
    for (std::size_t v = 0; v < nv; ++v) dom[v] = dominant_bone(weights[v]);
    std::vector<int> tri_bone(nt);
    std::vector<Vec3> rest_normal(nt), rest_centroid(nt);
    const auto corners = [&](const std::vector<Vec3>& pts, std::size_t t) {
        const auto& tri = mesh.triangles[t];
        return Tri{pts[tri[0]], pts[tri[1]], pts[tri[2]]};
    };
    for (std::size_t t = 0; t < nt; ++t) {
        const auto& tri = mesh.triangles[t];
        tri_bone[t] = combined_bone(weights, {tri[0], tri[1], tri[2]});
        const Tri c = corners(rest, t);
        rest_normal[t] = cross(sub(c[1], c[0]), sub(c[2], c[0]));
        rest_centroid[t] = mul(add(add(c[0], c[1]), c[2]), 1.0 / 3.0);
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    for (const auto& t : mesh.triangles)
        for (int k = 0; k < 3; ++k) {
            std::uint32_t a = t[k], b = t[(k + 1) % 3];
            if (a == b) continue;
            if (a > b) std::swap(a, b);
            edges.emplace_back(a, b);
        }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    std::vector<int> edge_bone(edges.size());
    std::vector<double> rest_len(edges.size());
    std::map<std::pair<int, int>, std::vector<Vec3>> border;  // label border points per bone pair (lower index first)
    for (std::size_t e = 0; e < edges.size(); ++e) {
        const auto [a, b] = edges[e];
        edge_bone[e] = combined_bone(weights, {a, b});
        rest_len[e] = norm(sub(rest[a], rest[b]));
        if (dom[a] != dom[b]) {
            auto& pts = border[std::minmax(dom[a], dom[b])];
            pts.push_back(rest[a]);
            pts.push_back(rest[b]);
        }
    }
    const auto related = [&](int a, int b) {
        return (a >= 0 && skeleton.bones[static_cast<std::size_t>(a)].parent == b) ||
               (b >= 0 && skeleton.bones[static_cast<std::size_t>(b)].parent == a);
    };
    // in_joint of quadruped_rom_blender.py: the same bone, or parent and child with both triangles near their border
    const auto in_joint = [&](std::size_t ta, std::size_t tb) {
        const int ga = tri_bone[ta], gb = tri_bone[tb];
        if (ga == gb) return true;
        if (!related(ga, gb)) return false;
        const auto it = border.find(std::minmax(ga, gb));
        if (it == border.end()) return false;
        const auto nearest = [&](Vec3 c) {
            double best = std::numeric_limits<double>::infinity();
            for (const Vec3& p : it->second) best = std::min(best, norm(sub(p, c)));
            return best;
        };
        return std::max(nearest(rest_centroid[ta]), nearest(rest_centroid[tb])) < o.joint_reach_m;
    };
    const double inversion_cos = std::cos(o.inversion_angle_deg * std::numbers::pi / 180.0);

    for (const Pose& pose : set.poses) {
        if (invalid.contains(pose.name)) continue;
        const std::vector<Mat4> s = pose_skinning_matrices(skeleton, pose);
        const std::vector<Vec3> posed = skin_positions(rest, weights, s);
        PoseEvidence ev;
        ev.name = pose.name;
        for (std::size_t v = 0; v < nv; ++v) {
            const double d = norm(sub(posed[v], rest[v]));
            if (d > ev.max_displacement_m) ev.max_displacement_m = d, ev.max_displacement_vertex = static_cast<std::uint32_t>(v);
        }

        // inversions: normal turned beyond the threshold from the rigid turn of the triangle's bone
        for (std::size_t t = 0; t < nt; ++t) {
            const Tri c = corners(posed, t);
            const Vec3 n1 = cross(sub(c[1], c[0]), sub(c[2], c[0]));
            const Vec3 n0 = tri_bone[t] >= 0 ? rotate(s[static_cast<std::size_t>(tri_bone[t])], rest_normal[t]) : rest_normal[t];
            const double cosang = dot(n0, n1) / std::max(norm(n0) * norm(n1), 1e-12);
            if (cosang < inversion_cos) {
                ++ev.inverted_triangles;
                if (ev.inverted.size() < o.max_listed) ev.inverted.push_back(static_cast<std::uint32_t>(t));
            }
        }

        // stretch per bone
        std::vector<std::vector<double>> ratios(nb);
        for (std::size_t e = 0; e < edges.size(); ++e) {
            const double r = norm(sub(posed[edges[e].first], posed[edges[e].second])) / std::max(rest_len[e], 1e-9);
            if (std::abs(r - 1.0) > o.stretch_limit) ++ev.stretched_edges;
            if (edge_bone[e] >= 0) ratios[static_cast<std::size_t>(edge_bone[e])].push_back(r);
        }
        ev.stretched_edge_fraction = edges.empty() ? 0.0 : static_cast<double>(ev.stretched_edges) / static_cast<double>(edges.size());
        for (std::size_t b = 0; b < nb; ++b) {
            if (!skeleton.bones[b].deform) continue;
            auto& r = ratios[b];
            std::sort(r.begin(), r.end());
            BoneStretch bs;
            bs.bone = static_cast<int>(b);
            bs.name = skeleton.bones[b].name;
            bs.edges = r.size();
            if (!r.empty()) {
                bs.min_ratio = r.front();
                bs.max_ratio = r.back();
                bs.p01 = nearest_rank(r, 0.01);
                bs.p50 = nearest_rank(r, 0.50);
                bs.p99 = nearest_rank(r, 0.99);
                const auto over = std::count_if(r.begin(), r.end(), [&](double x) { return std::abs(x - 1.0) > o.stretch_limit; });
                bs.stretched_fraction = static_cast<double>(over) / static_cast<double>(r.size());
            }
            ev.stretch.push_back(std::move(bs));
        }

        // contacts and self-intersections: one sweep over posed boxes padded by half the contact tolerance
        std::vector<Box> box(nt);
        std::vector<std::uint32_t> order(nt);
        for (std::size_t t = 0; t < nt; ++t) {
            const Tri c = corners(posed, t);
            Box b{c[0], c[0]};
            for (const Vec3& p : c) {
                b.lo = {std::min(b.lo.x, p.x), std::min(b.lo.y, p.y), std::min(b.lo.z, p.z)};
                b.hi = {std::max(b.hi.x, p.x), std::max(b.hi.y, p.y), std::max(b.hi.z, p.z)};
            }
            const double pad = o.contact_tol_m * 0.5;
            b.lo = sub(b.lo, Vec3{pad, pad, pad});
            b.hi = add(b.hi, Vec3{pad, pad, pad});
            box[t] = b;
            order[t] = static_cast<std::uint32_t>(t);
        }
        std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
            return box[a].lo.x < box[b].lo.x || (box[a].lo.x == box[b].lo.x && a < b);
        });
        std::vector<std::uint32_t> active;
        for (std::size_t i = 0; i < nt && !ev.self_incomplete; ++i) {
            const std::uint32_t cur = order[i];
            active.erase(std::remove_if(active.begin(), active.end(), [&](std::uint32_t k) { return box[k].hi.x < box[cur].lo.x; }),
                         active.end());
            for (std::uint32_t other : active) {
                const Box &x = box[cur], &y = box[other];
                if (y.hi.y < x.lo.y || x.hi.y < y.lo.y || y.hi.z < x.lo.z || x.hi.z < y.lo.z) continue;
                const std::uint32_t ta = std::min(cur, other), tb = std::max(cur, other);
                const auto& A = mesh.triangles[ta];
                const auto& B = mesh.triangles[tb];
                bool shared = false;
                for (auto va : A)
                    for (auto vb : B) shared |= va == vb;
                if (shared) continue;  // neighbours touch by construction
                if (ev.self_pair_tests == o.max_self_pair_tests) {
                    ev.self_incomplete = true;
                    break;
                }
                ++ev.self_pair_tests;
                const double posed_d = triangle_distance(corners(posed, ta), corners(posed, tb));
                if (posed_d >= o.contact_tol_m) continue;
                const double rest_d = triangle_distance(corners(rest, ta), corners(rest, tb));
                const TrianglePair pair{ta, tb, tri_bone[ta], tri_bone[tb], posed_d, rest_d};
                const bool joint = in_joint(ta, tb);
                if (tri_bone[ta] != tri_bone[tb]) {
                    const Mat4& bone_a = tri_bone[ta] >= 0 ? s[static_cast<std::size_t>(tri_bone[ta])] : kIdentity;
                    if (repeats_rest_contact(rest_d, corners(rest, tb), corners(posed, tb), bone_a, o.contact_tol_m)) {
                        ++ev.repeated_rest_contacts;
                    } else if (joint) {
                        ++ev.joint_contacts;
                    } else {
                        ++ev.new_contacts;
                        if (ev.contact_pairs.size() < o.max_listed) ev.contact_pairs.push_back(pair);
                    }
                }
                if (posed_d == 0.0 && rest_d >= o.self_min_rest_gap_m) {
                    if (joint) {
                        ++ev.joint_intersections;
                    } else {
                        ++ev.self_intersections;
                        if (ev.intersection_pairs.size() < o.max_listed) ev.intersection_pairs.push_back(pair);
                    }
                }
            }
            active.push_back(cur);
        }
        std::sort(ev.contact_pairs.begin(), ev.contact_pairs.end(),
                  [](const TrianglePair& x, const TrianglePair& y) { return std::tie(x.a, x.b) < std::tie(y.a, y.b); });
        std::sort(ev.intersection_pairs.begin(), ev.intersection_pairs.end(),
                  [](const TrianglePair& x, const TrianglePair& y) { return std::tie(x.a, x.b) < std::tie(y.a, y.b); });

        if (ev.inverted_triangles > o.max_inverted_triangles) ev.failed_checks.push_back("inverted_triangles");
        if (ev.self_intersections > o.max_self_intersections) ev.failed_checks.push_back("self_intersections");
        if (ev.stretched_edge_fraction > o.max_stretched_edge_fraction) ev.failed_checks.push_back("stretched_edges");
        ev.status = ev.self_incomplete ? "incomplete" : ev.failed_checks.empty() ? "pass" : "fail";
        rep.executed.push_back(pose.name);
        if (std::find(rep.required.begin(), rep.required.end(), pose.name) == rep.required.end()) rep.extra.push_back(pose.name);
        rep.poses.push_back(std::move(ev));
    }

    bool incomplete = false, failed = false;
    for (const std::string& r : rep.required)
        if (std::find(rep.executed.begin(), rep.executed.end(), r) == rep.executed.end()) incomplete = true;
    for (const PoseEvidence& ev : rep.poses) {
        incomplete |= ev.status == "incomplete";
        failed |= ev.status == "fail";
    }
    rep.status = incomplete ? "incomplete" : failed ? "fail" : "pass";
    return rep;
}

std::string rom_report_to_json(const RomReport& r) {
    const auto pairs = [](const std::vector<TrianglePair>& v) {
        nlohmann::ordered_json a = nlohmann::ordered_json::array();
        for (const TrianglePair& p : v)
            a.push_back({{"a", p.a}, {"b", p.b}, {"bone_a", p.bone_a}, {"bone_b", p.bone_b},
                         {"posed_distance_m", p.posed_distance_m}, {"rest_distance_m", p.rest_distance_m}});
        return a;
    };
    nlohmann::ordered_json poses = nlohmann::ordered_json::array();
    for (const PoseEvidence& e : r.poses) {
        nlohmann::ordered_json stretch = nlohmann::ordered_json::array();
        for (const BoneStretch& b : e.stretch)
            stretch.push_back({{"bone", b.name}, {"edges", b.edges}, {"min", b.min_ratio}, {"p01", b.p01}, {"p50", b.p50},
                               {"p99", b.p99}, {"max", b.max_ratio}, {"stretched_fraction", b.stretched_fraction}});
        nlohmann::ordered_json j;
        j["name"] = e.name;
        j["status"] = e.status;
        j["failed_checks"] = e.failed_checks;
        j["max_displacement_m"] = e.max_displacement_m;
        j["max_displacement_vertex"] = e.max_displacement_vertex;
        j["new_contacts"] = e.new_contacts;
        j["joint_contacts"] = e.joint_contacts;
        j["repeated_rest_contacts"] = e.repeated_rest_contacts;
        j["contact_pairs"] = pairs(e.contact_pairs);
        j["self_intersections"] = e.self_intersections;
        j["joint_intersections"] = e.joint_intersections;
        j["self_pair_tests"] = e.self_pair_tests;
        j["self_incomplete"] = e.self_incomplete;
        j["intersection_pairs"] = pairs(e.intersection_pairs);
        j["inverted_triangles"] = e.inverted_triangles;
        j["inverted"] = e.inverted;
        j["stretched_edges"] = e.stretched_edges;
        j["stretched_edge_fraction"] = e.stretched_edge_fraction;
        j["stretch"] = std::move(stretch);
        poses.push_back(std::move(j));
    }
    nlohmann::ordered_json issues = nlohmann::ordered_json::array();
    for (const PoseIssue& i : r.issues) issues.push_back({{"pose", i.pose}, {"code", i.code}, {"detail", i.detail}});
    nlohmann::ordered_json doc;
    doc["schema"] = "uzasset.rom-report/1";
    doc["archetype"] = r.archetype;
    doc["status"] = r.status;
    doc["required"] = r.required;
    doc["executed"] = r.executed;
    doc["missing"] = r.missing;
    doc["invalid"] = r.invalid;
    doc["extra"] = r.extra;
    doc["issues"] = std::move(issues);
    doc["poses"] = std::move(poses);
    return doc.dump(2);
}


// ---- layer coverage and attachment follow ----

namespace {

// Vertices referenced by the triangles of one layer, ascending.
std::vector<std::uint32_t> layer_vertices(const IndexedMesh& mesh, const std::vector<int>& triangle_layer, int layer) {
    std::vector<std::uint8_t> used(mesh.positions.size(), 0);
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
        if (triangle_layer[t] == layer)
            for (std::uint32_t v : mesh.triangles[t]) used[v] = 1;
    std::vector<std::uint32_t> out;
    for (std::size_t v = 0; v < used.size(); ++v)
        if (used[v]) out.push_back(static_cast<std::uint32_t>(v));
    return out;
}

std::vector<std::uint32_t> layer_triangles(const std::vector<int>& triangle_layer, int layer) {
    std::vector<std::uint32_t> out;
    for (std::size_t t = 0; t < triangle_layer.size(); ++t)
        if (triangle_layer[t] == layer) out.push_back(static_cast<std::uint32_t>(t));
    return out;
}

// Signed side of p against the closest triangle: > 0 in front of its face normal.
double side_of(const IndexedMesh& mesh, const TriangleSearch::Hit& hit, Vec3 p) {
    const auto& tri = mesh.triangles[static_cast<std::size_t>(hit.triangle)];
    const Vec3 a = mesh.positions[tri[0]], b = mesh.positions[tri[1]], c = mesh.positions[tri[2]];
    return dot(sub(p, hit.point), cross(sub(b, a), sub(c, a)));
}

} // namespace

void validate_layers(const LayerDeclaration& layers, const IndexedMesh& mesh, const Skeleton& skeleton) {
    const auto fail = [](const std::string& what) { throw std::invalid_argument("rom: layers " + what); };
    const int nl = static_cast<int>(layers.names.size());
    if (layers.triangle_layer.size() != mesh.triangles.size()) fail("need one layer index per mesh triangle");
    std::vector<std::size_t> count(layers.names.size(), 0);
    for (int l : layers.triangle_layer) {
        if (l < -1 || l >= nl) fail("triangle layer index out of range");
        if (l >= 0) ++count[static_cast<std::size_t>(l)];
    }
    for (const CoverPair& c : layers.cover) {
        if (c.outer < 0 || c.outer >= nl || c.inner < 0 || c.inner >= nl) fail("cover names a missing layer");
        if (c.outer == c.inner) fail("cover needs two different layers");
        if (!(c.reach_m > 0.0) || !std::isfinite(c.reach_m)) fail("cover reach must be positive and finite");
        for (int l : {c.outer, c.inner})
            if (count[static_cast<std::size_t>(l)] == 0) fail("cover layer " + layers.names[static_cast<std::size_t>(l)] + " has no triangle");
    }
    for (const FollowDeclaration& f : layers.follow) {
        if (f.layer < 0 || f.layer >= nl) fail("follow names a missing layer");
        if (f.bone < 0 || static_cast<std::size_t>(f.bone) >= skeleton.bones.size()) fail("follow names a missing bone");
        if (f.kind != "equipment" && f.kind != "hair") fail("follow kind must be equipment or hair");
        if (f.kind == "hair" && f.vertices.empty()) fail("hair follow needs its root vertices listed");
        const auto in_layer = layer_vertices(mesh, layers.triangle_layer, f.layer);
        if (in_layer.empty()) fail("follow layer " + layers.names[static_cast<std::size_t>(f.layer)] + " has no triangle");
        for (std::uint32_t v : f.vertices)
            if (!std::binary_search(in_layer.begin(), in_layer.end(), v))
                fail("follow vertex " + std::to_string(v) + " is not a vertex of layer " + layers.names[static_cast<std::size_t>(f.layer)]);
    }
}

PoseCoverage measure_pose_coverage(const IndexedMesh& mesh, const std::vector<Vec3>& posed, const std::vector<Mat4>& skinning,
                                   const Skeleton& skeleton, const LayerDeclaration& layers, const std::string& pose_name,
                                   const CoverageOptions& o) {
    validate_layers(layers, mesh, skeleton);
    if (posed.size() != mesh.positions.size()) throw std::invalid_argument("rom: posed positions need one entry per vertex");
    if (skinning.size() != skeleton.bones.size()) throw std::invalid_argument("rom: skinning needs one matrix per bone");
    if (!(o.follow_tolerance_m >= 0.0) || !std::isfinite(o.follow_tolerance_m))
        throw std::invalid_argument("rom: invalid coverage options");
    PoseCoverage out;
    out.name = pose_name;
    IndexedMesh posed_mesh;
    posed_mesh.positions = posed;
    posed_mesh.triangles = mesh.triangles;
    for (const CoverPair& c : layers.cover) {
        CoverEvidence ev;
        ev.outer = layers.names[static_cast<std::size_t>(c.outer)];
        ev.inner = layers.names[static_cast<std::size_t>(c.inner)];
        const auto outer = layer_triangles(layers.triangle_layer, c.outer);
        const TriangleSearch rest_search(mesh, outer);
        const TriangleSearch pose_search(posed_mesh, outer);
        for (std::uint32_t v : layer_vertices(mesh, layers.triangle_layer, c.inner)) {
            const auto rest_hit = rest_search.closest(mesh.positions[v]);
            if (rest_hit.distance_m > c.reach_m || side_of(mesh, rest_hit, mesh.positions[v]) > 0.0) continue;
            ++ev.covered_rest;
            const auto hit = pose_search.closest(posed[v]);
            if (hit.distance_m > c.reach_m) {
                ++ev.uncovered;
            } else if (side_of(posed_mesh, hit, posed[v]) > 0.0) {
                ++ev.poke_through;
                ev.max_penetration_m = std::max(ev.max_penetration_m, hit.distance_m);
                if (ev.poke_through_vertices.size() < o.max_listed) ev.poke_through_vertices.push_back(v);
            } else {
                ++ev.still_covered;
                ev.min_clearance_m = std::min(ev.min_clearance_m, hit.distance_m);
            }
        }
        if (ev.poke_through > o.max_poke_through &&
            std::find(out.failed_checks.begin(), out.failed_checks.end(), "coverage_poke_through") == out.failed_checks.end())
            out.failed_checks.push_back("coverage_poke_through");
        out.cover.push_back(std::move(ev));
    }
    for (const FollowDeclaration& f : layers.follow) {
        FollowEvidence ev;
        ev.layer = layers.names[static_cast<std::size_t>(f.layer)];
        ev.bone = skeleton.bones[static_cast<std::size_t>(f.bone)].name;
        ev.kind = f.kind;
        const auto vertices = f.vertices.empty() ? layer_vertices(mesh, layers.triangle_layer, f.layer) : f.vertices;
        ev.vertices = vertices.size();
        for (std::uint32_t v : vertices) {
            const double d = norm(sub(posed[v], transform(skinning[static_cast<std::size_t>(f.bone)], mesh.positions[v])));
            if (d > ev.max_deviation_m) ev.max_deviation_m = d, ev.worst_vertex = v;
        }
        if (ev.max_deviation_m > o.follow_tolerance_m &&
            std::find(out.failed_checks.begin(), out.failed_checks.end(), "follow_deviation") == out.failed_checks.end())
            out.failed_checks.push_back("follow_deviation");
        out.follow.push_back(std::move(ev));
    }
    out.status = out.failed_checks.empty() ? "pass" : "fail";
    return out;
}

std::string pose_coverage_to_json(const PoseCoverage& c) {
    nlohmann::ordered_json cover = nlohmann::ordered_json::array();
    for (const CoverEvidence& e : c.cover)
        cover.push_back({{"outer", e.outer}, {"inner", e.inner}, {"covered_rest", e.covered_rest},
                         {"still_covered", e.still_covered}, {"poke_through", e.poke_through}, {"uncovered", e.uncovered},
                         {"max_penetration_m", e.max_penetration_m},
                         {"min_clearance_m", std::isfinite(e.min_clearance_m) ? nlohmann::ordered_json(e.min_clearance_m)
                                                                              : nlohmann::ordered_json(nullptr)},
                         {"poke_through_vertices", e.poke_through_vertices}});
    nlohmann::ordered_json follow = nlohmann::ordered_json::array();
    for (const FollowEvidence& e : c.follow)
        follow.push_back({{"layer", e.layer}, {"bone", e.bone}, {"kind", e.kind}, {"vertices", e.vertices},
                          {"max_deviation_m", e.max_deviation_m}, {"worst_vertex", e.worst_vertex}});
    nlohmann::ordered_json doc;
    doc["name"] = c.name;
    doc["status"] = c.status;
    doc["failed_checks"] = c.failed_checks;
    doc["cover"] = std::move(cover);
    doc["follow"] = std::move(follow);
    return doc.dump();
}

// ---- headless pose evidence images ----

OrthoFrame ortho_frame(const OrthoView& view, const std::vector<const std::vector<Vec3>*>& point_sets, std::uint32_t resolution) {
    if (resolution < 16 || resolution > 8192) throw std::invalid_argument("rom: render resolution must be 16 to 8192");
    double r0 = std::numeric_limits<double>::infinity(), r1 = -r0, u0 = r0, u1 = -r0;
    std::size_t points = 0;
    for (const auto* set : point_sets)
        for (const Vec3& p : *set) {
            if (!finite(p)) throw std::invalid_argument("rom: nonfinite render position");
            const double r = dot(p, view.right), u = dot(p, view.up);
            r0 = std::min(r0, r), r1 = std::max(r1, r), u0 = std::min(u0, u), u1 = std::max(u1, u);
            ++points;
        }
    if (points == 0) throw std::invalid_argument("rom: nothing to frame");
    constexpr std::uint32_t margin = 4;
    const double extent = std::max({r1 - r0, u1 - u0, 1e-6});
    OrthoFrame f;
    f.pixel_m = extent / static_cast<double>(resolution - 2 * margin);
    f.width = static_cast<std::uint32_t>(std::ceil((r1 - r0) / f.pixel_m)) + 2 * margin;
    f.height = static_cast<std::uint32_t>(std::ceil((u1 - u0) / f.pixel_m)) + 2 * margin;
    f.width = std::min(f.width, resolution);
    f.height = std::min(f.height, resolution);
    f.min_right = r0 - margin * f.pixel_m;
    f.min_up = u0 - margin * f.pixel_m;
    return f;
}

GreyImage render_silhouette(const IndexedMesh& mesh, const std::vector<Vec3>& positions, const OrthoView& view,
                            const OrthoFrame& frame, const std::vector<int>& triangle_layer, std::size_t layers) {
    if (positions.size() != mesh.positions.size()) throw std::invalid_argument("rom: render positions need one entry per vertex");
    if (!triangle_layer.empty() && triangle_layer.size() != mesh.triangles.size())
        throw std::invalid_argument("rom: render layers need one entry per triangle");
    if (frame.width == 0 || frame.height == 0 || !(frame.pixel_m > 0.0)) throw std::invalid_argument("rom: invalid render frame");
    const Vec3 toward = cross(view.right, view.up);
    GreyImage img;
    img.width = frame.width;
    img.height = frame.height;
    img.pixels.assign(static_cast<std::size_t>(img.width) * img.height, 0);
    std::vector<double> depth(img.pixels.size(), -std::numeric_limits<double>::infinity());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const auto& tri = mesh.triangles[t];
        std::array<double, 3> x{}, y{}, z{};
        for (int k = 0; k < 3; ++k) {
            const Vec3 p = positions[tri[k]];
            x[k] = (dot(p, view.right) - frame.min_right) / frame.pixel_m;
            y[k] = static_cast<double>(frame.height) - (dot(p, view.up) - frame.min_up) / frame.pixel_m;
            z[k] = dot(p, toward);
        }
        const double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (std::abs(area) < 1e-12) continue;
        const int layer = triangle_layer.empty() ? -1 : triangle_layer[t];
        const auto grey = static_cast<std::uint8_t>(
            layer < 0 || layers <= 1 ? 255 : 255 - (128 * static_cast<std::size_t>(layer)) / (layers - 1));
        const auto lo = [&](const std::array<double, 3>& a) { return std::max(0.0, std::floor(std::min({a[0], a[1], a[2]}) - 0.5)); };
        const auto hi = [&](const std::array<double, 3>& a, std::uint32_t n) {
            return std::min(static_cast<double>(n) - 1.0, std::ceil(std::max({a[0], a[1], a[2]}) - 0.5));
        };
        const double x0 = lo(x), x1 = hi(x, img.width), y0 = lo(y), y1 = hi(y, img.height);
        for (double py = y0; py <= y1; py += 1.0)
            for (double px = x0; px <= x1; px += 1.0) {
                const double cx = px + 0.5, cy = py + 0.5;
                const double w0 = ((x[1] - cx) * (y[2] - cy) - (x[2] - cx) * (y[1] - cy)) / area;
                const double w1 = ((x[2] - cx) * (y[0] - cy) - (x[0] - cx) * (y[2] - cy)) / area;
                const double w2 = 1.0 - w0 - w1;
                if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0) continue;
                const double d = w0 * z[0] + w1 * z[1] + w2 * z[2];
                const auto i = static_cast<std::size_t>(py) * img.width + static_cast<std::size_t>(px);
                if (d > depth[i]) depth[i] = d, img.pixels[i] = grey;
            }
    }
    return img;
}

std::string encode_grey_png(const GreyImage& image) {
    if (image.width == 0 || image.height == 0 || image.pixels.size() != static_cast<std::size_t>(image.width) * image.height)
        throw std::invalid_argument("rom: invalid grey image");
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = image.width;
    ihdr.height = image.height;
    ihdr.bit_depth = 8;
    ihdr.color_type = static_cast<std::uint8_t>(SPNG_COLOR_TYPE_GRAYSCALE);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), image.pixels.data(), image.pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    return {static_cast<const char*>(buffer.get()), size};
}

} // namespace uzasset::rig
