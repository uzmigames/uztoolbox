#include "uzasset/fbx_scene.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <type_traits>

namespace uzasset::fbx {
namespace {

using Json = nlohmann::json;
constexpr std::string_view kMagic = "UZSOURCE";
constexpr const char* kSchema = "uzasset.source/2";
constexpr const char* kFirstSchema = "uzasset.source/1";
constexpr const char* kMorphSchema = "uzasset.source/3";  // written only when a mesh has morphs, so that every other file stays as it was

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument("Scene: " + what); }

void known(const Json& object, const std::string& where, std::initializer_list<const char*> keys) {
    if (!object.is_object()) refuse(where + " must be an object");
    for (const auto& item : object.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return item.key() == k; }))
            refuse("unknown key " + where + "." + item.key());
}

// Keys that version 1 does not have.
void newer(const Json& object, const std::string& where, bool second, std::initializer_list<const char*> keys) {
    if (second) return;
    for (const char* key : keys)
        if (object.contains(key)) refuse(where + "." + key + " needs the schema " + kSchema);
}

bool yes_or_no(const Json& object, const char* key, const std::string& where, bool fallback) {
    const auto it = object.find(key);
    if (it == object.end()) return fallback;
    if (!it->is_boolean()) refuse(where + "." + key + " must be true or false");
    return it->get<bool>();
}

std::string text(const Json& object, const char* key, const std::string& where, bool optional = false) {
    const auto it = object.find(key);
    if (it == object.end() && optional) return {};
    if (it == object.end() || !it->is_string()) refuse(where + "." + key + " must be a string");
    return it->get<std::string>();
}

double real(const Json& object, const char* key, const std::string& where, double fallback) {
    const auto it = object.find(key);
    if (it == object.end()) return fallback;
    if (!it->is_number()) refuse(where + "." + key + " must be a number");
    return it->get<double>();
}

Double3 color(const Json& object, const char* key, const std::string& where, Double3 fallback) {
    const auto it = object.find(key);
    if (it == object.end()) return fallback;
    if (!it->is_array() || it->size() != 3 || !std::all_of(it->begin(), it->end(), [](const Json& v) { return v.is_number(); }))
        refuse(where + "." + key + " must be three numbers");
    return {(*it)[0].get<double>(), (*it)[1].get<double>(), (*it)[2].get<double>()};
}

class Arrays {
public:
    explicit Arrays(std::string_view block) : block_(block) {}

    std::vector<double> reals(const Json& a, const std::string& where) const {
        const View v = view(a, where);
        std::vector<double> out(v.count);
        if (v.type == "f32") {
            for (std::size_t i = 0; i < v.count; ++i) out[i] = at<float>(v, i);
        } else if (v.type == "f64") {
            for (std::size_t i = 0; i < v.count; ++i) out[i] = at<double>(v, i);
        } else {
            refuse(where + " must be f32 or f64");
        }
        return out;
    }

    std::vector<std::uint32_t> indices(const Json& a, const std::string& where) const {
        const View v = view(a, where);
        std::vector<std::uint32_t> out(v.count);
        if (v.type == "u32") {
            for (std::size_t i = 0; i < v.count; ++i) out[i] = at<std::uint32_t>(v, i);
        } else if (v.type == "i32") {
            for (std::size_t i = 0; i < v.count; ++i) {
                const auto value = at<std::int32_t>(v, i);
                if (value < 0) refuse(where + " holds a negative index");
                out[i] = static_cast<std::uint32_t>(value);
            }
        } else if (v.type == "u8") {
            for (std::size_t i = 0; i < v.count; ++i) out[i] = at<std::uint8_t>(v, i);
        } else {
            refuse(where + " must be u32, i32 or u8");
        }
        return out;
    }

    // One number per entry; the type of the array says what kind of number it is.
    void numbers(const Json& a, const std::string& where, Attribute& out) const {
        const View v = view(a, where);
        out.values.resize(v.count);
        if (v.type == "i32") {
            out.kind = Attribute::Kind::whole;
            for (std::size_t i = 0; i < v.count; ++i) out.values[i] = at<std::int32_t>(v, i);
        } else if (v.type == "u8") {
            out.kind = Attribute::Kind::flag;
            for (std::size_t i = 0; i < v.count; ++i) out.values[i] = at<std::uint8_t>(v, i);
        } else {
            out.kind = Attribute::Kind::real;
            out.values = reals(a, where);
        }
    }

    template <std::size_t N> std::vector<std::array<double, N>> rows(const Json& a, const std::string& where) const {
        const auto flat = reals(a, where);
        if (flat.size() % N) refuse(where + " must hold " + std::to_string(N) + " numbers per entry");
        std::vector<std::array<double, N>> out(flat.size() / N);
        for (std::size_t i = 0; i < flat.size(); ++i) out[i / N][i % N] = flat[i];
        return out;
    }

private:
    struct View {
        std::string type;
        std::size_t offset{}, count{};
    };

    View view(const Json& a, const std::string& where) const {
        known(a, where, {"type", "offset", "count"});
        View v;
        v.type = text(a, "type", where);
        for (const char* key : {"offset", "count"})
            if (!a.contains(key) || !a.at(key).is_number_unsigned()) refuse(where + "." + key + " must be a whole number");
        v.offset = a.at("offset").get<std::size_t>();
        v.count = a.at("count").get<std::size_t>();
        const std::size_t size = v.type == "f64" ? 8 : v.type == "u8" ? 1 : 4;
        if (v.offset > block_.size() || v.count > (block_.size() - v.offset) / size) refuse(where + " runs out of the block");
        return v;
    }

    template <class T> T at(const View& v, std::size_t i) const {
        T out;
        std::memcpy(&out, block_.data() + v.offset + i * sizeof(T), sizeof(T));
        return out;
    }

    std::string_view block_;
};

const Json& required(const Json& object, const char* key, const std::string& where) {
    const auto it = object.find(key);
    if (it == object.end()) refuse(where + "." + key + " is missing");
    return *it;
}

const Json& list(const Json& object, const char* key, const std::string& where) {
    static const Json empty = Json::array();
    const auto it = object.find(key);
    if (it == object.end()) return empty;
    if (!it->is_array()) refuse(where + "." + key + " must be a list");
    return *it;
}

Mesh read_mesh(const Json& m, const std::string& at, const Arrays& arrays, bool second, bool third) {
    known(m, at, {"name", "node", "positions", "face_sizes", "corners", "corner_normals", "vertex_normals", "corner_tangents", "uv", "colors",
                  "materials", "face_materials", "face_smooth", "skin", "attributes", "properties", "morphs"});
    newer(m, at, second, {"attributes", "properties"});
    if (!third && m.contains("morphs")) refuse(at + ".morphs needs the schema " + kMorphSchema);
    Mesh out;
    out.name = text(m, "name", at);
    out.node = m.contains("node") ? text(m, "node", at) : out.name;
    out.positions = arrays.rows<3>(required(m, "positions", at), at + ".positions");
    out.corners = arrays.indices(required(m, "corners", at), at + ".corners");
    out.face_offsets.push_back(0);
    if (m.contains("face_sizes")) {
        std::uint64_t sum = 0;
        for (const auto size : arrays.indices(m.at("face_sizes"), at + ".face_sizes")) {
            sum += size;
            if (sum > out.corners.size()) refuse(at + ".face_sizes ask for more corners than there are");
            out.face_offsets.push_back(static_cast<std::uint32_t>(sum));
        }
    } else {
        for (std::size_t c = 3; c <= out.corners.size(); c += 3) out.face_offsets.push_back(static_cast<std::uint32_t>(c));
    }
    if (m.contains("corner_normals")) out.corner_normals = arrays.rows<3>(m.at("corner_normals"), at + ".corner_normals");
    if (m.contains("vertex_normals")) out.vertex_normals = arrays.rows<3>(m.at("vertex_normals"), at + ".vertex_normals");
    if (m.contains("corner_tangents")) out.corner_tangents = arrays.rows<4>(m.at("corner_tangents"), at + ".corner_tangents");
    for (const Json& layer : list(m, "uv", at)) {
        known(layer, at + ".uv", {"name", "values"});
        out.uv_layers.push_back({text(layer, "name", at + ".uv"), arrays.rows<2>(required(layer, "values", at + ".uv"), at + ".uv.values")});
    }
    for (const Json& layer : list(m, "colors", at)) {
        known(layer, at + ".colors", {"name", "values"});
        out.color_layers.push_back({text(layer, "name", at + ".colors"), arrays.rows<4>(required(layer, "values", at + ".colors"), at + ".colors.values")});
    }
    for (const Json& slot : list(m, "materials", at)) {
        if (!slot.is_number_unsigned()) refuse(at + ".materials must be whole numbers");
        out.materials.push_back(slot.get<std::uint32_t>());
    }
    if (m.contains("face_materials")) out.face_materials = arrays.indices(m.at("face_materials"), at + ".face_materials");
    if (m.contains("face_smooth"))
        for (const auto v : arrays.indices(m.at("face_smooth"), at + ".face_smooth")) out.face_smooth.push_back(v ? 1 : 0);
    if (m.contains("skin")) {
        const Json& s = m.at("skin");
        known(s, at + ".skin", {"offsets", "bones", "weights"});
        Skin skin;
        skin.offsets = arrays.indices(required(s, "offsets", at + ".skin"), at + ".skin.offsets");
        const auto bones = arrays.indices(required(s, "bones", at + ".skin"), at + ".skin.bones");
        const auto weights = arrays.reals(required(s, "weights", at + ".skin"), at + ".skin.weights");
        if (bones.size() != weights.size()) refuse(at + ".skin: one weight per bone index");
        for (std::size_t i = 0; i < bones.size(); ++i) skin.weights.push_back({bones[i], weights[i]});
        out.skin = std::move(skin);
    }
    for (const Json& a : list(m, "attributes", at)) {
        known(a, at + ".attributes", {"name", "domain", "values"});
        Attribute attribute;
        attribute.name = text(a, "name", at + ".attributes");
        const std::string domain = text(a, "domain", at + ".attributes");
        if (domain != "vertex" && domain != "face") refuse(at + ".attributes.domain must be vertex or face");
        attribute.domain = domain == "face" ? Attribute::Domain::face : Attribute::Domain::vertex;
        arrays.numbers(required(a, "values", at + ".attributes"), at + ".attributes.values", attribute);
        out.attributes.push_back(std::move(attribute));
    }
    for (const Json& a : list(m, "morphs", at)) {
        known(a, at + ".morphs", {"name", "offsets"});
        out.morphs.push_back({text(a, "name", at + ".morphs"), arrays.rows<3>(required(a, "offsets", at + ".morphs"), at + ".morphs.offsets")});
    }
    if (m.contains("properties")) {
        const Json& all = m.at("properties");
        if (!all.is_object()) refuse(at + ".properties must be an object");
        for (const auto& item : all.items()) {
            if (!item.value().is_string()) refuse(at + ".properties." + item.key() + " must be a string");
            out.properties[item.key()] = item.value().get<std::string>();
        }
    }
    return out;
}

template <std::size_t N> bool finite(const std::array<double, N>& v) {
    return std::all_of(v.begin(), v.end(), [](double x) { return std::isfinite(x); });
}
template <std::size_t N> void all_finite(const std::vector<std::array<double, N>>& rows, const std::string& where) {
    for (const auto& r : rows)
        if (!finite(r)) refuse(where + " holds a value that is not finite");
}

void check_name(const std::string& name, const std::string& where) {
    if (name.empty()) refuse(where + " needs a name");
    // FBX joins a name and its class with a zero byte: a name with one would be cut there.
    if (name.find('\0') != std::string::npos) refuse(where + " has a zero byte in its name");
}

} // namespace

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (std::size_t r = 0; r < 4; ++r)
        for (std::size_t c = 0; c < 4; ++c)
            for (std::size_t k = 0; k < 4; ++k) out[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    return out;
}

Mat4 inverse_rigid(const Mat4& m) {
    Mat4 out{};
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) {
            out[r * 4 + c] = m[c * 4 + r];
            out[r * 4 + 3] -= m[c * 4 + r] * m[c * 4 + 3];
        }
    }
    out[15] = 1;
    return out;
}

// The rotation nearest to an almost rotation: the mean of the matrix and the inverse of its transpose, repeated.
Mat4 nearest_rotation(Mat4 m) {
    for (int step = 0; step < 4; ++step) {
        const Mat4 a = m;
        const auto cross = [&](std::size_t p, std::size_t q, std::size_t r) {
            return a[((r + 1) % 3) * 4 + p] * a[((r + 2) % 3) * 4 + q] - a[((r + 2) % 3) * 4 + p] * a[((r + 1) % 3) * 4 + q];
        };
        const double size = a[0] * cross(1, 2, 0) + a[4] * cross(1, 2, 1) + a[8] * cross(1, 2, 2);
        for (std::size_t c = 0; c < 3; ++c)
            for (std::size_t r = 0; r < 3; ++r) m[r * 4 + c] = (a[r * 4 + c] + cross((c + 1) % 3, (c + 2) % 3, r) / size) / 2;
    }
    m[12] = m[13] = m[14] = 0;
    m[15] = 1;
    return m;
}

Mat4 compose(const Double3& t, const Double4& q, const Double3& s) {
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    const double x = q[0] / n, y = q[1] / n, z = q[2] / n, w = q[3] / n;
    return {(1 - 2 * (y * y + z * z)) * s[0], 2 * (x * y - z * w) * s[1], 2 * (x * z + y * w) * s[2], t[0],
            2 * (x * y + z * w) * s[0], (1 - 2 * (x * x + z * z)) * s[1], 2 * (y * z - x * w) * s[2], t[1],
            2 * (x * z - y * w) * s[0], 2 * (y * z + x * w) * s[1], (1 - 2 * (x * x + y * y)) * s[2], t[2],
            0, 0, 0, 1};
}

void validate_scene(const Scene& scene) {
    check_name(scene.name, "the scene");
    if (scene.meshes.empty() && scene.clips.empty()) refuse("no mesh and no clip: nothing to write");
    for (std::size_t i = 0; i < scene.materials.size(); ++i) {
        const Material& m = scene.materials[i];
        check_name(m.name, "materials[" + std::to_string(i) + "]");
        if (!finite(m.base_color) || !finite(m.emissive_color) || !std::isfinite(m.emissive_factor) || !(m.roughness >= 0 && m.roughness <= 1) ||
            !(m.metallic >= 0 && m.metallic <= 1))
            refuse("material " + m.name + " has a value out of range");
        if (m.alpha_cutoff && !(*m.alpha_cutoff >= 0 && *m.alpha_cutoff <= 1)) refuse("material " + m.name + " has a value out of range");
        for (const std::string* map : {&m.base_color_map, &m.emissive_map, &m.normal_map, &m.orm_map})
            if (map->find_first_of(std::string_view("\\:\0", 3)) != std::string::npos || map->rfind('/', 0) == 0 || (!map->empty() && map->back() == '/'))
                refuse("material " + m.name + ": a map is a file relative to the document, with / between the folders");
    }
    std::set<std::string> names;
    for (std::size_t b = 0; b < scene.bones.size(); ++b) {
        const Bone& bone = scene.bones[b];
        check_name(bone.name, "bones[" + std::to_string(b) + "]");
        if (!names.insert(bone.name).second) refuse("two bones are called " + bone.name);
        if (bone.parent < -1 || bone.parent >= static_cast<int>(b)) refuse("bone " + bone.name + " must come after its parent");
        if (!(bone.length >= 0) || !std::isfinite(bone.length)) refuse("bone " + bone.name + " has a length that is not one");
        if (!finite(bone.rest)) refuse("bone " + bone.name + " has a rest matrix that is not finite");
        const Mat4 unit = multiply(inverse_rigid(bone.rest), bone.rest);
        for (std::size_t k = 0; k < 16; ++k)
            if (std::abs(unit[k] - (k % 5 == 0 ? 1.0 : 0.0)) > 1e-4) refuse("the rest matrix of bone " + bone.name + " is not a rotation with a translation");
    }
    std::set<std::string> nodes;
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& m = scene.meshes[i];
        const std::string at = "mesh " + (m.name.empty() ? std::to_string(i) : m.name);
        check_name(m.name, at);
        check_name(m.node, at + ": its object");
        if (!nodes.insert(m.node).second) refuse("two objects are called " + m.node);
        if (m.positions.empty() || m.face_count() == 0) refuse(at + " has no vertices or no polygons");
        if (m.positions.size() > 0x7fffffffu || m.corners.size() > 0x7fffffffu) refuse(at + " is too large for FBX");
        all_finite(m.positions, at + ".positions");
        if (m.face_offsets.front() != 0 || m.face_offsets.back() != m.corners.size()) refuse(at + ": the polygons do not use every corner once");
        for (std::size_t f = 0; f + 1 < m.face_offsets.size(); ++f)
            if (m.face_offsets[f + 1] < m.face_offsets[f] + 3) refuse(at + ": polygon " + std::to_string(f) + " has fewer than three corners");
        for (const auto v : m.corners)
            if (v >= m.positions.size()) refuse(at + ": a corner names a vertex that does not exist");
        const auto per = [&](std::size_t have, std::size_t want, const char* what) {
            if (have && have != want) refuse(at + ": " + what + " has " + std::to_string(have) + " entries instead of " + std::to_string(want));
        };
        per(m.corner_normals.size(), m.corners.size(), "corner_normals");
        per(m.vertex_normals.size(), m.positions.size(), "vertex_normals");
        per(m.corner_tangents.size(), m.corners.size(), "corner_tangents");
        per(m.face_materials.size(), m.face_count(), "face_materials");
        per(m.face_smooth.size(), m.face_count(), "face_smooth");
        if (!m.corner_normals.empty() && !m.vertex_normals.empty()) refuse(at + ": normals per corner or per vertex, not both");
        all_finite(m.corner_normals, at + ".corner_normals");
        all_finite(m.vertex_normals, at + ".vertex_normals");
        all_finite(m.corner_tangents, at + ".corner_tangents");
        for (const auto& layer : m.uv_layers) {
            check_name(layer.name, at + ": a UV layer");
            if (layer.values.size() != m.corners.size()) refuse(at + ": UV layer " + layer.name + " needs one value per corner");
            all_finite(layer.values, at + ".uv");
        }
        for (const auto& layer : m.color_layers) {
            check_name(layer.name, at + ": a colour layer");
            if (layer.values.size() != m.corners.size()) refuse(at + ": colour layer " + layer.name + " needs one value per corner");
            all_finite(layer.values, at + ".colors");
        }
        std::set<std::uint32_t> slots;
        for (const auto slot : m.materials) {
            if (slot >= scene.materials.size()) refuse(at + ": a material slot names a material that does not exist");
            if (!slots.insert(slot).second) refuse(at + ": two slots hold the same material");
        }
        for (const auto slot : m.face_materials)
            if (slot >= std::max<std::size_t>(m.materials.size(), 1)) refuse(at + ": a polygon names a slot that does not exist");
        std::set<std::string> attributes;
        for (const Attribute& a : m.attributes) {
            check_name(a.name, at + ": an attribute");
            if (!attributes.insert(a.name).second) refuse(at + ": two attributes are called " + a.name);
            const std::size_t want = a.domain == Attribute::Domain::face ? m.face_count() : m.positions.size();
            if (a.values.size() != want) refuse(at + ": attribute " + a.name + " has " + std::to_string(a.values.size()) + " entries instead of " + std::to_string(want));
            for (const double v : a.values)
                if (!std::isfinite(v) || (a.kind == Attribute::Kind::flag && v != 0 && v != 1) ||
                    (a.kind == Attribute::Kind::whole && (v != std::floor(v) || std::abs(v) > 0x7fffffff)))
                    refuse(at + ": attribute " + a.name + " holds a value that is not of its kind");
        }
        for (const auto& [key, value] : m.properties) check_name(key, at + ": a property");
        std::set<std::string> morphs;
        for (const Morph& a : m.morphs) {
            check_name(a.name, at + ": a morph");
            if (!morphs.insert(a.name).second) refuse(at + ": two morphs are called " + a.name);
            if (a.offsets.size() != m.positions.size()) refuse(at + ": morph " + a.name + " has " + std::to_string(a.offsets.size()) + " entries instead of " + std::to_string(m.positions.size()));
            all_finite(a.offsets, at + ": morph " + a.name);
        }
        if (m.skin) {
            const Skin& s = *m.skin;
            if (scene.bones.empty()) refuse(at + " has weights and the scene has no bones");
            if (s.offsets.size() != m.positions.size() + 1 || s.offsets.front() != 0 || s.offsets.back() != s.weights.size() ||
                !std::is_sorted(s.offsets.begin(), s.offsets.end()))
                refuse(at + ": skin.offsets must run over every vertex");
            for (std::size_t v = 0; v + 1 < s.offsets.size(); ++v)
                for (std::uint32_t k = s.offsets[v]; k < s.offsets[v + 1]; ++k) {
                    if (s.weights[k].bone >= scene.bones.size()) refuse(at + ": a weight names a bone that does not exist");
                    if (!(s.weights[k].weight >= 0) || !std::isfinite(s.weights[k].weight)) refuse(at + ": a weight is negative or not finite");
                    for (std::uint32_t j = s.offsets[v]; j < k; ++j)
                        if (s.weights[j].bone == s.weights[k].bone) refuse(at + ": vertex " + std::to_string(v) + " names a bone twice");
                }
        }
    }
    std::set<std::string> clips;
    for (const Clip& c : scene.clips) {
        check_name(c.name, "a clip");
        if (!clips.insert(c.name).second) refuse("two clips are called " + c.name);
        if (scene.bones.empty()) refuse("clip " + c.name + " needs bones");
        if (!(c.fps > 0) || !std::isfinite(c.fps)) refuse("clip " + c.name + " needs a frame rate");
        const std::size_t values = (static_cast<std::size_t>(c.frames) + 1) * scene.bones.size();
        if (c.translation.size() != values || c.rotation.size() != values || (!c.scale.empty() && c.scale.size() != values))
            refuse("clip " + c.name + " needs one value for each of its " + std::to_string(c.frames + 1) + " keys and " + std::to_string(scene.bones.size()) + " bones");
        all_finite(c.translation, "clip " + c.name + ".translation");
        all_finite(c.rotation, "clip " + c.name + ".rotation");
        all_finite(c.scale, "clip " + c.name + ".scale");
        for (const Marker& marker : c.markers) {
            check_name(marker.name, "a marker of clip " + c.name);
            if (marker.frame > c.frames) refuse("clip " + c.name + ": marker " + marker.name + " lies after its end");
        }
        for (const auto& q : c.rotation)
            if (std::abs(std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) - 1) > 1e-3) refuse("clip " + c.name + " holds a rotation that is not a unit quaternion");
    }
}

Scene parse_scene(std::string_view bytes) {
    if (bytes.size() < 16 || bytes.substr(0, 8) != kMagic) refuse("not a .uzsource file");
    std::uint64_t length = 0;
    std::memcpy(&length, bytes.data() + 8, 8);
    if (length > bytes.size() - 16) refuse("the JSON runs out of the file");
    Json doc;
    try {
        doc = Json::parse(bytes.substr(16, static_cast<std::size_t>(length)));
    } catch (const Json::exception&) {
        refuse("the JSON does not parse");
    }
    const Arrays arrays(bytes.substr(16 + static_cast<std::size_t>(length)));
    known(doc, "scene", {"schema", "units", "frame", "name", "materials", "bones", "rest", "meshes", "clips"});
    const std::string schema = text(doc, "schema", "scene");
    const bool third = schema == kMorphSchema, second = third || schema == kSchema;
    if (!second && schema != kFirstSchema) refuse(std::string("schema must be ") + kSchema + ", " + kMorphSchema + " or " + kFirstSchema);
    if (text(doc, "units", "scene") != "metres" || text(doc, "frame", "scene") != "z_up") refuse("units must be metres and frame z_up");
    Scene out;
    out.name = text(doc, "name", "scene");
    for (const Json& m : list(doc, "materials", "scene")) {
        known(m, "materials", {"name", "base_color", "emissive_color", "emissive_factor", "roughness", "metallic", "base_color_map", "emissive_map", "normal_map", "orm_map", "alpha_cutoff", "two_sided"});
        newer(m, "materials", second, {"orm_map", "alpha_cutoff", "two_sided"});
        Material material;
        material.name = text(m, "name", "materials");
        material.base_color = color(m, "base_color", "materials", material.base_color);
        material.emissive_color = color(m, "emissive_color", "materials", material.emissive_color);
        material.emissive_factor = real(m, "emissive_factor", "materials", material.emissive_factor);
        material.roughness = real(m, "roughness", "materials", material.roughness);
        material.metallic = real(m, "metallic", "materials", material.metallic);
        material.base_color_map = text(m, "base_color_map", "materials", true);
        material.emissive_map = text(m, "emissive_map", "materials", true);
        material.normal_map = text(m, "normal_map", "materials", true);
        material.orm_map = text(m, "orm_map", "materials", true);
        if (m.contains("alpha_cutoff")) material.alpha_cutoff = real(m, "alpha_cutoff", "materials", 0);
        material.two_sided = yes_or_no(m, "two_sided", "materials", false);
        if (!second)
            for (const std::string* map : {&material.base_color_map, &material.emissive_map, &material.normal_map})
                if (map->find('/') != std::string::npos) refuse("a map with a folder needs the schema " + std::string(kSchema));
        out.materials.push_back(std::move(material));
    }
    for (const Json& b : list(doc, "bones", "scene")) {
        known(b, "bones", {"name", "parent", "deform", "length"});
        newer(b, "bones", second, {"deform", "length"});
        if (!b.contains("parent") || !b.at("parent").is_number_integer()) refuse("bones.parent must be a whole number");
        out.bones.push_back({text(b, "name", "bones"), b.at("parent").get<int>(), {}, yes_or_no(b, "deform", "bones", true), real(b, "length", "bones", 0)});
    }
    if (!out.bones.empty()) {
        const auto rest = arrays.rows<16>(required(doc, "rest", "scene"), "rest");
        if (rest.size() != out.bones.size()) refuse("rest needs one matrix per bone");
        for (std::size_t b = 0; b < rest.size(); ++b) out.bones[b].rest = rest[b];
    }
    std::size_t index = 0;
    for (const Json& m : list(doc, "meshes", "scene")) out.meshes.push_back(read_mesh(m, "meshes[" + std::to_string(index++) + "]", arrays, second, third));
    for (const Json& c : list(doc, "clips", "scene")) {
        known(c, "clips", {"name", "fps", "frames", "translation", "rotation", "scale", "markers"});
        newer(c, "clips", second, {"markers"});
        Clip clip;
        clip.name = text(c, "name", "clips");
        clip.fps = real(c, "fps", "clips", 30);
        if (!c.contains("frames") || !c.at("frames").is_number_unsigned() || c.at("frames").get<std::uint64_t>() > 1000000) refuse("clips.frames must be a whole number up to 1000000");
        clip.frames = c.at("frames").get<std::uint32_t>();
        clip.translation = arrays.rows<3>(required(c, "translation", "clips"), "clips.translation");
        clip.rotation = arrays.rows<4>(required(c, "rotation", "clips"), "clips.rotation");
        if (c.contains("scale")) clip.scale = arrays.rows<3>(c.at("scale"), "clips.scale");
        for (const Json& marker : list(c, "markers", "clips")) {
            known(marker, "clips.markers", {"name", "frame"});
            if (!marker.contains("frame") || !marker.at("frame").is_number_unsigned() || marker.at("frame").get<std::uint64_t>() > clip.frames)
                refuse("clips.markers.frame must be a frame of the clip");
            clip.markers.push_back({text(marker, "name", "clips.markers"), marker.at("frame").get<std::uint32_t>()});
        }
        out.clips.push_back(std::move(clip));
    }
    validate_scene(out);
    // A rest matrix that was stored in 32 bits is a rotation only up to 0.00001; along a chain of bones that adds up.
    for (Bone& bone : out.bones) {
        const Mat4 unit = multiply(inverse_rigid(bone.rest), bone.rest);
        double off = 0;
        for (std::size_t r = 0; r < 3; ++r)
            for (std::size_t c = 0; c < 3; ++c) off = std::max(off, std::abs(unit[r * 4 + c] - (r == c ? 1.0 : 0.0)));
        if (off > 1e-12) bone.rest = nearest_rotation(bone.rest);
    }
    return out;
}

Scene load_scene(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the scene file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the scene file");
    return parse_scene(bytes);
}

std::string serialize_scene(const Scene& scene) {
    validate_scene(scene);
    std::string block;
    const auto put = [&](const char* type, const void* data, std::size_t bytes, std::size_t count) {
        while (block.size() % 8) block.push_back('\0');
        Json a = {{"type", type}, {"offset", block.size()}, {"count", count}};
        block.append(static_cast<const char*>(data), bytes);
        return a;
    };
    const auto rows = [&](const auto& v) {
        using Row = typename std::decay_t<decltype(v)>::value_type;
        return put("f64", v.data(), v.size() * sizeof(Row), v.size() * std::tuple_size_v<Row>);
    };
    const auto whole = [&](const std::vector<std::uint32_t>& v) { return put("u32", v.data(), v.size() * 4, v.size()); };
    Json doc = {{"schema", kSchema}, {"units", "metres"}, {"frame", "z_up"}, {"name", scene.name}, {"materials", Json::array()}, {"bones", Json::array()}, {"meshes", Json::array()}, {"clips", Json::array()}};
    for (const Material& m : scene.materials) {
        Json out = {{"name", m.name}, {"base_color", m.base_color}, {"emissive_color", m.emissive_color}, {"emissive_factor", m.emissive_factor}, {"roughness", m.roughness}, {"metallic", m.metallic}};
        if (!m.base_color_map.empty()) out["base_color_map"] = m.base_color_map;
        if (!m.emissive_map.empty()) out["emissive_map"] = m.emissive_map;
        if (!m.normal_map.empty()) out["normal_map"] = m.normal_map;
        if (!m.orm_map.empty()) out["orm_map"] = m.orm_map;
        if (m.alpha_cutoff) out["alpha_cutoff"] = *m.alpha_cutoff;
        if (m.two_sided) out["two_sided"] = true;
        doc["materials"].push_back(std::move(out));
    }
    std::vector<Mat4> rest;
    for (const Bone& b : scene.bones) {
        Json bone = {{"name", b.name}, {"parent", b.parent}};
        if (!b.deform) bone["deform"] = false;
        if (b.length > 0) bone["length"] = b.length;
        doc["bones"].push_back(std::move(bone));
        rest.push_back(b.rest);
    }
    if (!rest.empty()) doc["rest"] = rows(rest);
    for (const Mesh& m : scene.meshes) {
        std::vector<std::uint32_t> sizes;
        for (std::size_t f = 0; f < m.face_count(); ++f) sizes.push_back(m.face_offsets[f + 1] - m.face_offsets[f]);
        Json out = {{"name", m.name}, {"node", m.node}, {"positions", rows(m.positions)}, {"face_sizes", whole(sizes)}, {"corners", whole(m.corners)}, {"materials", m.materials}, {"uv", Json::array()}, {"colors", Json::array()}};
        if (!m.corner_normals.empty()) out["corner_normals"] = rows(m.corner_normals);
        if (!m.vertex_normals.empty()) out["vertex_normals"] = rows(m.vertex_normals);
        if (!m.corner_tangents.empty()) out["corner_tangents"] = rows(m.corner_tangents);
        for (const auto& l : m.uv_layers) out["uv"].push_back({{"name", l.name}, {"values", rows(l.values)}});
        for (const auto& l : m.color_layers) out["colors"].push_back({{"name", l.name}, {"values", rows(l.values)}});
        if (!m.face_materials.empty()) out["face_materials"] = whole(m.face_materials);
        if (!m.face_smooth.empty()) out["face_smooth"] = put("u8", m.face_smooth.data(), m.face_smooth.size(), m.face_smooth.size());
        if (m.skin) {
            std::vector<std::uint32_t> bones;
            std::vector<double> weights;
            for (const auto& w : m.skin->weights) {
                bones.push_back(w.bone);
                weights.push_back(w.weight);
            }
            out["skin"] = {{"offsets", whole(m.skin->offsets)}, {"bones", whole(bones)}, {"weights", put("f64", weights.data(), weights.size() * 8, weights.size())}};
        }
        for (const Attribute& a : m.attributes) {
            Json values;
            if (a.kind == Attribute::Kind::real) {
                values = put("f64", a.values.data(), a.values.size() * 8, a.values.size());
            } else if (a.kind == Attribute::Kind::flag) {
                const std::vector<std::uint8_t> flags(a.values.begin(), a.values.end());
                values = put("u8", flags.data(), flags.size(), flags.size());
            } else {
                const std::vector<std::int32_t> numbers(a.values.begin(), a.values.end());
                values = put("i32", numbers.data(), numbers.size() * 4, numbers.size());
            }
            out["attributes"].push_back({{"name", a.name}, {"domain", a.domain == Attribute::Domain::face ? "face" : "vertex"}, {"values", std::move(values)}});
        }
        if (!m.properties.empty()) out["properties"] = m.properties;
        for (const Morph& a : m.morphs) {
            doc["schema"] = kMorphSchema;
            out["morphs"].push_back({{"name", a.name}, {"offsets", rows(a.offsets)}});
        }
        doc["meshes"].push_back(std::move(out));
    }
    for (const Clip& c : scene.clips) {
        Json out = {{"name", c.name}, {"fps", c.fps}, {"frames", c.frames}, {"translation", rows(c.translation)}, {"rotation", rows(c.rotation)}};
        if (!c.scale.empty()) out["scale"] = rows(c.scale);
        for (const Marker& marker : c.markers) out["markers"].push_back({{"name", marker.name}, {"frame", marker.frame}});
        doc["clips"].push_back(std::move(out));
    }
    std::string head = doc.dump();
    while (head.size() % 8) head.push_back(' ');
    const std::uint64_t length = head.size();
    std::string out(kMagic);
    out.append(reinterpret_cast<const char*>(&length), 8);
    return out + head + block;
}

} // namespace uzasset::fbx
