#include "uzasset/blend_write.hpp"

#include "uzasset/blend_file.hpp"
#include "uzasset/blend_normals.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace uzasset::blend {
namespace {

using fbx::Double3;
using fbx::Double4;
using fbx::Mat4;

constexpr const char* schema =
#include "blend_schema.inc"
    ;

constexpr const char* defaults =
#include "blend_defaults.inc"
    ;

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument("export.blend: " + what); }

const Dna& our_dna() {
    static const Dna dna = Dna::from_schema(schema);
    return dna;
}

struct Ref {
    std::uint64_t old{};
};

// Rows of one block that is already in the file, all zero until set.
class Rows {
public:
    Rows(std::string& out, int structure, std::size_t base) : out_(&out), structure_(structure), base_(base) {}

    Rows row(std::size_t i) const { return {*out_, structure_, base_ + i * our_dna().structures[structure_].size}; }

    Rows& set(std::string_view path, double value) { return set(path, std::span<const double>(&value, 1)); }
    Rows& set(std::string_view path, std::initializer_list<double> values) { return set(path, std::span<const double>(values.begin(), values.size())); }
    Rows& set(std::string_view path, std::span<const double> values) {
        Dna::Place p = our_dna().place(structure_, path);
        if (p.member->pointer || values.size() > p.member->count) throw std::logic_error("blend: " + std::string(path) + " does not take these numbers");
        const std::string& t = p.member->type;
        char* to = out_->data() + base_ + p.offset;
        for (double v : values) {
            if (t == "float") to = write<float>(to, v);
            else if (t == "int") to = write<std::int32_t>(to, v);
            else if (t == "short") to = write<std::int16_t>(to, v);
            else if (t == "ushort") to = write<std::uint16_t>(to, v);
            else if (t == "char" || t == "int8_t") to = write<std::int8_t>(to, v);
            else if (t == "uchar") to = write<std::uint8_t>(to, v);
            else if (t == "int64_t") to = write<std::int64_t>(to, v);
            else if (t == "uint64_t") to = write<std::uint64_t>(to, v);
            else throw std::logic_error("blend: no number goes into " + std::string(path));
        }
        return *this;
    }
    Rows& set(std::string_view path, const std::string& text) {
        Dna::Place p = our_dna().place(structure_, path);
        if (p.member->type != "char" || p.member->pointer) throw std::logic_error("blend: no text goes into " + std::string(path));
        // The sub-version in the head of the file fills its four bytes; every other name ends with a zero.
        if (text.size() >= p.member->count && path != "subvstr") refuse("'" + text + "' is longer than the " + std::to_string(p.member->count - 1) + " bytes that Blender keeps");
        std::memcpy(out_->data() + base_ + p.offset, text.data(), text.size());
        return *this;
    }
    Rows& set(std::string_view path, const char* text) { return set(path, std::string(text)); }
    Rows& set(std::string_view path, Ref ref) {
        Dna::Place p = our_dna().place(structure_, path);
        if (!p.member->pointer) throw std::logic_error("blend: " + std::string(path) + " is no pointer");
        std::memcpy(out_->data() + base_ + p.offset, &ref.old, 8);
        return *this;
    }
    // The values that Blender gives this structure in an untouched scene (blend_defaults.inc). What the writer sets afterwards wins.
    Rows& standard() {
        const std::string& name = our_dna().structures[structure_].name;
        std::string_view table = defaults;
        std::size_t at = table.find("\n" + name + "\n");
        if (at == std::string_view::npos) throw std::logic_error("blend: no standard values of " + name);
        for (at += name.size() + 2; table.substr(at, 2) == "  ";) {
            std::size_t end = table.find('\n', at);
            std::string line(table.substr(at + 2, end - at - 2));
            std::size_t gap = line.find(' ');
            std::string path = line.substr(0, gap), value = line.substr(gap + 1);
            if (value.front() == '"') {
                set(path, value.substr(1, value.size() - 2));
            } else {
                std::istringstream in(value);
                std::vector<double> numbers{std::istream_iterator<double>(in), {}};
                set(path, std::span<const double>(numbers));
            }
            at = end + 1;
        }
        return *this;
    }
    template <class List> Rows& ends(const std::string& path, const List& refs) {
        if (refs.empty()) return *this;
        return set(path + ".first", refs.front()).set(path + ".last", refs.back());
    }
    template <class List> Rows& link(const List& refs, std::size_t i) {  // its place in a list
        if (i) set("prev", refs[i - 1]);
        if (i + 1 < refs.size()) set("next", refs[i + 1]);
        return *this;
    }

private:
    template <class T> static char* write(char* to, double value) {
        T v = static_cast<T>(value);
        std::memcpy(to, &v, sizeof(T));
        return to + sizeof(T);
    }
    std::string* out_;
    int structure_;
    std::size_t base_;
};

class Book {
public:
    std::string out = "BLENDER17-01v0503";

    Ref ref() { return {++last_ * 64}; }
    std::vector<Ref> refs(std::size_t n) {
        std::vector<Ref> all(n);
        for (Ref& r : all) r = ref();
        return all;
    }

    Rows add(const char* structure, Ref ref, std::size_t count = 1, const char* code = "DATA") {
        int index = our_dna().index.at(structure);
        std::size_t base = head(code, index, ref, count * our_dna().structures[index].size, count);
        return {out, index, base};
    }
    // Bytes without a structure; the null pointer when there are none.
    Ref raw(std::string_view bytes) {
        if (bytes.empty()) return {};
        Ref r = ref();
        std::size_t base = head("DATA", 0, r, (bytes.size() + 7) / 8 * 8, 1);
        std::memcpy(out.data() + base, bytes.data(), bytes.size());
        return r;
    }
    template <class T> Ref raw(const std::vector<T>& values) { return raw(std::string_view(reinterpret_cast<const char*>(values.data()), values.size() * sizeof(T))); }
    Ref text(const std::string& value) { return raw(std::string_view(value.c_str(), value.size() + 1)); }

    std::string finish() {
        const std::string& dna = our_dna().block;
        std::size_t base = head("DNA1", 0, ref(), dna.size(), 1);  // to the byte: Blender refuses a description with anything after its end
        std::memcpy(out.data() + base, dna.data(), dna.size());
        head("ENDB", 0, {}, 0, 0);
        return std::move(out);
    }

private:
    std::uint64_t last_{};

    std::size_t head(const char* code, int structure, Ref ref, std::size_t size, std::size_t count) {
        char head[32]{};
        std::memcpy(head, code, std::strlen(code));
        std::int32_t s = structure;
        std::int64_t bytes = static_cast<std::int64_t>(size), n = static_cast<std::int64_t>(count);
        std::memcpy(head + 4, &s, 4);
        std::memcpy(head + 8, &ref.old, 8);
        std::memcpy(head + 16, &bytes, 8);
        std::memcpy(head + 24, &n, 8);
        out.append(head, 32);
        std::size_t base = out.size();
        out.resize(base + size, '\0');
        return base;
    }
};

// ---------------------------------------------------------------- small mathematics; matrices row by row, acting on columns

using Mat3 = std::array<std::array<double, 3>, 3>;

Mat3 turn_of(const Mat4& m) { return {{{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}}}; }
Double3 place_of(const Mat4& m) { return {m[3], m[7], m[11]}; }

Mat3 transposed(const Mat3& a) {
    Mat3 t;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) t[r][c] = a[c][r];
    return t;
}
Mat3 times(const Mat3& a, const Mat3& b) {
    Mat3 p{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k) p[r][c] += a[r][k] * b[k][c];
    return p;
}
Double3 times(const Mat3& a, const Double3& v) {
    Double3 p{};
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 3; ++k) p[r] += a[r][k] * v[k];
    return p;
}
Double3 minus(const Double3& a, const Double3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

Double4 quaternion_of(const Mat3& m) {  // x, y, z, w
    double w = 1 + m[0][0] + m[1][1] + m[2][2], x = 1 + m[0][0] - m[1][1] - m[2][2], y = 1 - m[0][0] + m[1][1] - m[2][2], z = 1 - m[0][0] - m[1][1] + m[2][2];
    double most = std::max({w, x, y, z}), s = 0.5 / std::sqrt(most);
    if (most == w) return {(m[2][1] - m[1][2]) * s, (m[0][2] - m[2][0]) * s, (m[1][0] - m[0][1]) * s, w * s};
    if (most == x) return {x * s, (m[0][1] + m[1][0]) * s, (m[0][2] + m[2][0]) * s, (m[2][1] - m[1][2]) * s};
    if (most == y) return {(m[0][1] + m[1][0]) * s, y * s, (m[1][2] + m[2][1]) * s, (m[0][2] - m[2][0]) * s};
    return {(m[0][2] + m[2][0]) * s, (m[1][2] + m[2][1]) * s, z * s, (m[1][0] - m[0][1]) * s};
}
Double4 times(const Double4& a, const Double4& b) {
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

// The angle about its own axis by which a bone stands off from the bone that was turned the shortest way from +Y.
double roll_of(const Mat3& turn) {
    double x = turn[0][1], y = turn[1][1], z = turn[2][1];
    Mat3 shortest{{{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}}};
    if (1 + y > 1e-6) {
        double k = 1 / (1 + y);
        shortest = {{{1 - x * x * k, x, -x * z * k}, {-x, y, -z}, {-x * z * k, z, 1 - z * z * k}}};
    }
    Mat3 rest = times(transposed(shortest), turn);
    return std::atan2(rest[0][2], rest[0][0]);
}

double linear_of(double srgb) { return srgb <= 0.04045 ? srgb / 12.92 : std::pow((srgb + 0.055) / 1.055, 2.4); }

// ---------------------------------------------------------------- names

class Names {  // each once; a second one gets .001 as Blender does it
public:
    std::string once(const std::string& wanted, std::size_t most = 255) {
        std::string name = wanted;
        for (int i = 1; used_.contains(name); ++i) {
            std::string number = std::to_string(i);
            name = wanted + "." + std::string(number.size() < 3 ? 3 - number.size() : 0, '0') + number;
        }
        if (name.empty() || name.size() > most) refuse("the name '" + name + "' has " + std::to_string(name.size()) + " bytes; 1 to " + std::to_string(most) + " fit");
        used_.insert(name);
        return name;
    }

private:
    std::unordered_set<std::string> used_;
};

// ---------------------------------------------------------------- nodes of a material

enum Kind { real = 0, vector = 1, colour = 2, shader = 3 };

struct Socket {
    std::string identifier, name, idname;
    int type{};
    int flag{64};
    std::array<double, 4> value{};
    double max{1};
    Ref ref{}, link{};
};

struct Node {
    std::string idname, name;
    int type{}, flag{3}, custom1{}, custom2{};
    double x{}, y{}, width{140};
    std::vector<Socket> in, out;
    Ref image{};
    const char* storage{};
    Ref ref{};
};

Socket value_socket(const std::string& name, double value, double max = 1, const char* idname = "NodeSocketFloatFactor") { return {name, name, idname, real, 64, {value}, max}; }
Socket colour_socket(const std::string& name, const Double3& c = {0.5, 0.5, 0.5}) { return {name, name, "NodeSocketColor", colour, 64, {c[0], c[1], c[2], 1}}; }
Socket vector_socket(const std::string& name, int flag = 64) { return {name, name, "NodeSocketVector", vector, flag}; }
Socket shader_socket(const std::string& name) { return {name, name, "NodeSocketShader", shader}; }

struct Tree {
    struct Link {
        std::size_t from, out, to, in;
    };
    std::deque<Node> nodes;
    std::vector<Link> links;
    Names names;

    std::size_t add(Node node) {
        node.name = names.once(node.name, 63);
        nodes.push_back(std::move(node));
        return nodes.size() - 1;
    }
    void link(std::size_t from, const char* out, std::size_t to, std::size_t in) {
        const std::vector<Socket>& all = nodes[from].out;
        auto found = std::find_if(all.begin(), all.end(), [&](const Socket& s) { return s.name == out; });
        links.push_back({from, static_cast<std::size_t>(found - all.begin()), to, in});
    }

    void write(Book& book, Ref tree, Ref owner) {
        std::vector<Ref> node_refs, link_refs = book.refs(links.size());
        for (Node& n : nodes) {
            node_refs.push_back(n.ref = book.ref());
            for (std::vector<Socket>* side : {&n.in, &n.out})
                for (Socket& s : *side) s.ref = book.ref();
        }
        for (std::size_t i = 0; i < links.size(); ++i) nodes[links[i].to].in[links[i].in].link = link_refs[i];

        Rows t = book.add("bNodeTree", tree);
        t.set("id.name", "NTShader Nodetree").set("id.flag", 1024).set("owner_id", owner).set("idname", "ShaderNodeTree");
        t.ends("nodes", node_refs).ends("links", link_refs);
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const Node& n = nodes[i];
            auto refs_of = [](const std::vector<Socket>& all) {
                std::vector<Ref> refs;
                for (const Socket& s : all) refs.push_back(s.ref);
                return refs;
            };
            std::vector<Ref> in = refs_of(n.in), out = refs_of(n.out);
            Ref storage = n.storage ? book.ref() : Ref{};
            Rows row = book.add("bNode", n.ref);
            row.link(node_refs, i).set("name", n.name).set("identifier", static_cast<double>(i + 1)).set("flag", 65536 + n.flag).set("idname", n.idname);
            row.set("type", n.type).set("custom1", n.custom1).set("custom2", n.custom2).set("id", n.image).set("storage", storage);
            row.set("location", {n.x, n.y}).set("width", n.width).set("height", 100).ends("inputs", in).ends("outputs", out);
            if (storage.old) {
                Rows s = book.add(n.storage, storage);
                if (std::string(n.storage) == "NodeShaderNormalMap") s.set("base", 1);
                if (std::string(n.storage) == "NodeTexImage") {
                    // As Blender saves an untouched picture node: a texture mapping that changes nothing.
                    s.set("base.tex_mapping.size", {1, 1, 1}).set("base.tex_mapping.projx", 1).set("base.tex_mapping.projy", 2).set("base.tex_mapping.projz", 3);
                    s.set("base.tex_mapping.mat", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}).set("base.tex_mapping.max", {1, 1, 1});
                    s.set("base.color_mapping.bright", 1).set("base.color_mapping.contrast", 1).set("base.color_mapping.saturation", 1);
                    s.set("base.color_mapping.blend_color", {0.8, 0.8, 0.8}).set("iuser.frames", 100).set("iuser.sfra", 1);
                }
            }
            write_sockets(book, n.in, in, 1);
            write_sockets(book, n.out, out, 2);
        }
        for (std::size_t i = 0; i < links.size(); ++i) {
            const Link& l = links[i];
            const Node &from = nodes[l.from], &to = nodes[l.to];
            book.add("bNodeLink", link_refs[i]).link(link_refs, i).set("fromnode", from.ref).set("tonode", to.ref).set("fromsock", from.out[l.out].ref).set("tosock", to.in[l.in].ref).set("flag", 2);
        }
    }

private:
    static void write_sockets(Book& book, const std::vector<Socket>& sockets, const std::vector<Ref>& refs, int side) {
        for (std::size_t i = 0; i < sockets.size(); ++i) {
            const Socket& s = sockets[i];
            Ref value = s.type == shader ? Ref{} : book.ref();
            Rows row = book.add("bNodeSocket", s.ref);
            row.link(refs, i).set("identifier", s.identifier).set("name", s.name).set("type", s.type).set("flag", s.flag).set("limit", side == 1 ? 1 : 4095);
            row.set("in_out", side).set("idname", s.idname).set("default_value", value).set("link", s.link);
            if (s.type == real) book.add("bNodeSocketValueFloat", value).set("value", s.value[0]).set("max", s.max);
            if (s.type == colour) book.add("bNodeSocketValueRGBA", value).set("value", std::span<const double>(s.value));
            if (s.type == vector) book.add("bNodeSocketValueVector", value).set("min", -1).set("max", 1).set("dimensions", 3);
        }
    }
};

// ---------------------------------------------------------------- the file

class Writer {
public:
    Writer(const fbx::Scene& scene, const Options& options) : scene_(scene), options_(options) {}

    Written run() {
        prepare();
        settings();
        for (std::size_t i = 0; i < scene_.meshes.size(); ++i) mesh_object(i);
        if (rigged()) {
            rig_object();
            armature();
        }
        for (std::size_t i = 0; i < scene_.meshes.size(); ++i) mesh_data(i);
        for (std::size_t i = 0; i < scene_.materials.size(); ++i) material(i);
        for (const auto& [key, image] : images_) write_image(key, image);
        for (std::size_t i = 0; i < scene_.clips.size(); ++i) action(i);
        result_.images = images_.size();
        std::string plain = book_.finish();
        result_.plain_bytes = plain.size();
        result_.bytes = options_.compress ? gzip(plain) : std::move(plain);
        return std::move(result_);
    }

private:
    struct Picture {
        Ref ref;
        std::string name;
        int users{};
    };
    using PictureKey = std::tuple<std::string, bool, int>;  // path, is data, way of the alpha channel

    const fbx::Scene& scene_;
    const Options& options_;
    Book book_;
    Written result_;
    Ref scene_ref_, rig_ref_, armature_ref_;
    std::vector<Ref> object_refs_, mesh_refs_, material_refs_, action_refs_;
    std::vector<std::string> object_names_, mesh_names_, material_names_, clip_names_;
    std::vector<int> material_users_;
    std::map<PictureKey, Picture> images_;
    Names image_names_;
    std::string rig_name_;

    bool rigged() const { return !scene_.bones.empty(); }
    void note(std::string text) { result_.notes.push_back(std::move(text)); }

    template <class List, class Name> std::vector<std::string> named(const List& all, const char* what, Names& names, Name name) {
        std::vector<std::string> given;
        for (const auto& one : all) {
            given.push_back(names.once(name(one)));
            if (given.back() != name(one)) note(std::string(what) + " '" + name(one) + "' comes twice; the second one is called '" + given.back() + "'");
        }
        return given;
    }

    void prepare() {
        Names objects, meshes, materials, clips;
        object_names_ = named(scene_.meshes, "object", objects, [](const fbx::Mesh& m) { return m.node; });
        mesh_names_ = named(scene_.meshes, "mesh", meshes, [](const fbx::Mesh& m) { return m.name; });
        material_names_ = named(scene_.materials, "material", materials, [](const fbx::Material& m) { return m.name; });
        clip_names_ = named(scene_.clips, "clip", clips, [](const fbx::Clip& c) { return c.name; });
        if (rigged()) rig_name_ = objects.once(rig_name(scene_));
        if (rigged() && rig_name_ != rig_name(scene_)) note("a mesh is called '" + rig_name(scene_) + "' already; the skeleton is called '" + rig_name_ + "'");
        if (!scene_.clips.empty() && !rigged()) refuse("the document has clips and no bones");
        for (const fbx::Clip& c : scene_.clips)
            if (c.fps != scene_.clips.front().fps) refuse("clips of " + std::to_string(scene_.clips.front().fps) + " and " + std::to_string(c.fps) + " frames a second; a .blend has one rate");
        for (const fbx::Bone& b : scene_.bones) {
            if (b.name.empty() || b.name.size() > 63) refuse("the bone name '" + b.name + "' does not fit into 63 bytes");
            if (b.name.find_first_of("\"\\") != std::string::npos) refuse("the bone name '" + b.name + "' has a quotation mark or a backslash");
        }
        scene_ref_ = book_.ref();
        rig_ref_ = rigged() ? book_.ref() : Ref{};
        armature_ref_ = rigged() ? book_.ref() : Ref{};
        object_refs_ = book_.refs(scene_.meshes.size());
        mesh_refs_ = book_.refs(scene_.meshes.size());
        material_refs_ = book_.refs(scene_.materials.size());
        action_refs_ = book_.refs(scene_.clips.size());
        material_users_.assign(scene_.materials.size(), 0);
        for (const fbx::Mesh& m : scene_.meshes)
            for (std::uint32_t slot : m.materials) ++material_users_[slot];
    }

    // Window, scene and collection: what Blender wants to find in a file besides the data.
    void settings() {
        Book& b = book_;
        Ref win = b.ref(), hook = b.ref(), ws = b.ref(), lay = b.ref(), rel = b.ref(), screen = b.ref(), area = b.ref(), view = b.ref(), region_view = b.ref();
        Ref layer = b.ref(), lc = b.ref(), collection = b.ref(), tools = b.ref(), shutter = b.ref();
        std::vector<Ref> eyes = b.refs(2);
        std::vector<Ref> corner = b.refs(4), edge = b.refs(4), region = b.refs(2);

        b.add("FileGlobal", b.ref(), 1, "GLOB").set("subvstr", "  31").set("subversion", 31).set("minversion", 405).set("minsubversion", 85)
            .set("curscreen", screen).set("curscene", scene_ref_).set("cur_view_layer", layer).set("colorspace_scene_linear_name", "Linear Rec.709")
            .set("colorspace_scene_linear_to_xyz", {0.41239086, 0.21263908, 0.01933082, 0.35758480, 0.71516907, 0.11919463, 0.18048124, 0.07219274, 0.95053244});

        b.add("wmWindowManager", b.ref(), 1, "WM").set("id.name", "WMWinMan").set("id.us", 1).ends("windows", std::vector<Ref>{win}).set("file_saved", 1);
        b.add("wmWindow", win).set("scene", scene_ref_).set("view_layer_name", "ViewLayer").set("workspace_hook", hook).set("winid", 1).set("sizex", 1920).set("sizey", 1080);
        b.add("WorkSpaceInstanceHook", hook).set("active", ws).set("act_layout", lay);
        b.add("WorkSpace", ws, 1, "WS").set("id.name", "WSLayout").set("id.us", 1).ends("layouts", std::vector<Ref>{lay}).ends("hook_layout_relations", std::vector<Ref>{rel});
        b.add("WorkSpaceLayout", lay).set("screen", screen).set("name", "Layout");
        b.add("WorkSpaceDataRelation", rel).set("parent", hook).set("value", lay).set("parentid", 1);
        b.add("bScreen", screen, 1, "SN").set("id.name", "SRLayout").set("id.us", 1).ends("vertbase", corner).ends("edgebase", edge).ends("areabase", std::vector<Ref>{area}).set("scene", scene_ref_).set("winid", 1);
        const double at[4][2] = {{0, 0}, {0, 1079}, {1919, 1079}, {1919, 0}};
        for (std::size_t i = 0; i < 4; ++i) {
            b.add("ScrVert", corner[i]).link(corner, i).set("vec.x", at[i][0]).set("vec.y", at[i][1]);
            std::size_t next = (i + 1) % 4;
            b.add("ScrEdge", edge[i]).link(edge, i).set("v1", corner[std::min(i, next)]).set("v2", corner[std::max(i, next)]);
        }
        b.add("ScrArea", area).set("v1", corner[0]).set("v2", corner[1]).set("v3", corner[2]).set("v4", corner[3]).set("totrct.xmax", 1919).set("totrct.ymax", 1079).set("spacetype", 1)
            .set("butspacetype", 1).set("winx", 1920).set("winy", 1080).set("headertype", 1).set("region_active_win", -1).ends("spacedata", std::vector<Ref>{view}).ends("regionbase", region);
        b.add("ARegion", region[0]).link(region, 0).set("regiontype", 1).set("alignment", 1);
        b.add("ARegion", region[1]).link(region, 1).set("regiondata", region_view);
        const double quarter = 0.7071068;
        b.add("RegionView3D", region_view).set("viewquat", {quarter, quarter, 0, 0}).set("dist", 6).set("persp", 1);
        b.add("View3D", view).standard().set("viewquat", {quarter, quarter, 0, 0}).set("dist", 6).set("persp", 1).set("flag2", 786456).set("gridflag", 23);

        double fps = scene_.clips.empty() ? 30 : scene_.clips.front().fps, whole = std::max(1.0, std::round(fps));
        double last = scene_.clips.empty() ? 0 : scene_.clips.front().frames;
        b.add("Scene", scene_ref_, 1, "SC").standard().set("id.name", "SCScene").set("id.us", 1).set("toolsettings", tools).set("r.efra", last).set("r.frs_sec", whole).set("r.frs_sec_base", whole / fps)
            .set("r.mblur_shutter_curve.cm[0].totpoint", 3).set("r.mblur_shutter_curve.cm[0].curve", shutter).ends("r.views", eyes)
            .ends("view_layers", std::vector<Ref>{layer}).set("master_collection", collection);
        // A shutter that is open for the whole frame. Cycles reads this curve in every render and crashes when it is not there.
        Rows points = b.add("CurveMapPoint", shutter, 3);
        for (std::size_t i = 0; i < 3; ++i) points.row(i).set("x", 0.5 * static_cast<double>(i)).set("y", 1);
        b.add("SceneRenderView", eyes[0]).link(eyes, 0).set("name", "left").set("suffix", "_L");
        b.add("SceneRenderView", eyes[1]).link(eyes, 1).set("name", "right").set("suffix", "_R");
        b.add("ToolSettings", tools).standard();
        b.add("ViewLayer", layer).standard().set("name", "ViewLayer").ends("layer_collections", std::vector<Ref>{lc}).set("active_collection", lc);
        b.add("LayerCollection", lc).set("collection", collection);
        std::vector<Ref> objects = object_refs_;
        if (rigged()) objects.push_back(rig_ref_);
        std::vector<Ref> members = b.refs(objects.size());
        b.add("Collection", collection).set("id.name", "GRScene Collection").set("id.flag", 1024).set("owner_id", scene_ref_).ends("gobject", members).set("flag", 32).set("color_tag", -1);
        for (std::size_t i = 0; i < members.size(); ++i) b.add("CollectionObject", members[i]).link(members, i).set("ob", objects[i]);
    }

    Rows object(Ref ref, const std::string& name, int type, Ref data) {
        Rows o = book_.add("Object", ref, 1, "OB");
        o.standard().set("id.name", "OB" + name).set("id.us", 1).set("type", type).set("data", data).set("size", {1, 1, 1}).set("dscale", {1, 1, 1}).set("quat", {1, 0, 0, 0}).set("dquat", {1, 0, 0, 0});
        o.set("rotAxis", {0, 1, 0}).set("drotAxis", {0, 1, 0}).set("parentinv", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}).set("constinv", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
        o.set("actcol", 1).set("flag", 2048).set("protectflag", 1024).set("trackflag", 1).set("upflag", 2).set("rotmode", 1).set("dt", 5).set("empty_drawtype", 2).set("empty_drawsize", 1);
        o.set("dupfacesca", 1).set("col", {1, 1, 1, 1});
        return o;
    }

    void mesh_object(std::size_t i) {
        const fbx::Mesh& m = scene_.meshes[i];
        Rows o = object(object_refs_[i], object_names_[i], 1, mesh_refs_[i]);
        std::size_t slots = m.materials.size();
        Ref modifier = m.skin ? book_.ref() : Ref{};
        Ref group = m.properties.empty() ? Ref{} : book_.ref();
        o.set("totcol", static_cast<double>(slots)).set("id.properties", group);
        if (m.skin) o.set("parent", rig_ref_).ends("modifiers", std::vector<Ref>{modifier});
        // Rows points into the file, which grows from here on; its own offsets stay right.
        Ref mat = book_.raw(std::vector<std::uint64_t>(slots)), bits = book_.raw(std::vector<char>(slots));
        o.set("mat", mat).set("matbits", bits);
        if (m.skin)
            book_.add("ArmatureModifierData", modifier).set("modifier.type", 8).set("modifier.mode", 3).set("modifier.ui_expand_flag", 1).set("modifier.persistent_uid", 77).set("modifier.name", "Armature")
                .set("deformflag", 1).set("object", rig_ref_);
        custom_values(group, m);
    }

    // Texts by name. The scripts of a pipeline look for them on the object or on its mesh; both have them.
    void custom_values(Ref group, const fbx::Mesh& m) {
        if (!group.old) return;
        std::vector<Ref> entries = book_.refs(m.properties.size());
        book_.add("IDProperty", group).set("type", 6).set("name", "user_properties").set("len", static_cast<double>(entries.size())).ends("data.group", entries);
        std::size_t k = 0;
        for (const auto& [name, value] : m.properties) {
            if (name.empty() || name.size() > 63) refuse("the name of the value '" + name + "' does not fit into 63 bytes");
            Rows entry = book_.add("IDProperty", entries[k]).link(entries, k).set("name", name).set("len", static_cast<double>(value.size() + 1)).set("totallen", static_cast<double>(value.size() + 1));
            entry.set("data.pointer", book_.text(value));
            ++k;
        }
    }

    // ------------------------------------------------------------ meshes

    struct Layer {
        std::string name;
        int type, domain;
        std::size_t size;
        Ref data;
    };

    template <class T, std::size_t N, class List> static std::vector<std::array<T, N>> narrowed(const List& values) {
        std::vector<std::array<T, N>> out(values.size());
        for (std::size_t i = 0; i < values.size(); ++i)
            for (std::size_t k = 0; k < N; ++k) out[i][k] = static_cast<T>(values[i][k]);
        return out;
    }

    void mesh_data(std::size_t i) {
        const fbx::Mesh& m = scene_.meshes[i];
        const std::string what = "mesh '" + m.node + "': ";
        std::size_t faces = m.face_offsets.size() - 1;

        std::vector<std::array<std::int32_t, 2>> edges;
        std::vector<std::int32_t> corner_edge(m.corners.size()), corner_vertex(m.corners.begin(), m.corners.end()), offsets(m.face_offsets.begin(), m.face_offsets.end());
        std::unordered_map<std::uint64_t, std::int32_t> known;
        for (std::size_t f = 0; f < faces; ++f)
            for (std::uint32_t c = m.face_offsets[f]; c < m.face_offsets[f + 1]; ++c) {
                std::uint32_t a = m.corners[c], b = m.corners[c + 1 == m.face_offsets[f + 1] ? m.face_offsets[f] : c + 1];
                auto [found, is_new] = known.emplace(std::uint64_t{std::min(a, b)} << 32 | std::max(a, b), static_cast<std::int32_t>(edges.size()));
                if (is_new) edges.push_back({static_cast<std::int32_t>(a), static_cast<std::int32_t>(b)});
                corner_edge[c] = found->second;
            }

        std::vector<Ref> slots;
        for (std::uint32_t s : m.materials) slots.push_back(material_refs_[s]);
        std::vector<std::uint32_t> groups = bones_of(m, what);
        std::vector<Ref> group_refs = book_.refs(groups.size());
        Ref attributes = book_.ref(), weights = m.skin ? book_.ref() : Ref{};
        Ref group = m.properties.empty() ? Ref{} : book_.ref();

        Rows me = book_.add("Mesh", mesh_refs_[i], 1, "ME").standard();
        me.set("id.name", "ME" + mesh_names_[i]).set("id.us", 1).set("id.properties", group).set("totvert", static_cast<double>(m.positions.size())).set("totedge", static_cast<double>(edges.size()));
        me.set("totpoly", static_cast<double>(faces)).set("totloop", static_cast<double>(m.corners.size())).set("size", {1, 1, 1}).set("texflag", 3).set("editflag", 1);
        me.set("attributes_active_index", -1).set("totcol", static_cast<double>(slots.size())).ends("vertex_group_names", group_refs).set("attribute_storage.dna_attributes", attributes);
        me.set("mat", book_.raw(slots)).set("poly_offset_indices", book_.raw(offsets));

        std::vector<Layer> layers;
        std::set<std::string> taken{"position", "sharp_face", "material_index", "custom_normal", "sharp_edge", "uv_seam"};
        auto layer = [&](const std::string& name, int type, int domain, const auto& values) { layers.push_back({name, type, domain, values.size(), book_.raw(values)}); };
        auto free_name = [&](const std::string& name) {
            if (name.empty() || name.size() > 67) refuse(what + "the name of the layer '" + name + "' does not fit into 67 bytes");
            if (name.front() == '.' || !taken.insert(name).second) refuse(what + "the layer '" + name + "' has a name that is taken or belongs to Blender");
        };
        std::vector<std::array<float, 3>> points = narrowed<float, 3>(m.positions);
        layer("position", 7, 0, points);
        layer(".edge_verts", 4, 1, edges);
        layer(".corner_vert", 3, 3, corner_vertex);
        layer(".corner_edge", 3, 3, corner_edge);
        std::vector<std::uint8_t> flat;
        for (auto smooth : m.face_smooth) flat.push_back(!smooth);
        if (!flat.empty()) layer("sharp_face", 0, 2, flat);
        if (!m.face_materials.empty()) layer("material_index", 3, 2, std::vector<std::int32_t>(m.face_materials.begin(), m.face_materials.end()));
        if (m.skin && !(m.corner_normals.empty() && m.vertex_normals.empty())) {
            // A normal kept as a vector stays in the rest pose while the body moves; the packed form follows it.
            std::vector<Double3> wanted = m.corner_normals;
            if (wanted.empty())
                for (std::uint32_t v : m.corners) wanted.push_back(m.vertex_normals[v]);
            PackedNormals n = pack_normals({points, offsets, corner_vertex, corner_edge, edges.size(), flat}, wanted);
            layer("custom_normal", 2, 3, n.pairs);
            layer("sharp_edge", 0, 1, n.sharp);
            std::ostringstream said;
            said << what << "the normals are packed so that they follow the pose, at most " << n.largest << " degrees off";
            if (n.unsure) said << "; at " << n.unsure << " points whose faces nearly cancel each other Blender's rounding decides, up to 1 degree";
            if (n.split) said << "; at " << n.split << " folded points every face stands alone (marked sharp)";
            note(said.str());
        } else if (!m.corner_normals.empty()) layer("custom_normal", 7, 3, narrowed<float, 3>(m.corner_normals));
        else if (!m.vertex_normals.empty()) layer("custom_normal", 7, 0, narrowed<float, 3>(m.vertex_normals));
        if (!m.corner_tangents.empty()) note(what + "the tangents are not written; Blender computes them from UV and normals");
        for (const fbx::UvLayer& uv : m.uv_layers) {
            free_name(uv.name);
            layer(uv.name, 6, 3, narrowed<float, 2>(uv.values));
        }
        for (const fbx::ColorLayer& c : m.color_layers) {
            free_name(c.name);
            colour_layer(c, what, layer);
        }
        for (const fbx::Attribute& a : m.attributes) {
            free_name(a.name);
            int domain = a.domain == fbx::Attribute::Domain::vertex ? 0 : 2;
            if (a.kind == fbx::Attribute::Kind::whole) {
                std::vector<std::int32_t> wholes;
                for (double v : a.values) {
                    if (std::abs(v) > 2147483647) refuse(what + "a value of '" + a.name + "' is too large for a whole number of Blender");
                    wholes.push_back(static_cast<std::int32_t>(v));
                }
                layer(a.name, 3, domain, wholes);
            } else if (a.kind == fbx::Attribute::Kind::flag) {
                std::vector<std::uint8_t> flags;
                for (double v : a.values) flags.push_back(v != 0);
                layer(a.name, 0, domain, flags);
            } else {
                std::vector<float> reals;
                bool rounded = false;
                for (double v : a.values) {
                    reals.push_back(static_cast<float>(v));
                    rounded = rounded || reals.back() != v;
                }
                if (rounded) note(what + "the values of '" + a.name + "' are rounded to the nearest number of 32 bits");
                layer(a.name, 5, domain, reals);
            }
        }

        me.set("attribute_storage.dna_attributes_num", static_cast<double>(layers.size()));
        std::vector<Ref> arrays = book_.refs(layers.size());
        Rows rows = book_.add("Attribute", attributes, layers.size());
        for (std::size_t k = 0; k < layers.size(); ++k) {
            const Layer& l = layers[k];
            rows.row(k).set("data_type", l.type).set("domain", l.domain).set("data", arrays[k]).set("name", book_.text(l.name));
            book_.add("AttributeArray", arrays[k]).set("data", l.data).set("size", static_cast<double>(l.size));
        }
        if (!m.uv_layers.empty()) me.set("active_uv_map_attribute", book_.text(m.uv_layers.front().name)).set("default_uv_map_attribute", book_.text(m.uv_layers.front().name));
        if (!m.color_layers.empty()) me.set("active_color_attribute", book_.text(m.color_layers.front().name)).set("default_color_attribute", book_.text(m.color_layers.front().name));

        for (std::size_t k = 0; k < groups.size(); ++k) book_.add("bDeformGroup", group_refs[k]).link(group_refs, k).set("name", scene_.bones[groups[k]].name);
        if (m.skin) skin(m, groups, weights, me);
        custom_values(group, m);
    }

    template <class Add> void colour_layer(const fbx::ColorLayer& c, const std::string& what, Add& layer) {
        // The values of the document are those of sRGB. In whole steps of 1/255 a byte holds them exactly; others go into the
        // colour layer of Blender with 32 bits, which is linear.
        bool bytes = std::all_of(c.values.begin(), c.values.end(), [](const Double4& v) {
            return std::all_of(v.begin(), v.end(), [](double x) { return x >= 0 && x <= 1 && std::abs(x * 255 - std::round(x * 255)) < 1e-4; });
        });
        if (bytes) {
            std::vector<std::array<std::uint8_t, 4>> values(c.values.size());
            for (std::size_t k = 0; k < values.size(); ++k)
                for (int q = 0; q < 4; ++q) values[k][q] = static_cast<std::uint8_t>(std::lround(c.values[k][q] * 255));
            layer(c.name, 9, 3, values);
            return;
        }
        std::vector<std::array<float, 4>> values(c.values.size());
        for (std::size_t k = 0; k < values.size(); ++k)
            for (int q = 0; q < 4; ++q) values[k][q] = static_cast<float>(q < 3 ? linear_of(c.values[k][q]) : c.values[k][q]);
        note(what + "the colours '" + c.name + "' are written as linear values of 32 bits");
        layer(c.name, 10, 3, values);
    }

    std::vector<std::uint32_t> bones_of(const fbx::Mesh& m, const std::string& what) const {
        if (!m.skin) return {};
        std::set<std::uint32_t> used;
        for (const fbx::SkinWeight& w : m.skin->weights) used.insert(w.bone);
        for (std::uint32_t b : used)
            if (!scene_.bones[b].deform) refuse(what + "weights on the bone '" + scene_.bones[b].name + "', which does not deform");
        return {used.begin(), used.end()};
    }

    void skin(const fbx::Mesh& m, const std::vector<std::uint32_t>& groups, Ref weights, Rows me) {
        std::vector<int> group_of(scene_.bones.size(), -1);
        for (std::size_t k = 0; k < groups.size(); ++k) group_of[groups[k]] = static_cast<int>(k);
        Ref layers = book_.ref();
        me.set("vdata.layers", layers).set("vdata.totlayer", 1).set("vdata.maxlayer", 1);
        book_.add("CustomDataLayer", layers).set("type", 2).set("data", weights);
        std::size_t points = m.positions.size();
        Rows rows = book_.add("MDeformVert", weights, points);
        for (std::size_t v = 0; v < points; ++v) {
            std::uint32_t from = m.skin->offsets[v], to = m.skin->offsets[v + 1];
            if (from == to) continue;
            Ref list = book_.ref();
            rows.row(v).set("dw", list).set("totweight", to - from);
            Rows entries = book_.add("MDeformWeight", list, to - from);
            for (std::uint32_t w = from; w < to; ++w) entries.row(w - from).set("def_nr", group_of[m.skin->weights[w].bone]).set("weight", m.skin->weights[w].weight);
        }
    }

    // ------------------------------------------------------------ skeleton

    void rig_object() {
        std::size_t n = scene_.bones.size();
        Ref pose = book_.ref(), animation = action_refs_.empty() ? Ref{} : book_.ref();
        object(rig_ref_, rig_name_, 25, armature_ref_).set("pose", pose).set("adt", animation);
        std::vector<Ref> channels = book_.refs(n);
        book_.add("bPose", pose).ends("chanbase", channels);
        for (std::size_t i = 0; i < n; ++i) {
            const fbx::Bone& b = scene_.bones[i];
            Rows c = book_.add("bPoseChannel", channels[i]).link(channels, i).set("name", b.name).set("size", {1, 1, 1}).set("quat", {1, 0, 0, 0}).set("rotAxis", {0, 1, 0});
            if (b.parent >= 0) c.set("parent", channels[b.parent]);
        }
        if (animation.old) book_.add("AnimData", animation).set("action", action_refs_.front()).set("slot_handle", 1).set("slot_name", "OB" + rig_name_).set("act_influence", 1);
    }

    void armature() {
        const std::vector<fbx::Bone>& bones = scene_.bones;
        std::vector<Ref> refs = book_.refs(bones.size()), roots;
        std::vector<std::vector<Ref>> children(bones.size());
        std::vector<std::pair<const std::vector<Ref>*, std::size_t>> place(bones.size());
        for (std::size_t i = 0; i < bones.size(); ++i) {
            std::vector<Ref>& list = bones[i].parent < 0 ? roots : children[bones[i].parent];
            place[i] = {&list, list.size()};
            list.push_back(refs[i]);
        }
        book_.add("bArmature", armature_ref_, 1, "AR").standard().set("id.name", "AR" + rig_name_).set("id.us", 1).ends("bonebase", roots);

        auto length_of = [](const fbx::Bone& b) { return b.length > 0 ? b.length : 0.05; };
        auto tail_of = [&](const fbx::Bone& b) {
            Double3 p = place_of(b.rest);
            for (int k = 0; k < 3; ++k) p[k] += b.rest[k * 4 + 1] * length_of(b);
            return p;
        };
        std::size_t without_length = 0;
        for (std::size_t i = 0; i < bones.size(); ++i) {
            const fbx::Bone& b = bones[i];
            without_length += b.length <= 0;
            Mat3 turn = turn_of(b.rest), own = turn;
            Double3 head = place_of(b.rest), tail = tail_of(b), near_head = head, near_tail = tail;
            if (b.parent >= 0) {  // seen from the end of the parent, in its axes
                const fbx::Bone& p = bones[b.parent];
                Mat3 back = transposed(turn_of(p.rest));
                own = times(back, turn);
                near_head = times(back, minus(head, tail_of(p)));
                near_tail = times(back, minus(tail, tail_of(p)));
            }
            double roll = roll_of(turn), small[9], large[16];
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r) small[c * 3 + r] = own[r][c];
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) large[c * 4 + r] = b.rest[r * 4 + c];
            Rows row = book_.add("Bone", refs[i]).link(*place[i].first, place[i].second).set("name", b.name).ends("childbase", children[i]);
            if (b.parent >= 0) row.set("parent", refs[b.parent]);
            row.set("head", std::span<const double>(near_head)).set("tail", std::span<const double>(near_tail)).set("bone_mat", std::span<const double>(small)).set("roll", roll_of(own));
            row.set("arm_head", std::span<const double>(head)).set("arm_tail", std::span<const double>(tail)).set("arm_mat", std::span<const double>(large)).set("arm_roll", roll);
            row.set("length", length_of(b)).set("flag", b.deform ? 0 : 4096).set("dist", 0.25).set("weight", 1).set("xwidth", 0.1).set("zwidth", 0.1).set("rad_head", 0.1).set("rad_tail", 0.05);
            row.set("ease1", 1).set("ease2", 1).set("scale_in", {1, 1, 1}).set("scale_out", {1, 1, 1}).set("size", {1, 1, 1}).set("segments", 1);
        }
        if (without_length) note(std::to_string(without_length) + " bones have no length in the document; they are drawn 5 cm long");
    }

    // ------------------------------------------------------------ materials

    Ref image(const std::string& map, bool data, int alpha) {
        PictureKey key{map, data, alpha};
        auto [found, is_new] = images_.try_emplace(key);
        if (is_new) found->second = {book_.ref(), image_names_.once(map.substr(map.find_last_of("/\\") + 1)), 0};
        ++found->second.users;
        return found->second.ref;
    }

    void write_image(const PictureKey& key, const Picture& picture) {
        const auto& [map, data, alpha] = key;
        Ref tile = book_.ref();
        book_.add("Image", picture.ref, 1, "IM").set("id.name", "IM" + picture.name).set("id.us", picture.users).set("name", options_.picture(map)).set("source", 1).set("gen_x", 1024).set("gen_y", 1024)
            .set("aspx", 1).set("aspy", 1).set("colorspace_settings.name", data ? "Non-Color" : "sRGB").set("alpha_mode", alpha).ends("tiles", std::vector<Ref>{tile});
        book_.add("ImageTile", tile).set("tile_number", 1001);
    }

    void material(std::size_t i) {
        const fbx::Material& m = scene_.materials[i];
        const std::string what = "material '" + m.name + "': ";
        Ref tree = book_.ref();
        book_.add("Material", material_refs_[i], 1, "MA").standard().set("id.name", "MA" + material_names_[i]).set("id.us", material_users_[i]).set("id.flag", material_users_[i] ? 0 : 512)
            .set("r", m.base_color[0]).set("g", m.base_color[1]).set("b", m.base_color[2]).set("a", 1).set("specr", 1).set("specg", 1).set("specb", 1).set("spec", 0.5)
            .set("roughness", m.roughness).set("metallic", m.metallic).set("pr_type", 1).set("nodetree", tree).set("alpha_threshold", 0.5).set("blend_flag", m.two_sided ? 64 : 68);

        Tree t;
        enum { base, metallic, roughness, alpha, normal, emission, strength };
        Node p{"ShaderNodeBsdfPrincipled", "Principled BSDF", 193, 3, 4, 6, 0, 300, 240};
        p.in = {colour_socket("Base Color", m.base_color), value_socket("Metallic", m.metallic), value_socket("Roughness", m.roughness), value_socket("Alpha", 1),
                vector_socket("Normal", 192), colour_socket("Emission Color", m.emissive_color), value_socket("Emission Strength", m.emissive_factor, 1e6, "NodeSocketFloat")};
        p.out = {shader_socket("BSDF")};
        std::size_t principled = t.add(std::move(p));
        Node o{"ShaderNodeOutputMaterial", "Material Output", 124, 67, 0, 0, 300, 300};
        o.in = {shader_socket("Surface")};
        t.link(principled, "BSDF", t.add(std::move(o)), 0);
        auto picture = [&](const std::string& map, bool data, int way, double y) {
            Node n{"ShaderNodeTexImage", "Image Texture", 143, 3, 0, 0, -900, y, 240};
            n.storage = "NodeTexImage";
            n.in = {vector_socket("Vector", 192)};
            n.out = {colour_socket("Color"), value_socket("Alpha", 0)};
            n.image = image(map, data, way);
            return t.add(std::move(n));
        };
        if (!m.base_color_map.empty()) {
            std::size_t map = picture(m.base_color_map, false, m.alpha_cutoff ? 2 : 0, 400);
            t.link(map, "Color", principled, base);
            if (m.alpha_cutoff) {
                auto math = [&](int operation, double x, double first, double second) {
                    Node n{"ShaderNodeMath", "Math", 115, 3, operation, 0, x, 100};
                    n.in = {value_socket("Value", first, 10000, "NodeSocketFloat"), value_socket("Value", second, 10000, "NodeSocketFloat"), value_socket("Value", 0, 10000, "NodeSocketFloat")};
                    n.in[1].identifier = "Value_001";
                    n.in[2].identifier = "Value_002";
                    n.out = {value_socket("Value", 0, 1, "NodeSocketFloat")};
                    return t.add(std::move(n));
                };
                std::size_t below = math(15, -500, 0.5, *m.alpha_cutoff), flip = math(1, -250, 1, 0.5);  // 1 - (alpha < limit)
                t.link(map, "Alpha", below, 0);
                t.link(below, "Value", flip, 1);
                t.link(flip, "Value", principled, alpha);
            }
        } else if (m.alpha_cutoff) note(what + "a limit of the cut-out without a colour map that could be cut");
        if (!m.orm_map.empty()) {
            std::size_t map = picture(m.orm_map, true, 0, 0);
            Node n{"ShaderNodeSeparateColor", "Separate Color", 712, 3, 0, 0, -500, -100};
            n.in = {colour_socket("Color")};
            n.out = {value_socket("Red", 0), value_socket("Green", 0), value_socket("Blue", 0)};
            n.storage = "NodeCombSepColor";
            std::size_t parts = t.add(std::move(n));
            t.link(map, "Color", parts, 0);
            t.link(parts, "Green", principled, roughness);
            t.link(parts, "Blue", principled, metallic);
            note(what + "the occlusion of '" + m.orm_map + "' has no input in the material of Blender; the picture still holds it");
        }
        if (!m.normal_map.empty()) {
            std::size_t map = picture(m.normal_map, true, 0, -400);
            Node n{"ShaderNodeNormalMap", "Normal Map", 175, 3, 0, 0, -500, -400, 160};
            n.in = {value_socket("Strength", 1, 10, "NodeSocketFloat"), colour_socket("Color", {0.5, 0.5, 1})};
            n.out = {vector_socket("Normal")};
            n.storage = "NodeShaderNormalMap";
            std::size_t turned = t.add(std::move(n));
            t.link(map, "Color", turned, 1);
            t.link(turned, "Normal", principled, normal);
        }
        if (!m.emissive_map.empty()) t.link(picture(m.emissive_map, false, 0, -800), "Color", principled, emission);
        t.write(book_, tree, material_refs_[i]);
    }

    // ------------------------------------------------------------ clips

    void action(std::size_t index) {
        const fbx::Clip& clip = scene_.clips[index];
        const std::vector<fbx::Bone>& bones = scene_.bones;
        std::size_t n = bones.size(), keys = clip.frames + std::size_t{1};
        Book& b = book_;
        Ref layer = b.ref(), strip = b.ref(), slot = b.ref(), data = b.ref(), bag = b.ref();
        std::vector<Ref> groups = b.refs(n), curves = b.refs(n * 10), markers = b.refs(clip.markers.size());
        auto pointer_to = [&](Ref r) { return b.raw(std::vector<Ref>{r}); };

        Rows a = b.add("bAction", action_refs_[index], 1, "AC");
        a.set("id.name", "AC" + clip_names_[index]).set("id.us", index ? 1 : 2).set("id.flag", 512).set("layer_array_num", 1).set("slot_array_num", 1).set("last_slot_handle", 1);
        a.set("strip_keyframe_data_array_num", 1).set("idroot", 16975).ends("markers", markers);
        a.set("layer_array", pointer_to(layer)).set("slot_array", pointer_to(slot)).set("strip_keyframe_data_array", pointer_to(data));
        b.add("ActionSlot", slot).set("name", "OB" + rig_name_).set("idtype", 16975).set("handle", 1);
        Rows l = b.add("ActionLayer", layer).set("name", "Layer").set("influence", 1).set("strip_array_num", 1);
        l.set("strip_array", pointer_to(strip));
        const double endless = std::numeric_limits<double>::infinity();
        b.add("ActionStrip", strip).set("frame_start", -endless).set("frame_end", endless);
        Rows d = b.add("ActionStripKeyframeData", data).set("channelbag_array_num", 1);
        d.set("channelbag_array", pointer_to(bag));
        Rows g = b.add("ActionChannelBag", bag).set("slot_handle", 1).set("group_array_num", static_cast<double>(n)).set("fcurve_array_num", static_cast<double>(curves.size()));
        g.set("group_array", b.raw(groups)).set("fcurve_array", b.raw(curves));
        for (std::size_t k = 0; k < markers.size(); ++k) b.add("TimeMarker", markers[k]).link(markers, k).set("frame", clip.markers[k].frame).set("name", clip.markers[k].name);

        std::vector<std::array<double, 10>> values(keys);
        for (std::size_t bone = 0; bone < n; ++bone) {
            // The document gives a bone relative to its parent, Blender relative to its own place at rest.
            const fbx::Bone& own = bones[bone];
            Mat4 rest = own.parent < 0 ? own.rest : fbx::multiply(fbx::inverse_rigid(bones[own.parent].rest), own.rest);
            Mat3 back = transposed(turn_of(rest));
            Double4 rest_turn = quaternion_of(turn_of(rest)), unturn{-rest_turn[0], -rest_turn[1], -rest_turn[2], rest_turn[3]};
            for (std::size_t k = 0; k < keys; ++k) {
                std::size_t at = k * n + bone;
                Double3 move = times(back, minus(clip.translation[at], place_of(rest)));
                Double4 q = times(unturn, clip.rotation[at]);
                double size = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]), sign = 1 / size;
                if (k) {
                    const auto& before = values[k - 1];
                    if (before[3] * q[3] + before[4] * q[0] + before[5] * q[1] + before[6] * q[2] < 0) sign = -sign;
                } else if (q[3] < 0) sign = -sign;
                Double3 scale = clip.scale.empty() ? Double3{1, 1, 1} : clip.scale[at];
                values[k] = {move[0], move[1], move[2], q[3] * sign, q[0] * sign, q[1] * sign, q[2] * sign, scale[0], scale[1], scale[2]};
            }
            b.add("bActionGroup", groups[bone]).set("fcurve_range_start", static_cast<double>(bone * 10)).set("fcurve_range_length", 10).set("channel_bag", bag).set("name", own.name);
            for (std::size_t c = 0; c < 10; ++c) {
                bool still = std::all_of(values.begin(), values.end(), [&](const auto& v) { return static_cast<float>(v[c]) == static_cast<float>(values[0][c]); });
                std::size_t count = still ? std::min<std::size_t>(keys, 2) : keys;
                Ref bezier = b.ref();
                const char* path = c < 3 ? "location" : c < 7 ? "rotation_quaternion" : "scale";
                Rows curve = b.add("FCurve", curves[bone * 10 + c]);
                curve.set("grp", groups[bone]).set("bezt", bezier).set("totvert", static_cast<double>(count)).set("flag", 1).set("array_index", static_cast<double>(c < 3 ? c : c < 7 ? c - 3 : c - 7));
                curve.set("rna_path", b.text("pose.bones[\"" + own.name + "\"]." + path));
                Rows points = b.add("BezTriple", bezier, count);
                for (std::size_t k = 0; k < count; ++k) {
                    std::size_t frame = still && k ? clip.frames : k;
                    double f = static_cast<double>(frame), v = values[frame][c];
                    points.row(k).set("vec", {f - 1.0 / 3, v, 0, f, v, 0, f + 1.0 / 3, v, 0}).set("ipo", 1).set("h1", 1).set("h2", 1).set("back", 1.70158).set("amplitude", 0.8).set("period", 4.1);
                }
                result_.keys += count;
            }
        }
    }
};

} // namespace

std::string rig_name(const fbx::Scene& scene) { return scene.name + "_Rig"; }

Written write_blend(const fbx::Scene& scene, const Options& options) {
    fbx::validate_scene(scene);
    return Writer(scene, options).run();
}

} // namespace uzasset::blend
