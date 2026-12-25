// The .blend writer, read back by the reader of our own: the container, the layers, the skeleton, the clips and the names;
// what cannot be written is refused; a damaged file is noticed. Whether Blender reads the same is checked with Blender
// (docs/blend-export.md). `blend_tests --scene DIR` writes the small documents and pictures for tests/blend_ops_tests.ps1.
#include "uzasset/blend_file.hpp"
#include "uzasset/blend_normals.hpp"
#include "uzasset/blend_write.hpp"
#include "uzasset/fbx_scene.hpp"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>

using namespace uzasset;
using namespace uzasset::fbx;
using blend::Block;
using blend::File;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

void near(double have, double want, double limit, const std::string& what) {
    check(std::abs(have - want) <= limit, what + ": " + std::to_string(have) + " instead of " + std::to_string(want));
}

void refused(const std::function<void(Scene&)>& change, const Scene& good, const std::string& what, const std::string& says) {
    Scene s = good;
    change(s);
    try {
        blend::write_blend(s);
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

// A tube of six sides on a branching skeleton, and a lid that no bone moves: two UV layers, colours in bytes and in reals,
// normals that are not those of the form, sharp faces, every kind of attribute, custom values, four kinds of material, and
// two clips, the first with turns past a whole one.
Scene probe() {
    Scene s;
    s.name = "Probe";
    Material skin{"Skin", {0.6, 0.4, 0.3}, {1, 0.2, 0}, 0.5, 0.7, 0, "pictures/skin.png", "pictures/glow.png", "pictures/bumps.png"};
    Material net{"Net", {1, 1, 1}, {1, 1, 1}, 0, 0.3, 1, "pictures/net.png", "", "pictures/bumps.png"};
    net.orm_map = "pictures/orm.png";
    net.alpha_cutoff = 0.333;
    net.two_sided = true;
    s.materials = {skin, net, {"Plain", {0.2, 0.2, 0.25}, {0, 0, 0}, 0, 0.35, 1, "", "", ""}, {"Unused", {0.9, 0.1, 0.1}, {0, 0, 0}, 0, 0.5, 0, "", "", ""}};

    const Mat4 root = compose({0, 0, 0}, about(0, 90), {1, 1, 1});
    s.bones = {{"root", -1, root},
               {"spine_01", 0, compose({0.1, 0, 0.2}, about(1, 30), {1, 1, 1})},
               {"head", 1, compose({0.1, 0.05, 1.1}, about(2, -70), {1, 1, 1})},
               {"arm.L", 1, compose({0.5, -0.1, 0.9}, about(0, 180), {1, 1, 1})}};
    s.bones[0].deform = false;
    s.bones[0].length = 0.3;
    s.bones[1].length = 0.9;
    s.bones[3].length = 0.25;

    Mesh m;
    m.name = "Tube_Low";
    m.node = "Tube";
    m.materials = {0, 1};
    m.uv_layers = {{"UVMap", {}}, {"Second", {}}};
    m.color_layers = {{"ID", {}}, {"Heat", {}}};
    Skin weights;
    weights.offsets.push_back(0);
    const std::uint32_t rings = 7, sides = 6;
    for (std::uint32_t r = 0; r < rings; ++r)
        for (std::uint32_t c = 0; c < sides; ++c) {
            const double a = c * 2 * kPi / sides + 0.1, up = r / double(rings - 1);
            m.positions.push_back({0.2 * std::cos(a), 0.3 * std::sin(a), 0.2 * r});
            if (c == 5 && r == 0) {
                // no weight at all
            } else if (r == 0) weights.weights.push_back({1, 1});
            else {
                weights.weights.push_back({1, 1 - up * 0.75});
                weights.weights.push_back({2, up * 0.5});
                weights.weights.push_back({3, up * 0.25});
            }
            weights.offsets.push_back(static_cast<std::uint32_t>(weights.weights.size()));
        }
    m.face_offsets.push_back(0);
    const auto corner = [&](std::uint32_t v, double u, double w) {
        m.corners.push_back(v);
        const Double3& p = m.positions[v];
        const double n = std::sqrt(p[0] * p[0] + p[1] * p[1] + 0.01);
        m.corner_normals.push_back({p[0] / n, p[1] / n, 0.1 / n});
        m.uv_layers[0].values.push_back({u, w});
        m.uv_layers[1].values.push_back({1 - w, u * 2});
        m.color_layers[0].values.push_back({std::round(u * 255) / 255, std::round(w * 255) / 255, 51 / 255.0, 1});
        m.color_layers[1].values.push_back({u * 3, w, 0.123456, 0.5});
    };
    const auto face = [&](std::uint32_t slot, bool smooth) {
        m.face_offsets.push_back(static_cast<std::uint32_t>(m.corners.size()));
        m.face_materials.push_back(slot);
        m.face_smooth.push_back(smooth);
    };
    for (std::uint32_t r = 0; r + 1 < rings; ++r)
        for (std::uint32_t c = 0; c < sides; ++c) {
            const std::uint32_t d = (c + 1) % sides;
            corner(r * sides + c, c / 6.0, r / 6.0);
            corner(r * sides + d, (c + 1) / 6.0, r / 6.0);
            corner(r * sides + sides + d, (c + 1) / 6.0, (r + 1) / 6.0);
            corner(r * sides + sides + c, c / 6.0, (r + 1) / 6.0);
            face(r > 3, r != 3);
        }
    for (std::uint32_t t = 0; t + 2 < sides; ++t) {
        const std::uint32_t top = (rings - 1) * sides;
        corner(top, 0, 0.5);
        corner(top + 1 + t, 0.5, 0.5);
        corner(top + 2 + t, 0.5, 1);
        face(1, false);
    }
    m.skin = weights;
    m.attributes = {{"UV_region", Attribute::Domain::face, Attribute::Kind::whole, {}},
                    {"rib_cage", Attribute::Domain::vertex, Attribute::Kind::flag, {}},
                    {"stiff", Attribute::Domain::vertex, Attribute::Kind::real, {}},
                    {"hidden_face", Attribute::Domain::face, Attribute::Kind::flag, {}}};
    for (std::size_t f = 0; f < m.face_count(); ++f) {
        m.attributes[0].values.push_back(static_cast<double>(f) - 1);
        m.attributes[3].values.push_back(static_cast<double>(f % 3 == 0));
    }
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        m.attributes[1].values.push_back(static_cast<double>(v % 2));
        m.attributes[2].values.push_back(static_cast<double>(v) / 3);
    }
    m.properties = {{"part_names", "[\"tube\", \"lid\"]"}, {"hand_item", "Final/Tubo de \xc3\xa1gua"}};
    s.meshes.push_back(m);

    Mesh lid;
    lid.name = "Lid_Low";
    lid.node = "Lid";
    lid.materials = {2, 0};
    lid.face_materials = {1, 0};
    lid.positions = {{-0.3, -0.4, 1.3}, {0.3, -0.4, 1.3}, {0.3, 0.4, 1.35}, {-0.3, 0.4, 1.3}, {0, 0, 1.6}};
    lid.face_offsets = {0, 3, 7};
    lid.corners = {0, 1, 4, 3, 2, 1, 0};
    for (const Double3& p : lid.positions) {
        const double n = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
        lid.vertex_normals.push_back({p[0] / n, p[1] / n, p[2] / n});
    }
    s.meshes.push_back(lid);

    Clip turn;
    turn.name = "turn";
    turn.fps = 30;
    turn.frames = 12;
    for (std::uint32_t k = 0; k <= turn.frames; ++k)
        for (std::size_t b = 0; b < s.bones.size(); ++b) {
            const int up = s.bones[b].parent;
            const Mat4 local = up < 0 ? s.bones[b].rest : multiply(inverse_rigid(s.bones[static_cast<std::size_t>(up)].rest), s.bones[b].rest);
            turn.translation.push_back({local[3] + 0.01 * k * (b != 3), local[7], local[11]});
            turn.rotation.push_back(b == 0 ? about(0, 90) : b == 1 ? about(2, 40.0 * k) : b == 2 ? about(1, 15.0 * k) : about(0, 90 + 7.0 * k));
            turn.scale.push_back(b == 1 ? Double3{1.1, 1, 0.9} : b == 2 ? Double3{1, 1 + 0.01 * k, 1} : Double3{1, 1, 1});
        }
    turn.markers = {{"foot_l", 3}, {"foot_r", 12}};
    s.clips.push_back(turn);
    Clip still = turn;
    still.name = "still";
    still.frames = 1;
    still.translation.resize(8);
    still.rotation.resize(8);
    still.scale.clear();
    still.markers.clear();
    s.clips.push_back(still);
    return s;
}

std::string save(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("cannot write " + path.string());
    return bytes;
}

const Block& named(const File& f, const std::string& code, const std::string& name) {
    for (const Block* b : f.with_code(code))
        if (f.text(*b, "id.name") == code + name) return *b;
    throw std::runtime_error("no " + code + " called " + name);
}

template <class T>
T raw(const File& f, const Block& b, std::size_t i) {
    T v;
    std::memcpy(&v, f.content(b).data() + i * sizeof(T), sizeof(T));
    return v;
}

// The data of a layer, by its name.
const Block* layer(const File& f, const Block& mesh, const std::string& name) {
    const Block* rows = f.follow(mesh, "attribute_storage.dna_attributes");
    for (std::size_t i = 0; rows && i < rows->count; ++i) {
        const Block* text = f.follow(*rows, "name", i);
        if (!text || std::string(f.content(*text).data()) != name) continue;
        const Block* array = f.follow(*rows, "data", i);
        return array ? f.follow(*array, "data") : nullptr;
    }
    return nullptr;
}

void container() {
    const std::string text(100000, 'a');
    check(blend::gunzip(blend::gzip(text)) == text, "gzip and back");
    const Scene s = probe();
    blend::Options plain;
    plain.compress = false;
    const blend::Written a = blend::write_blend(s, plain), b = blend::write_blend(s);
    check(a.bytes == blend::write_blend(s, plain).bytes, "the same document gives the same file");
    check(a.bytes.starts_with("BLENDER17-01v0503"), "the head of the file");
    check(blend::gunzip(b.bytes) == a.bytes && b.plain_bytes == a.bytes.size() && b.bytes.size() < a.bytes.size(), "packed and plain hold the same");
    const File f(a.bytes);
    for (const std::string& fault : f.faults()) check(false, "fault: " + fault);
    check(a.bytes.find("ENDB", a.bytes.size() - 32) == a.bytes.size() - 32, "the last block");
    // Blender 5.3.1 refuses a DNA1 block with bytes after its description, builds a node without the bit 65536 anew and
    // loses what we stored in it, and does not know a picture node without its own storage.
    std::string_view d = std::string_view(a.bytes).substr(a.bytes.rfind("SDNA"));  // up to ENDB, the last 32 bytes
    d.remove_suffix(32);
    std::size_t at = d.rfind("STRC") + 4;
    auto word = [&](std::size_t bytes) { std::uint32_t v{}; std::memcpy(&v, d.data() + at, bytes); at += bytes; return v; };
    for (std::uint32_t n = word(4); n; --n) { word(2); at += word(2) * std::size_t(4); }
    check(d.size() - at < 4, "DNA1 ends with its description");
    int nodes = 0, storages = 0;
    for (const Block& node : f.blocks()) {
        if (f.dna().structures[std::size_t(node.structure)].name != "bNode") continue;
        ++nodes;
        check((int(f.number(node, "flag")) & 65536) != 0, "a node is marked as set up: " + f.text(node, "name"));
        if (f.text(node, "idname") != "ShaderNodeTexImage") continue;
        const Block* storage = f.follow(node, "storage");
        check(storage && f.dna().structures[std::size_t(storage->structure)].name == "NodeTexImage", "a picture node has its storage");
        ++storages;
    }
    check(nodes > 0 && storages > 0, "nodes were looked at");
    check(a.images == 5 && f.with_code("IM").size() == 5, "five pictures, the shared one once: " + std::to_string(a.images));

    // A pointer that leads nowhere, and a file cut short.
    const Block& tube = named(f, "OB", "Tube");
    std::string bad = a.bytes;
    const auto place = f.dna().place(tube.structure, "data");
    const std::uint64_t nowhere = 77;
    std::memcpy(bad.data() + tube.offset + place.offset, &nowhere, 8);
    const File damaged(bad);
    check(damaged.faults().size() == 1 && damaged.faults()[0].find("leads nowhere") != std::string::npos, "a pointer to nothing is noticed");
    bool thrown = false;
    try {
        const File cut(a.bytes.substr(0, a.bytes.size() / 2));
        thrown = !cut.faults().empty();
    } catch (const std::exception&) {
        thrown = true;
    }
    check(thrown, "a file cut short is noticed");
}

void same_normals(const std::vector<Double3>& have, const std::vector<Double3>& want, const std::string& what) {
    double worst = have.size() == want.size() ? 0 : 180;
    for (std::size_t c = 0; c < have.size() && c < want.size(); ++c) {
        const Double3 &a = have[c], &b = want[c];
        const Double3 x{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        worst = std::max(worst, std::atan2(std::sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) * 180 / kPi);
    }
    near(worst, 0, 0.01, what + ", degrees");
}

// Packed normals without a file. The numbers of the thin triangle were read back from Blender 5.3.1.
void packed_normals() {
    const std::vector<std::int32_t> one{0, 3}, corners{0, 1, 2}, edges{0, 1, 2};
    const std::vector<std::uint8_t> smooth{0};
    const std::vector<Double3> want{{0.6, 0, 0.8}, {0, -0.6, 0.8}, {-0.36, 0.48, 0.8}};
    for (const double degrees : {60.0, 5.0, 0.9, 0.7, 0.1}) {
        const float y = static_cast<float>(std::tan(degrees * kPi / 180));
        const std::vector<std::array<float, 3>> points{{0, 0, 0}, {1, 0, 0}, {1, y, 0}};
        const blend::NormalSurface surface{points, one, corners, edges, 3, smooth};
        const blend::PackedNormals packed = blend::pack_normals(surface, want);
        same_normals(blend::unpack_normals(surface, packed.sharp, packed.pairs), want, "a lone triangle of " + std::to_string(degrees) + " degrees");
        check(packed.largest < 0.01, "and the packing says so");
        // Half of the way round: the whole circle below 0.81 degrees, the angle between the two edges above it.
        const std::vector<std::array<std::int16_t, 2>> half(3, {16384, 16384});
        const Double3 n = blend::unpack_normals(surface, packed.sharp, half)[0];
        const double azimuth = std::fmod(std::atan2(n[1], n[0]) * 180 / kPi + 360, 360);
        near(azimuth, degrees < 0.81 ? 180 : degrees / 2, 0.02, "half of the way round at " + std::to_string(degrees) + " degrees");
    }
    // Two triangles back to back: their normals cancel, every corner has to stand alone.
    const std::vector<std::array<float, 3>> points{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 1, 1e-7f}};
    const std::vector<std::int32_t> two{0, 3, 6}, folded{0, 1, 2, 1, 0, 3}, folded_edges{0, 1, 2, 0, 3, 4};
    const std::vector<std::uint8_t> both{0, 0};
    const blend::NormalSurface fold{points, two, folded, folded_edges, 5, both};
    const std::vector<Double3> there{{0, 0, 1}, {0.6, 0, 0.8}, {0, 0, 1}, {0.6, 0, 0.8}, {0, 0, 1}, {0, 0, -1}};
    const blend::PackedNormals packed = blend::pack_normals(fold, there);
    check(packed.split > 0 && packed.sharp[0] == 1, "a folded point is split");
    same_normals(blend::unpack_normals(fold, packed.sharp, packed.pairs), there, "a folded point");
}

// What Blender needs beside the document: without the shutter curve Cycles crashes, without the samples Workbench does.
void standard_settings() {
    const File f(blend::write_blend(probe()).bytes);
    const Block& scene = *f.with_code("SC").front();
    const Block* curve = f.follow(scene, "r.mblur_shutter_curve.cm[0].curve");
    check(curve && curve->count == 3, "the shutter curve has three points");
    near(f.number(scene, "r.dither_intensity"), 1, 0, "dither");
    near(f.number(scene, "physics_settings.gravity[2]"), -9.81, 1e-6, "gravity");
    near(f.number(scene, "orientation_slots[1].index_custom"), -1, 0, "the slot of an own orientation");
    near(f.number(scene, "display.matcap_ssao_samples"), 16, 0, "the samples that a Workbench render divides by");
    bool thrown = false;
    try {
        f.dna().place(scene.structure, "orientation_slots[99].index_custom");
    } catch (const std::exception&) {
        thrown = true;
    }
    check(thrown, "a place outside of an array is refused");
}

void meshes() {
    const Scene s = probe();
    const File f(blend::write_blend(s).bytes);
    const Mesh& m = s.meshes[0];
    const Block& tube = named(f, "ME", "Tube_Low");
    check(f.number(tube, "totvert") == 42 && f.number(tube, "totpoly") == 40 && f.number(tube, "totloop") == 156, "the counts of the tube");
    check(f.number(tube, "totedge") == 6 * 7 + 6 * 6 + 3, "the edges of the tube, each once");
    for (const char* code : {"OB", "ME"}) {
        const Block* group = f.follow(named(f, code, code[0] == 'O' ? m.node : m.name), "id.properties");
        const Block* entry = group ? f.follow(*group, "data.group.first") : nullptr;
        const Block* text = entry ? f.follow(*entry, "data.pointer") : nullptr;
        check(text && f.number(*group, "len") == 2 && f.text(*entry, "name") == m.properties.begin()->first && std::string(f.content(*text).data()) == m.properties.begin()->second,
              std::string("the custom values on ") + code);
    }
    const Block* place = layer(f, tube, "position");
    const Block* corner = layer(f, tube, ".corner_vert");
    const Block* edge = layer(f, tube, ".corner_edge");
    const Block* ends = layer(f, tube, ".edge_verts");
    const Block* uv = layer(f, tube, "Second");
    const Block* id = layer(f, tube, "ID");
    const Block* heat = layer(f, tube, "Heat");
    const Block* normal = layer(f, tube, "custom_normal");
    const Block* sharp = layer(f, tube, "sharp_face");
    const Block* slot = layer(f, tube, "material_index");
    if (!place || !corner || !edge || !ends || !uv || !id || !heat || !normal || !sharp || !slot) return check(false, "a layer of the tube is missing");
    for (std::size_t v = 0; v < m.positions.size(); ++v)
        for (std::size_t c = 0; c < 3; ++c) check(raw<float>(f, *place, v * 3 + c) == static_cast<float>(m.positions[v][c]), "a point of the tube");
    for (std::size_t p = 0; p < m.face_count(); ++p) {
        const std::uint32_t from = m.face_offsets[p], to = m.face_offsets[p + 1];
        for (std::uint32_t c = from; c < to; ++c) {
            const std::uint32_t here = m.corners[c], next = m.corners[c + 1 < to ? c + 1 : from];
            check(raw<std::uint32_t>(f, *corner, c) == here, "a corner of the tube");
            const std::uint32_t e = raw<std::uint32_t>(f, *edge, c), x = raw<std::uint32_t>(f, *ends, e * 2), y = raw<std::uint32_t>(f, *ends, e * 2 + 1);
            check((x == here && y == next) || (x == next && y == here), "the edge of a corner joins it to the next one");
        }
        check(raw<std::uint8_t>(f, *sharp, p) == (m.face_smooth[p] ? 0 : 1), "a sharp face");
        check(raw<std::uint32_t>(f, *slot, p) == m.face_materials[p], "the slot of a face");
    }
    for (std::size_t c = 0; c < m.corners.size(); ++c) {
        for (std::size_t i = 0; i < 2; ++i) check(raw<float>(f, *uv, c * 2 + i) == static_cast<float>(m.uv_layers[1].values[c][i]), "the second UV");
        for (std::size_t i = 0; i < 4; ++i) {
            check(raw<std::uint8_t>(f, *id, c * 4 + i) == std::lround(m.color_layers[0].values[c][i] * 255), "a colour in bytes");
            const double v = m.color_layers[1].values[c][i], linear = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
            near(raw<float>(f, *heat, c * 4 + i), i < 3 ? linear : v, 1e-6, "a colour in reals, which Blender keeps linear");
        }
    }
    // The normals of a mesh with a skin are packed, so that they turn with the pose; those of the lid stay exact.
    std::vector<std::array<float, 3>> points;
    std::vector<std::int32_t> offsets(m.face_offsets.begin(), m.face_offsets.end()), at(m.corners.begin(), m.corners.end()), along;
    std::vector<std::uint8_t> flat, parted(static_cast<std::size_t>(f.number(tube, "totedge")));
    std::vector<std::array<std::int16_t, 2>> pairs;
    for (std::size_t v = 0; v < m.positions.size(); ++v) points.push_back({raw<float>(f, *place, v * 3), raw<float>(f, *place, v * 3 + 1), raw<float>(f, *place, v * 3 + 2)});
    for (std::size_t p = 0; p < m.face_count(); ++p) flat.push_back(raw<std::uint8_t>(f, *sharp, p));
    for (std::size_t c = 0; c < m.corners.size(); ++c) {
        along.push_back(raw<std::int32_t>(f, *edge, c));
        pairs.push_back({raw<std::int16_t>(f, *normal, c * 2), raw<std::int16_t>(f, *normal, c * 2 + 1)});
    }
    if (const Block* marks = layer(f, tube, "sharp_edge"))
        for (std::size_t e = 0; e < parted.size(); ++e) parted[e] = raw<std::uint8_t>(f, *marks, e);
    same_normals(blend::unpack_normals({points, offsets, at, along, parted.size(), flat}, parted, pairs), m.corner_normals, "a normal of the tube");
    const Mesh& cover = s.meshes[1];
    const Block* exact = layer(f, named(f, "ME", "Lid_Low"), "custom_normal");
    check(exact != nullptr, "the lid has normals");
    for (std::size_t c = 0; exact && c < cover.positions.size(); ++c)
        for (std::size_t i = 0; i < 3; ++i) check(raw<float>(f, *exact, c * 3 + i) == static_cast<float>(cover.vertex_normals[c][i]), "a normal of the lid");

    const Block* region = layer(f, tube, "UV_region");
    const Block* rib = layer(f, tube, "rib_cage");
    const Block* stiff = layer(f, tube, "stiff");
    check(region && raw<std::int32_t>(f, *region, 0) == -1 && raw<std::int32_t>(f, *region, 39) == 38, "a whole number per face");
    check(rib && raw<std::uint8_t>(f, *rib, 0) == 0 && raw<std::uint8_t>(f, *rib, 41) == 1, "a flag per point");
    check(stiff && raw<float>(f, *stiff, 7) == static_cast<float>(7 / 3.0), "a real per point");

    // The weights: groups in the order of the bones that have some, a point without weight has none.
    std::vector<std::string> groups;
    for (const Block* g : f.chain(tube, "vertex_group_names")) groups.push_back(f.text(*g, "name"));
    check(groups == std::vector<std::string>{"spine_01", "head", "arm.L"}, "the groups are named after the bones");
    const Block* rows = nullptr;
    for (const Block& b : f.blocks())
        if (b.code == "DATA" && f.dna().structures[static_cast<std::size_t>(b.structure)].name == "MDeformVert") rows = &b;
    check(rows && rows->count == 42, "one row of weights per point");
    if (!rows) return;
    for (std::size_t v = 0; v < 42; ++v) {
        const Block* w = f.follow(*rows, "dw", v);
        const std::uint32_t from = m.skin->offsets[v], to = m.skin->offsets[v + 1];
        check(static_cast<std::uint32_t>(f.number(*rows, "totweight", v)) == to - from && (w != nullptr) == (to > from), "the number of weights of a point");
        for (std::uint32_t i = from; w && i < to; ++i) {
            const auto group = static_cast<std::size_t>(f.number(*w, "def_nr", i - from));
            check(group < groups.size() && groups[group] == s.bones[m.skin->weights[i].bone].name, "the bone of a weight");
            near(f.number(*w, "weight", i - from), m.skin->weights[i].weight, 1e-7, "a weight");
        }
    }

    const Block& lid = named(f, "OB", "Lid");
    check(!f.pointer(lid, "parent") && !f.pointer(lid, "modifiers.first"), "a mesh without weights hangs on nothing");
    const Block& body = named(f, "OB", "Tube");
    check(f.follow(body, "parent") == &named(f, "OB", blend::rig_name(s)) && f.pointer(body, "modifiers.first") && f.pointer(body, "modifiers.first") == f.pointer(body, "modifiers.last"), "a mesh with weights hangs on the skeleton");
}

void skeleton_and_clips() {
    const Scene s = probe();
    const blend::Written made = blend::write_blend(s);
    const File f(made.bytes);
    std::size_t bones = 0;
    for (const Block& b : f.blocks()) {
        if (b.code != "DATA" || f.dna().structures[static_cast<std::size_t>(b.structure)].name != "Bone") continue;
        ++bones;
        std::size_t i = 0;
        while (i < s.bones.size() && s.bones[i].name != f.text(b, "name")) ++i;
        if (i == s.bones.size()) {
            check(false, "an unknown bone");
            continue;
        }
        const Block* up = f.follow(b, "parent");
        check((up ? f.text(*up, "name") : "") == (s.bones[i].parent < 0 ? "" : s.bones[static_cast<std::size_t>(s.bones[i].parent)].name), "the parent of " + s.bones[i].name);
        // Blender keeps the matrix by columns; the document by rows.
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t column = 0; column < 4; ++column) near(f.number(b, "arm_mat", 0, column * 4 + row), s.bones[i].rest[row * 4 + column], 1e-6, "the rest of " + s.bones[i].name);
        if (s.bones[i].length > 0) near(f.number(b, "length"), s.bones[i].length, 1e-6, "the length of " + s.bones[i].name);
        check(((static_cast<int>(f.number(b, "flag")) & 4096) != 0) == !s.bones[i].deform, "whether " + s.bones[i].name + " deforms");
    }
    check(bones == 4, "four bones");

    check(f.with_code("AC").size() == 2 && f.with_code("AC")[0] == &named(f, "AC", "turn"), "one action per clip, in their order");
    check(f.chain(named(f, "AC", "turn"), "markers").size() == 2 && f.chain(named(f, "AC", "still"), "markers").empty(), "the markers");
    std::size_t keys = 0, curves = 0;
    for (const Block& b : f.blocks()) {
        if (b.code != "DATA") continue;
        const std::string& kind = f.dna().structures[static_cast<std::size_t>(b.structure)].name;
        if (kind == "BezTriple") keys += b.count;
        if (kind == "FCurve") curves += b.count;
    }
    check(curves == 2 * 4 * 10 && keys == made.keys, "ten curves per bone and clip");
    // The turn of the spine past a whole one: the four numbers of its rotation go on without a jump.
    std::vector<double> spine[4];
    for (const Block& b : f.blocks()) {
        if (b.code != "DATA" || f.dna().structures[static_cast<std::size_t>(b.structure)].name != "FCurve") continue;
        const Block* path = f.follow(b, "rna_path");
        const Block* rows = f.follow(b, "bezt");
        if (!path || !rows || std::string(f.content(*path).data()) != "pose.bones[\"spine_01\"].rotation_quaternion" || rows->count != 13) continue;
        auto& line = spine[static_cast<std::size_t>(f.number(b, "array_index"))];
        for (std::size_t k = 0; k < rows->count; ++k) line.push_back(f.number(*rows, "vec", k, 4));
    }
    std::size_t moving = 0;
    for (const auto& line : spine) {
        moving += line.size() == 13;
        for (std::size_t k = 1; k < line.size(); ++k) check(std::abs(line[k] - line[k - 1]) < 0.36, "a turn without a jump");
    }
    check(moving >= 2, "the spine turns");
}

void names_and_limits() {
    const Scene s = probe();
    refused([](Scene& c) { c.clips[1].fps = 24; }, s, "two rates", "one rate");
    refused([](Scene& c) { c.bones[2].name = "he\"ad"; }, s, "a quotation mark in a bone", "quotation mark");
    refused([](Scene& c) { c.bones[2].name = std::string(64, 'b'); }, s, "a long bone name", "63 bytes");
    refused([](Scene& c) { c.meshes[0].node = std::string(256, 'n'); }, s, "a long object name", "256 bytes");
    refused([](Scene& c) { c.meshes[0].uv_layers[1].name = "position"; }, s, "a layer with a name of Blender", "is taken");
    refused([](Scene& c) { c.meshes[0].attributes[0].name = "UVMap"; }, s, "two layers of one name", "is taken");
    refused([](Scene& c) { c.meshes[0].skin->weights[0].bone = 0; }, s, "a weight on a bone that does not deform", "does not deform");
    Scene twice = s;
    twice.meshes[1].node = "Probe_Rig";  // the name that the writer gives the skeleton
    twice.meshes[1].name = "Tube_Low";
    const blend::Written made = blend::write_blend(twice);
    const File f(made.bytes);
    check(f.faults().empty(), "two objects of one name are told apart");
    named(f, "OB", "Probe_Rig");
    named(f, "OB", "Probe_Rig.001");
    named(f, "ME", "Tube_Low.001");
    std::size_t said = 0;
    for (const std::string& n : made.notes) said += n.find("comes twice") != std::string::npos || n.find("the skeleton is called") != std::string::npos;
    check(said == 2, "and the notes say so");

    Scene bare;  // one mesh, nothing else
    bare.name = "Bare";
    bare.meshes = {s.meshes[1]};
    bare.meshes[0].materials.clear();
    bare.meshes[0].face_materials.clear();
    const File one(blend::write_blend(bare).bytes);
    check(one.faults().empty() && one.with_code("OB").size() == 1 && one.with_code("AR").empty() && one.with_code("MA").empty(), "one mesh alone");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--scene") {
            const std::filesystem::path dir(argv[2]);
            const Scene s = probe();
            const std::string good = save(dir / "probe.uzsource", serialize_scene(s));
            save(dir / "cut.uzsource", good.substr(0, good.size() - 8));
            Scene rates = s;
            rates.clips[1].fps = 24;
            save(dir / "rates.uzsource", serialize_scene(rates));
            return 0;
        }
        container();
        meshes();
        packed_normals();
        standard_settings();
        skeleton_and_clips();
        names_and_limits();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        ++failures;
    }
    if (failures) std::cerr << failures << " failed\n";
    else std::cout << "blend tests passed\n";
    return failures ? 1 : 0;
}
