#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_skin_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/assembly.hpp"
#include "uzasset/hair_atlas.hpp"

#include <cgltf.h>
#include <spng/spng.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>

using namespace uzasset;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

template <class Exception, class F>
void expect_throw(F&& f, const std::string& what) {
    try {
        f();
        check(false, what + " (no exception)");
    } catch (const Exception&) {
    } catch (const std::exception& e) {
        check(false, what + " (wrong exception: " + e.what() + ")");
    }
}

std::filesystem::path g_dir;

std::filesystem::path out(const std::string& name) { return g_dir / name; }

GlbWriteOptions reloading(GlbWriteOptions options = {}) {
    options.reload = [](const std::filesystem::path& p) { return load_gltf(p).mesh; };
    return options;
}

std::string read_bytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// Unit quad in the XY plane split along (0,0,0)-(1,1,0).
IndexedMesh quad() {
    IndexedMesh m;
    m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    m.triangles = {{0, 1, 2}, {0, 2, 3}};
    m.material_domain = {0, 0};
    m.corner_uv = std::vector<std::array<Vec2, 3>>{
        {Vec2{0, 0}, Vec2{1, 0}, Vec2{1, 1}}, {Vec2{0, 0}, Vec2{1, 1}, Vec2{0, 1}}};
    m.source_triangle = {0, 1};
    return m;
}

// The file must pass cgltf's own validation; returns the parsed data (caller frees) or nullptr.
cgltf_data* parse_valid(const std::filesystem::path& p) {
    cgltf_options options{};
    cgltf_data* data = nullptr;
    const auto path = p.string();
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success) return nullptr;
    if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        return nullptr;
    }
    return data;
}

const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type) {
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == 0) return p.attributes[i].data;
    return nullptr;
}

void test_two_material_quad_with_seam() {
    auto m = quad();
    m.material_domain = {0, 1};
    // A seam on the shared diagonal: triangle 1 uses a different UV island.
    (*m.corner_uv)[1] = {Vec2{0.5, 0.125}, Vec2{0.875, 0.5}, Vec2{0.5, 0.5}};
    m.positions[1] = {0.1, -0.3, 0.7};  // not exactly representable in float32
    GlbWriteOptions o = reloading();
    o.material_names = {"bone", "cloth"};
    const auto r = write_glb(m, out("quad.glb"), o);
    check(r.round_trip && r.round_trip->ok, "two-material quad round trip ok");
    check(r.layout.material_count == 2 && r.layout.primitive_domains == std::vector<std::uint32_t>{0, 1},
          "one primitive per domain");
    check(r.layout.triangle_order == std::vector<std::uint32_t>{0, 1}, "grouped order kept");
    check(r.layout.vertex_count == 6, "3 + 3 vertices across the two primitives");
    const auto loaded = load_gltf(r.output).mesh;
    check(loaded.triangles.size() == 2 && loaded.triangles[1].material_domain == 1, "domains reload");
    check(loaded.triangles[0].positions[1].x == static_cast<double>(static_cast<float>(0.1)) &&
              loaded.triangles[0].positions[1].y == static_cast<double>(static_cast<float>(-0.3)) &&
              loaded.triangles[0].positions[1].z == static_cast<double>(static_cast<float>(0.7)),
          "position equals float32 of the source");
    const auto& uv = *loaded.triangles[1].uv;
    check(uv[0].x == 0.5 && uv[0].y == 0.875 && uv[1].x == 0.875 && uv[1].y == 0.5, "seam UVs kept and flipped");
    const auto welded = weld(loaded);
    check(welded.positions.size() == 4, "welded reload has the 4 source positions");
    check(r.round_trip->max_uv_error == 0.0, "dyadic UVs round trip exactly");
    if (auto* data = parse_valid(r.output)) {
        check(data->materials_count == 2 && std::string(data->materials[1].name) == "cloth", "material names");
        const auto* pos = attribute(data->meshes[0].primitives[0], cgltf_attribute_type_position);
        check(pos && pos->has_min && pos->has_max && pos->max[0] == 1.0f && pos->min[1] == static_cast<float>(-0.3),
              "POSITION min/max");
        check(data->meshes[0].primitives[0].indices->component_type == cgltf_component_type_r_32u, "uint32 indices");
        check(!attribute(data->meshes[0].primitives[0], cgltf_attribute_type_normal), "no NORMAL by default");
        cgltf_free(data);
    } else {
        check(false, "quad passes cgltf_validate");
    }
    const auto bytes = read_bytes(r.output);
    check(bytes.size() == r.bytes && bytes.size() % 4 == 0, "GLB length 4-byte aligned");
}

void test_seam_splits_within_one_primitive() {
    auto continuous = quad();
    auto seam = quad();
    (*seam.corner_uv)[1] = {Vec2{0.25, 0}, Vec2{0.75, 0.5}, Vec2{0.25, 0.5}};
    GlbLayout a, b;
    encode_glb(continuous, {}, &a);
    encode_glb(seam, {}, &b);
    check(a.vertex_count == 4, "continuous UVs share the diagonal corners");
    check(b.vertex_count == 6, "a UV seam splits the diagonal corners");
    const auto r = write_glb(seam, out("seam.glb"), reloading());
    check(r.round_trip && r.round_trip->ok && weld(load_gltf(r.output).mesh).positions.size() == 4,
          "seam survives, positions still weld to 4");
}

void test_interleaved_domains_and_gaps() {
    IndexedMesh m;
    m.positions = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {2, 0, 0}};
    m.triangles = {{0, 1, 2}, {0, 2, 3}, {1, 4, 2}};
    m.material_domain = {3, 0, 3};
    m.source_triangle = {0, 1, 2};
    const auto r = write_glb(m, out("interleaved.glb"), reloading());
    check(r.round_trip && r.round_trip->ok, "interleaved round trip ok");
    check(r.layout.triangle_order == std::vector<std::uint32_t>{1, 0, 2}, "stable domain grouping");
    check(r.layout.material_count == 4, "materials cover domains 0..3");
    const auto loaded = load_gltf(r.output).mesh;
    check(loaded.triangles[0].material_domain == 0 && loaded.triangles[1].material_domain == 3 &&
              loaded.triangles[2].material_domain == 3, "domain gap kept: material index equals domain");
    check(!loaded.triangles[0].uv, "no TEXCOORD_0 when the mesh has no UV");
}

void test_uv_flip_is_exact() {
    auto m = quad();
    (*m.corner_uv)[0][1] = Vec2{0.5, 0.25};
    const auto r = write_glb(m, out("flip.glb"), reloading());
    const auto loaded = load_gltf(r.output).mesh;
    const double file_v = (*loaded.triangles[0].uv)[1].y;
    check(file_v == 0.75, "v = 0.25 is written as 0.75");
    check(1.0 - file_v == 0.25, "and reads back as 0.25 (ops_cli convention)");
}

void test_z_up_conversion() {
    IndexedMesh m;
    m.positions = {{0, 0, 1}, {1, 0, 1}, {0, 1, 1}};  // a triangle facing +Z in Blender space
    m.triangles = {{0, 1, 2}};
    m.material_domain = {0};
    m.source_triangle = {0};
    GlbWriteOptions o = reloading();
    o.basis = SourceBasis::blender_z_up;
    o.normals = NormalMode::flat;
    const auto r = write_glb(m, out("zup.glb"), o);
    check(r.round_trip && r.round_trip->ok, "Z-up round trip ok");
    const auto loaded = load_gltf(r.output).mesh;
    const auto& p = loaded.triangles[0].positions;
    check(p[0].x == 0 && p[0].y == 1 && p[0].z == 0, "(0,0,1) -> (0,1,0)");
    check(p[2].x == 0 && p[2].y == 1 && p[2].z == -1, "(0,1,1) -> (0,1,-1)");
    if (auto* data = parse_valid(r.output)) {
        const auto* n = attribute(data->meshes[0].primitives[0], cgltf_attribute_type_normal);
        float v[3]{};
        check(n && cgltf_accessor_read_float(n, 0, v, 3) && v[0] == 0 && v[1] == 1 && v[2] == 0,
              "flat normal +Z -> +Y");
        cgltf_free(data);
    } else {
        check(false, "Z-up file passes cgltf_validate");
    }
}

void test_provided_normals() {
    auto m = quad();
    GlbWriteOptions o;
    o.normals = NormalMode::provided;
    o.corner_normals = std::vector<std::array<Vec3, 3>>{{Vec3{0, 0, 2}, Vec3{0, 0, 2}, Vec3{0, 0, 2}},
                                                        {Vec3{0, 0, 2}, Vec3{3, 0, 0}, Vec3{0, 0, 2}}};
    const auto r = write_glb(m, out("normals.glb"), reloading(o));
    check(r.layout.vertex_count == 5, "a differing provided normal splits its corner");
    if (auto* data = parse_valid(r.output)) {
        const auto* n = attribute(data->meshes[0].primitives[0], cgltf_attribute_type_normal);
        float v[3]{};
        check(n && n->count == 5 && cgltf_accessor_read_float(n, 3, v, 3) && v[0] == 1 && v[1] == 0 && v[2] == 0,
              "provided normals normalised");
        cgltf_free(data);
    } else {
        check(false, "normals file passes cgltf_validate");
    }
    (*o.corner_normals)[0][0] = Vec3{0, 0, 0};
    expect_throw<std::invalid_argument>([&] { encode_glb(m, o); }, "zero provided normal rejected");
    o.corner_normals->pop_back();
    expect_throw<std::invalid_argument>([&] { encode_glb(m, o); }, "normals size mismatch rejected");
    auto flat = quad();
    flat.positions[2] = {2, 0, 0};  // triangle 0 collinear
    GlbWriteOptions f;
    f.normals = NormalMode::flat;
    expect_throw<std::invalid_argument>([&] { encode_glb(flat, f); }, "degenerate flat normal rejected");
}

void test_invalid_input_rejected() {
    expect_throw<std::invalid_argument>([] { encode_glb(IndexedMesh{}); }, "empty mesh rejected");
    auto m = quad();
    m.positions[3].y = std::numeric_limits<double>::quiet_NaN();
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "NaN position rejected");
    m = quad();
    m.positions[0].x = 1e39;
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "position beyond float32 rejected");
    m = quad();
    (*m.corner_uv)[0][2].x = std::numeric_limits<double>::infinity();
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "infinite UV rejected");
    m = quad();
    m.triangles[1][2] = 7;
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "index outside positions rejected");
    m = quad();
    m.material_domain.pop_back();
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "material_domain size mismatch rejected");
    m = quad();
    m.material_domain[0] = 70000;
    expect_throw<std::invalid_argument>([&] { encode_glb(m); }, "excessive domain rejected");
    m = quad();
    GlbWriteOptions o;
    o.mesh_name = std::string("\xff\xfe");
    expect_throw<std::invalid_argument>([&] { encode_glb(m, o); }, "invalid UTF-8 name rejected");
    check(!std::filesystem::exists(out("never.glb")), "nothing published for rejected input");
    expect_throw<std::invalid_argument>([&] { auto bad = quad(); bad.positions[0].z = NAN; write_glb(bad, out("never.glb")); },
                                        "write_glb rejects NaN");
    check(!std::filesystem::exists(out("never.glb")), "rejected write leaves no output");
}

void test_never_overwrites() {
    const auto path = out("existing.glb");
    write_glb(quad(), path);
    const auto before = read_bytes(path);
    auto other = quad();
    other.positions[0] = {5, 5, 5};
    expect_throw<std::runtime_error>([&] { write_glb(other, path); }, "existing output refused");
    check(read_bytes(path) == before, "existing output unchanged");
}

void test_round_trip_mismatch_blocks_publish() {
    auto m = quad();
    GlbWriteOptions o;
    o.reload = [](const std::filesystem::path& p) {
        auto mesh = load_gltf(p).mesh;
        mesh.triangles[1].positions[2].x += 0.5;  // corrupt the reloaded copy
        return mesh;
    };
    expect_throw<std::runtime_error>([&] { write_glb(m, out("tampered.glb"), o); }, "mismatching round trip refused");
    check(!std::filesystem::exists(out("tampered.glb")), "mismatching file not published");
    const auto loaded = load_gltf(write_glb(m, out("clean.glb")).output).mesh;
    auto moved = loaded;
    std::swap(moved.triangles[0], moved.triangles[1]);
    check(!compare_round_trip(m, moved).ok, "reordered triangles detected");
    auto domain = loaded;
    domain.triangles[0].material_domain = 1;
    check(!compare_round_trip(m, domain).ok, "domain change detected");
    auto uv = loaded;
    (*uv.triangles[0].uv)[0].y += 1e-6;
    check(!compare_round_trip(m, uv).ok, "UV change detected");
    check(compare_round_trip(m, loaded).ok, "clean reload matches");
}

// ---- Skinned output ----

// Open tube of radius 0.1 m and length 1 m along the up axis (+Y, or +Z for a Z-up source), `rings` rings of
// `segments` positions, outward winding, UVs (u around, v along) with a seam column, so corners split there.
IndexedMesh tube(bool z_up, int rings = 11, int segments = 8) {
    IndexedMesh m;
    const double pi = 3.14159265358979323846;
    for (int r = 0; r < rings; ++r)
        for (int s = 0; s < segments; ++s) {
            const double a = 2 * pi * s / segments, h = static_cast<double>(r) / (rings - 1);
            const double x = 0.1 * std::cos(a), w = 0.1 * std::sin(a);
            m.positions.push_back(z_up ? Vec3{x, -w, h} : Vec3{x, h, w});  // Z-up (x, -z, y) of the Y-up tube
        }
    std::vector<std::array<Vec2, 3>> uv;
    for (int r = 0; r + 1 < rings; ++r)
        for (int s = 0; s < segments; ++s) {
            const auto at = [&](int rr, int ss) { return static_cast<std::uint32_t>(rr * segments + ss % segments); };
            const auto tc = [&](int rr, int ss) {
                return Vec2{static_cast<double>(ss) / segments, static_cast<double>(rr) / (rings - 1)};
            };
            m.triangles.push_back({at(r, s), at(r + 1, s + 1), at(r, s + 1)});
            uv.push_back({tc(r, s), tc(r + 1, s + 1), tc(r, s + 1)});
            m.triangles.push_back({at(r, s), at(r + 1, s), at(r + 1, s + 1)});
            uv.push_back({tc(r, s), tc(r + 1, s), tc(r + 1, s + 1)});
        }
    m.corner_uv = uv;
    m.material_domain.assign(m.triangles.size(), 0);
    for (std::uint32_t t = 0; t < m.triangles.size(); ++t) m.source_triangle.push_back(t);
    return m;
}

double height(const Vec3& p, bool z_up) { return z_up ? p.z : p.y; }

// Blender-style bones along the up axis: local +Y along the bone. In Z-up the bind rotation maps Y to +Z.
rig::Bone bone(const char* name, int parent, double head, double tail, bool z_up) {
    rig::Bone b;
    b.name = name;
    b.parent = parent;
    b.head = z_up ? Vec3{0, 0, head} : Vec3{0, head, 0};
    b.tail = z_up ? Vec3{0, 0, tail} : Vec3{0, tail, 0};
    b.bind = z_up ? rig::Mat4{1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, head, 0, 0, 0, 1}
                  : rig::Mat4{1, 0, 0, 0, 0, 1, 0, head, 0, 0, 1, 0, 0, 0, 0, 1};
    return b;
}

double upper_weight(double h) { return std::clamp((h - 0.4) / 0.2, 0.0, 1.0); }

GlbSkin two_bone_skin(const IndexedMesh& m, bool z_up) {
    GlbSkin skin;
    skin.skeleton.bones = {bone("lower", -1, 0.0, 0.5, z_up), bone("upper", 0, 0.5, 1.0, z_up)};
    for (const auto& p : m.positions) {
        const double w = upper_weight(height(p, z_up));
        std::vector<rig::Influence> list;
        if (w < 1) list.push_back({0, 1 - w});
        if (w > 0) list.push_back({1, w});
        skin.weights.push_back(list);
    }
    skin.skin_name = "SK_tube";
    return skin;
}

GlbWriteOptions skinned(GlbSkin skin) {
    GlbWriteOptions o;
    o.skin = std::move(skin);
    o.reload_skinned = [](const std::filesystem::path& p) { return load_skinned_glb(p); };
    return o;
}

const cgltf_accessor* attribute_set(const cgltf_primitive& p, cgltf_attribute_type type, cgltf_int index) {
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == index) return p.attributes[i].data;
    return nullptr;
}

// Expected inverse bind of the "upper" joint after the Z-up conversion: bind rotation R stays R (C R C^T = R for this
// R), translation (0, 0, 0.5) -> (0, 0.5, 0); inverse = [R^T, -R^T t], row-major.
constexpr double kUpperInverseZUp[16] = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0.5, 0, 0, 0, 1};

void test_skinned_two_bone_tube(bool z_up) {
    const auto label = std::string(z_up ? "Z-up" : "Y-up") + " skinned tube: ";
    const auto m = tube(z_up);
    auto o = skinned(two_bone_skin(m, z_up));
    o.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    o.normals = NormalMode::flat;
    o.tangents = true;
    o.mesh_name = "SKM_tube";
    const auto r = write_glb(m, out(z_up ? "skinned-zup.glb" : "skinned-yup.glb"), o);
    check(r.skin_round_trip && r.skin_round_trip->ok, label + "reimport verification ok");
    if (!r.skin_round_trip) return;
    const auto& v = *r.skin_round_trip;
    check(v.joints == 2 && v.influence_sets == 1 && v.joint_component == "uint8", label + "2 joints, one uint8 set");
    check(v.corners == m.triangles.size() * 3, label + "every corner verified");
    check(v.max_inverse_bind_error <= 1e-6 && v.max_bind_error <= 1e-6 && v.max_rest_skin_error_m <= 1e-6,
          label + "inverse binds and rest skinning within 1e-6 (" + std::to_string(v.max_inverse_bind_error) + ", " +
              std::to_string(v.max_rest_skin_error_m) + ")");
    check(r.layout.vertex_count > m.positions.size(), label + "corners split (seam, flat normals)");
    cgltf_data* data = parse_valid(r.output);
    check(data != nullptr, label + "passes cgltf_validate");
    if (!data) return;
    check(data->skins_count == 1 && data->skins[0].joints_count == 2 &&
              std::string(data->skins[0].joints[0]->name) == "lower" && std::string(data->skins[0].joints[1]->name) == "upper",
          label + "skin joints in skeleton order");
    check(data->skins[0].joints[1]->parent == data->skins[0].joints[0] && data->skins[0].skeleton == data->skins[0].joints[0],
          label + "upper is a child of lower, skeleton root set");
    check(data->nodes[0].skin == &data->skins[0] && data->nodes[0].mesh, label + "mesh node skinned");
    // Independent inverse-bind check against the hand-derived matrix.
    float ibm[16]{};
    check(cgltf_accessor_read_float(data->skins[0].inverse_bind_matrices, 1, ibm, 16), label + "inverse bind readable");
    double ibm_error = 0;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            const double expected = z_up ? kUpperInverseZUp[row * 4 + col]
                                         : (row == col ? 1.0 : (row == 1 && col == 3 ? -0.5 : 0.0));
            ibm_error = std::max(ibm_error, std::abs(ibm[col * 4 + row] - expected));
        }
    check(ibm_error <= 1e-6, label + "inverse bind of upper equals the inverse of its converted bind");
    float world[16]{};
    cgltf_node_transform_world(data->skins[0].joints[1], world);
    check(std::abs(world[12]) < 1e-6 && std::abs(world[13] - 0.5f) < 1e-6 && std::abs(world[14]) < 1e-6,
          label + "upper joint world head at (0, 0.5, 0) in Y-up");
    // Joints/weights per written vertex: the weight of "upper" follows the vertex height (Y in the file).
    const auto& prim = data->meshes[0].primitives[0];
    const auto* pos = attribute_set(prim, cgltf_attribute_type_position, 0);
    const auto* joints = attribute_set(prim, cgltf_attribute_type_joints, 0);
    const auto* weights = attribute_set(prim, cgltf_attribute_type_weights, 0);
    const auto* tangent = attribute_set(prim, cgltf_attribute_type_tangent, 0);
    check(joints && joints->component_type == cgltf_component_type_r_8u && weights &&
              weights->component_type == cgltf_component_type_r_32f && tangent,
          label + "JOINTS_0 uint8, WEIGHTS_0 float, TANGENT present");
    if (pos && joints && weights && tangent) {
        int bad = 0;
        for (cgltf_size i = 0; i < pos->count; ++i) {
            float p[3]{}, w[4]{}, t[4]{};
            cgltf_uint j[4]{};
            cgltf_accessor_read_float(pos, i, p, 3);
            cgltf_accessor_read_uint(joints, i, j, 4);
            cgltf_accessor_read_float(weights, i, w, 4);
            cgltf_accessor_read_float(tangent, i, t, 4);
            double upper = 0, sum = 0;
            for (int k = 0; k < 4; ++k) {
                sum += w[k];
                if (j[k] == 1) upper += w[k];
                if (j[k] > 1) ++bad;
            }
            if (std::abs(sum - 1) > 1e-6 || std::abs(upper - upper_weight(p[1])) > 1e-6) ++bad;
            if (t[3] != 1.0f && t[3] != -1.0f) ++bad;
        }
        check(bad == 0, label + "every vertex carries its position's weights, sum 1, tangent handedness +-1");
    }
    cgltf_free(data);
}

void test_skinned_many_influences_and_wide_joints() {
    // Five influences per vertex on a six-bone chain: two JOINTS/WEIGHTS sets.
    const auto m = tube(false, 7, 6);
    GlbSkin skin;
    for (int b = 0; b < 6; ++b)
        skin.skeleton.bones.push_back(bone(("b" + std::to_string(b)).c_str(), b - 1, b / 6.0, (b + 1) / 6.0, false));
    for (std::size_t v = 0; v < m.positions.size(); ++v)
        skin.weights.push_back({{0, 0.3}, {1, 0.25}, {2, 0.2}, {3, 0.15}, {4, 0.1}});
    auto o = skinned(skin);
    o.normals = NormalMode::flat;
    const auto r = write_glb(m, out("skinned-five.glb"), o);
    check(r.skin_round_trip && r.skin_round_trip->ok && r.layout.influence_sets == 2, "five influences use two sets");
    if (auto* data = parse_valid(r.output)) {
        check(attribute_set(data->meshes[0].primitives[0], cgltf_attribute_type_joints, 1) &&
                  attribute_set(data->meshes[0].primitives[0], cgltf_attribute_type_weights, 1),
              "JOINTS_1 and WEIGHTS_1 written");
        cgltf_free(data);
    }
    // 300 joints: JOINTS as uint16.
    GlbSkin wide;
    for (int b = 0; b < 300; ++b)
        wide.skeleton.bones.push_back(bone(("j" + std::to_string(b)).c_str(), b - 1, b * 0.003, (b + 1) * 0.003, false));
    for (const auto& p : m.positions)
        wide.weights.push_back({{std::min(299, static_cast<int>(p.y / 0.003)), 1.0}});
    auto ow = skinned(wide);
    const auto rw = write_glb(m, out("skinned-wide.glb"), ow);
    check(rw.skin_round_trip && rw.skin_round_trip->ok && rw.skin_round_trip->joint_component == "uint16" &&
              rw.layout.joint_count == 300,
          "300 joints written as uint16 and verified");
}

void test_skinned_rejections() {
    const auto m = tube(false);
    const auto skin = two_bone_skin(m, false);
    {
        auto o = skinned(skin);
        o.reload = [](const std::filesystem::path& p) { return load_gltf(p).mesh; };
        expect_throw<std::invalid_argument>([&] { write_glb(m, out("rej-reload.glb"), o); }, "static reload with a skin");
    }
    {
        auto bad = skin;
        bad.weights.pop_back();
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "weights not matching positions");
    }
    {
        auto bad = skin;
        bad.weights[0] = {{0, 0.1}, {1, 0.1}, {0, 0.1}, {1, 0.1}, {0, 0.1}, {1, 0.1}, {0, 0.1}, {1, 0.1}, {0, 0.1}};
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "more than 8 influences");
        bad.weights[0] = {{0, -0.5}, {1, 1.5}};
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "negative weight");
        bad.weights[0] = {{2, 1.0}};
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "joint outside the skeleton");
        bad.weights[0] = {};
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "vertex without weight");
    }
    {
        auto bad = skin;
        bad.skeleton.bones[1].parent = 1;
        expect_throw<std::invalid_argument>([&] { encode_glb(m, skinned(bad)); }, "invalid skeleton");
    }
    {
        auto o = skinned(skin);
        o.tangents = true;  // no normals
        expect_throw<std::invalid_argument>([&] { encode_glb(m, o); }, "tangents without normals");
    }
    // A reloaded file that disagrees blocks the publish and leaves nothing behind.
    auto o = skinned(skin);
    o.reload_skinned = [](const std::filesystem::path& p) {
        auto f = load_skinned_glb(p);
        f.influences[0][0][0].second += 0.25f;
        return f;
    };
    const auto target = out("tampered.glb");
    expect_throw<std::runtime_error>([&] { write_glb(m, target, o); }, "a weight mismatch blocks the publish");
    check(!std::filesystem::exists(target), "tampered skinned output not published");
    auto o2 = skinned(skin);
    o2.reload_skinned = [](const std::filesystem::path& p) {
        auto f = load_skinned_glb(p);
        f.joints[1].inverse_bind[13] += 1e-3;
        return f;
    };
    expect_throw<std::runtime_error>([&] { write_glb(m, out("tampered-ibm.glb"), o2); }, "an inverse bind mismatch blocks the publish");
}

void test_no_staging_left() {
    std::size_t leftovers = 0;
    for (const auto& entry : std::filesystem::directory_iterator(g_dir))
        if (entry.path().extension() == ".tmp") ++leftovers;
    check(leftovers == 0, "no staging files left behind");
}

// A real PNG (stored deflate blocks): width x height, colour type 2/6/0, 8- or 16-bit, filled with `seed`.
std::uint32_t crc32(const std::string& bytes) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const unsigned char c : bytes) {
        crc ^= c;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

void be32(std::string& out, std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<char>((v >> s) & 0xFF));
}

void chunk(std::string& png, const char* type, const std::string& data) {
    be32(png, static_cast<std::uint32_t>(data.size()));
    const std::string body = std::string(type, 4) + data;
    png += body;
    be32(png, crc32(body));
}

// defect: 0 none, 1 IDAT zlib stream truncated (chunk CRC still valid), 2 IDAT CRC corrupted, 3 bytes after IEND.
std::string make_png(std::uint32_t width, std::uint32_t height, int color_type, int depth, unsigned char seed,
                     int defect = 0) {
    const int channels = color_type == 2 ? 3 : color_type == 6 ? 4 : color_type == 4 ? 2 : 1;
    std::string raw;
    for (std::uint32_t y = 0; y < height; ++y) {
        raw.push_back('\0');  // filter: none
        for (std::uint32_t i = 0; i < width * static_cast<std::uint32_t>(channels * depth / 8); ++i)
            raw.push_back(static_cast<char>(seed + y * 7 + i));
    }
    std::string z{"\x78\x01", 2};
    z.push_back('\x01');  // final stored block (raw < 65536 bytes)
    const auto n = static_cast<std::uint16_t>(raw.size());
    z.push_back(static_cast<char>(n & 0xFF));
    z.push_back(static_cast<char>(n >> 8));
    z.push_back(static_cast<char>(~n & 0xFF));
    z.push_back(static_cast<char>((~n >> 8) & 0xFF));
    z += raw;
    std::uint32_t a = 1, b = 0;
    for (const unsigned char c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    be32(z, (b << 16) | a);
    std::string png{"\x89PNG\r\n\x1A\n", 8};
    std::string ihdr;
    be32(ihdr, width);
    be32(ihdr, height);
    ihdr += {static_cast<char>(depth), static_cast<char>(color_type), 0, 0, 0};
    chunk(png, "IHDR", ihdr);
    if (defect == 1) z.resize(z.size() - 12);
    chunk(png, "IDAT", z);
    if (defect == 2) png.back() = static_cast<char>(png.back() ^ 0x01);
    chunk(png, "IEND", "");
    if (defect == 3) png += "garbage";
    return png;
}

// Two domains: an opaque material with RGB base colour, a 16-bit normal map and an ORM; a double-sided hair-card
// material, alpha-masked, with an RGBA base colour only.
std::vector<GlbMaterial> card_materials() {
    GlbMaterial body;
    body.name = "MI_Body";
    body.base_color_factor = {0.75, 0.5, 0.25, 1.0};
    body.metallic_factor = 0.0;
    body.roughness_factor = 0.875;
    body.base_color_png = make_png(4, 4, 2, 8, 10);
    body.normal_png = make_png(4, 4, 2, 16, 20);
    body.orm_png = make_png(4, 4, 2, 8, 30);
    GlbMaterial card;
    card.name = "MI_Mane";
    card.alpha_mode = AlphaMode::mask;
    card.alpha_cutoff = 0.375;
    card.double_sided = true;
    card.base_color_png = make_png(2, 8, 6, 8, 40);
    return {body, card};
}

GlbWriteOptions textured(const std::vector<GlbMaterial>& materials, const std::vector<GlbMaterial>& expected) {
    GlbWriteOptions o;
    o.normals = NormalMode::flat;
    o.tangents = true;
    o.materials = materials;
    o.reload_materials = [expected](const std::filesystem::path& p) { return verify_textured_glb(p, expected); };
    return o;
}

void test_textured_two_domains() {
    auto m = quad();
    m.material_domain = {0, 1};
    const auto materials = card_materials();
    const auto r = write_glb(m, out("textured.glb"), textured(materials, materials));
    check(r.material_verification && r.material_verification->ok, "textured GLB verified before publishing");
    const auto& v = *r.material_verification;
    check(v.images == 4 && v.textures == 4 && v.samplers == 1, "four embedded images, four textures, one sampler");
    check(v.bindings.size() == 5, "body: base, normal, orm, occlusion; card: base");
    const std::string* sources[] = {&materials[0].base_color_png, &materials[0].normal_png, &materials[0].orm_png,
                                    &materials[0].orm_png, &materials[1].base_color_png};
    for (std::size_t i = 0; i < v.bindings.size() && i < 5; ++i)
        check(v.bindings[i].image_sha256 == assembly::sha256_hex(*sources[i]) && v.bindings[i].mime_type == "image/png" &&
                  v.bindings[i].bytes == sources[i]->size(),
              "binding " + std::to_string(i) + " image hash equals its source PNG");
    check(v.bindings[2].image == v.bindings[3].image, "ORM is one image for metallicRoughness and occlusion");
    if (cgltf_data* data = parse_valid(r.output)) {
        const cgltf_material& card = data->materials[1];
        check(card.alpha_mode == cgltf_alpha_mode_mask && card.alpha_cutoff == 0.375f && card.double_sided,
              "card material MASK 0.375 double-sided");
        check(data->materials[0].alpha_mode == cgltf_alpha_mode_opaque && !data->materials[0].double_sided,
              "body material opaque single-sided");
        check(data->materials[0].pbr_metallic_roughness.roughness_factor == 0.875f, "roughness factor written");
        check(attribute(data->meshes[0].primitives[0], cgltf_attribute_type_tangent) != nullptr, "TANGENT with a normal map");
        check(data->samplers[0].wrap_s == 10497 && data->samplers[0].min_filter == 9987, "repeat, mipmapped sampler");
        cgltf_free(data);
    } else {
        check(false, "textured GLB passes cgltf_validate");
    }
    // A reader expecting other image bytes refuses, and nothing is published.
    auto tampered = materials;
    tampered[1].base_color_png = make_png(2, 8, 6, 8, 41);
    expect_throw<std::runtime_error>([&] { write_glb(m, out("tampered.glb"), textured(materials, tampered)); }, "image hash mismatch blocks");
    check(!std::filesystem::exists(out("tampered.glb")), "no output after a failed material verification");
    auto flipped = materials;
    flipped[1].double_sided = false;
    expect_throw<std::runtime_error>([&] { write_glb(m, out("flipped.glb"), textured(materials, flipped)); }, "doubleSided mismatch blocks");
}

// Skinned and textured together: the tube with two domains (opaque body with normal map and ORM; upper rings an RGBA
// MASK double-sided card), a UV seam, the upper joint turned 90 degrees about the bone axis, and five influences on the
// top ring (three leaf bones). Both verifications run on the same staged file; deformation by the file's binds and
// weights agrees with the known two-bone transform.
void test_skinned_textured_tube(bool z_up) {
    const auto label = std::string(z_up ? "Z-up" : "Y-up") + " skinned textured tube: ";
    auto m = tube(z_up);
    for (std::size_t t = 0; t < m.triangles.size(); ++t)
        m.material_domain[t] = height(m.positions[m.triangles[t][0]], z_up) >= 0.7 - 1e-9 ? 1u : 0u;
    GlbSkin skin = two_bone_skin(m, z_up);
    skin.skeleton.bones[1].bind = z_up ? rig::Mat4{0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0.5, 0, 0, 0, 1}
                                       : rig::Mat4{0, 0, 1, 0, 0, 1, 0, 0.5, -1, 0, 0, 0, 0, 0, 0, 1};
    for (const char* leaf : {"tip_a", "tip_b", "tip_c"}) skin.skeleton.bones.push_back(bone(leaf, 1, 0.9, 1.0, z_up));
    std::size_t five = 0;
    for (std::size_t v = 0; v < m.positions.size(); ++v)
        if (height(m.positions[v], z_up) > 1 - 1e-9) {
            skin.weights[v] = {{0, 0.1}, {1, 0.5}, {2, 0.2}, {3, 0.1}, {4, 0.1}};
            ++five;
        }
    const auto materials = card_materials();
    auto o = skinned(skin);
    o.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    o.normals = NormalMode::flat;
    o.tangents = true;
    o.mesh_name = "SKM_tube";
    o.materials = materials;
    o.reload_materials = [materials](const std::filesystem::path& p) { return verify_textured_glb(p, materials); };
    const auto r = write_glb(m, out(z_up ? "skinned-textured-zup.glb" : "skinned-textured-yup.glb"), o);
    check(five == 8 && r.skin_round_trip && r.skin_round_trip->ok && r.material_verification && r.material_verification->ok,
          label + "skin and material verifications both ok on the published file");
    if (!r.skin_round_trip || !r.material_verification) return;
    check(r.skin_round_trip->influence_sets == 2 && r.layout.primitive_domains.size() == 2 && r.layout.joint_count == 5,
          label + "two influence sets, two primitives, five joints");
    const auto& v = *r.material_verification;
    const std::string* pngs[] = {&materials[0].base_color_png, &materials[0].normal_png, &materials[0].orm_png,
                                 &materials[0].orm_png, &materials[1].base_color_png};
    bool hashes = v.bindings.size() == 5;
    for (std::size_t i = 0; hashes && i < 5; ++i) hashes = v.bindings[i].image_sha256 == assembly::sha256_hex(*pngs[i]);
    check(hashes && v.bindings[2].image == v.bindings[3].image, label + "embedded PNG hashes equal the sources; ORM bound twice");
    cgltf_data* data = parse_valid(r.output);
    check(data != nullptr, label + "passes cgltf_validate");
    if (!data) return;
    check(data->materials[1].alpha_mode == cgltf_alpha_mode_mask && data->materials[1].alpha_cutoff == 0.375f &&
              data->materials[1].double_sided && data->materials[0].pbr_metallic_roughness.roughness_factor == 0.875f &&
              data->materials[0].pbr_metallic_roughness.base_color_factor[1] == 0.5f,
          label + "factors, cutoff and double-sided in the file");
    // Known deformation: the upper joint turned by Q (90 degrees about +X at its head, file Y-up frame).
    const auto mul = [](const float* a, const float* b, float* c) {  // column-major 4x4
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) {
                double s = 0;
                for (int k = 0; k < 4; ++k) s += double(a[k * 4 + row]) * b[col * 4 + k];
                c[col * 4 + row] = float(s);
            }
    };
    const float pose[16] = {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0.5f, -0.5f, 1};  // T(0,.5,0) Rx(90) T(0,-.5,0)
    std::vector<std::array<float, 16>> skinning(data->skins[0].joints_count);
    for (cgltf_size j = 0; j < skinning.size(); ++j) {
        float world[16]{}, ibm[16]{}, posed[16]{};
        cgltf_node_transform_world(data->skins[0].joints[j], world);
        cgltf_accessor_read_float(data->skins[0].inverse_bind_matrices, j, ibm, 16);
        if (j == 1) {
            mul(pose, world, posed);
            std::copy(posed, posed + 16, world);
        }
        mul(world, ibm, skinning[j].data());
    }
    double deform_error = 0, seam_error = 0, normal_error = 0;
    std::map<std::array<long long, 3>, std::vector<float>> by_position;
    for (cgltf_size pi = 0; pi < data->meshes[0].primitives_count; ++pi) {
        const auto& prim = data->meshes[0].primitives[pi];
        const auto* pos = attribute_set(prim, cgltf_attribute_type_position, 0);
        const auto* nrm = attribute_set(prim, cgltf_attribute_type_normal, 0);
        const auto* tan = attribute_set(prim, cgltf_attribute_type_tangent, 0);
        const cgltf_accessor* js[2] = {attribute_set(prim, cgltf_attribute_type_joints, 0), attribute_set(prim, cgltf_attribute_type_joints, 1)};
        const cgltf_accessor* ws[2] = {attribute_set(prim, cgltf_attribute_type_weights, 0), attribute_set(prim, cgltf_attribute_type_weights, 1)};
        if (!pos || !nrm || !tan || !js[0] || !js[1] || !ws[0] || !ws[1]) {
            check(false, label + "POSITION, NORMAL, TANGENT and two JOINTS/WEIGHTS sets in every primitive");
            continue;
        }
        for (cgltf_size i = 0; i < pos->count; ++i) {
            float p[3]{}, n[3]{}, t[4]{};
            cgltf_accessor_read_float(pos, i, p, 3);
            cgltf_accessor_read_float(nrm, i, n, 3);
            cgltf_accessor_read_float(tan, i, t, 4);
            normal_error = std::max({normal_error, std::abs(std::hypot(n[0], n[1], n[2]) - 1.0),
                                     std::abs(double(n[0]) * t[0] + double(n[1]) * t[1] + double(n[2]) * t[2])});
            double d[3]{}, upper = 0;
            std::vector<float> key_weights(5, 0.0f);
            for (int set = 0; set < 2; ++set) {
                cgltf_uint j[4]{};
                float w[4]{};
                cgltf_accessor_read_uint(js[set], i, j, 4);
                cgltf_accessor_read_float(ws[set], i, w, 4);
                for (int k = 0; k < 4; ++k) {
                    if (w[k] == 0 || j[k] >= skinning.size()) continue;
                    key_weights[j[k]] += w[k];
                    if (j[k] == 1) upper += w[k];
                    const float* s = skinning[j[k]].data();
                    for (int c = 0; c < 3; ++c) d[c] += w[k] * (s[c] * p[0] + s[4 + c] * p[1] + s[8 + c] * p[2] + s[12 + c]);
                }
            }
            // Expected: p + w_upper * (Rx(90) (p - h) + h - p), h = (0, 0.5, 0).
            const double e[3] = {p[0], p[1] + upper * ((0.5 - p[2]) - p[1]), p[2] + upper * ((p[1] - 0.5) - p[2])};
            deform_error = std::max({deform_error, std::abs(d[0] - e[0]), std::abs(d[1] - e[1]), std::abs(d[2] - e[2])});
            const std::array<long long, 3> key{std::llround(p[0] * 1e5), std::llround(p[1] * 1e5), std::llround(p[2] * 1e5)};
            const auto [it, fresh] = by_position.emplace(key, key_weights);
            if (!fresh)
                for (int k = 0; k < 5; ++k) seam_error = std::max(seam_error, double(std::abs(it->second[k] - key_weights[k])));
        }
    }
    check(deform_error <= 1e-5, label + "file binds and weights deform as the known two-bone transform (" + std::to_string(deform_error) + ")");
    check(seam_error == 0 && r.layout.vertex_count > by_position.size(), label + "split seam corners keep identical weights");
    check(normal_error <= 1e-5, label + "unit normals orthogonal to tangents");
    cgltf_free(data);
    // Tampered candidates: one image binding, then one inverse bind; neither publishes.
    auto bad_images = materials;
    bad_images[0].normal_png = make_png(4, 4, 2, 16, 21);
    auto oi = o;
    oi.reload_materials = [bad_images](const std::filesystem::path& p) { return verify_textured_glb(p, bad_images); };
    expect_throw<std::runtime_error>([&] { write_glb(m, out("skt-tampered-image.glb"), oi); }, label + "image binding mismatch blocks");
    check(!std::filesystem::exists(out("skt-tampered-image.glb")), label + "no output after the image mismatch");
    auto ob = o;
    ob.reload_skinned = [](const std::filesystem::path& p) {
        auto f = load_skinned_glb(p);
        f.joints[1].inverse_bind[13] += 1e-3;
        return f;
    };
    expect_throw<std::runtime_error>([&] { write_glb(m, out("skt-tampered-ibm.glb"), ob); }, label + "inverse bind mismatch blocks");
    check(!std::filesystem::exists(out("skt-tampered-ibm.glb")), label + "no output after the inverse bind mismatch");
}

void test_textured_refusals() {
    auto m = quad();
    m.material_domain = {0, 1};
    const auto good = card_materials();
    const auto refuse = [&](std::vector<GlbMaterial> materials, const std::string& what, bool tangents = true) {
        GlbWriteOptions o = textured(materials, materials);
        o.tangents = tangents;
        expect_throw<std::invalid_argument>([&] { write_glb(m, out("refused.glb"), o); }, what);
        check(!std::filesystem::exists(out("refused.glb")), what + " writes nothing");
    };
    auto x = good; x[0].base_color_png = make_png(4, 4, 0, 8, 1); refuse(x, "grey base colour");
    x = good; x[0].base_color_png = make_png(4, 4, 2, 16, 1); refuse(x, "16-bit base colour");
    x = good; x[1].base_color_png = make_png(4, 4, 2, 8, 1); refuse(x, "MASK material with an RGB base colour");
    x = good; x[0].normal_png = make_png(4, 4, 6, 8, 1); refuse(x, "RGBA normal map");
    x = good; x[0].orm_png = make_png(4, 4, 4, 8, 1); refuse(x, "grey-alpha ORM");
    x = good; x[0].orm_png = "JFIF not a png at all, long enough to pass the size check"; refuse(x, "non-PNG ORM");
    x = good; x[0].orm_png[30] ^= 0x55; refuse(x, "IHDR CRC mismatch");
    x = good; x[0].roughness_factor = 1.5; refuse(x, "roughness factor above 1");
    x = good; x[1].name.clear(); refuse(x, "unnamed material");
    x = good; x.pop_back(); refuse(x, "fewer materials than domains");
    refuse(good, "normal map without tangents", false);
    check(inspect_png(good[0].normal_png).bit_depth == 16, "16-bit normal map accepted");
    // Full decode: the image data itself is checked, not only the header.
    x = good; x[0].orm_png = make_png(4, 4, 2, 8, 1, 1); refuse(x, "truncated IDAT stream");
    x = good; x[0].normal_png = make_png(4, 4, 2, 16, 1, 1); refuse(x, "truncated 16-bit IDAT stream");
    x = good; x[0].orm_png = make_png(4, 4, 2, 8, 1, 2); refuse(x, "corrupted IDAT chunk CRC");
    x = good; x[0].base_color_png = make_png(4, 4, 2, 8, 1, 3); refuse(x, "bytes after IEND");
    expect_throw<std::invalid_argument>([] { inspect_png(make_png(4, 4, 2, 8, 1, 1)); }, "inspect_png refuses a truncated IDAT");
    const PngInfo wide = inspect_png(make_png(300, 2, 2, 16, 7));
    check(wide.width == 300 && wide.height == 2 && wide.bit_depth == 16 && wide.color_type == 2,
          "valid 16-bit RGB image decodes completely");
    // Huge IHDR with valid CRCs (a 2^31 - 1 pixel row of RGBA 16-bit would need 16 GiB): refused by the fixed side
    // limit before any decoder state or row buffer exists, so the refusal names the limit, not a decode error.
    const auto huge = [](std::uint32_t width, std::uint32_t height) {
        std::string png{"\x89PNG\r\n\x1A\n", 8}, ihdr;
        be32(ihdr, width);
        be32(ihdr, height);
        ihdr += {static_cast<char>(16), static_cast<char>(6), 0, 0, 0};
        chunk(png, "IHDR", ihdr);
        chunk(png, "IDAT", std::string("\x78\x01\x01\x00\x00\xFF\xFF\x00\x00\x00\x01", 11));
        chunk(png, "IEND", "");
        return png;
    };
    for (const auto& [w, h] : {std::pair<std::uint32_t, std::uint32_t>{0x7FFFFFFFu, 1}, {1, 0x7FFFFFFFu}, {16385, 1}}) {
        std::string message;
        try {
            inspect_png(huge(w, h));
        } catch (const std::invalid_argument& e) {
            message = e.what();
        }
        check(message.find("pixels per side") != std::string::npos,
              "huge IHDR " + std::to_string(w) + " x " + std::to_string(h) + " refused by the side limit: " + message);
    }
    // Any bound texture needs corner UVs: base colour only and ORM only on a mesh without UVs are refused.
    auto bare = quad();
    bare.material_domain = {0, 1};
    bare.corner_uv.reset();
    for (const int role : {0, 2}) {
        auto plain = good;
        for (auto& material : plain) {
            material.normal_png.clear();
            if (role == 0) material.orm_png.clear();
            else material.base_color_png.clear();
            material.alpha_mode = AlphaMode::opaque;
        }
        GlbWriteOptions o = textured(plain, plain);
        o.tangents = false;
        const std::string what = role == 0 ? "base colour on a mesh without UVs" : "ORM on a mesh without UVs";
        expect_throw<std::invalid_argument>([&] { write_glb(bare, out("no-uv.glb"), o); }, what);
        check(!std::filesystem::exists(out("no-uv.glb")), what + " writes nothing");
    }
    // The reimport check names a textured primitive without TEXCOORD_0 (a file written untextured, read as textured).
    GlbWriteOptions untextured;
    untextured.material_names = {"MI_Body", "MI_Mane"};
    const auto plain_file = write_glb(bare, out("untextured.glb"), untextured);
    const auto report = verify_textured_glb(plain_file.output, good);
    check(!report.ok && std::any_of(report.mismatches.begin(), report.mismatches.end(), [](const std::string& m) {
              return m.find("has no TEXCOORD_0") != std::string::npos;
          }),
          "reimport check refuses textured primitives without TEXCOORD_0");
}

// ---- hair cards on the strand atlas: one double-sided MASK material with the straight RGBA atlas ----

StrandAtlasOptions two_slot_atlas() {
    StrandAtlasOptions a;
    a.seed = 11;
    a.width = 64;
    a.height = 48;
    a.slots = 2;
    a.padding_px = 4;
    a.strands_per_slot = 10;
    a.points_per_strand = 10;
    a.root_width_px = 2.5;
    a.tone_jitter = 0.0;
    a.root_colour = {0.9, 0.1, 0.05};  // red roots
    a.tip_colour = {0.05, 0.2, 0.95};  // blue tips
    a.dilation_px = 3;
    return a;
}

// Two strands with their own facing (no body), one per slot.
HairCards two_slot_cards(const StrandAtlasPlan& plan, std::uint32_t slots_in_curves) {
    HairCurveSet curves;
    curves.atlas_slots = strand_atlas_uv_slots(plan);
    while (curves.atlas_slots.size() < slots_in_curves) curves.atlas_slots.push_back(curves.atlas_slots.back());
    for (int k = 0; k < 2; ++k) {
        HairStrand s;
        s.group = "mane";
        const double x = 0.05 * k;
        s.points = {{x, 1.0, 0.0}, {x, 0.95, 0.01}, {x, 0.9, 0.03}, {x, 0.85, 0.06}};
        s.root_width_m = 0.02;
        s.tip_width_m = 0.008;
        s.slot = static_cast<std::int32_t>(slots_in_curves > 2 && k == 1 ? 2 : k);
        s.facing = Vec3{0, 0, 1};
        curves.strands.push_back(s);
    }
    HairCardOptions o;
    o.seed = 5;
    o.segments = 4;
    return build_hair_cards(curves, o);
}

// Decodes an 8-bit RGBA PNG with the pinned spng after inspect_png has bounded and validated it.
std::vector<std::uint8_t> decode_rgba8(const std::string& png) {
    const PngInfo info = inspect_png(png);
    std::vector<std::uint8_t> pixels;
    spng_ctx* ctx = spng_ctx_new(0);
    std::size_t size = 0;
    if (ctx && !spng_set_png_buffer(ctx, png.data(), png.size()) && !spng_decoded_image_size(ctx, SPNG_FMT_RGBA8, &size) &&
        size == static_cast<std::size_t>(info.width) * info.height * 4) {
        pixels.resize(size);
        if (spng_decode_image(ctx, pixels.data(), size, SPNG_FMT_RGBA8, 0)) pixels.clear();
    }
    spng_ctx_free(ctx);
    return pixels;
}

GlbWriteOptions verified_cards(GlbWriteOptions o) {
    o.reload = [](const std::filesystem::path& p) { return load_gltf(p).mesh; };
    const std::vector<GlbMaterial> expected = o.materials;
    o.reload_materials = [expected](const std::filesystem::path& p) { return verify_textured_glb(p, expected); };
    return o;
}

void test_hair_card_glb() {
    const StrandAtlasPlan plan = plan_strand_atlas(two_slot_atlas());
    const StrandAtlasImage image = rasterize_strand_atlas(plan);
    const std::string png = encode_strand_atlas_rgba_png(image);
    const PngInfo info = inspect_png(png);
    check(info.width == 64 && info.height == 48 && info.bit_depth == 8 && info.color_type == 6, "atlas PNG is 8-bit RGBA 64 x 48");

    // Exact decoded RGBA: straight colour (with its dilation) and opacity in alpha, round(clamp(v) * 255).
    const std::vector<std::uint8_t> px = decode_rgba8(png);
    check(px.size() == 64u * 48u * 4u, "atlas PNG decodes to RGBA8");
    const auto q = [](float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(static_cast<double>(v), 0.0, 1.0) * 255.0)); };
    std::size_t wrong = 0, dilated = 0, transparent_ring = 0, ring = 0;
    for (std::size_t i = 0; i < 64u * 48u && px.size() == 64u * 48u * 4u; ++i) {
        for (int c = 0; c < 3; ++c) wrong += px[i * 4 + c] != q(image.base_color[i * 3 + c]);
        wrong += px[i * 4 + 3] != q(image.opacity[i]);
        if (px[i * 4 + 3] == 0 && (px[i * 4] | px[i * 4 + 1] | px[i * 4 + 2]) != 0) ++dilated;
        const std::size_t x = i % 64, y = i / 64;
        if (x == 0 || y == 0 || x == 63 || y == 47) {
            ++ring;
            transparent_ring += px[i * 4 + 3] == 0;
        }
    }
    check(wrong == 0, "every decoded RGBA sample equals the atlas colour and opacity (" + std::to_string(wrong) + " differ)");
    check(dilated > 0, "dilated colour kept in transparent texels (straight alpha, not premultiplied)");
    check(ring > 0 && transparent_ring == ring, "transparent texture border");
    // Asymmetric ramp: covered texels of each slot are red near the root (top) and blue near the tip (bottom).
    for (std::size_t s = 0; s < plan.slots.size() && px.size() == 64u * 48u * 4u; ++s) {
        const StrandAtlasRect& r = plan.slots[s];
        double root_r = 0, root_b = 0, tip_r = 0, tip_b = 0;
        for (std::uint32_t y = r.y; y < r.y + r.height; ++y)
            for (std::uint32_t x = r.x; x < r.x + r.width; ++x) {
                const std::size_t i = static_cast<std::size_t>(y) * 64 + x;
                if (px[i * 4 + 3] == 0) continue;
                const double t = (y - r.y + 0.5) / r.height;
                if (t < 0.4) { root_r += px[i * 4]; root_b += px[i * 4 + 2]; }
                if (t > 0.6) { tip_r += px[i * 4]; tip_b += px[i * 4 + 2]; }
            }
        check(root_r > root_b && tip_b > tip_r, "slot " + std::to_string(s) + " is red at the root and blue at the tip");
    }

    const HairCards cards = two_slot_cards(plan, 2);
    check(cards.cards.size() == 2 && cards.cards[0].slot == 0 && cards.cards[1].slot == 1, "one card per slot");
    HairCardGlbOptions go;
    go.alpha_cutoff = 0.375;
    const GlbWriteOptions o = verified_cards(hair_card_glb_options(cards, plan, png, go));
    const auto r = write_glb(cards.mesh, out("hair_cards.glb"), o);
    check(r.round_trip && r.round_trip->ok && r.round_trip->max_uv_error <= 6e-8,
          "card positions and UVs round-trip (UVs within float32 rounding: " + std::to_string(r.round_trip ? r.round_trip->max_uv_error : -1.0) + ")");
    check(r.material_verification && r.material_verification->ok && r.material_verification->bindings.size() == 1 &&
              r.material_verification->bindings[0].image_sha256 == assembly::sha256_hex(png),
          "one base-colour binding whose embedded image hash equals the atlas PNG");
    if (cgltf_data* data = parse_valid(r.output)) {
        const cgltf_material& m = data->materials[0];
        check(data->materials_count == 1 && m.alpha_mode == cgltf_alpha_mode_mask && m.alpha_cutoff == 0.375f && m.double_sided &&
                  m.pbr_metallic_roughness.metallic_factor == 0.0f,
              "one MASK 0.375 double-sided non-metal hair material");
        const cgltf_texture_view& base = m.pbr_metallic_roughness.base_color_texture;
        check(base.texture && base.texcoord == 0 && !m.normal_texture.texture && !m.pbr_metallic_roughness.metallic_roughness_texture.texture,
              "base colour bound on TEXCOORD_0, no other texture");
        const cgltf_primitive& prim = data->meshes[0].primitives[0];
        const auto* pos = attribute(prim, cgltf_attribute_type_position);
        const auto* nrm = attribute(prim, cgltf_attribute_type_normal);
        const auto* tan = attribute(prim, cgltf_attribute_type_tangent);
        const auto* uv = attribute(prim, cgltf_attribute_type_texcoord);
        check(prim.material == &data->materials[0] && pos && nrm && tan && uv && prim.indices, "card primitive has NORMAL, TANGENT and TEXCOORD_0");
        if (pos && nrm && tan && uv && prim.indices) {
            // Normals equal the card normals; tangents unit, orthogonal, w = +-1; bitangent w * (n x t) along dP/dV of
            // the source (bottom-left) UVs, the convention of the textured exporter.
            const auto expected_normals = hair_card_corner_normals(cards.mesh);
            std::size_t bad_normal = 0, bad_tangent = 0, bad_sign = 0;
            for (cgltf_size t = 0; t < prim.indices->count / 3; ++t) {
                float p[3][3]{}, n[3][3]{}, g[3][4]{}, w[3][2]{};
                for (int k = 0; k < 3; ++k) {
                    const cgltf_size v = cgltf_accessor_read_index(prim.indices, t * 3 + k);
                    cgltf_accessor_read_float(pos, v, p[k], 3);
                    cgltf_accessor_read_float(nrm, v, n[k], 3);
                    cgltf_accessor_read_float(tan, v, g[k], 4);
                    cgltf_accessor_read_float(uv, v, w[k], 2);
                    const Vec3 e = expected_normals[r.layout.triangle_order[t]][k];
                    bad_normal += std::abs(n[k][0] - e.x) > 1e-6 || std::abs(n[k][1] - e.y) > 1e-6 || std::abs(n[k][2] - e.z) > 1e-6;
                    const double tl = std::sqrt(g[k][0] * g[k][0] + g[k][1] * g[k][1] + g[k][2] * g[k][2]);
                    const double dot = g[k][0] * n[k][0] + g[k][1] * n[k][1] + g[k][2] * n[k][2];
                    bad_tangent += !std::isfinite(tl) || std::abs(tl - 1.0) > 1e-5 || std::abs(dot) > 1e-5 || std::abs(std::abs(g[k][3]) - 1.0f) > 0.0f;
                }
                // dP/dV from the triangle, with source v = 1 - v_file.
                const double du1 = w[1][0] - w[0][0], dv1 = (1.0 - w[1][1]) - (1.0 - w[0][1]);
                const double du2 = w[2][0] - w[0][0], dv2 = (1.0 - w[2][1]) - (1.0 - w[0][1]);
                const double det = du1 * dv2 - du2 * dv1;
                if (std::abs(det) < 1e-12) continue;
                double dpdv[3];
                for (int c = 0; c < 3; ++c) dpdv[c] = (du1 * (p[2][c] - p[0][c]) - du2 * (p[1][c] - p[0][c])) / det;
                for (int k = 0; k < 3; ++k) {
                    const double b[3] = {g[k][3] * (n[k][1] * g[k][2] - n[k][2] * g[k][1]),
                                         g[k][3] * (n[k][2] * g[k][0] - n[k][0] * g[k][2]),
                                         g[k][3] * (n[k][0] * g[k][1] - n[k][1] * g[k][0])};
                    bad_sign += b[0] * dpdv[0] + b[1] * dpdv[1] + b[2] * dpdv[2] <= 0.0;
                }
            }
            check(bad_normal == 0, "file normals equal the card normals");
            check(bad_tangent == 0, "tangents finite, unit, orthogonal to the normal, handedness +-1");
            check(bad_sign == 0, "bitangent points to +V (toward the root), as the textured exporter writes it");
        }
        cgltf_free(data);
    } else {
        check(false, "hair card GLB passes cgltf_validate");
    }

    // Root at root_v: the first card's root corners carry the slot's root V (file v = 1 - root_v).
    const AtlasSlot root_slot = strand_atlas_uv_slots(plan)[0];
    check((*cards.mesh.corner_uv)[cards.cards[0].first_triangle][0].y == root_slot.root_v && root_slot.root_v > root_slot.tip_v,
          "card V runs from root_v (top of the slot) toward tip_v");

    // Refusals: no UVs, a slot the atlas lacks, a UV outside the card's slot, a straight RGB image, a bad cutoff.
    HairCards bare = cards;
    bare.mesh.corner_uv.reset();
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(bare, plan, png); }, "cards without UVs refused");
    const HairCards extra = two_slot_cards(plan, 3);
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(extra, plan, png); }, "card on a slot the atlas lacks refused");
    HairCards moved = cards;
    (*moved.mesh.corner_uv)[0][0].x = 0.999;
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(moved, plan, png); }, "UV outside the card's slot refused");
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(cards, plan, make_png(64, 48, 2, 8, 3)); }, "RGB base colour refused");
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(cards, plan, make_png(32, 48, 6, 8, 3)); }, "other-size atlas refused");
    go.alpha_cutoff = 1.0;
    expect_throw<std::invalid_argument>([&] { hair_card_glb_options(cards, plan, png, go); }, "alpha cutoff 1 refused");
    GlbWriteOptions no_uv = o;
    no_uv.reload = nullptr;
    no_uv.reload_materials = nullptr;
    expect_throw<std::invalid_argument>([&] { encode_glb(bare.mesh, no_uv); }, "writer refuses the atlas on a mesh without UVs");

    // Same seeds: identical PNG and GLB bytes.
    const StrandAtlasPlan plan2 = plan_strand_atlas(two_slot_atlas());
    const std::string png2 = encode_strand_atlas_rgba_png(rasterize_strand_atlas(plan2));
    check(png2 == png, "same seed, same atlas PNG bytes");
    const auto r2 = write_glb(two_slot_cards(plan2, 2).mesh, out("hair_cards_again.glb"),
                              verified_cards(hair_card_glb_options(two_slot_cards(plan2, 2), plan2, png2, HairCardGlbOptions{0.375})));
    check(read_bytes(r2.output) == read_bytes(r.output), "same seeds, identical GLB bytes");
}

} // namespace

// ---- Authored corner normals through import and export ----

std::string base64(const std::string& bytes) {
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t a = static_cast<unsigned char>(bytes[i]);
        const std::uint32_t b = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0;
        const std::uint32_t c = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0;
        const std::uint32_t v = (a << 16) | (b << 8) | c;
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += i + 1 < bytes.size() ? table[(v >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? table[v & 63] : '=';
    }
    return out;
}

// Two triangles sharing the edge (1,0,0)-(0,1,0) with equal UVs there but different normals (a hard edge), as six
// unindexed vertices. The node is rotated (quaternion q) and scaled nonuniformly (scale). `normals`: 0 none, 1 every
// primitive, 2 mixed (the triangles in two primitives, only the first with NORMAL).
const float kHardPositions[6][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
const float kHardNormals[6][3] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0.6f, 0, 0.8f}, {0.6f, 0, 0.8f}, {0.6f, 0, 0.8f}};
const float kHardUvs[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
const double kHardQuat[4] = {0.2, 0.4, 0.1, 0.88881944173155887};  // x, y, z, w (unit)

std::filesystem::path hard_edge_gltf(const std::string& name, int normals, const std::array<double, 3>& scale) {
    std::string bin(reinterpret_cast<const char*>(kHardPositions), sizeof(kHardPositions));
    bin.append(reinterpret_cast<const char*>(kHardNormals), sizeof(kHardNormals));
    bin.append(reinterpret_cast<const char*>(kHardUvs), sizeof(kHardUvs));
    auto view = [](int offset, int length) {
        return "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(length) + "}";
    };
    // Accessors 0-2: the six corners; 3-5: the first triangle; 6-8: the second triangle.
    std::string accessors;
    for (int part = 0; part < 3; ++part) {
        const int first = part == 2 ? 3 : 0, count = part == 0 ? 6 : 3;
        accessors += std::string(part ? "," : "") +
                     "{\"bufferView\":0,\"byteOffset\":" + std::to_string(first * 12) + ",\"componentType\":5126,\"count\":" +
                     std::to_string(count) + ",\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]}," +
                     "{\"bufferView\":1,\"byteOffset\":" + std::to_string(first * 12) + ",\"componentType\":5126,\"count\":" +
                     std::to_string(count) + ",\"type\":\"VEC3\"}," +
                     "{\"bufferView\":2,\"byteOffset\":" + std::to_string(first * 8) + ",\"componentType\":5126,\"count\":" +
                     std::to_string(count) + ",\"type\":\"VEC2\"}";
    }
    auto primitive = [](int base, bool normal) {
        return "{\"attributes\":{\"POSITION\":" + std::to_string(base) + (normal ? ",\"NORMAL\":" + std::to_string(base + 1) : "") +
               ",\"TEXCOORD_0\":" + std::to_string(base + 2) + "}}";
    };
    const std::string primitives = normals == 2 ? primitive(3, true) + "," + primitive(6, false) : primitive(0, normals == 1);
    char node[256];
    std::snprintf(node, sizeof(node), "{\"mesh\":0,\"rotation\":[%.17g,%.17g,%.17g,%.17g],\"scale\":[%.17g,%.17g,%.17g]}",
                  kHardQuat[0], kHardQuat[1], kHardQuat[2], kHardQuat[3], scale[0], scale[1], scale[2]);
    const std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[" +
                             std::string(node) + "],\"meshes\":[{\"primitives\":[" + primitives + "]}],\"accessors\":[" +
                             accessors + "],\"bufferViews\":[" + view(0, 72) + "," + view(72, 72) + "," + view(144, 48) +
                             "],\"buffers\":[{\"byteLength\":192,\"uri\":\"data:application/octet-stream;base64," +
                             base64(bin) + "\"}]}";
    const auto path = out(name);
    std::ofstream(path, std::ios::binary) << json;
    return path;
}

// Independent expectation: n' = normalize(R * S^-1 * n) for a node with rotation R and scale S.
Vec3 rotate_unscaled(const float n[3], const std::array<double, 3>& scale) {
    const double x = kHardQuat[0], y = kHardQuat[1], z = kHardQuat[2], w = kHardQuat[3];
    const double v[3] = {n[0] / scale[0], n[1] / scale[1], n[2] / scale[2]};
    const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                            {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                            {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    Vec3 o{r[0][0] * v[0] + r[0][1] * v[1] + r[0][2] * v[2], r[1][0] * v[0] + r[1][1] * v[1] + r[1][2] * v[2],
           r[2][0] * v[0] + r[2][1] * v[1] + r[2][2] * v[2]};
    const double l = std::sqrt(o.x * o.x + o.y * o.y + o.z * o.z);
    return {o.x / l, o.y / l, o.z / l};
}

double distance(const Vec3& a, const Vec3& b) {
    return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)});
}

GlbCornerAttributes rich_attributes(const std::filesystem::path& p) {
    const auto rich = load_gltf_with_normals(p);
    GlbCornerAttributes a;
    for (const auto& tri : rich.corner_normals)
        a.normals.push_back({std::array<double, 3>{tri[0].x, tri[0].y, tri[0].z}, std::array<double, 3>{tri[1].x, tri[1].y, tri[1].z},
                             std::array<double, 3>{tri[2].x, tri[2].y, tri[2].z}});
    a.tangents = rich.corner_tangents;
    return a;
}

void test_preserved_corner_normals() {
    const std::array<double, 3> scale{2.0, 1.0, 0.5};
    const auto source = hard_edge_gltf("hard_edge.gltf", 1, scale);
    const auto before = read_bytes(source);
    const auto rich = load_gltf_with_normals(source);
    check(rich.loaded.mesh.triangles.size() == 2 && rich.corner_normals.size() == 2 && rich.corner_tangents.empty(),
          "rich import: two triangles, one normal per corner, no TANGENT in the source");
    double import_error = 0;
    for (int t = 0; t < 2; ++t)
        for (int k = 0; k < 3; ++k) import_error = std::max(import_error, distance(rich.corner_normals[t][k], rotate_unscaled(kHardNormals[t * 3 + k], scale)));
    check(import_error <= 1e-7, "rich import applies the inverse-transpose of the rotated nonuniform node (error " + std::to_string(import_error) + ")");
    const auto plain = load_gltf(source);
    check(plain.mesh.triangles.size() == 2 && plain.limitations == load_gltf(source).limitations &&
              plain.limitations[2].find("not inspected") != std::string::npos,
          "load_gltf keeps its inspection contract (normals not inspected)");
    for (int t = 0; t < 2; ++t)
        for (int k = 0; k < 3; ++k)
            check(distance(plain.mesh.triangles[t].positions[k], rich.loaded.mesh.triangles[t].positions[k]) == 0,
                  "rich import keeps load_gltf's positions and triangle order");

    // Welding merges the shared positions; the per-corner normals keep the hard edge.
    auto welded = weld(rich.loaded.mesh);
    check(welded.positions.size() == 4 && welded.triangles.size() == 2, "welding merges the shared edge positions (4 positions)");
    // Write from a Blender-style Z-up source: (x, y, z)_glTF = (x, -z, y)_Z-up inverse of the writer's conversion.
    auto z_up = [](const Vec3& v) { return Vec3{v.x, -v.z, v.y}; };
    IndexedMesh mesh = welded;
    for (auto& p : mesh.positions) p = z_up(p);
    std::vector<std::array<Vec3, 3>> normals;
    for (const auto& tri : rich.corner_normals) normals.push_back({z_up(tri[0]), z_up(tri[1]), z_up(tri[2])});
    GlbWriteOptions o = reloading();
    o.basis = SourceBasis::blender_z_up;
    o.normals = NormalMode::provided;
    o.corner_normals = normals;
    o.tangents = true;
    o.reload_attributes = rich_attributes;
    const auto r = write_glb(mesh, out("hard_edge.glb"), o);
    check(r.attribute_round_trip && r.attribute_round_trip->ok && r.attribute_round_trip->corners == 6,
          "the exact attribute verifier passes every corner of the faithful file");
    check(r.layout.vertex_count == 6, "the hard edge splits the two shared positions (6 written vertices)");
    const auto back = load_gltf_with_normals(r.output);
    double export_error = 0;
    for (std::size_t i = 0; i < 2; ++i)
        for (int k = 0; k < 3; ++k)
            export_error = std::max(export_error, distance(back.corner_normals[i][k], rich.corner_normals[r.layout.triangle_order[i]][k]));
    check(export_error <= 1e-6, "the transformed per-corner normals survive weld, Z-up conversion and export (error " +
                                    std::to_string(export_error) + ")");
    check(back.corner_tangents.size() == 2, "TANGENT read back per corner");

    // Tampering: a unit normal turned to another unit direction, a tangent turned to another orthogonal unit vector.
    const auto faithful = rich_attributes(r.output);
    auto bad_normal = faithful;
    const auto n0 = faithful.normals[0][0];
    bad_normal.normals[0][0] = {n0[1], n0[2], n0[0]};  // a permutation: still unit length
    check(!compare_corner_attributes(mesh, bad_normal, o).ok, "a normal turned to another unit direction fails verification");
    auto bad_tangent = faithful;
    const auto& t0 = faithful.tangents[0][0];
    const Vec3 n{n0[0], n0[1], n0[2]}, t{t0[0], t0[1], t0[2]};
    const Vec3 b{n.y * t.z - n.z * t.y, n.z * t.x - n.x * t.z, n.x * t.y - n.y * t.x};  // unit, orthogonal to n
    bad_tangent.tangents[0][0] = {b.x, b.y, b.z, t0[3]};
    const double length = std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z), dot = b.x * n.x + b.y * n.y + b.z * n.z;
    check(std::abs(length - 1) <= 1e-5 && std::abs(dot) <= 1e-3, "the tampered tangent passes the old unit/orthogonality check");
    check(!compare_corner_attributes(mesh, bad_tangent, o).ok, "a tangent turned to another orthogonal unit vector fails verification");
    auto flipped = faithful;
    flipped.tangents[0][0][3] = -flipped.tangents[0][0][3];
    check(!compare_corner_attributes(mesh, flipped, o).ok, "a flipped tangent handedness fails verification");
    auto missing = faithful;
    missing.normals.clear();
    check(!compare_corner_attributes(mesh, missing, o).ok, "a missing NORMAL fails verification");
    // The publish gate: a reader returning tampered values blocks write_glb and leaves nothing behind.
    GlbWriteOptions tampered = o;
    tampered.reload_attributes = [&](const std::filesystem::path&) { return bad_normal; };
    expect_throw<std::runtime_error>([&] { write_glb(mesh, out("hard_edge_tampered.glb"), tampered); },
                                     "a tampered attribute reader blocks publishing");
    check(!std::filesystem::exists(out("hard_edge_tampered.glb")), "nothing published after an attribute mismatch");
    check(read_bytes(source) == before, "the source glTF bytes are unchanged");
}

void test_preserved_normal_refusals() {
    const auto singular = hard_edge_gltf("singular.gltf", 1, {2.0, 0.0, 0.5});
    const auto singular_bytes = read_bytes(singular);
    expect_throw<std::runtime_error>([&] { load_gltf_with_normals(singular); }, "a singular node transform is refused");
    const auto missing = hard_edge_gltf("missing.gltf", 0, {1.0, 1.0, 1.0});
    expect_throw<std::runtime_error>([&] { load_gltf_with_normals(missing); }, "a primitive without NORMAL is refused");
    check(load_gltf(missing).mesh.triangles.size() == 2, "the inspection loader still reads a file without NORMAL");
    const auto mixed = hard_edge_gltf("mixed.gltf", 2, {1.0, 1.0, 1.0});
    expect_throw<std::runtime_error>([&] { load_gltf_with_normals(mixed); }, "mixed NORMAL presence is refused");
    check(load_gltf(mixed).mesh.triangles.size() == 2, "the mixed file is otherwise valid");
    check(read_bytes(singular) == singular_bytes, "refusal leaves the source bytes unchanged");
}

// The pre-parse nesting bound: exactly kGltfJsonDepthLimit levels pass, one more is refused; brackets inside strings
// (including after an escaped quote) do not count; a GLB is scanned in its JSON chunk only.
void test_json_depth_bound() {
    const auto nested = [](std::size_t levels, const std::string& inner) {
        return "{\"asset\":{\"version\":\"2.0\"},\"extras\":" + std::string(levels - 1, '[') + inner + std::string(levels - 1, ']') + "}";
    };
    const auto bounded = [](const std::string& json) { uzasset::require_bounded_gltf_json(json.data(), json.size()); };
    bounded(nested(uzasset::kGltfJsonDepthLimit, ""));
    expect_throw<std::runtime_error>([&] { bounded(nested(uzasset::kGltfJsonDepthLimit + 1, "")); }, "one level past the limit refused");
    bounded(nested(uzasset::kGltfJsonDepthLimit, "\"[[[{{\\\"[[\""));
    std::string glb(20, '\0');
    const std::string json = nested(uzasset::kGltfJsonDepthLimit + 1, "");
    const std::uint32_t magic = 0x46546C67u, length = static_cast<std::uint32_t>(json.size());
    std::memcpy(glb.data(), &magic, 4);
    std::memcpy(glb.data() + 12, &length, 4);
    expect_throw<std::runtime_error>([&] { bounded(glb + json); }, "GLB JSON chunk past the limit refused");
    const std::string shallow = nested(2, "");
    const std::uint32_t shallow_length = static_cast<std::uint32_t>(shallow.size());
    std::memcpy(glb.data() + 12, &shallow_length, 4);
    bounded(glb + shallow + std::string(4096, '[')); // bytes after the JSON chunk (the BIN chunk) are not JSON
}

int main() {
    g_dir = std::filesystem::temp_directory_path() /
            ("uzasset-gltf-write-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    std::filesystem::create_directories(g_dir);
    try {
        test_two_material_quad_with_seam();
        test_seam_splits_within_one_primitive();
        test_interleaved_domains_and_gaps();
        test_uv_flip_is_exact();
        test_z_up_conversion();
        test_provided_normals();
        test_invalid_input_rejected();
        test_never_overwrites();
        test_round_trip_mismatch_blocks_publish();
        test_skinned_two_bone_tube(false);
        test_skinned_two_bone_tube(true);
        test_skinned_many_influences_and_wide_joints();
        test_skinned_rejections();
        test_textured_two_domains();
        test_textured_refusals();
        test_skinned_textured_tube(false);
        test_skinned_textured_tube(true);
        test_hair_card_glb();
        test_preserved_corner_normals();
        test_preserved_normal_refusals();
        test_no_staging_left();
        test_json_depth_bound();
    } catch (const std::exception& e) {
        ++failures;
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
    }
    std::error_code ignored;
    std::filesystem::remove_all(g_dir, ignored);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "gltf_write_tests: all passed\n";
    return 0;
}
