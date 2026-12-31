#include "uzasset/skin_trim.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

namespace uzasset::trim {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr std::uint32_t kMagic = 0x46546C67u, kJsonChunk = 0x4E4F534Au, kBinChunk = 0x004E4942u;
constexpr std::uint64_t kLargestJson = 1ull << 30;

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

std::uint32_t u32(const std::string& s, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, s.data() + at, 4);
    return v;
}

void put(std::string& s, std::uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); }

// A GLB of which only the JSON is read at once; the rest comes in ranges, from a file of any size or from memory.
class Glb {
public:
    using Read = std::function<std::string(std::uint64_t at, std::uint64_t size)>;

    static Glb open(const fs::path& path, const std::string& what) {
        auto in = std::make_shared<std::ifstream>(path, std::ios::binary);
        if (!*in) refuse(what + ": cannot open the file");
        const std::uint64_t size = fs::file_size(path);
        return Glb(size, [in, what](std::uint64_t at, std::uint64_t n) {
            std::string bytes(static_cast<std::size_t>(n), '\0');
            in->clear();
            in->seekg(static_cast<std::streamoff>(at));
            if (n && !in->read(bytes.data(), static_cast<std::streamsize>(n))) throw std::runtime_error(what + ": cannot read the file");
            return bytes;
        }, what);
    }
    static Glb memory(const std::string& bytes, const std::string& what) {
        return Glb(bytes.size(), [&bytes](std::uint64_t at, std::uint64_t n) { return bytes.substr(static_cast<std::size_t>(at), static_cast<std::size_t>(n)); }, what);
    }

    Json json;
    std::uint64_t size{};
    std::string what;

    const Json& at(const char* list, std::size_t i) const {
        const auto it = json.find(list);
        if (it == json.end() || !it->is_array() || i >= it->size()) refuse(what + ": index " + std::to_string(i) + " is outside " + list);
        return (*it)[i];
    }
    std::size_t count(const char* list) const {
        const auto it = json.find(list);
        return it == json.end() ? 0 : it->size();
    }
    std::string view(std::size_t i) const {
        const Json& v = at("bufferViews", i);
        return range(v, 0, v.at("byteLength").get<std::uint64_t>());
    }
    static std::size_t component_size(int type) {
        switch (type) {
            case 5120: case 5121: return 1;
            case 5122: case 5123: return 2;
            case 5125: case 5126: return 4;
            default: refuse("unknown component type " + std::to_string(type));
        }
    }
    static std::size_t components(const std::string& type) {
        static const std::map<std::string, std::size_t> table = {{"SCALAR", 1}, {"VEC2", 2}, {"VEC3", 3}, {"VEC4", 4}, {"MAT4", 16}};
        const auto it = table.find(type);
        if (it == table.end()) refuse("unsupported accessor type " + type);
        return it->second;
    }
    // The bytes of an accessor, element after element, each one element_size() long.
    static std::size_t element_size(const Json& a) { return component_size(a.at("componentType").get<int>()) * components(a.at("type").get<std::string>()); }
    std::string accessor(std::size_t i) const {
        const Json& a = at("accessors", i);
        if (a.contains("sparse") || !a.contains("bufferView")) refuse(what + ": accessor " + std::to_string(i) + " is sparse or empty, which is not supported");
        const std::size_t element = element_size(a), n = a.at("count").get<std::size_t>();
        const Json& v = at("bufferViews", a.at("bufferView").get<std::size_t>());
        const std::size_t stride = v.value("byteStride", element), offset = a.value("byteOffset", std::size_t{0});
        if (!n) return {};
        if (stride < element || offset + (n - 1) * stride + element > v.at("byteLength").get<std::uint64_t>()) refuse(what + ": accessor " + std::to_string(i) + " leaves its view");
        std::string bytes = range(v, offset, (n - 1) * stride + element);
        if (stride == element) return bytes;
        std::string tight(n * element, '\0');
        for (std::size_t k = 0; k < n; ++k) std::memcpy(tight.data() + k * element, bytes.data() + k * stride, element);
        return tight;
    }

private:
    Glb(std::uint64_t bytes, Read read, std::string name) : size(bytes), what(std::move(name)), read_(std::move(read)) {
        const std::string head = size >= 20 ? read_(0, 20) : std::string();
        if (head.size() != 20 || u32(head, 0) != kMagic || u32(head, 4) != 2 || u32(head, 8) != size) refuse(what + ": not a GLB 2.0 file");
        const std::uint64_t length = u32(head, 12);
        if (u32(head, 16) != kJsonChunk || length > kLargestJson || 20 + length > size) refuse(what + ": bad JSON chunk");
        json = Json::parse(read_(20, length));
        if (20 + length + 8 <= size) {
            const std::string bin = read_(20 + length, 8);
            bin_ = 28 + length;
            bin_size_ = u32(bin, 0);
            if (u32(bin, 4) != kBinChunk || bin_ + bin_size_ > size) refuse(what + ": bad BIN chunk");
        }
        if (count("buffers") > 1 || (count("buffers") == 1 && json["buffers"][0].contains("uri"))) refuse(what + ": only the one buffer inside the GLB is supported");
    }
    std::string range(const Json& v, std::uint64_t offset, std::uint64_t n) const {
        if (v.contains("extensions")) refuse(what + ": compressed views are not supported");
        const std::uint64_t start = v.value("byteOffset", std::uint64_t{0});
        const std::uint64_t length = v.at("byteLength").get<std::uint64_t>();
        if (offset + n > length || start + length > bin_size_) refuse(what + ": a view leaves the buffer");
        return read_(bin_ + start + offset, n);
    }

    Read read_;
    std::uint64_t bin_{}, bin_size_{};
};

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix out{};
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            for (int k = 0; k < 4; ++k) out[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
    return out;
}

Matrix local_matrix(const Json& node) {
    if (node.contains("matrix")) return node.at("matrix").get<Matrix>();
    const auto t = node.value("translation", std::array<double, 3>{0, 0, 0});
    const auto q = node.value("rotation", std::array<double, 4>{0, 0, 0, 1});
    const auto s = node.value("scale", std::array<double, 3>{1, 1, 1});
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    return {(1 - 2 * (y * y + z * z)) * s[0], 2 * (x * y + z * w) * s[0], 2 * (x * z - y * w) * s[0], 0,
            2 * (x * y - z * w) * s[1], (1 - 2 * (x * x + z * z)) * s[1], 2 * (y * z + x * w) * s[1], 0,
            2 * (x * z + y * w) * s[2], 2 * (y * z - x * w) * s[2], (1 - 2 * (x * x + y * y)) * s[2], 0,
            t[0], t[1], t[2], 1};
}

double difference(const Matrix& a, const Matrix& b) {
    double most = 0;
    for (int i = 0; i < 16; ++i) most = std::max(most, std::abs(a[i] - b[i]));
    return most;
}

std::uint32_t whole(const char* p, int type) {
    if (type == 5121) return static_cast<unsigned char>(*p);
    std::uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

bool has_weight(const char* p, int type) {
    if (type != 5126) return whole(p, type) > 0;
    float v;
    std::memcpy(&v, p, 4);
    if (!std::isfinite(v)) refuse("a weight is not a number");
    return v > 0;
}

// One JOINTS_n / WEIGHTS_n pair.
struct Influences {
    std::size_t joints{}, weights{};
};

std::vector<Influences> influences(const Glb& glb, const Json& primitive) {
    std::vector<Influences> sets;
    const Json& attributes = primitive.at("attributes");
    for (int n = 0;; ++n) {
        const auto j = attributes.find("JOINTS_" + std::to_string(n)), w = attributes.find("WEIGHTS_" + std::to_string(n));
        if (j == attributes.end() && w == attributes.end()) break;
        if (j == attributes.end() || w == attributes.end()) refuse(glb.what + ": JOINTS and WEIGHTS do not come in pairs");
        const Influences set{j->get<std::size_t>(), w->get<std::size_t>()};
        const Json &ja = glb.at("accessors", set.joints), &wa = glb.at("accessors", set.weights);
        const int jt = ja.at("componentType").get<int>(), wt = wa.at("componentType").get<int>();
        if (ja.at("type") != "VEC4" || wa.at("type") != "VEC4" || (jt != 5121 && jt != 5123) || (wt != 5121 && wt != 5123 && wt != 5126) || ja.at("count") != wa.at("count"))
            refuse(glb.what + ": the weights are not in a form of glTF 2.0");
        sets.push_back(set);
    }
    if (sets.empty()) refuse(glb.what + ": a mesh of the piece has no weights");
    return sets;
}

// One source file: which nodes the piece has in it and what its skin says.
struct Source {
    Glb glb;
    std::vector<int> parent;               // of every node, -1 for a root
    std::vector<std::size_t> mesh_nodes;   // of the piece
    std::size_t skin{};
    std::vector<std::size_t> joints;       // node of every joint
    std::vector<std::string> names;        // of every joint
    std::vector<char> weighted;            // joint carries weight in this level
    std::string inverse_binds;             // 64 bytes for each joint
};

std::string node_name(const Glb& glb, std::size_t i) { return glb.at("nodes", i).value("name", std::string()); }

Source read_source(const Piece& piece, const fs::path& path, const std::string& what) {
    Source s{Glb::open(path, what), {}, {}, {}, {}, {}, {}, {}};
    const Glb& glb = s.glb;
    if (glb.json.contains("extensionsRequired"))
        for (const Json& e : glb.json["extensionsRequired"]) {
            const std::string name = e.get<std::string>();
            if (name.rfind("KHR_materials_", 0) != 0 && name.rfind("KHR_texture_", 0) != 0 && name.rfind("EXT_texture_", 0) != 0) refuse(what + ": the extension " + name + " is not supported");
        }
    const std::size_t nodes = glb.count("nodes");
    s.parent.assign(nodes, -1);
    for (std::size_t i = 0; i < nodes; ++i)
        for (const Json& c : glb.json["nodes"][i].value("children", Json::array())) {
            const std::size_t child = c.get<std::size_t>();
            if (child >= nodes || s.parent[child] >= 0) refuse(what + ": the nodes are not a tree");
            s.parent[child] = static_cast<int>(i);
        }
    for (std::size_t i = 0; i < nodes; ++i) {  // no ring
        std::size_t steps = 0;
        for (int p = s.parent[i]; p >= 0; p = s.parent[static_cast<std::size_t>(p)])
            if (++steps > nodes) refuse(what + ": the nodes are not a tree");
    }
    if (piece.nodes.empty()) {
        for (std::size_t i = 0; i < nodes; ++i)
            if (glb.json["nodes"][i].contains("mesh") && glb.json["nodes"][i].contains("skin")) s.mesh_nodes.push_back(i);
        if (s.mesh_nodes.empty()) refuse(what + ": no mesh with a skin in the file");
    }
    for (const std::string& name : piece.nodes) {
        std::vector<std::size_t> found;
        for (std::size_t i = 0; i < nodes; ++i)
            if (glb.json["nodes"][i].contains("mesh") && node_name(glb, i) == name) found.push_back(i);
        if (found.size() != 1) refuse(what + ": " + (found.empty() ? "no mesh node" : "more than one mesh node") + " named '" + name + "'");
        if (!glb.json["nodes"][found[0]].contains("skin")) refuse(what + ": '" + name + "' has no skin");
        s.mesh_nodes.push_back(found[0]);
    }
    s.skin = glb.json["nodes"][s.mesh_nodes[0]].at("skin").get<std::size_t>();
    for (const std::size_t n : s.mesh_nodes)
        if (glb.json["nodes"][n].at("skin").get<std::size_t>() != s.skin) refuse(what + ": the meshes of one piece have more than one skin; give them as pieces");
    const Json& skin = glb.at("skins", s.skin);
    s.joints = skin.at("joints").get<std::vector<std::size_t>>();
    std::set<std::string> seen;
    for (const std::size_t j : s.joints) {
        s.names.push_back(node_name(glb, j));
        if (s.names.back().empty()) refuse(what + ": a bone without a name");
        if (!seen.insert(s.names.back()).second) refuse(what + ": two bones named '" + s.names.back() + "'");
    }
    if (!skin.contains("inverseBindMatrices")) refuse(what + ": the skin has no inverse bind matrices");
    const std::size_t binds = skin.at("inverseBindMatrices").get<std::size_t>();
    if (glb.at("accessors", binds).at("type") != "MAT4" || glb.at("accessors", binds).at("componentType") != 5126) refuse(what + ": the inverse binds are not float matrices");
    s.inverse_binds = glb.accessor(binds);
    if (s.inverse_binds.size() < s.joints.size() * 64) refuse(what + ": fewer inverse binds than bones");
    s.weighted.assign(s.joints.size(), 0);
    for (const std::size_t n : s.mesh_nodes)
        for (const Json& primitive : glb.at("meshes", glb.json["nodes"][n].at("mesh").get<std::size_t>()).at("primitives")) {
            if (primitive.contains("extensions")) refuse(what + ": extensions on a mesh (compression, variants) are not supported");
            for (const Influences& set : influences(glb, primitive)) {
                const std::string joints = glb.accessor(set.joints), weights = glb.accessor(set.weights);
                const int jt = glb.at("accessors", set.joints).at("componentType").get<int>(), wt = glb.at("accessors", set.weights).at("componentType").get<int>();
                const std::size_t js = Glb::component_size(jt), ws = Glb::component_size(wt);
                for (std::size_t k = 0; k < joints.size() / js; ++k) {
                    if (!has_weight(weights.data() + k * ws, wt)) continue;
                    const std::uint32_t joint = whole(joints.data() + k * js, jt);
                    if (joint >= s.joints.size()) refuse(what + ": a weight names a bone that is not there");
                    s.weighted[joint] = 1;
                }
            }
        }
    return s;
}

std::vector<Bone> bones_of(const Source& s, const std::vector<std::size_t>& kept) {
    std::map<std::size_t, std::size_t> joint_of;  // node -> joint
    for (std::size_t j = 0; j < s.joints.size(); ++j) joint_of[s.joints[j]] = j;
    std::vector<Bone> out;
    for (const std::size_t j : kept) {
        Bone b;
        b.name = s.names[j];
        b.rest = local_matrix(s.glb.at("nodes", s.joints[j]));
        for (int p = s.parent[s.joints[j]]; p >= 0; p = s.parent[static_cast<std::size_t>(p)]) {
            const auto it = joint_of.find(static_cast<std::size_t>(p));
            if (it != joint_of.end()) {
                b.parent = s.names[it->second];
                break;
            }
            b.rest = multiply(local_matrix(s.glb.at("nodes", static_cast<std::size_t>(p))), b.rest);
        }
        std::array<float, 16> m;
        std::memcpy(m.data(), s.inverse_binds.data() + j * 64, 64);
        std::copy(m.begin(), m.end(), b.inverse_bind.begin());
        out.push_back(std::move(b));
    }
    return out;
}

// Why two bones of one name are not the same bone; "" when they are.
std::string unlike(const Bone& a, const Bone& b) {
    const auto named = [](const std::string& p) { return p.empty() ? std::string("none") : "'" + p + "'"; };
    if (a.parent != b.parent) return "another parent (" + named(a.parent) + " and " + named(b.parent) + ")";
    char text[96];
    const double rest = difference(a.rest, b.rest), bind = difference(a.inverse_bind, b.inverse_bind);
    if (rest > kRestTolerance) {
        std::snprintf(text, sizeof text, "another rest pose (largest difference %.6g)", rest);
        return text;
    }
    if (bind > 10 * kRestTolerance) {  // a product of a whole chain in floats
        std::snprintf(text, sizeof text, "another inverse bind (largest difference %.6g)", bind);
        return text;
    }
    return {};
}

// The list of new indices of one array of the GLB; the entries are written in the order in which they are asked for.
struct Places {
    std::map<std::size_t, std::size_t> of;
    std::vector<std::size_t> order;
    std::size_t operator()(std::size_t old) {
        const auto [it, fresh] = of.emplace(old, order.size());
        if (fresh) order.push_back(old);
        return it->second;
    }
};

// Every texture a material names, also inside its extensions: an object under a key that ends in "exture".
void remap_textures(Json& value, Places& textures) {
    if (value.is_array())
        for (Json& v : value) remap_textures(v, textures);
    if (!value.is_object()) return;
    for (auto& [key, v] : value.items()) {
        const bool texture = key.size() >= 6 && key.compare(key.size() - 6, 6, "exture") == 0;
        if (key == "extras") continue;
        if (texture && v.is_object() && v.contains("index")) v["index"] = textures(v["index"].get<std::size_t>());
        remap_textures(v, textures);
    }
}

double longest(const Glb& glb, const Json& animation, const std::function<bool(const Json&)>& counts) {
    double end = 0;
    for (const Json& c : animation.at("channels")) {
        if (!counts(c)) continue;
        const Json& a = glb.at("accessors", animation.at("samplers").at(c.at("sampler").get<std::size_t>()).at("input").get<std::size_t>());
        if (a.contains("max")) end = std::max(end, a["max"][0].get<double>());
    }
    return end;
}

Level write_level(const Source& s, const std::vector<std::size_t>& kept, const std::set<std::size_t>& extra_nodes) {
    const Glb& glb = s.glb;
    Level level;
    std::vector<char> stays(glb.count("nodes"));
    const auto up = [&](std::size_t n) {
        for (int p = static_cast<int>(n); p >= 0 && !stays[static_cast<std::size_t>(p)]; p = s.parent[static_cast<std::size_t>(p)]) stays[static_cast<std::size_t>(p)] = 1;
    };
    for (const std::size_t j : kept) up(s.joints[j]);
    for (const std::size_t n : s.mesh_nodes) up(n);
    for (const std::size_t n : extra_nodes) up(n);
    std::vector<std::size_t> node_place(stays.size());
    std::size_t node_count = 0;
    for (std::size_t i = 0; i < stays.size(); ++i)
        if (stays[i]) node_place[i] = node_count++;
    std::vector<int> joint_place(s.joints.size(), -1);
    for (std::size_t k = 0; k < kept.size(); ++k) joint_place[kept[k]] = static_cast<int>(k);

    Json out = Json::object();
    out["asset"] = glb.json.at("asset");
    for (const char* key : {"extensionsUsed", "extensionsRequired", "extras"})
        if (glb.json.contains(key)) out[key] = glb.json[key];
    std::string bin;
    Json views = Json::array(), accessors = Json::array();
    const auto add_view = [&](const std::string& bytes, const Json& more) {
        while (bin.size() % 4) bin += '\0';
        Json view = {{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", bytes.size()}};
        view.update(more);
        bin += bytes;
        views.push_back(std::move(view));
        return views.size() - 1;
    };
    enum class Use { plain, vertex };
    const auto add_accessor = [&](std::size_t old, std::string bytes, Use use, bool changed) {
        Json a = glb.at("accessors", old);
        const Json& view = glb.at("bufferViews", a.at("bufferView").get<std::size_t>());
        Json more = Json::object();
        if (view.contains("target")) more["target"] = view["target"];
        const std::size_t element = Glb::element_size(a);
        if (use == Use::vertex && element % 4) {  // elements of a vertex stand on four bytes
            const std::size_t stride = (element + 3) / 4 * 4, n = bytes.size() / element;
            std::string wide(n * stride, '\0');
            for (std::size_t k = 0; k < n; ++k) std::memcpy(wide.data() + k * stride, bytes.data() + k * element, element);
            bytes = std::move(wide);
            more["byteStride"] = stride;
        }
        a["bufferView"] = add_view(bytes, more);
        a.erase("byteOffset");
        if (changed) a.erase("min"), a.erase("max");
        accessors.push_back(std::move(a));
        return accessors.size() - 1;
    };
    std::map<std::size_t, std::size_t> accessor_place;
    const auto copy = [&](std::size_t old, Use use) {
        const auto it = accessor_place.find(old);
        if (it != accessor_place.end()) return it->second;
        return accessor_place[old] = add_accessor(old, glb.accessor(old), use, false);
    };
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> joint_accessors;
    const auto copy_joints = [&](const Influences& set) {  // the zeros of an influence without weight depend on the weights too
        const auto it = joint_accessors.find({set.joints, set.weights});
        if (it != joint_accessors.end()) return it->second;
        std::string joints = glb.accessor(set.joints);
        const std::string weights = glb.accessor(set.weights);
        const int jt = glb.at("accessors", set.joints).at("componentType").get<int>(), wt = glb.at("accessors", set.weights).at("componentType").get<int>();
        const std::size_t js = Glb::component_size(jt), ws = Glb::component_size(wt);
        for (std::size_t k = 0; k < joints.size() / js; ++k) {
            const std::uint32_t old = whole(joints.data() + k * js, jt);
            const int place = old < joint_place.size() ? joint_place[old] : -1;
            if (place < 0 && has_weight(weights.data() + k * ws, wt)) throw std::logic_error("a bone with weight was left out");
            const std::uint16_t now = static_cast<std::uint16_t>(std::max(place, 0));  // never larger than the old number
            std::memcpy(joints.data() + k * js, &now, js);
        }
        return joint_accessors[{set.joints, set.weights}] = add_accessor(set.joints, std::move(joints), Use::vertex, true);
    };

    Places materials, textures, images, samplers, meshes;
    for (std::size_t i = 0; i < stays.size(); ++i) {
        if (!stays[i]) continue;
        Json node = glb.json["nodes"][i];
        if (node.contains("extensions")) refuse(glb.what + ": extensions on the node '" + node_name(glb, i) + "' are not supported");
        node.erase("camera");
        Json children = Json::array();
        for (const Json& c : node.value("children", Json::array()))
            if (stays[c.get<std::size_t>()]) children.push_back(node_place[c.get<std::size_t>()]);
        if (children.empty()) node.erase("children");
        else node["children"] = children;
        if (std::find(s.mesh_nodes.begin(), s.mesh_nodes.end(), i) != s.mesh_nodes.end()) {
            node["mesh"] = meshes(node.at("mesh").get<std::size_t>());
            node["skin"] = 0;
        } else {  // a bone that also shows another mesh
            node.erase("mesh"), node.erase("skin"), node.erase("weights");
        }
        out["nodes"].push_back(std::move(node));
    }
    for (const std::size_t old : meshes.order) {
        Json mesh = glb.at("meshes", old);
        for (Json& primitive : mesh.at("primitives")) {
            const std::vector<Influences> sets = influences(glb, primitive);
            Json& attributes = primitive.at("attributes");
            for (auto& [key, value] : attributes.items())
                if (key.rfind("JOINTS_", 0) != 0) value = copy(value.get<std::size_t>(), Use::vertex);
            for (std::size_t n = 0; n < sets.size(); ++n) attributes["JOINTS_" + std::to_string(n)] = copy_joints(sets[n]);
            const std::size_t vertices = accessors[attributes.at("POSITION").get<std::size_t>()].at("count").get<std::size_t>();
            level.vertices += vertices;
            std::size_t corners = vertices;
            if (primitive.contains("indices")) {
                primitive["indices"] = copy(primitive["indices"].get<std::size_t>(), Use::plain);
                corners = accessors[primitive["indices"].get<std::size_t>()].at("count").get<std::size_t>();
            }
            if (primitive.value("mode", 4) == 4) level.triangles += corners / 3;
            if (primitive.contains("targets"))
                for (Json& target : primitive["targets"])
                    for (auto& [key, value] : target.items()) value = copy(value.get<std::size_t>(), Use::vertex);
            if (primitive.contains("material")) primitive["material"] = materials(primitive["material"].get<std::size_t>());
        }
        out["meshes"].push_back(std::move(mesh));
    }

    Json skin = glb.at("skins", s.skin);
    std::string binds;
    Json joints = Json::array();
    for (const std::size_t j : kept) {
        binds.append(s.inverse_binds, j * 64, 64);
        joints.push_back(node_place[s.joints[j]]);
    }
    skin["joints"] = joints;
    if (skin.contains("skeleton")) {
        const std::size_t root = skin["skeleton"].get<std::size_t>();
        if (root < stays.size() && stays[root]) skin["skeleton"] = node_place[root];
        else skin.erase("skeleton");
    }
    const std::size_t old_binds = skin.at("inverseBindMatrices").get<std::size_t>();
    skin["inverseBindMatrices"] = add_accessor(old_binds, binds, Use::plain, true);
    accessors.back()["count"] = kept.size();
    out["skins"] = Json::array({skin});

    for (const std::size_t old : materials.order) {
        Json material = glb.at("materials", old);
        remap_textures(material, textures);
        out["materials"].push_back(std::move(material));
    }
    for (const std::size_t old : textures.order) {
        Json texture = glb.at("textures", old);
        if (texture.contains("source")) texture["source"] = images(texture["source"].get<std::size_t>());
        if (texture.contains("sampler")) texture["sampler"] = samplers(texture["sampler"].get<std::size_t>());
        if (texture.contains("extensions"))
            for (auto& [key, e] : texture["extensions"].items())
                if (e.is_object() && e.contains("source")) e["source"] = images(e["source"].get<std::size_t>());
        out["textures"].push_back(std::move(texture));
    }
    for (const std::size_t old : samplers.order) out["samplers"].push_back(glb.at("samplers", old));
    for (const std::size_t old : images.order) {
        Json image = glb.at("images", old);
        if (image.contains("bufferView")) image["bufferView"] = add_view(glb.view(image["bufferView"].get<std::size_t>()), Json::object());
        else if (image.value("uri", std::string()).rfind("data:", 0) != 0) refuse(glb.what + ": a picture lies outside the file");
        out["images"].push_back(std::move(image));
    }

    for (const Json& source : glb.json.value("animations", Json::array())) {
        const auto counts = [&](const Json& c) {
            const Json& target = c.at("target");
            return target.contains("node") && target["node"].get<std::size_t>() < stays.size() && stays[target["node"].get<std::size_t>()];
        };
        Json animation = source, channels = Json::array(), tracks = Json::array();
        Places sampler_place;
        level.tracks_before += source.at("channels").size();
        for (const Json& c : source.at("channels")) {
            if (c.at("target").contains("extensions")) refuse(glb.what + ": extensions on a track are not supported");
            if (!counts(c)) continue;
            Json channel = c;
            channel["target"]["node"] = node_place[c["target"]["node"].get<std::size_t>()];
            channel["sampler"] = sampler_place(c.at("sampler").get<std::size_t>());
            channels.push_back(std::move(channel));
        }
        const std::string name = source.value("name", std::string());
        if (channels.empty()) {
            level.clips_dropped.push_back(name);
            continue;
        }
        for (const std::size_t old : sampler_place.order) {
            Json track = source.at("samplers").at(old);
            track["input"] = copy(track.at("input").get<std::size_t>(), Use::plain);
            track["output"] = copy(track.at("output").get<std::size_t>(), Use::plain);
            tracks.push_back(std::move(track));
        }
        if (longest(glb, source, counts) < longest(glb, source, [](const Json&) { return true; })) level.clips_shorter.push_back(name);
        level.tracks_after += channels.size();
        ++level.clips;
        animation["channels"] = std::move(channels);
        animation["samplers"] = std::move(tracks);
        out["animations"].push_back(std::move(animation));
    }

    Json roots = Json::array();
    for (std::size_t i = 0; i < stays.size(); ++i)
        if (stays[i] && s.parent[i] < 0) roots.push_back(node_place[i]);
    Json scene = glb.count("scenes") ? glb.at("scenes", glb.json.value("scene", std::size_t{0})) : Json::object();
    scene.erase("extensions");
    scene["nodes"] = roots;
    out["scenes"] = Json::array({scene});
    out["scene"] = 0;
    while (bin.size() % 4) bin += '\0';
    out["buffers"] = Json::array({{{"byteLength", bin.size()}}});
    out["bufferViews"] = std::move(views);
    out["accessors"] = std::move(accessors);

    std::string text = out.dump();
    while (text.size() % 4) text += ' ';
    const std::uint64_t total = 28ull + text.size() + bin.size();
    if (total > 0xFFFFFFFFull) refuse(glb.what + ": the piece is larger than a GLB can be");
    level.bytes.reserve(static_cast<std::size_t>(total));
    put(level.bytes, kMagic), put(level.bytes, 2), put(level.bytes, static_cast<std::uint32_t>(total));
    put(level.bytes, static_cast<std::uint32_t>(text.size())), put(level.bytes, kJsonChunk);
    level.bytes += text;
    put(level.bytes, static_cast<std::uint32_t>(bin.size())), put(level.bytes, kBinChunk);
    level.bytes += bin;
    level.source_bytes = glb.size;
    return level;
}

// Reads the written file again and lays it beside its source: everything equal to the bit but the joint numbers, and
// those name the same bones.
void check_level(const Source& s, const std::vector<std::size_t>& kept, const Level& level) {
    const Glb now = Glb::memory(level.bytes, level.file);
    const auto fail = [&](const std::string& what) { throw std::runtime_error(level.file + " differs from its source: " + what); };
    const std::vector<std::size_t> joints = now.at("skins", 0).at("joints").get<std::vector<std::size_t>>();
    if (joints.size() != kept.size()) fail("number of bones");
    const std::string binds = now.accessor(now.at("skins", 0).at("inverseBindMatrices").get<std::size_t>());
    for (std::size_t k = 0; k < kept.size(); ++k) {
        const Json &a = s.glb.at("nodes", s.joints[kept[k]]), &b = now.at("nodes", joints[k]);
        for (const char* key : {"name", "translation", "rotation", "scale", "matrix"})
            if (a.value(key, Json()) != b.value(key, Json())) fail("bone '" + s.names[kept[k]] + "', " + key);
        if (binds.compare(k * 64, 64, s.inverse_binds, kept[k] * 64, 64) != 0) fail("inverse bind of '" + s.names[kept[k]] + "'");
    }
    std::vector<std::size_t> old_nodes = s.mesh_nodes, new_nodes;  // both in the order of the file
    std::sort(old_nodes.begin(), old_nodes.end());
    for (std::size_t i = 0; i < now.count("nodes"); ++i)
        if (now.json["nodes"][i].contains("mesh")) new_nodes.push_back(i);
    if (new_nodes.size() != old_nodes.size()) fail("number of meshes");
    for (std::size_t m = 0; m < old_nodes.size(); ++m) {
        const std::size_t n = old_nodes[m];
        if (node_name(s.glb, n) != node_name(now, new_nodes[m])) fail("name of a mesh");
        const Json &before = s.glb.at("meshes", s.glb.at("nodes", n).at("mesh").get<std::size_t>()).at("primitives"),
                   &after = now.at("meshes", now.at("nodes", new_nodes[m]).at("mesh").get<std::size_t>()).at("primitives");
        if (before.size() != after.size()) fail("parts of a mesh");
        for (std::size_t p = 0; p < before.size(); ++p) {
            const auto same = [&](const Json& a, const Json& b) { return s.glb.accessor(a.get<std::size_t>()) == now.accessor(b.get<std::size_t>()); };
            for (const auto& [key, value] : before[p].at("attributes").items())
                if (key.rfind("JOINTS_", 0) != 0 && !same(value, after[p].at("attributes").at(key))) fail(key);
            if (before[p].contains("indices") && !same(before[p]["indices"], after[p].at("indices"))) fail("order of the triangles");
            const auto sets = influences(s.glb, before[p]), now_sets = influences(now, after[p]);
            if (sets.size() != now_sets.size()) fail("influences");
            for (std::size_t i = 0; i < sets.size(); ++i) {
                const std::string a = s.glb.accessor(sets[i].joints), b = now.accessor(now_sets[i].joints), w = s.glb.accessor(sets[i].weights);
                const int jt = s.glb.at("accessors", sets[i].joints).at("componentType").get<int>(), wt = s.glb.at("accessors", sets[i].weights).at("componentType").get<int>();
                const std::size_t js = Glb::component_size(jt), ws = Glb::component_size(wt);
                for (std::size_t k = 0; k < a.size() / js; ++k)
                    if (has_weight(w.data() + k * ws, wt) && kept.at(whole(b.data() + k * js, jt)) != whole(a.data() + k * js, jt)) fail("a weight went to another bone");
            }
        }
    }
}

} // namespace

Trimmed trim_piece(const Piece& piece) {
    if (piece.levels.empty()) refuse("'" + piece.name + "' has no file");
    std::vector<Source> sources;
    for (std::size_t l = 0; l < piece.levels.size(); ++l)
        sources.push_back(read_source(piece, piece.levels[l], "'" + piece.name + "', level " + std::to_string(l)));

    std::set<std::string> wanted;  // one list for all levels
    for (const Source& s : sources)
        for (std::size_t j = 0; j < s.joints.size(); ++j)
            if (s.weighted[j]) wanted.insert(s.names[j]);
    Trimmed out;
    out.name = piece.name;
    out.bones_before = sources[0].joints.size();
    out.weighted = wanted.size();
    std::vector<std::set<std::size_t>> extra(sources.size());
    for (const std::string& name : piece.keep)
        for (std::size_t l = 0; l < sources.size(); ++l) {
            const Source& s = sources[l];
            if (std::find(s.names.begin(), s.names.end(), name) != s.names.end()) {
                wanted.insert(name);
                continue;
            }
            bool found = false;
            for (std::size_t i = 0; i < s.parent.size() && !found; ++i)
                if (node_name(s.glb, i) == name && !s.glb.json["nodes"][i].contains("mesh")) extra[l].insert(i), found = true;
            if (!found) refuse(s.glb.what + ": no bone named '" + name + "', which has to stay");
        }
    for (std::size_t l = 0; l < sources.size(); ++l) {  // parents of bones and of sockets, by the tree of every level
        const Source& s = sources[l];
        std::map<std::size_t, std::size_t> joint_of;
        for (std::size_t j = 0; j < s.joints.size(); ++j) joint_of[s.joints[j]] = j;
        std::vector<std::size_t> start(extra[l].begin(), extra[l].end());
        for (std::size_t j = 0; j < s.joints.size(); ++j)
            if (wanted.count(s.names[j])) start.push_back(s.joints[j]);
        for (const std::size_t n : start)
            for (int p = static_cast<int>(n); p >= 0; p = s.parent[static_cast<std::size_t>(p)])
                if (const auto it = joint_of.find(static_cast<std::size_t>(p)); it != joint_of.end()) wanted.insert(s.names[it->second]);
    }
    for (std::size_t l = 0; l < sources.size(); ++l) {
        const Source& s = sources[l];
        std::vector<std::size_t> kept;
        for (std::size_t j = 0; j < s.joints.size(); ++j)
            if (wanted.count(s.names[j])) kept.push_back(j);
            else if (l == 0) out.removed.push_back(s.names[j]);
        if (kept.size() != wanted.size())
            for (const std::string& name : wanted)
                if (std::find(s.names.begin(), s.names.end(), name) == s.names.end()) refuse(s.glb.what + ": the bone '" + name + "' of another level is missing");
        const std::vector<Bone> bones = bones_of(s, kept);
        if (l == 0) out.bones = bones;
        for (std::size_t k = 0; k < bones.size(); ++k) {
            if (bones[k].name != out.bones[k].name) refuse(s.glb.what + ": the bones stand in another order than in level 0, from '" + bones[k].name + "' on");
            const std::string why = unlike(out.bones[k], bones[k]);
            if (!why.empty()) refuse(s.glb.what + ": the bone '" + bones[k].name + "' has " + why + " in level 0");
        }
        Level level = write_level(s, kept, extra[l]);
        level.source = piece.levels[l];
        level.file = piece.name + (l ? "-LOD" + std::to_string(l) : std::string()) + ".glb";
        check_level(s, kept, level);
        out.levels.push_back(std::move(level));
    }
    return out;
}

std::vector<Bone> unite(const std::vector<Trimmed>& pieces) {
    std::map<std::string, std::pair<const Bone*, const Trimmed*>> all;
    std::vector<const Bone*> order;
    for (const Trimmed& piece : pieces)
        for (const Bone& bone : piece.bones) {
            const auto [it, fresh] = all.emplace(bone.name, std::make_pair(&bone, &piece));
            if (fresh) {
                order.push_back(&bone);
                continue;
            }
            const std::string why = unlike(*it->second.first, bone);
            if (!why.empty()) refuse("the bone '" + bone.name + "' has " + why + " in '" + it->second.second->name + "' and '" + piece.name + "'");
        }
    std::vector<Bone> out;
    std::set<std::string> placed;
    const std::function<void(const Bone&)> place = [&](const Bone& bone) {
        if (placed.count(bone.name)) return;
        if (!bone.parent.empty()) place(*all.at(bone.parent).first);  // a joint above it is always in the list of its piece
        placed.insert(bone.name);
        out.push_back(bone);
    };
    for (const Bone* bone : order) place(*bone);
    return out;
}

} // namespace uzasset::trim
