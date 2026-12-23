#include "uzasset/assembly.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <nlohmann/json.hpp>
#include <spng.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <set>
#include <tuple>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace uzasset::assembly {
namespace {

using json = nlohmann::json;

[[noreturn]] void invalid(const std::string& what) { throw std::invalid_argument(what); }

bool finite(double v) { return std::isfinite(v); }
bool finite(const Vec3& v) { return finite(v.x) && finite(v.y) && finite(v.z); }

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mul(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(Vec3 a) { return std::sqrt(dot(a, a)); }
double degrees(double radians) { return radians * 180.0 / std::numbers::pi; }
double angle_deg(double cosine) { return degrees(std::acos(std::clamp(cosine, -1.0, 1.0))); }

double norm(const Quat& q) { return std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z); }

Quat multiply(const Quat& a, const Quat& b) {
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

using Matrix3 = std::array<std::array<double, 3>, 3>;

Matrix3 rotation_matrix(const Quat& q) {
    const double w = q.w, x = q.x, y = q.y, z = q.z;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}}};
}

Vec3 rotate(const Matrix3& r, Vec3 p) {
    return {r[0][0] * p.x + r[0][1] * p.y + r[0][2] * p.z,
            r[1][0] * p.x + r[1][1] * p.y + r[1][2] * p.z,
            r[2][0] * p.x + r[2][1] * p.y + r[2][2] * p.z};
}

// ---- SHA-256 through Windows BCrypt ----
class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
            throw std::runtime_error("BCrypt SHA256 unavailable");
        if (BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            BCryptCloseAlgorithmProvider(alg_, 0);
            throw std::runtime_error("SHA256 failed");
        }
    }
    ~Sha256() {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(alg_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void update(const char* data, std::size_t size) {
        while (size > 0) {
            const ULONG chunk = static_cast<ULONG>(std::min<std::size_t>(size, 1u << 30));
            if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), chunk, 0) < 0)
                throw std::runtime_error("SHA256 failed");
            data += chunk;
            size -= chunk;
        }
    }
    std::string hex() {
        unsigned char value[32];
        if (BCryptFinishHash(hash_, value, sizeof(value), 0) < 0) throw std::runtime_error("SHA256 failed");
        static constexpr char digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (unsigned char b : value) {
            out += digits[b >> 4];
            out += digits[b & 15];
        }
        return out;
    }

private:
    BCRYPT_ALG_HANDLE alg_{};
    BCRYPT_HASH_HANDLE hash_{};
};

bool is_sha256_hex(const std::string& s) {
    return s.size() == 64 &&
           std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool is_part_id(const std::string& s) {
    return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
               c == '-';
    });
}

std::string utf8(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}

// ---- Enum names ----
template <class E, std::size_t N>
E parse_name(std::string_view s, const std::array<std::pair<E, std::string_view>, N>& names, const char* what) {
    for (const auto& [value, name] : names)
        if (name == s) return value;
    invalid(std::string("unknown ") + what + ": '" + std::string(s) + "'");
}

template <class E, std::size_t N>
std::string_view name_of(E v, const std::array<std::pair<E, std::string_view>, N>& names) {
    for (const auto& [value, name] : names)
        if (value == v) return name;
    throw std::logic_error("enum value without a name");
}

constexpr std::array<std::pair<Side, std::string_view>, 4> kSides{
    {{Side::left, "left"}, {Side::right, "right"}, {Side::center, "center"}, {Side::pair, "pair"}}};
constexpr std::array<std::pair<Slot, std::string_view>, 8> kSlots{{{Slot::anatomy, "anatomy"},
                                                                   {Slot::helm, "helm"},
                                                                   {Slot::body_garment, "body_garment"},
                                                                   {Slot::pants, "pants"},
                                                                   {Slot::chest, "chest"},
                                                                   {Slot::footwear, "footwear"},
                                                                   {Slot::hand_item, "hand_item"},
                                                                   {Slot::tack, "tack"}}};
constexpr std::array<std::pair<PivotRule, std::string_view>, 3> kPivots{{{PivotRule::none, "none"},
                                                                         {PivotRule::hand_item_grip, "hand_item_grip"},
                                                                         {PivotRule::head_item_headband,
                                                                          "head_item_headband"}}};
constexpr std::array<std::pair<SideConvention, std::string_view>, 2> kConventions{
    {{SideConvention::left_positive_x, "left_positive_x"}, {SideConvention::left_negative_x, "left_negative_x"}}};

// ---- JSON (strict: every object has exactly the expected keys) ----
void require_keys(const json& j, std::initializer_list<const char*> keys, const char* what) {
    if (!j.is_object()) invalid(std::string(what) + ": expected an object");
    for (const char* k : keys)
        if (!j.contains(k)) invalid(std::string(what) + ": missing key '" + k + "'");
    if (j.size() != keys.size()) {
        for (const auto& item : j.items()) {
            const std::string& k = item.key();
            if (std::none_of(keys.begin(), keys.end(), [&](const char* e) { return k == e; }))
                invalid(std::string(what) + ": unexpected key '" + k + "'");
        }
    }
}

double get_number(const json& j, const char* what) {
    if (!j.is_number()) invalid(std::string(what) + ": expected a number");
    const double v = j.get<double>();
    if (!finite(v)) invalid(std::string(what) + ": nonfinite number");
    return v;
}

std::string get_string(const json& j, const char* what) {
    if (!j.is_string()) invalid(std::string(what) + ": expected a string");
    return j.get<std::string>();
}

std::size_t get_index(const json& j, const char* what) {
    if (!j.is_number_unsigned()) invalid(std::string(what) + ": expected a nonnegative integer");
    return j.get<std::size_t>();
}

json vec3_json(const Vec3& v) { return json::array({v.x, v.y, v.z}); }

Vec3 vec3_from(const json& j, const char* what) {
    if (!j.is_array() || j.size() != 3) invalid(std::string(what) + ": expected [x, y, z]");
    return {get_number(j[0], what), get_number(j[1], what), get_number(j[2], what)};
}

json transform_json(const RigidTransform& t) {
    return {{"translation_m", vec3_json(t.translation_m)},
            {"rotation_wxyz", json::array({t.rotation.w, t.rotation.x, t.rotation.y, t.rotation.z})},
            {"uniform_scale", t.uniform_scale}};
}

RigidTransform transform_from(const json& j) {
    if (j.is_object() && j.contains("scale"))
        invalid("transform: a per-axis 'scale' is rejected; assembly accepts only 'uniform_scale'");
    require_keys(j, {"translation_m", "rotation_wxyz", "uniform_scale"}, "transform");
    if (j["uniform_scale"].is_array()) invalid("transform: 'uniform_scale' must be one number, not per-axis values");
    const json& r = j["rotation_wxyz"];
    if (!r.is_array() || r.size() != 4) invalid("transform: expected rotation_wxyz [w, x, y, z]");
    RigidTransform t;
    t.translation_m = vec3_from(j["translation_m"], "transform.translation_m");
    t.rotation = {get_number(r[0], "rotation"), get_number(r[1], "rotation"), get_number(r[2], "rotation"),
                  get_number(r[3], "rotation")};
    t.uniform_scale = get_number(j["uniform_scale"], "transform.uniform_scale");
    validate(t);
    return t;
}

json part_json(const PartRecord& p) {
    json landmarks = json::object();
    for (const auto& [name, v] : p.landmarks) landmarks[name] = vec3_json(v);
    return {{"id", p.id},
            {"source_path", p.source_path},
            {"source_sha256", p.source_sha256},
            {"side", to_string(p.side)},
            {"slot", to_string(p.slot)},
            {"attachment",
             {{"socket", p.attachment.socket},
              {"parent_part", p.attachment.parent_part},
              {"pivot", to_string(p.attachment.pivot)}}},
            {"landmarks", landmarks}};
}

PartRecord part_from(const json& j) {
    require_keys(j, {"id", "source_path", "source_sha256", "side", "slot", "attachment", "landmarks"}, "part");
    PartRecord p;
    p.id = get_string(j["id"], "part.id");
    p.source_path = get_string(j["source_path"], "part.source_path");
    p.source_sha256 = get_string(j["source_sha256"], "part.source_sha256");
    p.side = parse_side(get_string(j["side"], "part.side"));
    p.slot = parse_slot(get_string(j["slot"], "part.slot"));
    const json& a = j["attachment"];
    require_keys(a, {"socket", "parent_part", "pivot"}, "part.attachment");
    p.attachment.socket = get_string(a["socket"], "attachment.socket");
    p.attachment.parent_part = get_string(a["parent_part"], "attachment.parent_part");
    p.attachment.pivot = parse_pivot_rule(get_string(a["pivot"], "attachment.pivot"));
    if (!j["landmarks"].is_object()) invalid("part.landmarks: expected an object");
    for (const auto& [name, v] : j["landmarks"].items()) p.landmarks[name] = vec3_from(v, "part.landmarks");
    validate(p);
    return p;
}

json cut_json(const CoveredCut& c) {
    return {{"derivative_path", c.derivative_path},
            {"derivative_sha256", c.derivative_sha256},
            {"rule", c.rule},
            {"covered_by", c.covered_by}};
}

CoveredCut cut_from(const json& j) {
    require_keys(j, {"derivative_path", "derivative_sha256", "rule", "covered_by"}, "cut");
    CoveredCut c;
    c.derivative_path = get_string(j["derivative_path"], "cut.derivative_path");
    c.derivative_sha256 = get_string(j["derivative_sha256"], "cut.derivative_sha256");
    c.rule = get_string(j["rule"], "cut.rule");
    if (!j["covered_by"].is_array()) invalid("cut.covered_by: expected a list of part ids");
    for (const auto& id : j["covered_by"]) c.covered_by.push_back(get_string(id, "cut.covered_by"));
    return c;
}

json op_json(const Operation& op) {
    return std::visit(
        [](const auto& o) -> json {
            using T = std::decay_t<decltype(o)>;
            if constexpr (std::is_same_v<T, OpAddPart>)
                return {{"type", "add_part"}, {"part", part_json(o.part)}, {"transform", transform_json(o.transform)}};
            else if constexpr (std::is_same_v<T, OpSetTransform>)
                return {{"type", "set_transform"}, {"part_id", o.part_id}, {"transform", transform_json(o.transform)}};
            else if constexpr (std::is_same_v<T, OpRemovePart>)
                return {{"type", "remove_part"}, {"part_id", o.part_id}};
            else
                return {{"type", "record_cut"}, {"part_id", o.part_id},
                        {"cut", o.cut ? cut_json(*o.cut) : json(nullptr)}};
        },
        op);
}

Operation op_from(const json& j) {
    if (!j.is_object() || !j.contains("type")) invalid("operation: missing 'type'");
    const std::string type = get_string(j["type"], "operation.type");
    if (type == "add_part") {
        require_keys(j, {"type", "part", "transform"}, "add_part");
        return OpAddPart{part_from(j["part"]), transform_from(j["transform"])};
    }
    if (type == "set_transform") {
        require_keys(j, {"type", "part_id", "transform"}, "set_transform");
        return OpSetTransform{get_string(j["part_id"], "set_transform.part_id"), transform_from(j["transform"])};
    }
    if (type == "remove_part") {
        require_keys(j, {"type", "part_id"}, "remove_part");
        return OpRemovePart{get_string(j["part_id"], "remove_part.part_id")};
    }
    if (type == "record_cut") {
        require_keys(j, {"type", "part_id", "cut"}, "record_cut");
        OpRecordCut op{get_string(j["part_id"], "record_cut.part_id"), std::nullopt};
        if (!j["cut"].is_null()) op.cut = cut_from(j["cut"]);
        return op;
    }
    invalid("operation: unknown type '" + type + "'");
}

json state_json(const AssemblyState& s) {
    json parts = json::array();
    for (const auto& p : s.parts) {
        json entry{{"part", part_json(p.record)}, {"transform", transform_json(p.transform)}};
        if (p.cut) entry["cut"] = cut_json(*p.cut); // absent without a cut: earlier state hashes are unchanged
        parts.push_back(std::move(entry));
    }
    return {{"parts", parts}};
}

auto find_part(AssemblyState& s, const std::string& id) {
    return std::find_if(s.parts.begin(), s.parts.end(), [&](const PlacedPart& p) { return p.record.id == id; });
}

AssemblyState apply_op(const AssemblyState& before, const Operation& op) {
    AssemblyState s = before;
    if (const auto* add = std::get_if<OpAddPart>(&op)) {
        validate(add->part);
        validate(add->transform);
        if (find_part(s, add->part.id) != s.parts.end()) invalid("add_part: part id '" + add->part.id + "' already exists");
        const std::string& parent = add->part.attachment.parent_part;
        if (!parent.empty() && find_part(s, parent) == s.parts.end())
            invalid("add_part: parent part '" + parent + "' of '" + add->part.id + "' is not in the assembly");
        s.parts.push_back({add->part, add->transform});
    } else if (const auto* set = std::get_if<OpSetTransform>(&op)) {
        validate(set->transform);
        const auto it = find_part(s, set->part_id);
        if (it == s.parts.end()) invalid("set_transform: unknown part '" + set->part_id + "'");
        it->transform = set->transform;
    } else if (const auto* remove = std::get_if<OpRemovePart>(&op)) {
        const auto it = find_part(s, remove->part_id);
        if (it == s.parts.end()) invalid("remove_part: unknown part '" + remove->part_id + "'");
        for (const auto& p : s.parts) {
            if (p.record.attachment.parent_part == remove->part_id)
                invalid("remove_part: part '" + p.record.id + "' is attached to '" + remove->part_id + "'");
            if (p.cut && std::find(p.cut->covered_by.begin(), p.cut->covered_by.end(), remove->part_id) !=
                             p.cut->covered_by.end())
                invalid("remove_part: the cut of '" + p.record.id + "' is covered by '" + remove->part_id + "'");
        }
        s.parts.erase(it);
    } else {
        const auto& record = std::get<OpRecordCut>(op);
        const auto it = find_part(s, record.part_id);
        if (it == s.parts.end()) invalid("record_cut: unknown part '" + record.part_id + "'");
        if (record.cut) {
            const CoveredCut& c = *record.cut;
            const std::string who = "record_cut '" + record.part_id + "': ";
            if (c.derivative_path.empty() || c.derivative_path.find('\0') != std::string::npos)
                invalid(who + "empty or invalid derivative_path");
            if (c.derivative_path == it->record.source_path)
                invalid(who + "the derivative must be a separate file, not the source");
            if (!is_sha256_hex(c.derivative_sha256))
                invalid(who + "derivative_sha256 must be 64 lowercase hex characters");
            if (c.derivative_sha256 == it->record.source_sha256)
                invalid(who + "the derivative hash equals the source hash: nothing was cut");
            if (c.rule.find_first_not_of(" \t\r\n") == std::string::npos) invalid(who + "the cut rule is required");
            if (c.covered_by.empty()) invalid(who + "covered_by must name the covering parts");
            for (const auto& id : c.covered_by) {
                if (id == record.part_id) invalid(who + "a part cannot cover itself");
                if (find_part(s, id) == s.parts.end()) invalid(who + "covering part '" + id + "' is not in the assembly");
            }
            if (std::set<std::string>(c.covered_by.begin(), c.covered_by.end()).size() != c.covered_by.size())
                invalid(who + "covered_by repeats a part");
        } else if (!it->cut) {
            invalid("record_cut '" + record.part_id + "': no cut to clear");
        }
        it->cut = record.cut;
    }
    return s;
}

// Bounds of the XY coordinates where the mesh crosses the plane z = 0.
std::optional<Vec2> section_centre(const IndexedMesh& mesh) {
    double minx = std::numeric_limits<double>::infinity(), miny = minx, maxx = -minx, maxy = -minx;
    bool any = false;
    auto take = [&](double x, double y) {
        any = true;
        minx = std::min(minx, x);
        maxx = std::max(maxx, x);
        miny = std::min(miny, y);
        maxy = std::max(maxy, y);
    };
    for (const auto& t : mesh.triangles) {
        for (int k = 0; k < 3; ++k) {
            const Vec3& a = mesh.positions[t[k]];
            const Vec3& b = mesh.positions[t[(k + 1) % 3]];
            if (a.z == 0.0) take(a.x, a.y);
            if ((a.z < 0.0 && b.z > 0.0) || (a.z > 0.0 && b.z < 0.0)) {
                const double f = a.z / (a.z - b.z);
                take(a.x + f * (b.x - a.x), a.y + f * (b.y - a.y));
            }
        }
    }
    if (!any) return std::nullopt;
    return Vec2{(minx + maxx) * 0.5, (miny + maxy) * 0.5};
}

} // namespace

// ---- Rigid transform ----
void validate(const RigidTransform& t) {
    if (!finite(t.translation_m)) invalid("transform: nonfinite translation");
    const Quat& q = t.rotation;
    if (!finite(q.w) || !finite(q.x) || !finite(q.y) || !finite(q.z)) invalid("transform: nonfinite rotation");
    if (std::abs(norm(q) - 1.0) > kUnitQuatTolerance)
        invalid("transform: rotation quaternion is not unit length (norm " + std::to_string(norm(q)) + ")");
    if (!finite(t.uniform_scale) || !(t.uniform_scale > 0.0))
        invalid("transform: uniform_scale must be finite and > 0 (zero or negative scale is rejected)");
}

Quat normalized(Quat q) {
    const double n = norm(q);
    if (!finite(n) || n == 0.0) invalid("quaternion: cannot normalise a zero or nonfinite quaternion");
    return {q.w / n, q.x / n, q.y / n, q.z / n};
}

Quat axis_angle(Vec3 axis, double radians) {
    const double n = length(axis);
    if (!finite(n) || n == 0.0 || !finite(radians)) invalid("axis_angle: zero or nonfinite axis/angle");
    const double s = std::sin(radians * 0.5) / n;
    return {std::cos(radians * 0.5), axis.x * s, axis.y * s, axis.z * s};
}

RigidTransform compose(const RigidTransform& a, const RigidTransform& b) {
    validate(a);
    validate(b);
    RigidTransform r;
    r.translation_m = add(a.translation_m, mul(rotate(rotation_matrix(a.rotation), b.translation_m), a.uniform_scale));
    r.rotation = normalized(multiply(a.rotation, b.rotation));
    r.uniform_scale = a.uniform_scale * b.uniform_scale;
    return r;
}

RigidTransform inverse(const RigidTransform& t) {
    validate(t);
    RigidTransform r;
    r.rotation = {t.rotation.w, -t.rotation.x, -t.rotation.y, -t.rotation.z};
    r.uniform_scale = 1.0 / t.uniform_scale;
    r.translation_m = mul(rotate(rotation_matrix(r.rotation), t.translation_m), -r.uniform_scale);
    return r;
}

Vec3 apply(const RigidTransform& t, Vec3 p) {
    validate(t);
    return add(t.translation_m, mul(rotate(rotation_matrix(t.rotation), p), t.uniform_scale));
}

IndexedMesh apply(const RigidTransform& t, const IndexedMesh& source) {
    validate(t);
    const Matrix3 r = rotation_matrix(t.rotation);
    IndexedMesh out = source;
    for (auto& p : out.positions) {
        if (!finite(p)) invalid("apply: nonfinite source position");
        p = add(t.translation_m, mul(rotate(r, p), t.uniform_scale));
    }
    return out;
}

Matrix4 to_matrix(const RigidTransform& t) {
    validate(t);
    const Matrix3 r = rotation_matrix(t.rotation);
    const double s = t.uniform_scale;
    return {{{r[0][0] * s, r[0][1] * s, r[0][2] * s, t.translation_m.x},
             {r[1][0] * s, r[1][1] * s, r[1][2] * s, t.translation_m.y},
             {r[2][0] * s, r[2][1] * s, r[2][2] * s, t.translation_m.z},
             {0.0, 0.0, 0.0, 1.0}}};
}

RigidTransform from_matrix(const Matrix4& m, double tolerance) {
    if (!finite(tolerance) || tolerance < 0.0) invalid("from_matrix: invalid tolerance");
    for (const auto& row : m)
        for (double v : row)
            if (!finite(v)) invalid("from_matrix: nonfinite matrix entry");
    if (std::abs(m[3][0]) > tolerance || std::abs(m[3][1]) > tolerance || std::abs(m[3][2]) > tolerance ||
        std::abs(m[3][3] - 1.0) > tolerance)
        invalid("from_matrix: projective last row; expected [0, 0, 0, 1]");
    const Vec3 c0{m[0][0], m[1][0], m[2][0]}, c1{m[0][1], m[1][1], m[2][1]}, c2{m[0][2], m[1][2], m[2][2]};
    const double det = dot(c0, cross(c1, c2));
    if (det < 0.0) invalid("from_matrix: mirror (negative determinant) rejected; assembly never mirrors a part");
    if (!(det > 0.0)) invalid("from_matrix: singular linear part rejected");
    const double s0 = length(c0), s1 = length(c1), s2 = length(c2);
    const double s = (s0 + s1 + s2) / 3.0;
    if (std::max({std::abs(s0 - s), std::abs(s1 - s), std::abs(s2 - s)}) > tolerance * s)
        invalid("from_matrix: nonuniform scale rejected (axis scales " + std::to_string(s0) + ", " +
                std::to_string(s1) + ", " + std::to_string(s2) + ")");
    const Vec3 r0 = mul(c0, 1.0 / s), r1 = mul(c1, 1.0 / s), r2 = mul(c2, 1.0 / s);
    if (std::max({std::abs(dot(r0, r1)), std::abs(dot(r1, r2)), std::abs(dot(r0, r2))}) > tolerance)
        invalid("from_matrix: shear rejected (axes are not orthogonal)");
    // R[row][col] with columns r0, r1, r2.
    const double m00 = r0.x, m01 = r1.x, m02 = r2.x, m10 = r0.y, m11 = r1.y, m12 = r2.y, m20 = r0.z, m21 = r1.z,
                 m22 = r2.z;
    Quat q;
    const double trace = m00 + m11 + m22;
    if (trace > 0.0) {
        const double k = std::sqrt(trace + 1.0) * 2.0;
        q = {0.25 * k, (m21 - m12) / k, (m02 - m20) / k, (m10 - m01) / k};
    } else if (m00 > m11 && m00 > m22) {
        const double k = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        q = {(m21 - m12) / k, 0.25 * k, (m01 + m10) / k, (m02 + m20) / k};
    } else if (m11 > m22) {
        const double k = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        q = {(m02 - m20) / k, (m01 + m10) / k, 0.25 * k, (m12 + m21) / k};
    } else {
        const double k = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        q = {(m10 - m01) / k, (m02 + m20) / k, (m12 + m21) / k, 0.25 * k};
    }
    RigidTransform t;
    t.translation_m = {m[0][3], m[1][3], m[2][3]};
    t.rotation = normalized(q);
    t.uniform_scale = s;
    return t;
}

// ---- Names ----
std::string_view to_string(Side v) { return name_of(v, kSides); }
std::string_view to_string(Slot v) { return name_of(v, kSlots); }
std::string_view to_string(PivotRule v) { return name_of(v, kPivots); }
std::string_view to_string(SideConvention v) { return name_of(v, kConventions); }
Side parse_side(std::string_view s) { return parse_name(s, kSides, "side"); }
Slot parse_slot(std::string_view s) { return parse_name(s, kSlots, "slot"); }
PivotRule parse_pivot_rule(std::string_view s) { return parse_name(s, kPivots, "pivot rule"); }
SideConvention parse_side_convention(std::string_view s) { return parse_name(s, kConventions, "side convention"); }

PivotRule required_pivot(Slot slot) {
    switch (slot) {
    case Slot::hand_item: return PivotRule::hand_item_grip;
    case Slot::helm: return PivotRule::head_item_headband;
    default: return PivotRule::none;
    }
}

// ---- Part records ----
void validate(const PartRecord& p) {
    if (!is_part_id(p.id)) invalid("part: id must be 1..128 characters of [A-Za-z0-9_.-], got '" + p.id + "'");
    if (p.source_path.empty() || p.source_path.find('\0') != std::string::npos)
        invalid("part '" + p.id + "': empty or invalid source_path");
    if (!is_sha256_hex(p.source_sha256))
        invalid("part '" + p.id + "': source_sha256 must be 64 lowercase hex characters");
    if (p.attachment.pivot != required_pivot(p.slot))
        invalid("part '" + p.id + "': slot " + std::string(to_string(p.slot)) + " requires pivot " +
                std::string(to_string(required_pivot(p.slot))) + ", got " + std::string(to_string(p.attachment.pivot)));
    if (p.attachment.parent_part == p.id) invalid("part '" + p.id + "': attached to itself");
    for (const auto& [name, v] : p.landmarks) {
        if (name.empty()) invalid("part '" + p.id + "': empty landmark name");
        if (!finite(v)) invalid("part '" + p.id + "': nonfinite landmark '" + name + "'");
    }
}

std::string sha256_hex(std::string_view bytes) {
    Sha256 h;
    h.update(bytes.data(), bytes.size());
    return h.hex();
}

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open source: " + utf8(path));
    Sha256 h;
    std::vector<char> buffer(1u << 20);
    while (f) {
        f.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize n = f.gcount();
        if (n > 0) h.update(buffer.data(), static_cast<std::size_t>(n));
    }
    if (f.bad()) throw std::runtime_error("read failed: " + utf8(path));
    return h.hex();
}

PartRecord record_from_file(std::string id, const std::filesystem::path& source, Side side, Slot slot,
                            Attachment attachment, std::map<std::string, Vec3> landmarks) {
    PartRecord p;
    p.id = std::move(id);
    p.source_path = utf8(source);
    p.source_sha256 = sha256_file(source);
    p.side = side;
    p.slot = slot;
    p.attachment = std::move(attachment);
    p.landmarks = std::move(landmarks);
    validate(p);
    return p;
}

bool source_unchanged(const PartRecord& part, const std::filesystem::path& source) {
    return sha256_file(source) == part.source_sha256;
}

// ---- Measurements ----
Bounds bounds(const IndexedMesh& mesh) {
    if (mesh.positions.empty()) invalid("bounds: mesh has no positions");
    Bounds b{mesh.positions[0], mesh.positions[0]};
    for (const auto& p : mesh.positions) {
        if (!finite(p)) invalid("bounds: nonfinite position");
        b.min = {std::min(b.min.x, p.x), std::min(b.min.y, p.y), std::min(b.min.z, p.z)};
        b.max = {std::max(b.max.x, p.x), std::max(b.max.y, p.y), std::max(b.max.z, p.z)};
    }
    return b;
}

Vec3 surface_centroid(const IndexedMesh& mesh) {
    double total = 0.0;
    Vec3 sum{};
    for (const auto& t : mesh.triangles) {
        const Vec3 a = mesh.positions.at(t[0]), b = mesh.positions.at(t[1]), c = mesh.positions.at(t[2]);
        const double area = 0.5 * length(cross(sub(b, a), sub(c, a)));
        total += area;
        sum = add(sum, mul(add(add(a, b), c), area / 3.0));
    }
    if (!(total > 0.0)) invalid("surface_centroid: mesh has zero surface area");
    return mul(sum, 1.0 / total);
}

PartMeasurement measure(const PlacedPart& part, const IndexedMesh& source) {
    const IndexedMesh world = apply(part.transform, source);
    PartMeasurement m;
    m.part_id = part.record.id;
    m.world_bounds = bounds(world);
    m.height_m = height_m(m.world_bounds);
    m.dimensions_m = dimensions_m(m.world_bounds);
    m.surface_centroid_m = surface_centroid(world);
    for (const auto& [name, p] : part.record.landmarks) m.landmarks_world[name] = apply(part.transform, p);
    return m;
}

std::optional<SideFinding> check_side(const PartRecord& part, const PartMeasurement& m, SideConvention convention,
                                      double tolerance_m) {
    if (!finite(tolerance_m) || tolerance_m < 0.0) invalid("check_side: invalid tolerance");
    const double left_sign = convention == SideConvention::left_positive_x ? 1.0 : -1.0;
    const double cx = m.surface_centroid_m.x;
    SideFinding f{part.id, part.side, cx, {}};
    if (part.side == Side::left || part.side == Side::right) {
        const double own = (part.side == Side::left ? left_sign : -left_sign) * cx;
        if (own >= tolerance_m) return std::nullopt;
        const std::string declared(to_string(part.side));
        f.issue = own <= -tolerance_m
                      ? "declared " + declared + " but its centroid lies on the opposite side"
                      : "declared " + declared + " but its centroid lies within tolerance of the midline";
        return f;
    }
    if (part.side == Side::pair) {
        if (m.world_bounds.min.x < -tolerance_m && m.world_bounds.max.x > tolerance_m) return std::nullopt;
        f.issue = "declared pair but its bounds do not reach both sides";
        return f;
    }
    return std::nullopt;
}

// ---- Pivot validation ----
PivotReport validate_pivot(const PartRecord& part, const IndexedMesh& source, const PivotTolerances& tol) {
    PivotReport r;
    r.rule = part.attachment.pivot;
    auto fail = [&](std::string s) {
        r.passed = false;
        r.failures.push_back(std::move(s));
    };
    if (r.rule == PivotRule::none) {
        r.notes.push_back("no pivot rule for slot " + std::string(to_string(part.slot)));
        return r;
    }
    const std::string_view anchor_name = r.rule == PivotRule::hand_item_grip ? kGripCentre : kHeadbandCentre;
    const auto anchor = part.landmarks.find(std::string(anchor_name));
    if (anchor == part.landmarks.end()) {
        fail("missing landmark '" + std::string(anchor_name) + "'");
    } else {
        r.anchor_distance_m = length(anchor->second);
        if (*r.anchor_distance_m > tol.origin_m)
            fail(std::string(anchor_name) + " is " + std::to_string(*r.anchor_distance_m) + " m from the origin");
    }
    r.section_centre_m = section_centre(source);
    if (!r.section_centre_m) {
        fail("the mesh does not cross the plane z = 0 at the pivot");
    } else {
        const double off = std::hypot(r.section_centre_m->x, r.section_centre_m->y);
        if (off > tol.section_centre_m)
            fail("the z = 0 section centre is " + std::to_string(off) + " m off the item axis");
    }
    if (r.rule == PivotRule::hand_item_grip) {
        const auto end = part.landmarks.find(std::string(kWorkingEnd));
        if (end == part.landmarks.end()) {
            fail("missing landmark 'working_end'");
        } else {
            const Vec3 from = anchor != part.landmarks.end() ? anchor->second : Vec3{};
            const Vec3 d = sub(end->second, from);
            const double n = length(d);
            if (n == 0.0) {
                fail("working_end coincides with the grip centre");
            } else {
                r.axis_error_deg = angle_deg(d.z / n);
                if (*r.axis_error_deg > tol.axis_deg)
                    fail("item axis is " + std::to_string(*r.axis_error_deg) + " deg from +Z toward the working end");
            }
        }
        const auto front = part.landmarks.find(std::string(kFront));
        if (front == part.landmarks.end()) {
            r.notes.push_back("front landmark not declared; the -Y front was not checked");
        } else {
            const Vec3 from = anchor != part.landmarks.end() ? anchor->second : Vec3{};
            const double fx = front->second.x - from.x, fy = front->second.y - from.y;
            const double n = std::hypot(fx, fy);
            if (n == 0.0) {
                fail("front landmark has no horizontal offset from the axis");
            } else if (const double err = angle_deg(-fy / n); err > tol.front_deg) {
                fail("front is " + std::to_string(err) + " deg from -Y");
            }
        }
    }
    return r;
}

// ---- Assembly ----
// ---- Covered cuts ----
namespace {
using TriKey = std::array<double, 9>;

// The triangle's positions starting at its lexicographically smallest corner, winding kept.
TriKey tri_key(const IndexedMesh& m, const std::array<std::uint32_t, 3>& t) {
    std::array<Vec3, 3> v{m.positions[t[0]], m.positions[t[1]], m.positions[t[2]]};
    const auto less = [](const Vec3& a, const Vec3& b) { return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z); };
    std::size_t first = 0;
    for (std::size_t i = 1; i < 3; ++i)
        if (less(v[i], v[first])) first = i;
    TriKey k{};
    for (std::size_t i = 0; i < 3; ++i) {
        const Vec3& p = v[(first + i) % 3];
        k[3 * i] = p.x;
        k[3 * i + 1] = p.y;
        k[3 * i + 2] = p.z;
    }
    return k;
}
} // namespace

CutCheck check_cut(const IndexedMesh& source, const IndexedMesh& derivative) {
    CutCheck c;
    c.source_triangles = source.triangles.size();
    c.derivative_triangles = derivative.triangles.size();
    std::multiset<TriKey> remaining;
    for (const auto& t : source.triangles) remaining.insert(tri_key(source, t));
    for (const auto& t : derivative.triangles) {
        const auto it = remaining.find(tri_key(derivative, t));
        if (it == remaining.end())
            ++c.foreign_triangles;
        else
            remaining.erase(it);
    }
    c.removed_triangles = remaining.size();
    if (c.foreign_triangles)
        c.failures.push_back(std::to_string(c.foreign_triangles) +
                             " derivative triangles are not source triangles: the cut moved or added geometry");
    if (c.derivative_triangles == 0) c.failures.push_back("the derivative has no triangles");
    if (c.removed_triangles == 0) c.failures.push_back("no source triangle was removed");
    c.passed = c.failures.empty();
    return c;
}

// ---- Multiview raster ----
std::string_view to_string(EvidenceView v) {
    switch (v) {
    case EvidenceView::front: return "front";
    case EvidenceView::back: return "back";
    case EvidenceView::left: return "left";
    case EvidenceView::right: return "right";
    case EvidenceView::front_three_quarter: return "front_three_quarter";
    case EvidenceView::rear_three_quarter: return "rear_three_quarter";
    }
    return "unknown";
}

ViewBasis view_basis(EvidenceView view, SideConvention convention) {
    const double sx = convention == SideConvention::left_positive_x ? 1.0 : -1.0; // anatomical left along X
    const double h = std::sqrt(0.5);
    Vec3 f{};
    switch (view) {
    case EvidenceView::front: f = {0, 1, 0}; break;                    // camera at -Y, ahead of the creature
    case EvidenceView::back: f = {0, -1, 0}; break;
    case EvidenceView::left: f = {-sx, 0, 0}; break;                   // camera on the anatomical left
    case EvidenceView::right: f = {sx, 0, 0}; break;
    case EvidenceView::front_three_quarter: f = {-sx * h, h, 0}; break; // camera at front-left
    case EvidenceView::rear_three_quarter: f = {sx * h, -h, 0}; break;  // camera at rear-right
    }
    return {f, {f.y, -f.x, 0}, {0, 0, 1}}; // right = forward x up
}

ViewRaster rasterize_view(const std::vector<IndexedMesh>& placed, EvidenceView view, SideConvention convention,
                          const Bounds& frame, const RasterOptions& options) {
    if (options.size_px < 16 || options.size_px > 8192) invalid("raster: size_px must be 16..8192");
    if (!finite(options.margin) || options.margin < 0 || options.margin > 1) invalid("raster: margin must be 0..1");
    if (placed.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
        invalid("raster: too many meshes");
    if (!finite(frame.min) || !finite(frame.max)) invalid("raster: nonfinite frame");
    ViewRaster r;
    r.view = view;
    r.size_px = options.size_px;
    r.centre_m = mul(add(frame.min, frame.max), 0.5);
    r.radius_m = 0.5 * length(sub(frame.max, frame.min));
    if (!(r.radius_m > 0)) invalid("raster: the frame has no extent");
    r.pixel_size_m = 2.0 * r.radius_m * (1.0 + 2.0 * options.margin) / options.size_px;
    const std::size_t n = std::size_t(options.size_px) * options.size_px;
    r.depth.assign(n, 0);
    r.part.assign(n, -1);
    r.part_pixels.assign(placed.size(), 0);
    std::vector<double> zbuf(n, std::numeric_limits<double>::infinity());
    const ViewBasis b = view_basis(view, convention);
    const double half = 0.5 * options.size_px;
    for (std::size_t m = 0; m < placed.size(); ++m) {
        const IndexedMesh& mesh = placed[m];
        for (const auto& t : mesh.triangles) {
            double u[3], v[3], d[3];
            for (int k = 0; k < 3; ++k) {
                const Vec3 q = sub(mesh.positions.at(t[k]), r.centre_m);
                u[k] = dot(q, b.right) / r.pixel_size_m + half;
                v[k] = half - dot(q, b.up) / r.pixel_size_m;
                d[k] = dot(q, b.forward);
            }
            const double area = (u[1] - u[0]) * (v[2] - v[0]) - (u[2] - u[0]) * (v[1] - v[0]);
            if (area == 0 || !finite(area)) continue;
            // Pixel ranges clamped to the image before the integer conversion (geometry far outside the frame).
            const double last = static_cast<double>(options.size_px) - 1.0;
            const auto lo = [&](double a, double c, double e) {
                return static_cast<std::int64_t>(std::clamp(std::floor(std::min({a, c, e}) - 0.5), 0.0, last + 1.0));
            };
            const auto hi = [&](double a, double c, double e) {
                return static_cast<std::int64_t>(std::clamp(std::ceil(std::max({a, c, e}) - 0.5), -1.0, last));
            };
            const std::int64_t x0 = lo(u[0], u[1], u[2]), x1 = hi(u[0], u[1], u[2]);
            const std::int64_t y0 = lo(v[0], v[1], v[2]), y1 = hi(v[0], v[1], v[2]);
            for (std::int64_t y = y0; y <= y1; ++y) {
                const double py = y + 0.5;
                for (std::int64_t x = x0; x <= x1; ++x) {
                    const double px = x + 0.5;
                    const double w0 = (u[2] - u[1]) * (py - v[1]) - (v[2] - v[1]) * (px - u[1]);
                    const double w1 = (u[0] - u[2]) * (py - v[2]) - (v[0] - v[2]) * (px - u[2]);
                    const double w2 = (u[1] - u[0]) * (py - v[0]) - (v[1] - v[0]) * (px - u[0]);
                    const bool inside = area > 0 ? (w0 >= 0 && w1 >= 0 && w2 >= 0) : (w0 <= 0 && w1 <= 0 && w2 <= 0);
                    if (!inside) continue;
                    const double depth = (w0 * d[0] + w1 * d[1] + w2 * d[2]) / area;
                    const std::size_t i = std::size_t(y) * options.size_px + std::size_t(x);
                    if (!(depth < zbuf[i])) continue;
                    zbuf[i] = depth;
                    r.part[i] = static_cast<std::int32_t>(m);
                }
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (r.part[i] < 0) continue;
        const double t = std::clamp((zbuf[i] + r.radius_m) / (2.0 * r.radius_m), 0.0, 1.0); // 0 near, 1 far
        r.depth[i] = static_cast<std::uint16_t>(1 + std::lround((1.0 - t) * 65534.0));
        ++r.part_pixels[std::size_t(r.part[i])];
        ++r.covered_pixels;
    }
    return r;
}

std::string encode_depth_png(const ViewRaster& raster) {
    if (raster.depth.size() != std::size_t(raster.size_px) * raster.size_px || raster.size_px == 0)
        invalid("encode_depth_png: the raster size does not match its pixels");
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = raster.size_px;
    ihdr.height = raster.size_px;
    ihdr.bit_depth = 16;
    ihdr.color_type = SPNG_COLOR_TYPE_GRAYSCALE;
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    // SPNG_FMT_PNG takes 16-bit samples in host byte order and stores them big-endian, as PNG requires.
    if (!err)
        err = spng_encode_image(ctx.get(), raster.depth.data(), raster.depth.size() * sizeof(std::uint16_t),
                                SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    return {static_cast<const char*>(buffer.get()), size};
}

std::string canonical_json(const AssemblyState& state) { return state_json(state).dump(); }
std::string state_sha256(const AssemblyState& state) { return sha256_hex(canonical_json(state)); }

AssemblyMeasurement measure_assembly(const AssemblyState& state, const std::map<std::string, IndexedMesh>& sources,
                                     SideConvention convention, double side_tolerance_m) {
    AssemblyMeasurement out;
    for (const auto& part : state.parts) {
        const auto it = sources.find(part.record.id);
        if (it == sources.end()) invalid("measure_assembly: no source mesh for part '" + part.record.id + "'");
        PartMeasurement m = measure(part, it->second);
        if (out.parts.empty()) {
            out.overall = m.world_bounds;
        } else {
            out.overall.min = {std::min(out.overall.min.x, m.world_bounds.min.x),
                               std::min(out.overall.min.y, m.world_bounds.min.y),
                               std::min(out.overall.min.z, m.world_bounds.min.z)};
            out.overall.max = {std::max(out.overall.max.x, m.world_bounds.max.x),
                               std::max(out.overall.max.y, m.world_bounds.max.y),
                               std::max(out.overall.max.z, m.world_bounds.max.z)};
        }
        if (auto f = check_side(part.record, m, convention, side_tolerance_m)) out.side_findings.push_back(std::move(*f));
        out.parts.push_back(std::move(m));
    }
    if (out.parts.empty()) invalid("measure_assembly: the assembly has no parts");
    return out;
}

AssemblyDocument::AssemblyDocument(std::string name, SideConvention convention)
    : name_(std::move(name)), convention_(convention), states_(1) {}

std::size_t AssemblyDocument::apply(const Operation& op) {
    AssemblyState next = apply_op(states_[head_], op);
    Revision r{revisions_.size() + 1, head_, op, assembly::state_sha256(next)};
    revisions_.push_back(std::move(r));
    states_.push_back(std::move(next));
    head_ = revisions_.size();
    return head_;
}

void AssemblyDocument::undo() {
    if (head_ == 0) throw std::logic_error("undo: already at the empty root state");
    head_ = revisions_[head_ - 1].parent;
}

void AssemblyDocument::checkout(std::size_t revision) {
    if (revision > revisions_.size()) throw std::out_of_range("checkout: unknown revision " + std::to_string(revision));
    head_ = revision;
}

const AssemblyState& AssemblyDocument::state_at(std::size_t revision) const {
    if (revision > revisions_.size()) throw std::out_of_range("state_at: unknown revision " + std::to_string(revision));
    return states_[revision];
}

std::string AssemblyDocument::state_sha256() const { return assembly::state_sha256(states_[head_]); }

std::string AssemblyDocument::to_json() const {
    json revisions = json::array();
    for (const auto& r : revisions_)
        revisions.push_back(
            {{"number", r.number}, {"parent", r.parent}, {"op", op_json(r.op)}, {"state_sha256", r.state_sha256}});
    const json doc{{"schema", "uzasset.assembly"},
                   {"version", 1},
                   {"name", name_},
                   {"side_convention", to_string(convention_)},
                   {"head", head_},
                   {"revisions", revisions}};
    return doc.dump();
}

AssemblyDocument AssemblyDocument::from_json(std::string_view text) {
    json j;
    try {
        j = json::parse(text);
    } catch (const json::exception& e) {
        invalid(std::string("assembly document: invalid JSON: ") + e.what());
    }
    require_keys(j, {"schema", "version", "name", "side_convention", "head", "revisions"}, "assembly document");
    if (get_string(j["schema"], "schema") != "uzasset.assembly") invalid("assembly document: unknown schema");
    if (get_index(j["version"], "version") != 1) invalid("assembly document: unsupported version");
    AssemblyDocument doc(get_string(j["name"], "name"),
                         parse_side_convention(get_string(j["side_convention"], "side_convention")));
    if (!j["revisions"].is_array()) invalid("assembly document: revisions must be an array");
    for (const auto& rj : j["revisions"]) {
        require_keys(rj, {"number", "parent", "op", "state_sha256"}, "revision");
        const std::size_t number = get_index(rj["number"], "revision.number");
        const std::size_t parent = get_index(rj["parent"], "revision.parent");
        if (number != doc.revisions_.size() + 1) invalid("revision numbers must run 1..N in order");
        if (parent >= number) invalid("revision " + std::to_string(number) + ": parent must precede it");
        doc.head_ = parent;
        doc.apply(op_from(rj["op"]));
        if (doc.revisions_.back().state_sha256 != get_string(rj["state_sha256"], "revision.state_sha256"))
            invalid("revision " + std::to_string(number) + ": recorded state_sha256 differs from the replayed state");
    }
    const std::size_t head = get_index(j["head"], "head");
    if (head > doc.revisions_.size()) invalid("assembly document: head names an unknown revision");
    doc.head_ = head;
    return doc;
}

std::string AssemblyDocument::document_sha256() const { return sha256_hex(to_json()); }

} // namespace uzasset::assembly
