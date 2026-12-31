// The scene document, the FBX writer and the comparison. The files are read back with ufbx, which shares no code with
// the writer. `fbx_tests --scene DIR` writes the small scenes that tests/fbx_ops_tests.ps1 runs through the program;
// `fbx_tests --rewrite IN.uzsource OUT.uzsource` reads a document and writes it again.
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"
#include "ufbx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <type_traits>

using namespace uzasset::fbx;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

void near(double have, double want, double limit, const std::string& what) { check(std::abs(have - want) <= limit, what + ": " + std::to_string(have) + " instead of " + std::to_string(want)); }

void refused(const std::function<void()>& f, const std::string& what, const std::string& says) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        check(std::string(e.what()).find(says) != std::string::npos, what + " says: " + e.what());
        return;
    }
    check(false, what + " is accepted");
}

constexpr double kPi = 3.14159265358979323846;
Double4 about(int axis, double degrees) {
    Double4 q{0, 0, 0, std::cos(degrees * kPi / 360)};
    q[static_cast<std::size_t>(axis)] = std::sin(degrees * kPi / 360);
    return q;
}

// A square tube along Z on three bones: quads and one triangle fan end, two materials, UV with a seam, colours, a root
// whose axes are turned at rest, and two clips.
Scene tube() {
    Scene s;
    s.name = "SKM_Tube";
    s.materials = {{"Skin", {0.6, 0.4, 0.3}, {1, 0.2, 0}, 0.5, 0.7, 0, "T_Skin.png", "T_Skin_Emissive.png", "T_Skin_Normal.png"}, {"Iron", {0.2, 0.2, 0.25}, {1, 1, 1}, 0, 0.3, 1, "", "", ""}};
    const Mat4 root = compose({0, 0, 0}, about(0, 90), {1, 1, 1});
    const Mat4 low = compose({0.1, 0, 0.2}, about(1, 30), {1, 1, 1}), high = compose({0.1, 0.05, 1.1}, about(2, -70), {1, 1, 1});
    s.bones = {{"root", -1, root}, {"spine_01", 0, low}, {"head", 1, high}};
    Mesh m;
    m.name = "Tube_Low";
    m.node = "SKM_Tube";
    m.materials = {0, 1};
    m.uv_layers.push_back({"UVMap", {}});
    m.color_layers.push_back({"ID", {}});
    Skin skin;
    skin.offsets.push_back(0);
    const int rings = 5;
    for (int r = 0; r < rings; ++r)
        for (int c = 0; c < 4; ++c) {
            m.positions.push_back({0.2 * std::cos(c * kPi / 2 + 0.1), 0.3 * std::sin(c * kPi / 2 + 0.1), 0.4 * r});
            const double up = r / double(rings - 1);
            if (r == 0) skin.weights.push_back({0, 1});
            else {
                skin.weights.push_back({1, 1 - up * 0.75});
                skin.weights.push_back({2, up * 0.75});
            }
            skin.offsets.push_back(static_cast<std::uint32_t>(skin.weights.size()));
        }
    m.face_offsets.push_back(0);
    const auto corner = [&](std::uint32_t v, double u, double w) {
        m.corners.push_back(v);
        const Double3& p = m.positions[v];
        const double n = std::hypot(p[0], p[1]);
        m.corner_normals.push_back({p[0] / n, p[1] / n, 0});
        m.uv_layers[0].values.push_back({u, w});
        m.color_layers[0].values.push_back({u, w, 0.25, 1});
    };
    const auto face = [&](std::uint32_t slot, bool smooth) {
        m.face_offsets.push_back(static_cast<std::uint32_t>(m.corners.size()));
        m.face_materials.push_back(slot);
        m.face_smooth.push_back(smooth);
    };
    for (std::uint32_t r = 0; r + 1 < rings; ++r)
        for (std::uint32_t c = 0; c < 4; ++c) {
            const std::uint32_t d = (c + 1) % 4;
            corner(r * 4 + c, c / 4.0, r / 4.0);
            corner(r * 4 + d, (c + 1) / 4.0, r / 4.0);
            corner(r * 4 + 4 + d, (c + 1) / 4.0, (r + 1) / 4.0);
            corner(r * 4 + 4 + c, c / 4.0, (r + 1) / 4.0);
            face(r == 2, r != 3);
        }
    for (std::uint32_t t = 0; t < 2; ++t) {
        corner(16, 0, 0.5);
        corner(17 + t, 0.5, 0.5);
        corner(18 + t, 0.5, 1);
        face(1, false);
    }
    m.skin = skin;
    // What only version 2 of the document holds.
    m.attributes = {{"UV_region", Attribute::Domain::face, Attribute::Kind::whole, {}}, {"rib_cage", Attribute::Domain::vertex, Attribute::Kind::flag, {}}, {"stiff", Attribute::Domain::vertex, Attribute::Kind::real, {}}};
    for (std::size_t f = 0; f < m.face_count(); ++f) m.attributes[0].values.push_back(static_cast<double>(f) - 1);
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        m.attributes[1].values.push_back(static_cast<double>(v % 2));
        m.attributes[2].values.push_back(static_cast<double>(v) / 3);
    }
    m.properties = {{"part_names", "[\"tube\", \"lid\"]"}, {"hand_item", "Final/Tubo de \xc3\xa1gua"}};
    s.materials[1].orm_map = "../maps/T_Iron_ORM.png";
    s.materials[1].alpha_cutoff = 0.333;
    s.materials[1].two_sided = true;
    s.bones[1].length = 0.9;
    s.meshes.push_back(m);

    Clip turn;
    turn.name = "turn";
    turn.fps = 30;
    turn.frames = 12;
    for (std::uint32_t k = 0; k <= turn.frames; ++k)
        for (std::size_t b = 0; b < 3; ++b) {
            const Mat4 local = b == 0 ? s.bones[0].rest : multiply(inverse_rigid(s.bones[b - 1].rest), s.bones[b].rest);
            turn.translation.push_back({local[3] + 0.01 * k, local[7], local[11]});
            // 40 degrees a frame: past half a turn and past a whole one. The head goes through 90 degrees about Y.
            turn.rotation.push_back(b == 0 ? about(0, 90) : b == 1 ? about(2, 40.0 * k) : about(1, 15.0 * k));
            turn.scale.push_back(b == 1 ? Double3{1.1, 1, 0.9} : b == 2 ? Double3{1, 1 + 0.01 * k, 1} : Double3{1, 1, 1});
        }
    turn.markers = {{"foot_l", 3}, {"foot_r", 12}};
    s.clips.push_back(turn);
    Clip still = turn;
    still.name = "still";
    still.fps = 24;
    still.frames = 1;
    still.translation.resize(6);
    still.rotation.resize(6);
    still.scale.clear();
    still.markers.clear();
    s.clips.push_back(still);
    return s;
}

double worst(const Difference& d, const char* kind) {
    const auto it = d.largest.find(kind);
    return it == d.largest.end() ? -1 : it->second;
}

void expect_same(const Difference& d, double limit, const std::string& what) {
    for (const auto& u : d.unequal) check(false, what + ": " + u);
    for (const auto& [kind, value] : d.largest) check(value <= limit, what + ": " + kind + " " + std::to_string(value));
}

Scene one_clip(const Scene& s, std::size_t i) {
    Scene out = s;
    out.meshes.clear();
    out.clips = {s.clips[i]};
    out.clips[0].name = "Scene";
    return out;
}

// ufbx reads each morph back: its points, moved from metres to the units of the file.
void morphs_in_fbx(const Scene& scene, const std::string& bytes) {
    ufbx_scene* file = ufbx_load_memory(bytes.data(), bytes.size(), nullptr, nullptr);
    if (!file) return check(false, "ufbx reads a file with morphs");
    const auto& want = scene.meshes[0].morphs;
    check(file->blend_channels.count == want.size(), "one channel for each morph");
    for (std::size_t k = 0; k < std::min(want.size(), file->blend_channels.count); ++k) {
        const ufbx_blend_channel* channel = file->blend_channels.data[k];
        check(std::string(channel->name.data) == want[k].name && channel->keyframes.count == 1 && channel->weight == 0, "a morph with its name, at rest");
        double most = 0, longest = 0;
        for (std::size_t v = 0; v < want[k].offsets.size() && channel->keyframes.count; ++v) {
            const ufbx_vec3 have = ufbx_get_blend_shape_vertex_offset(channel->keyframes.data[0].shape, v);
            const Double3& o = want[k].offsets[v];
            const double length = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]), found = std::sqrt(have.x * have.x + have.y * have.y + have.z * have.z);
            most = std::max(most, std::abs(found - length * 100)), longest = std::max(longest, length);
        }
        check(most < 1e-4 && longest > 0, "a morph moves its points as far as asked: " + std::to_string(most) + " cm off");
    }
    ufbx_free_scene(file);
}

void document() {
    const Scene s = tube();
    const std::string bytes = serialize_scene(s);
    const Scene back = parse_scene(bytes);
    check(serialize_scene(back) == bytes, "a scene survives its document");
    expect_same(compare_scenes(s, back), 0, "the document");
    Scene rough = s;  // as stored in 32 bits
    for (double& v : rough.bones[2].rest) v = static_cast<float>(v * (1 + 1e-6));
    const Mat4 made = parse_scene(serialize_scene(rough)).bones[2].rest, unit = multiply(inverse_rigid(made), made);
    for (std::size_t e = 0; e < 16; ++e) {
        near(unit[e], e % 5 == 0, 1e-14, "a rough rest matrix becomes a rotation");
        near(made[e], s.bones[2].rest[e], 3e-6, "the rotation it was");
    }
    const Mesh& m = back.meshes[0];
    check(m.attributes.size() == 3 && m.attributes[0].domain == Attribute::Domain::face && m.attributes[0].kind == Attribute::Kind::whole && m.attributes[0].values == s.meshes[0].attributes[0].values &&
              m.attributes[1].domain == Attribute::Domain::vertex && m.attributes[1].kind == Attribute::Kind::flag && m.attributes[1].values == s.meshes[0].attributes[1].values &&
              m.attributes[2].kind == Attribute::Kind::real && m.attributes[2].values == s.meshes[0].attributes[2].values,
          "numbers per polygon and per vertex");
    check(m.properties == s.meshes[0].properties, "texts of a mesh");
    check(back.materials[1].orm_map == "../maps/T_Iron_ORM.png" && back.materials[1].alpha_cutoff == 0.333 && back.materials[1].two_sided && !back.materials[0].alpha_cutoff && !back.materials[0].two_sided, "how a material cuts");
    check(back.bones[1].length == 0.9 && back.bones[2].length == 0 && back.bones[1].deform, "the length of a bone");
    check(back.clips[0].markers.size() == 2 && back.clips[0].markers[1].name == "foot_r" && back.clips[0].markers[1].frame == 12 && back.clips[1].markers.empty(), "markers");
    // Version 1: read without the new keys, refused with one of them. The version is one letter, so the file keeps its length.
    const auto first = [](Scene c) {
        std::string old = serialize_scene(c);
        old.replace(old.find("uzasset.source/2"), 16, "uzasset.source/1");
        return old;
    };
    Scene plain = tube();
    plain.meshes[0].attributes.clear();
    plain.meshes[0].properties.clear();
    plain.materials[1] = {"Iron", {0.2, 0.2, 0.25}, {1, 1, 1}, 0, 0.3, 1, "", "", ""};
    plain.bones[1].length = 0;
    plain.clips[0].markers.clear();
    check(serialize_scene(parse_scene(first(plain))) == serialize_scene(plain), "a document of version 1");
    const auto too_new = [&](const char* what, const std::function<void(Scene&)>& change) {
        Scene c = plain;
        change(c);
        refused([&] { parse_scene(first(c)); }, std::string("version 1 with ") + what, "needs the schema uzasset.source/2");
    };
    too_new("an attribute", [](Scene& c) { c.meshes[0].attributes = tube().meshes[0].attributes; });
    too_new("a property", [](Scene& c) { c.meshes[0].properties["a"] = "b"; });
    too_new("a helper bone", [](Scene& c) { c.bones[0].deform = false; });
    too_new("a length", [](Scene& c) { c.bones[0].length = 1; });
    too_new("a marker", [](Scene& c) { c.clips[0].markers = {{"foot", 0}}; });
    too_new("a cut-out", [](Scene& c) { c.materials[0].alpha_cutoff = 0.5; });
    too_new("a map in a folder", [](Scene& c) { c.materials[0].base_color_map = "maps/a.png"; });
    std::string later = bytes;
    later.replace(later.find("uzasset.source/2"), 16, "uzasset.source/4");
    refused([&] { parse_scene(later); }, "a version to come", "schema must be");

    // Morphs: version 3, written only for them.
    Scene shaped = s;
    shaped.meshes[0].morphs = {{"wide", std::vector<Double3>(s.meshes[0].positions.size(), {0.01, 0.02, 0.03})}, {"low", std::vector<Double3>(s.meshes[0].positions.size(), Double3{})}};
    shaped.meshes[0].morphs[1].offsets[3] = {0, 0, -0.125};
    const std::string with_morphs = serialize_scene(shaped);
    const Scene again = parse_scene(with_morphs);
    check(with_morphs.find("uzasset.source/3") != std::string::npos && again.meshes[0].morphs.size() == 2 && again.meshes[0].morphs[0].name == "wide" && again.meshes[0].morphs[1].offsets == shaped.meshes[0].morphs[1].offsets, "morphs come back");
    std::string early = with_morphs;
    early.replace(early.find("uzasset.source/3"), 16, "uzasset.source/2");
    refused([&] { parse_scene(early); }, "morphs in version 2", "needs the schema uzasset.source/3");
    check(read_fbx(write_mesh_file(shaped)).facts.not_read == std::vector<std::string>{"2 blend shapes: " + s.meshes[0].node}, "an FBX holds the morphs");
    morphs_in_fbx(shaped, write_mesh_file(shaped));
    shaped.meshes[0].morphs[1].offsets.pop_back();
    refused([&] { validate_scene(shaped); }, "a morph of another size", "morph low");
    shaped.meshes[0].morphs[1] = shaped.meshes[0].morphs[0];
    refused([&] { validate_scene(shaped); }, "two morphs of one name", "two morphs");
    refused([&] { parse_scene("nothing"); }, "a file that is no scene", "not a .uzsource");
    refused([&] { parse_scene(bytes.substr(0, bytes.size() - 8)); }, "a scene cut short", "runs out of the block");
    refused([&] { parse_scene(bytes.substr(0, 60)); }, "a scene cut in its head", "runs out of the file");
    std::string other = bytes;
    other.replace(other.find("\"units\""), 7, "\"unitz\"");
    refused([&] { parse_scene(other); }, "an unknown key", "unknown key");

    const auto broken = [&](const char* what, const char* says, const std::function<void(Scene&)>& change) {
        Scene c = tube();
        change(c);
        refused([&] { write_mesh_file(c); }, what, says);
    };
    broken("a corner without its vertex", "does not exist", [](Scene& c) { c.meshes[0].corners[0] = 99; });
    broken("a value that is not finite", "not finite", [](Scene& c) { c.meshes[0].positions[0][1] = std::nan(""); });
    broken("a bone before its parent", "after its parent", [](Scene& c) { std::swap(c.bones[1], c.bones[2]); });
    broken("a rest matrix with a scale", "not a rotation", [](Scene& c) { c.bones[1].rest[0] *= 2; });
    broken("two bones of one name", "two bones", [](Scene& c) { c.bones[2].name = "root"; });
    broken("a weight for a bone that is not there", "does not exist", [](Scene& c) { c.meshes[0].skin->weights[0].bone = 7; });
    broken("a negative weight", "negative", [](Scene& c) { c.meshes[0].skin->weights[0].weight = -0.1; });
    broken("a map with a folder", "without a folder", [](Scene& c) { c.materials[0].normal_map = "maps/n.png"; });
    broken("a map with a drive", "relative to the document", [](Scene& c) { c.materials[0].normal_map = "C:/n.png"; });
    broken("a map from the root", "relative to the document", [](Scene& c) { c.materials[0].orm_map = "/n.png"; });
    broken("a cut-out past 1", "out of range", [](Scene& c) { c.materials[0].alpha_cutoff = 2; });
    broken("an attribute that is too short", "instead of", [](Scene& c) { c.meshes[0].attributes[0].values.pop_back(); });
    broken("two attributes of one name", "two attributes", [](Scene& c) { c.meshes[0].attributes[1].name = "UV_region"; });
    broken("a flag of 2", "not of its kind", [](Scene& c) { c.meshes[0].attributes[1].values[0] = 2; });
    broken("half a whole number", "not of its kind", [](Scene& c) { c.meshes[0].attributes[0].values[0] = 0.5; });
    broken("a marker after the end", "after its end", [](Scene& c) { c.clips[0].markers[0].frame = 13; });
    broken("a negative length", "length", [](Scene& c) { c.bones[0].length = -1; });
    broken("a clip with a key too few", "needs one value", [](Scene& c) { c.clips[0].rotation.pop_back(); });
    broken("a slot that is not there", "slot", [](Scene& c) { c.meshes[0].face_materials[0] = 5; });
}

void mesh_file() {
    Scene s = tube();
    const std::string bytes = write_mesh_file(s);
    check(bytes == write_mesh_file(s), "the same scene gives the same bytes");
    check(bytes.compare(0, 23, std::string("Kaydara FBX Binary  \0\x1a\0", 23)) == 0, "the head of the file");
    std::uint32_t version = 0;
    std::memcpy(&version, bytes.data() + 23, 4);
    check(version == 7400, "version 7.4");

    const File file = read_fbx(bytes);
    Scene want = s;
    want.clips.clear();
    expect_same(compare_scenes(want, file.scene), 1e-6, "the mesh file");
    check(file.facts.warnings.empty(), "ufbx has nothing to say about the mesh file");
    near(file.facts.unit_metres, 0.01, 0, "centimetres");
    near(file.facts.bind_place_mm, 0, 1e-6, "bind and rest");
    near(file.facts.bind_turn_deg, 0, 1e-6, "bind and rest, turned");
check(file.facts.top_nodes == std::vector<std::string>{"Armature (plain)", "SKM_Tube (mesh)"}, "an armature without an attribute, and the mesh beside it");
    check(file.facts.edges.at("SKM_Tube") == 4 * 5 + 4 * 4 + 1, "every edge once");  // rings, sides, the diagonal of the lid
    check(file.scene.bones.size() == 3 && file.scene.bones[2].parent == 1, "the chain of the bones");

    near(worst(compare_scenes(want, read_fbx(write_mesh_file(s, {true})).scene), "position_mm"), 0, 1e-6, "the same mesh in metres");
    near(read_fbx(write_mesh_file(s, {true})).facts.unit_metres, 1, 0, "metres");

    // Without weights: no bones in the file. Normals per vertex, no material, two UV layers.
    Scene still = want;
    Mesh& m = still.meshes[0];
    m.skin.reset();
    m.corner_normals.clear();
    for (const auto& p : m.positions) m.vertex_normals.push_back({p[0] / std::hypot(p[0], p[1]), p[1] / std::hypot(p[0], p[1]), 0});
    m.materials.clear();
    m.face_materials.clear();
    m.face_smooth.clear();
    m.uv_layers.push_back({"Second", m.uv_layers[0].values});
    for (auto& v : m.uv_layers[1].values) v[0] += 0.5;
    const File plain = read_fbx(write_mesh_file(still));
    check(plain.scene.bones.empty(), "no skeleton without weights");
    still.bones.clear();
    still.materials.clear();
    expect_same(compare_scenes(still, plain.scene), 1e-6, "the mesh without weights");

    // The same mesh twice as levels of detail under one group.
    still.name = "SM_Tube";
    still.meshes.push_back(still.meshes[0]);
    still.meshes[0].name = still.meshes[0].node = "Tube_LOD0";
    still.meshes[1].name = still.meshes[1].node = "Tube_LOD1";
    const File levels = read_fbx(write_mesh_file(still, {true, true}));
    expect_same(compare_scenes(still, levels.scene), 1e-6, "the levels stand where the meshes stood");
    check(levels.facts.top_nodes.size() == 1 && levels.facts.top_nodes[0].rfind("SM_Tube", 0) == 0, "one group at the top, named like the scene");
    check(levels.facts.not_read == std::vector<std::string>{"1 groups of levels of detail (their meshes are read)"}, "the group is one of levels of detail");
    check(levels.facts.warnings.empty(), "ufbx has nothing to say about the levels");
    refused([&] { write_mesh_file(s, {false, true}); }, "levels with weights", "without weights only");
}

void tangents() {
    Scene s;
    s.name = "Square";
    Mesh m;
    m.name = m.node = "Square";
    m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}};
    m.corners = {0, 1, 2, 3};
    m.face_offsets = {0, 4};
    m.corner_normals.assign(4, {0, -1, 0});
    m.uv_layers = {{"UVMap", {{1, 0}, {0, 0}, {0, 1}, {1, 1}}}};  // U runs against X
    s.meshes = {m};
    add_tangents(s);
    for (const auto& t : s.meshes[0].corner_tangents) {
        near(t[0], -1, 1e-6, "the tangent follows U");
        near(t[3], -1, 0, "a mirrored UV has the other side");
    }
    expect_same(compare_scenes(s, read_fbx(write_mesh_file(s)).scene), 1e-6, "tangents in the file");
    s.meshes[0].uv_layers.clear();
    refused([&] { add_tangents(s); }, "tangents without a UV", "no UV layer");
}

void clip_file() {
    const Scene s = tube();
    for (std::size_t i = 0; i < 2; ++i) {
        const std::string bytes = write_clip_file(s, i);
        const File file = read_fbx(bytes);
        const Scene want = one_clip(s, i);
        const Difference d = compare_scenes(want, file.scene, true);
        expect_same(d, 1e-4, "clip " + s.clips[i].name);  // keys are floats
        check(file.scene.meshes.empty(), "a clip file holds no mesh");
        Mat4 last{};  // the head where the clip leaves it
        for (std::size_t b = 0; b < 3; ++b) {
            const std::size_t at = want.clips[0].frames * 3 + b;
            const Mat4 local = compose(want.clips[0].translation[at], want.clips[0].rotation[at], want.clips[0].scale.empty() ? Double3{1, 1, 1} : want.clips[0].scale[at]);
            last = b ? multiply(last, local) : local;
        }
        for (const std::size_t e : {3, 7, 11}) near(file.scene.bones[2].rest[e], last[e], 1e-9, "the pose without a time is the last key");
        check(file.facts.warnings.empty(), "ufbx has nothing to say about the clip");
        check(file.facts.curves == 4 * 9 && file.facts.animated_nodes == 4 && !file.facts.keys_differ, "nine curves for every node");
        check(file.facts.key_times.size() == s.clips[i].frames + 1, "a key on every frame");
        near(file.facts.key_times.back(), s.clips[i].frames / s.clips[i].fps, 1e-9, "the time of the last key");
        near(file.facts.fps, s.clips[i].fps, 0, "the frame rate");
        near(compare_motion(s, want, s, file.scene, 0), 0, 1e-3, "the moved vertices");
    }
    // Halfway between two keys the turning bone stands halfway: no jump where the angle passes 180 degrees.
    const Scene between = read_fbx(write_clip_file(s, 0), 2).scene;
    for (std::size_t k = 0; k <= 24; ++k) {
        const Mat4 have = compose({}, between.clips[0].rotation[k * 3 + 1], {1, 1, 1}), want = compose({}, about(2, 20.0 * k), {1, 1, 1});
        for (std::size_t e = 0; e < 16; ++e) near(have[e], want[e], 1e-6, "sample " + std::to_string(k) + " of the turn");
    }
}

// Keys of a real clip whose packed form ufbx refused (code lengths that run from one table into the other).
void packing() {
    static constexpr int steps[] = {-2, 0, -2, 0, -2, -2, 0, 0, -2, 0, 2, 0, 0, 2, 2, 0, -2, 0, -4, 0, 2, 0, 0, -1, -2, 0, 0, 0, 2, 0, 2, -2, -2, 0, -2, 0, -2};
    Scene s = tube();
    Clip& c = s.clips[0];
    const std::size_t keys = std::size(steps);
    c.frames = static_cast<std::uint32_t>(keys - 1);
    c.translation.assign(keys * 3, {});
    c.rotation.assign(keys * 3, {0, 0, 0, 1});
    c.scale.clear();
    for (std::size_t k = 0; k < keys; ++k) c.translation[k * 3 + 1][0] = steps[k] * 1.1102230246251565e-14 / 100;
    expect_same(compare_scenes(one_clip(s, 0), read_fbx(write_clip_file(s, 0)).scene, true), 1e-3, "an array that miniz packs in a form ufbx refuses");
}

void root() {
    const Scene before = tube();
    Scene s = before;
    straighten_root(s);
    const Mat4 want{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (std::size_t e = 0; e < 16; ++e) near(s.bones[0].rest[e], want[e], 1e-12, "the root stands along the axes of the world");
    check(s.bones[1].rest == before.bones[1].rest, "no other bone moves");
    for (std::size_t c = 0; c < 2; ++c) near(compare_motion(before, before, s, s, c), 0, 1e-9, "no vertex moves with a straight root");
    s.clips[0].scale[0] = {2, 2, 2};
    s.bones[0].rest = before.bones[0].rest;
    refused([&] { straighten_root(s); }, "a root that is scaled", "scales the root");
}

// The comparison must see what is wrong, and how much.
void comparison() {
    const Scene a = tube();
    const auto changed = [&](const std::function<void(Scene&)>& change) {
        Scene b = tube();
        change(b);
        return compare_scenes(a, b);
    };
    near(worst(changed([](Scene& b) { b.meshes[0].positions[3][2] += 2e-5; }), "position_mm"), 0.02, 1e-9, "a vertex moved by 0.02 mm");
    near(worst(changed([](Scene& b) { b.meshes[0].corner_normals[5] = {0, 0, 1}; }), "normal_deg"), 90, 1e-9, "a normal turned by 90 degrees");
    near(worst(changed([](Scene& b) { b.meshes[0].uv_layers[0].values[2][1] += 0.001; }), "uv"), 0.001, 1e-12, "a UV moved by 0.001");
    near(worst(changed([](Scene& b) { b.meshes[0].skin->weights[1].weight -= 0.01; }), "weight"), 0.01, 1e-12, "a weight changed by 0.01");
    near(worst(changed([](Scene& b) { b.bones[2].rest[3] += 0.001; }), "bone_place_mm"), 1, 1e-9, "a bone moved by 1 mm");
    near(worst(changed([](Scene& b) { b.bones[2].rest = multiply(b.bones[2].rest, compose({}, about(0, 0.01), {1, 1, 1})); }), "bone_turn_deg"), 0.01, 1e-9, "a bone turned by 0.01 degrees");
    near(worst(changed([](Scene& b) { b.clips[0].translation[4][0] += 0.001; }), "clip_place_mm"), 1, 1e-9, "a key moved by 1 mm");
    const auto says = [&](const char* what, const std::function<void(Scene&)>& change) { check(!changed(change).unequal.empty(), std::string("the comparison sees ") + what); };
    says("a polygon turned round", [](Scene& b) { std::swap(b.meshes[0].corners[0], b.meshes[0].corners[1]); });
    says("another material on a polygon", [](Scene& b) { b.meshes[0].face_materials[0] = 1; });
    says("a flat polygon", [](Scene& b) { b.meshes[0].face_smooth[0] = 0; });
    says("another parent", [](Scene& b) { b.bones[2].parent = 0; });
    says("another bone name", [](Scene& b) { b.bones[2].name = "Head"; });
    says("another map", [](Scene& b) { b.materials[0].normal_map = "other.png"; });
    says("a missing clip", [](Scene& b) { b.clips.pop_back(); });
    says("another frame rate", [](Scene& b) { b.clips[0].fps = 24; });
    Scene moved = tube();
    moved.clips[0].translation[3 * 5 + 2][0] += 0.01;  // the head, which holds the lid at 0.75, under a bone scaled by 1.1 along X
    near(compare_motion(a, a, moved, moved, 0), 7.5 * 1.1, 1e-6, "a vertex held to three quarters moves by three quarters");
}

// A triangle in a small text FBX, with the axes, the unit, the scale of the object and the slots that are asked for.
std::string foreign(const std::string& axes, const std::string& scale, const std::string& unit = "1") {
    return "; FBX 7.4.0 project file\nFBXHeaderExtension:  {\n FBXHeaderVersion: 1003\n FBXVersion: 7400\n}\n"
           "GlobalSettings:  {\n Version: 1000\n Properties70:  {\n" + axes + "  P: \"UnitScaleFactor\", \"double\", \"Number\", \"\"," + unit + "\n }\n}\n"
           "Objects:  {\n"
           " Geometry: 1, \"Geometry::Tri\", \"Mesh\" {\n  Vertices: *12 {\n   a: 0,0,0,100,0,0,100,0,100,0,0,100\n  }\n  PolygonVertexIndex: *6 {\n   a: 0,1,-3,0,2,-4\n  }\n"
           "  LayerElementNormal: 0 {\n   Version: 101\n   Name: \"\"\n   MappingInformationType: \"ByPolygonVertex\"\n   ReferenceInformationType: \"Direct\"\n"
           "   Normals: *18 {\n    a: 0,0.6,0.8,0,0.6,0.8,0,0.6,0.8,0,0.6,0.8,0,0.6,0.8,0,0.6,0.8\n   }\n  }\n"
           "  LayerElementMaterial: 0 {\n   Version: 101\n   Name: \"\"\n   MappingInformationType: \"ByPolygon\"\n   ReferenceInformationType: \"IndexToDirect\"\n   Materials: *2 {\n    a: 1,2\n   }\n  }\n"
           "  Layer: 0 {\n   Version: 100\n   LayerElement:  {\n    Type: \"LayerElementNormal\"\n    TypedIndex: 0\n   }\n   LayerElement:  {\n    Type: \"LayerElementMaterial\"\n    TypedIndex: 0\n   }\n  }\n }\n"
           " Model: 2, \"Model::Tri\", \"Mesh\" {\n  Version: 232\n  Properties70:  {\n   P: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\"," + scale + "\n  }\n }\n"
           " Material: 3, \"Material::One\", \"\" {\n  Version: 102\n }\n Material: 4, \"Material::Two\", \"\" {\n  Version: 102\n }\n}\n"
           "Connections:  {\n C: \"OO\",2,0\n C: \"OO\",1,2\n C: \"OO\",3,2\n C: \"OO\",4,2\n C: \"OO\",3,2\n}\n";
}

std::string axes_of(int up, int up_sign, int front, int front_sign, int right, int right_sign) {
    std::string out;
    const auto say = [&](const char* name, int value) { out += std::string("  P: \"") + name + "\", \"int\", \"Integer\", \"\"," + std::to_string(value) + "\n"; };
    say("UpAxis", up), say("UpAxisSign", up_sign), say("FrontAxis", front), say("FrontAxisSign", front_sign), say("CoordAxis", right), say("CoordAxisSign", right_sign);
    return out;
}

// Files that other programs write: every axis and unit ends in the frame of the scene.
void other_files() {
    const auto is = [](const Double3& have, const Double3& want, const std::string& what) {
        for (std::size_t i = 0; i < 3; ++i) near(have[i], want[i], 1e-12, what);
    };
    const Scene z = read_fbx(foreign(axes_of(2, 1, 1, -1, 0, 1), "1,1,1", "2.54")).scene;
    is(z.meshes.at(0).positions.at(2), {2.54, 0, 2.54}, "a Z-up file in inches");
    is(z.meshes[0].corner_normals.at(0), {0, 0.6, 0.8}, "its normal");
    const Scene y = read_fbx(foreign(axes_of(1, 1, 2, 1, 0, 1), "1,1,1")).scene;
    is(y.meshes.at(0).positions.at(2), {1, -1, 0}, "a Y-up file");
    is(y.meshes[0].corner_normals.at(0), {0, -0.8, 0.6}, "its normal");
    const Scene x = read_fbx(foreign(axes_of(1, 1, 0, 1, 2, -1), "1,1,1")).scene;
    is(x.meshes.at(0).positions.at(1), {0, -1, 0}, "a file whose front looks along X");
    is(x.meshes[0].positions.at(3), {-1, 0, 0}, "its left side");
    const Scene stretched = read_fbx(foreign(axes_of(2, 1, 1, -1, 0, 1), "1,1,2")).scene;
    is(stretched.meshes.at(0).positions.at(2), {1, 0, 2}, "an uneven scale");
    is(stretched.meshes[0].corner_normals.at(0), {0, 0.6 / std::hypot(0.6, 0.4), 0.4 / std::hypot(0.6, 0.4)}, "a normal stays upright on its surface");
    refused([] { read_fbx(foreign(axes_of(2, 1, 1, -1, 0, 1), "-1,1,1")); }, "a mirrored object", "mirrored");
    refused([] { read_fbx(foreign(axes_of(2, 1, 1, 1, 0, 1), "1,1,1")); }, "a left-handed file", "left-handed");
    const Mesh& m = z.meshes[0];
    check(m.materials.size() == 2 && z.materials[m.materials[m.face_materials.at(0)]].name == "Two" && z.materials[m.materials[m.face_materials.at(1)]].name == "One", "two slots with one material become one");
    parse_scene(serialize_scene([&] { Scene named = z; named.name = "Tri"; return named; }()));
}

// Helpers leave the skeleton of an FBX; nothing that stays moves.
void helpers() {
    Scene s = tube();
    const Mat4 at = compose({0.3, 0.1, 0.5}, about(1, 20), {1, 1, 1});
    s.bones.insert(s.bones.begin() + 2, Bone{"socket", 1, at, false, 0.1});  // between spine_01 and head
    s.bones.push_back({"tip", 3, at, false, 0});                              // holds a weight below
    s.bones[0].deform = false;                                               // carries bones that deform
    for (SkinWeight& w : s.meshes[0].skin->weights)
        if (w.bone == 2) w.bone = 3;
    s.meshes[0].skin->weights[0].bone = 4;
    for (Clip& c : s.clips) {
        const auto wider = [&](auto& values, const auto& added) {
            std::remove_reference_t<decltype(values)> out;
            for (std::size_t i = 0; i < values.size(); i += 3) out.insert(out.end(), {values[i], values[i + 1], added, values[i + 2], added});
            values = out;
        };
        wider(c.translation, Double3{9, 9, 9});
        wider(c.rotation, Double4{0, 0, 0, 1});
        if (!c.scale.empty()) wider(c.scale, Double3{1, 1, 1});
    }
    s.materials[0].normal_map = "../maps/T_Skin_Normal.png";
    parse_scene(serialize_scene(s));
    keep_for_fbx(s);
    check(s.bones.size() == 4 && s.bones[0].name == "root" && s.bones[2].name == "head" && s.bones[2].parent == 1 && s.bones[3].name == "tip" && s.bones[3].parent == 2, "the socket is gone, the others stay");
    check(s.meshes[0].skin->weights[0].bone == 3 && s.meshes[0].skin->weights[4].bone == 1 && s.meshes[0].skin->weights[5].bone == 2, "weights follow their bone");
    const Scene t = tube();
    for (std::size_t k = 0; k <= t.clips[0].frames; ++k)
        check(s.clips[0].translation[k * 4 + 2] == t.clips[0].translation[k * 3 + 2] && s.clips[0].rotation[k * 4 + 1] == t.clips[0].rotation[k * 3 + 1] && s.clips[0].scale[k * 4 + 2] == t.clips[0].scale[k * 3 + 2], "keys follow their bone");
    check(s.materials[0].normal_map == "T_Skin_Normal.png", "a map without its folder");
    write_mesh_file(s);

    Scene worn = tube();  // the tip deforms but holds nothing
    for (SkinWeight& w : worn.meshes[0].skin->weights)
        if (w.bone == 2) w.bone = 1;
    Scene whole = worn;
    keep_for_fbx(whole);
    check(whole.bones.size() == 3, "a bone that deforms stays when nobody asks for less");
    keep_for_fbx(worn, true);
    check(worn.bones.size() == 2 && worn.bones[1].name == t.bones[1].name, "a worn piece keeps the bones it uses and their parents");
    check(worn.clips[0].translation.size() == (t.clips[0].frames + 1) * 2, "and only their keys");
}

void save(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("Cannot write the fixture");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--scene") {
            const std::filesystem::path dir(argv[2]);
            const std::string good = serialize_scene(tube());
            save(dir / "tube.uzsource", good);
            save(dir / "cut.uzsource", good.substr(0, good.size() - 8));
            return 0;
        }
        if (argc == 4 && std::string(argv[1]) == "--rewrite") {  // a document read and written again, for the checks from outside
            save(argv[3], serialize_scene(load_scene(argv[2])));
            return 0;
        }
        document();
        helpers();
        mesh_file();
        tangents();
        clip_file();
        packing();
        root();
        comparison();
        other_files();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        ++failures;
    }
    if (failures) std::cerr << failures << " failed\n";
    else std::cout << "fbx tests passed\n";
    return failures ? 1 : 0;
}
