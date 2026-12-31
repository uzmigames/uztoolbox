// skin.trim: the bones a worn piece uses. The results are read with cgltf, which shares no code with the trimming.
// `skin_trim_tests --fixture DIR` writes the small files that tests/ops_skin_tests.ps1 runs through the program.
#include "uzasset/skin_trim.hpp"
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace uzasset;
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

int failures = 0;

const cgltf_accessor* data_of(const cgltf_primitive* primitive, cgltf_attribute_type type, cgltf_int index) {
    for (cgltf_size a = 0; a < primitive->attributes_count; ++a)
        if (primitive->attributes[a].type == type && primitive->attributes[a].index == index) return primitive->attributes[a].data;
    throw std::runtime_error("The primitive has no such data");
}

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

void refused(const std::function<void()>& act, const std::string& word, const std::string& what) {
    try {
        act();
    } catch (const std::invalid_argument& e) {
        check(std::string(e.what()).find(word) != std::string::npos, what + ", but the message is: " + e.what());
        return;
    }
    check(false, what + " is not refused");
}

struct Weight {
    const char* bone;
    float weight;
};

struct Options {
    std::vector<std::vector<Weight>> strap = {{{"spine", 1}}, {{"spine", .25f}, {"head", .75f}}, {{"head", 1}, {"tail", 0}}};
    std::string head_parent = "spine";
    float head_y = .4f;
    int spare_bones = 0;  // bones without a use, before all others
};

// A figure: Armature > root > spine > (head > jaw, arm > hand, tail), a socket on the hand, two worn meshes and a coat.
std::string figure(const Options& o) {
    struct Node { std::string name, parent; std::array<float, 3> at; };
    std::vector<Node> nodes = {{"Armature", "", {0, .125f, 0}}, {"root", "Armature", {0, .1f, 0}}};
    for (int i = 0; i < o.spare_bones; ++i) nodes.push_back({"spare" + std::to_string(i), "root", {0, 0, .01f * float(i + 1)}});
    for (const Node& n : std::vector<Node>{{"tail", "spine", {0, 0, -.3f}}, {"spine", "root", {0, 1, 0}}, {"head", o.head_parent, {0, o.head_y, 0}}, {"jaw", "head", {0, 0, .1f}},
                                           {"arm", "spine", {.3f, .2f, 0}}, {"hand", "arm", {.4f, 0, .05f}}, {"socket", "hand", {.1f, 0, 0}}, {"Strap", "", {}}, {"Glove", "", {}}, {"Rock", "", {}}})
        nodes.push_back(n);
    const auto index = [&](const std::string& name) {
        for (std::size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].name == name) return i;
        throw std::logic_error(name);
    };
    std::string bin;
    Json views = Json::array(), accessors = Json::array();
    const auto add = [&](const void* data, std::size_t bytes, int component, const char* type, std::size_t count, bool normalized = false) {
        while (bin.size() % 4) bin += '\0';
        views.push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", bytes}});
        bin.append(static_cast<const char*>(data), bytes);
        Json a = {{"bufferView", views.size() - 1}, {"componentType", component}, {"type", type}, {"count", count}};
        if (normalized) a["normalized"] = true;
        accessors.push_back(a);
        return accessors.size() - 1;
    };

    Json doc = {{"asset", {{"version", "2.0"}}}, {"scene", 0}};
    std::vector<std::string> joints;
    for (const Node& n : nodes)
        if (n.name != "Armature" && n.name != "socket" && n.at != std::array<float, 3>{}) joints.push_back(n.name);
    const auto joint = [&](const std::string& name) { return static_cast<std::size_t>(std::find(joints.begin(), joints.end(), name) - joints.begin()); };
    std::vector<float> binds;
    Json joint_nodes = Json::array();
    for (const std::string& name : joints) {
        std::array<float, 3> at{};
        for (std::string n = name; !n.empty(); n = nodes[index(n)].parent)
            for (int k = 0; k < 3; ++k) at[k] += nodes[index(n)].at[k];
        binds.insert(binds.end(), {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -at[0], -at[1], -at[2], 1});
        joint_nodes.push_back(index(name));
    }

    // Points and normals lie in one view, turn about; the weights of the glove are bytes, those of the strap floats.
    const auto mesh = [&](const std::vector<std::vector<Weight>>& weights, bool bytes, int material, float side) {
        const std::size_t n = weights.size();
        std::vector<float> mixed;
        std::vector<std::uint8_t> j8(n * 4), w8(n * 4);
        std::vector<std::uint16_t> j16(n * 4);
        std::vector<float> wf(n * 4);
        for (std::size_t v = 0; v < n; ++v) {
            mixed.insert(mixed.end(), {side + .1f * float(v), 1.3f + .07f * float(v * v), .03f * float(v), 0, 0, 1});
            for (std::size_t k = 0; k < weights[v].size(); ++k) {
                j8[v * 4 + k] = static_cast<std::uint8_t>(joint(weights[v][k].bone));
                j16[v * 4 + k] = static_cast<std::uint16_t>(joint(weights[v][k].bone));
                wf[v * 4 + k] = weights[v][k].weight;
                w8[v * 4 + k] = static_cast<std::uint8_t>(std::lround(weights[v][k].weight * 255));
            }
        }
        const std::size_t points = add(mixed.data(), mixed.size() * 4, 5126, "VEC3", n);
        views.back()["byteStride"] = 24;
        accessors.push_back({{"bufferView", views.size() - 1}, {"byteOffset", 12}, {"componentType", 5126}, {"type", "VEC3"}, {"count", n}});
        const std::size_t normals = accessors.size() - 1;
        const std::size_t js = bytes && joints.size() <= 256 ? add(j8.data(), j8.size(), 5121, "VEC4", n) : add(j16.data(), j16.size() * 2, 5123, "VEC4", n);
        const std::size_t ws = bytes ? add(w8.data(), w8.size(), 5121, "VEC4", n, true) : add(wf.data(), wf.size() * 4, 5126, "VEC4", n);
        const std::uint16_t order[] = {2, 0, 1};
        const std::size_t indices = add(order, 6, 5123, "SCALAR", 3);
        doc["meshes"].push_back({{"primitives", Json::array({{{"attributes", {{"POSITION", points}, {"NORMAL", normals}, {"JOINTS_0", js}, {"WEIGHTS_0", ws}}}, {"indices", indices}, {"material", material}}})}});
        return doc["meshes"].size() - 1;
    };
    const std::size_t strap = mesh(o.strap, false, 1, 0), glove = mesh({{{"hand", 1}}, {{"hand", 1}}, {{"arm", .5f}, {"hand", .5f}}}, true, 0, .6f);

    for (const Node& n : nodes) {
        Json node = {{"name", n.name}};
        if (n.at != std::array<float, 3>{}) node["translation"] = n.at;
        for (std::size_t c = 0; c < nodes.size(); ++c)
            if (nodes[c].parent == n.name) node["children"].push_back(c);
        if (n.name == "Strap") node["mesh"] = strap, node["skin"] = 0, node["extras"] = {{"label", "Moon"}};
        if (n.name == "Glove") node["mesh"] = glove, node["skin"] = 0;
        if (n.name == "Rock") node["mesh"] = glove;
        doc["nodes"].push_back(node);
        if (n.parent.empty()) doc["scenes"][0]["nodes"].push_back(doc["nodes"].size() - 1);
    }
    doc["skins"] = Json::array({{{"joints", joint_nodes}, {"skeleton", index("root")}, {"inverseBindMatrices", add(binds.data(), binds.size() * 4, 5126, "MAT4", joints.size())}}});

    for (int i = 0; i < 2; ++i) {
        const std::string picture = "picture " + std::to_string(i);
        add(picture.data(), picture.size(), 5121, "SCALAR", 0);
        accessors.erase(accessors.size() - 1);
        doc["images"].push_back({{"mimeType", "image/png"}, {"bufferView", views.size() - 1}});
        doc["textures"].push_back({{"source", i}, {"sampler", 0}});
        doc["materials"].push_back({{"name", i ? "Leather" : "Iron"}, {"normalTexture", {{"index", i}}}, {"extensions", {{"KHR_materials_sheen", {{"sheenColorTexture", {{"index", i}}}}}}}});
    }
    doc["samplers"].push_back({{"wrapS", 10497}});
    doc["extensionsUsed"] = {"KHR_materials_sheen"};

    const float half = std::sqrt(.5f);
    const auto clip = [&](const std::string& name, const std::vector<std::pair<std::string, float>>& bones) {
        Json animation = {{"name", name}, {"channels", Json::array()}, {"samplers", Json::array()}};
        for (const auto& [bone, end] : bones) {
            const float times[] = {0, end}, turns[] = {0, 0, 0, 1, half, 0, 0, half};
            const std::size_t in = add(times, 8, 5126, "SCALAR", 2);
            accessors.back()["min"] = {0}, accessors.back()["max"] = {end};
            animation["samplers"].push_back({{"input", in}, {"output", add(turns, 32, 5126, "VEC4", 2)}});
            animation["channels"].push_back({{"sampler", animation["samplers"].size() - 1}, {"target", {{"node", index(bone)}, {"path", "rotation"}}}});
        }
        doc["animations"].push_back(animation);
    };
    clip("nod", {{"tail", 1}, {"spine", 1}, {"head", 1}, {"arm", 1}});
    clip("wag", {{"tail", 1}});
    clip("late", {{"spine", 1}, {"tail", 2}});

    while (bin.size() % 4) bin += '\0';
    doc["buffers"] = Json::array({{{"byteLength", bin.size()}}});
    doc["bufferViews"] = views;
    doc["accessors"] = accessors;
    std::string text = doc.dump();
    while (text.size() % 4) text += ' ';
    std::string out;
    const auto put = [&](std::size_t v) { const auto x = static_cast<std::uint32_t>(v); out.append(reinterpret_cast<const char*>(&x), 4); };
    put(0x46546C67u), put(2), put(28 + text.size() + bin.size()), put(text.size()), put(0x4E4F534Au);
    out += text;
    put(bin.size()), put(0x004E4942u);
    return out + bin;
}

void save(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("Cannot write the fixture");
}

// Reading with cgltf.
struct File {
    explicit File(std::string b) : bytes(std::move(b)) {
        cgltf_options options{};
        if (cgltf_parse(&options, bytes.data(), bytes.size(), &data) != cgltf_result_success || cgltf_load_buffers(&options, data, nullptr) != cgltf_result_success ||
            cgltf_validate(data) != cgltf_result_success)
            throw std::runtime_error("cgltf refuses the file");
    }
    ~File() { cgltf_free(data); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    cgltf_node* node(const std::string& name) const {
        for (cgltf_size i = 0; i < data->nodes_count; ++i)
            if (data->nodes[i].name && name == data->nodes[i].name) return &data->nodes[i];
        return nullptr;
    }
    std::string bytes;
    cgltf_data* data{};
};

// The points of a mesh with the last key of a clip.
std::vector<float> posed(const File& f, const std::string& mesh, const std::string& clip) {
    for (cgltf_size a = 0; a < f.data->animations_count; ++a) {
        const cgltf_animation& animation = f.data->animations[a];
        if (clip != animation.name) continue;
        for (cgltf_size c = 0; c < animation.channels_count; ++c) {
            cgltf_node& n = *animation.channels[c].target_node;
            n.has_rotation = 1;
            cgltf_accessor_read_float(animation.channels[c].sampler->output, 1, n.rotation, 4);
        }
    }
    const cgltf_node& node = *f.node(mesh);
    const cgltf_primitive& p = node.mesh->primitives[0];
    const cgltf_accessor *points = data_of(&p, cgltf_attribute_type_position, 0), *joints = data_of(&p, cgltf_attribute_type_joints, 0),
                         *weights = data_of(&p, cgltf_attribute_type_weights, 0);
    std::vector<float> out;
    for (cgltf_size v = 0; v < points->count; ++v) {
        float at[3], w[4], sum[3] = {};
        cgltf_uint j[4];
        cgltf_accessor_read_float(points, v, at, 3);
        cgltf_accessor_read_uint(joints, v, j, 4);
        cgltf_accessor_read_float(weights, v, w, 4);
        for (int k = 0; k < 4; ++k) {
            float world[16], bind[16], first[3];
            cgltf_node_transform_world(node.skin->joints[j[k]], world);
            cgltf_accessor_read_float(node.skin->inverse_bind_matrices, j[k], bind, 16);
            for (int r = 0; r < 3; ++r) first[r] = bind[r] * at[0] + bind[4 + r] * at[1] + bind[8 + r] * at[2] + bind[12 + r];
            for (int r = 0; r < 3; ++r) sum[r] += w[k] * (world[r] * first[0] + world[4 + r] * first[1] + world[8 + r] * first[2] + world[12 + r]);
        }
        out.insert(out.end(), sum, sum + 3);
    }
    return out;
}

std::string names(const trim::Trimmed& t) {
    std::string out;
    for (const trim::Bone& b : t.bones) out += (out.empty() ? "" : " ") + b.name;
    return out;
}

void fixtures(const fs::path& dir) {
    fs::create_directories(dir);
    Options far;
    far.strap = {{{"spine", 1}}, {{"spine", 1}}, {{"arm", 1}}};
    save(dir / "figure.glb", figure({}));
    save(dir / "figure-LOD1.glb", figure(far));
    Options other;
    other.head_parent = "root";
    save(dir / "other-parent.glb", figure(other));
    other = {};
    other.head_y = .41f;
    save(dir / "other-rest.glb", figure(other));
    other = {};
    other.spare_bones = 252;
    save(dir / "crowd.glb", figure(other));
}

void tests(const fs::path& dir) {
    const auto strap = [&](std::vector<fs::path> levels, std::vector<std::string> keep = {}) { return trim::Piece{"strap", std::move(levels), {"Strap"}, std::move(keep)}; };
    const trim::Trimmed one = trim::trim_piece(strap({dir / "figure.glb"}));
    check(one.bones_before == 7 && one.weighted == 2 && names(one) == "root spine head", "weight and parents: " + names(one));
    check(one.removed == std::vector<std::string>{"tail", "jaw", "arm", "hand"}, "the names of the bones that are gone");
    const trim::Trimmed both = trim::trim_piece(strap({dir / "figure.glb", dir / "figure-LOD1.glb"}));
    check(names(both) == "root spine head arm" && both.levels.size() == 2 && both.levels[1].file == "strap-LOD1.glb", "one list for all levels");
    check(names(trim::trim_piece(strap({dir / "figure.glb"}, {"jaw"}))) == "root spine head jaw", "a bone named to stay");
    const trim::Trimmed socket = trim::trim_piece(strap({dir / "figure.glb"}, {"socket"}));
    check(names(socket) == "root spine head arm hand", "a socket keeps the bones above it");
    refused([&] { trim::trim_piece(strap({dir / "figure.glb"}, {"horn"})); }, "horn", "a bone to stay that is not there");
    refused([&] { trim::trim_piece({"x", {dir / "figure.glb"}, {"Rock"}, {}}); }, "no skin", "a mesh without weights");
    refused([&] { trim::trim_piece({"x", {dir / "figure.glb"}, {"Hat"}, {}}); }, "Hat", "a mesh that is not there");
    refused([&] { trim::trim_piece(strap({dir / "figure.glb", dir / "other-rest.glb"})); }, "'head' has another rest pose", "a level with another rest pose");

    const File before(figure({})), after(both.levels[0].bytes), held(socket.levels[0].bytes);
    check(held.node("socket") && held.node("socket")->parent == held.node("hand"), "the socket is in the file");
    check(!after.node("tail") && !after.node("Glove") && !after.node("Rock") && after.node("Armature"), "only the nodes of the piece and what is above them");
    check(after.data->materials_count == 1 && std::string(after.data->materials[0].name) == "Leather" && after.data->images_count == 1 && after.data->textures_count == 1, "only its material");
    const cgltf_buffer_view* picture = after.data->images[0].buffer_view;
    check(std::string(static_cast<const char*>(picture->buffer->data) + picture->offset, picture->size) == "picture 1", "the bytes of its picture");
    check(after.data->materials[0].normal_texture.texture == &after.data->textures[0] && after.data->materials[0].sheen.sheen_color_texture.texture == &after.data->textures[0], "textures, also in an extension");
    check(after.data->animations_count == 2 && both.levels[0].clips_dropped == std::vector<std::string>{"wag"} && both.levels[0].clips_shorter == std::vector<std::string>{"late"}, "clips without a track and shorter clips are told");
    check(both.levels[0].tracks_before == 7 && both.levels[0].tracks_after == 4, "tracks");
    check(both.levels[0].vertices == 3 && both.levels[0].triangles == 1, "points and triangles are counted");

    // Points, normals, order and weights to the bit; the bone of every weight by its name.
    const cgltf_primitive &a = before.node("Strap")->mesh->primitives[0], &b = after.node("Strap")->mesh->primitives[0];
    for (cgltf_size v = 0; v < 3; ++v) {
        for (const cgltf_attribute_type type : {cgltf_attribute_type_position, cgltf_attribute_type_normal, cgltf_attribute_type_weights}) {
            float x[4] = {}, y[4] = {};
            cgltf_accessor_read_float(data_of(&a, type, 0), v, x, 4), cgltf_accessor_read_float(data_of(&b, type, 0), v, y, 4);
            check(!std::memcmp(x, y, sizeof x), "the data of a point to the bit");
        }
        check(cgltf_accessor_read_index(a.indices, v) == cgltf_accessor_read_index(b.indices, v), "the order of the triangles");
        cgltf_uint x[4], y[4];
        float w[4];
        cgltf_accessor_read_uint(data_of(&a, cgltf_attribute_type_joints, 0), v, x, 4), cgltf_accessor_read_uint(data_of(&b, cgltf_attribute_type_joints, 0), v, y, 4);
        cgltf_accessor_read_float(data_of(&a, cgltf_attribute_type_weights, 0), v, w, 4);
        for (int k = 0; k < 4; ++k)
            if (w[k] > 0) check(!std::strcmp(before.data->skins[0].joints[x[k]]->name, after.data->skins[0].joints[y[k]]->name), "a weight stays on its bone");
    }
    for (const char* clip : {"none", "nod", "late"}) check(posed(before, "Strap", clip) == posed(after, "Strap", clip), std::string("the points in the clip ") + clip);

    // Byte joints and weights, and a file without a choice of nodes.
    const trim::Trimmed glove = trim::trim_piece({"glove", {dir / "figure.glb"}, {"Glove"}, {}});
    check(names(glove) == "root spine arm hand", "the bones of the glove: " + names(glove));
    const File whole(figure({})), worn(glove.levels[0].bytes);
    check(posed(whole, "Glove", "nod") == posed(worn, "Glove", "nod"), "the glove moves as before");
    const trim::Trimmed all = trim::trim_piece({"all", {dir / "figure.glb"}, {}, {}});
    check(names(all) == "root spine head arm hand", "every mesh with a skin");
    const trim::Trimmed twice = [&] {
        save(dir / "again.glb", glove.levels[0].bytes);
        return trim::trim_piece({"glove", {dir / "again.glb"}, {"Glove"}, {}});
    }();
    check(twice.removed.empty() && names(twice) == names(glove), "a trimmed piece loses nothing more");

    // An outfit.
    const std::vector<trim::Bone> together = trim::unite({one, glove});
    std::string order;
    for (const trim::Bone& bone : together) order += bone.name + " ";
    check(order == "root spine head arm hand ", "one skeleton by name: " + order);
    const trim::Trimmed parent = trim::trim_piece({"hat", {dir / "other-parent.glb"}, {"Strap"}, {}}), rest = trim::trim_piece({"hat", {dir / "other-rest.glb"}, {"Strap"}, {}});
    refused([&] { trim::unite({one, parent}); }, "'head' has another parent ('spine' and 'root') in 'strap' and 'hat'", "a bone with another parent");
    refused([&] { trim::unite({one, rest}); }, "'head' has another rest pose", "a bone with another rest pose");

    std::string cut = figure({});
    cut.resize(cut.size() - 8);
    save(dir / "cut.glb", cut);
    refused([&] { trim::trim_piece(strap({dir / "cut.glb"})); }, "not a GLB", "a file that is cut off");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--fixture") {
            fixtures(argv[2]);
            return 0;
        }
        const fs::path dir = fs::absolute(argv[0]).parent_path() / "skin_trim_tests_work";
        fixtures(dir);
        tests(dir);
        fs::remove_all(dir);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    if (!failures) std::cout << "skin trim checks passed\n";
    return failures ? 1 : 0;
}
