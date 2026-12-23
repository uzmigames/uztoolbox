// Reader of a skinned GLB for the reimport verification of write_glb (see gltf_skin_import.hpp). The cgltf
// implementation is compiled in gltf_import.cpp.
#include "uzasset/gltf_skin_import.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/gltf_import.hpp"

#include <cgltf.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace uzasset {
namespace {

constexpr std::uint64_t kByteLimit = 256ull << 20;
using Matrix = std::array<double, 16>;  // glTF column-major

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error("Skinned GLB: " + what); }

std::vector<unsigned char> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) fail("cannot open the file");
    const auto size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > kByteLimit) fail("file must be 1 byte to 256 MiB");
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) fail("cannot read the file");
    return bytes;
}

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 4; ++k) r[c * 4 + row] += a[k * 4 + row] * b[c * 4 + k];
    return r;
}

Matrix local_of(const cgltf_node& node) {
    cgltf_float local[16];
    cgltf_node_transform_local(&node, local);
    Matrix m{};
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(local[i])) fail("nonfinite node transform");
        m[i] = local[i];
    }
    return m;
}

const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type, cgltf_int index) {
    const cgltf_accessor* found = nullptr;
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == index) {
            if (found) fail("duplicate attribute");
            found = p.attributes[i].data;
        }
    return found;
}

cgltf_int attribute_sets(const cgltf_primitive& p, cgltf_attribute_type type) {
    cgltf_int sets = 0;
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type) sets = std::max(sets, p.attributes[i].index + 1);
    return sets;
}

void require(const cgltf_accessor* a, cgltf_type type, cgltf_size count, const char* what) {
    if (!a || a->type != type || a->count != count || a->is_sparse) fail(std::string("invalid ") + what + " accessor");
}

} // namespace

SkinnedGlbFile load_skinned_glb(const std::filesystem::path& path) {
    const auto bytes = read_file(path);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    require_bounded_gltf_json(bytes.data(), bytes.size());
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) fail("not a valid glTF/GLB");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    if (raw->file_type != cgltf_file_type_glb || !raw->bin) fail("not a binary GLB with a BIN chunk");
    if (raw->extensions_required_count) fail("required extensions are unsupported");
    if (raw->buffers_count != 1 || raw->buffers[0].uri || raw->buffers[0].size > raw->bin_size)
        fail("must hold exactly one embedded BIN buffer");
    raw->buffers[0].data = const_cast<void*>(raw->bin);
    for (cgltf_size i = 0; i < raw->buffer_views_count; ++i) {
        const auto& v = raw->buffer_views[i];
        if (!v.buffer || v.has_meshopt_compression || v.offset > v.buffer->size || v.size > v.buffer->size - v.offset)
            fail("invalid buffer view");
    }
    for (cgltf_size i = 0; i < raw->accessors_count; ++i) {
        const auto& a = raw->accessors[i];
        const auto size = cgltf_calc_size(a.type, a.component_type);
        if (a.is_sparse || !a.buffer_view || !size || !a.count || a.stride < size || a.offset > a.buffer_view->size ||
            size > a.buffer_view->size - a.offset || a.count - 1 > (a.buffer_view->size - a.offset - size) / a.stride)
            fail("invalid accessor bounds");
    }
    if (cgltf_validate(raw) != cgltf_result_success) fail("cgltf_validate failed");
    if (raw->skins_count != 1) fail("must hold exactly one skin");
    const cgltf_skin& skin = raw->skins[0];
    const cgltf_node* mesh_node = nullptr;
    for (cgltf_size i = 0; i < raw->nodes_count; ++i)
        if (raw->nodes[i].mesh) {
            if (mesh_node) fail("must hold exactly one mesh node");
            mesh_node = &raw->nodes[i];
        }
    if (!mesh_node || mesh_node->skin != &skin) fail("the mesh node is not skinned by the skin");

    SkinnedGlbFile out;
    {
        cgltf_float world[16];
        cgltf_node_transform_world(mesh_node, world);
        out.mesh_node_identity = true;
        for (int i = 0; i < 16; ++i)
            if (world[i] != ((i % 5 == 0) ? 1.0f : 0.0f)) out.mesh_node_identity = false;
    }

    // Joints: parents inside the skin, world matrices composed in double from the root down.
    std::unordered_map<const cgltf_node*, int> joint_index;
    for (cgltf_size j = 0; j < skin.joints_count; ++j) joint_index.emplace(skin.joints[j], static_cast<int>(j));
    if (!skin.inverse_bind_matrices) fail("the skin has no inverseBindMatrices");
    require(skin.inverse_bind_matrices, cgltf_type_mat4, skin.joints_count, "inverseBindMatrices");
    for (cgltf_size j = 0; j < skin.joints_count; ++j) {
        const cgltf_node& node = *skin.joints[j];
        SkinnedGlbJoint joint;
        joint.name = node.name ? node.name : "";
        if (node.parent) {
            const auto found = joint_index.find(node.parent);
            if (found == joint_index.end()) joint.parent_outside_skin = true;
            else joint.parent = found->second;
        }
        Matrix world = local_of(node);
        for (const cgltf_node* p = node.parent; p; p = p->parent) world = multiply(local_of(*p), world);
        joint.world = world;
        cgltf_float inverse[16];
        if (!cgltf_accessor_read_float(skin.inverse_bind_matrices, j, inverse, 16)) fail("cannot read an inverse bind matrix");
        for (int i = 0; i < 16; ++i) joint.inverse_bind[i] = inverse[i];
        out.joints.push_back(std::move(joint));
    }

    // Triangles in file order: primitives in mesh order, indices in order.
    const cgltf_mesh& mesh = *mesh_node->mesh;
    bool first = true;
    bool has_normals = false, has_tangents = false;
    for (cgltf_size pi = 0; pi < mesh.primitives_count; ++pi) {
        const cgltf_primitive& p = mesh.primitives[pi];
        if (p.type != cgltf_primitive_type_triangles || p.targets_count || p.has_draco_mesh_compression)
            fail("only uncompressed triangle primitives without morph targets are supported");
        const cgltf_accessor* pos = attribute(p, cgltf_attribute_type_position, 0);
        if (!pos) fail("a primitive has no POSITION");
        const cgltf_size count = pos->count;
        require(pos, cgltf_type_vec3, count, "POSITION");
        const cgltf_accessor* uv = attribute(p, cgltf_attribute_type_texcoord, 0);
        const cgltf_accessor* normal = attribute(p, cgltf_attribute_type_normal, 0);
        const cgltf_accessor* tangent = attribute(p, cgltf_attribute_type_tangent, 0);
        if (uv) require(uv, cgltf_type_vec2, count, "TEXCOORD_0");
        if (normal) require(normal, cgltf_type_vec3, count, "NORMAL");
        if (tangent) require(tangent, cgltf_type_vec4, count, "TANGENT");
        const cgltf_int sets = attribute_sets(p, cgltf_attribute_type_joints);
        if (sets == 0 || sets != attribute_sets(p, cgltf_attribute_type_weights)) fail("JOINTS_n and WEIGHTS_n must pair up");
        std::vector<const cgltf_accessor*> joints, weights;
        for (cgltf_int s = 0; s < sets; ++s) {
            joints.push_back(attribute(p, cgltf_attribute_type_joints, s));
            weights.push_back(attribute(p, cgltf_attribute_type_weights, s));
            require(joints.back(), cgltf_type_vec4, count, "JOINTS_n");
            require(weights.back(), cgltf_type_vec4, count, "WEIGHTS_n");
            if (joints.back()->component_type != joints.front()->component_type) fail("JOINTS_n component types differ");
        }
        const std::string component = joints.front()->component_type == cgltf_component_type_r_8u ? "uint8"
            : joints.front()->component_type == cgltf_component_type_r_16u ? "uint16" : "other";
        if (first) {
            out.influence_sets = static_cast<std::uint32_t>(sets);
            out.joint_component = component;
            has_normals = normal != nullptr;
            has_tangents = tangent != nullptr;
            first = false;
        } else if (out.influence_sets != static_cast<std::uint32_t>(sets) || out.joint_component != component ||
                   has_normals != (normal != nullptr) || has_tangents != (tangent != nullptr)) {
            fail("primitives differ in their attributes");
        }
        const cgltf_accessor* ix = p.indices;
        if (ix && (ix->type != cgltf_type_scalar || ix->is_sparse)) fail("invalid index accessor");
        const cgltf_size corners = ix ? ix->count : count;
        if (corners % 3) fail("index count is not a multiple of 3");
        if (!p.material) fail("a primitive has no material");
        const auto material = static_cast<std::uint32_t>(p.material - raw->materials);
        for (cgltf_size c = 0; c < corners; c += 3) {
            Triangle tri;
            tri.material_domain = material;
            if (uv) tri.uv = std::array<Vec2, 3>{};
            std::array<std::vector<std::pair<std::uint32_t, float>>, 3> influences;
            std::array<std::array<float, 3>, 3> normals{};
            std::array<std::array<float, 4>, 3> tangents{};
            for (std::size_t k = 0; k < 3; ++k) {
                const cgltf_size v = ix ? cgltf_accessor_read_index(ix, c + k) : c + k;
                if (v >= count) fail("index outside POSITION");
                float value[4]{};
                if (!cgltf_accessor_read_float(pos, v, value, 3)) fail("cannot read POSITION");
                tri.positions[k] = {value[0], value[1], value[2]};
                if (uv) {
                    if (!cgltf_accessor_read_float(uv, v, value, 2)) fail("cannot read TEXCOORD_0");
                    (*tri.uv)[k] = {value[0], value[1]};
                }
                if (normal && !cgltf_accessor_read_float(normal, v, normals[k].data(), 3)) fail("cannot read NORMAL");
                if (tangent && !cgltf_accessor_read_float(tangent, v, tangents[k].data(), 4)) fail("cannot read TANGENT");
                for (cgltf_int s = 0; s < sets; ++s) {
                    cgltf_uint j[4]{};
                    float w[4]{};
                    if (!cgltf_accessor_read_uint(joints[static_cast<std::size_t>(s)], v, j, 4) ||
                        !cgltf_accessor_read_float(weights[static_cast<std::size_t>(s)], v, w, 4))
                        fail("cannot read JOINTS_n/WEIGHTS_n");
                    for (int m = 0; m < 4; ++m) influences[k].emplace_back(j[m], w[m]);
                }
            }
            out.soup.triangles.push_back(tri);
            out.influences.push_back(std::move(influences));
            if (normal) out.normals.push_back(normals);
            if (tangent) out.tangents.push_back(tangents);
        }
    }
    if (out.soup.triangles.empty()) fail("the skinned mesh has no triangles");
    return out;
}

MaterialVerificationReport verify_textured_glb(const std::filesystem::path& path, const std::vector<GlbMaterial>& materials) {
    const auto bytes = read_file(path);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    require_bounded_gltf_json(bytes.data(), bytes.size());
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) throw std::runtime_error("Textured GLB: not a valid GLB");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, nullptr) != cgltf_result_success) throw std::runtime_error("Textured GLB: cannot load the embedded buffer");
    if (cgltf_validate(raw) != cgltf_result_success) throw std::runtime_error("Textured GLB: cgltf_validate rejects the file");
    MaterialVerificationReport report;
    report.images = static_cast<std::uint32_t>(raw->images_count);
    report.textures = static_cast<std::uint32_t>(raw->textures_count);
    report.samplers = static_cast<std::uint32_t>(raw->samplers_count);
    auto note = [&](const std::string& what) { report.mismatches.push_back(what); };
    if (raw->materials_count != materials.size())
        note("material count " + std::to_string(raw->materials_count) + " != " + std::to_string(materials.size()));
    const auto near = [](double a, double b) { return std::abs(a - b) <= 1e-6; };
    const cgltf_size count = std::min<cgltf_size>(raw->materials_count, materials.size());
    for (cgltf_size i = 0; i < count; ++i) {
        const cgltf_material& file = raw->materials[i];
        const GlbMaterial& source = materials[i];
        const std::string tag = "material " + std::to_string(i) + " '" + source.name + "'";
        if (!file.name || source.name != file.name) note(tag + ": name differs");
        if (!file.has_pbr_metallic_roughness) {
            note(tag + ": no pbrMetallicRoughness");
            continue;
        }
        const auto& pbr = file.pbr_metallic_roughness;
        for (int c = 0; c < 4; ++c)
            if (!near(pbr.base_color_factor[c], source.base_color_factor[static_cast<std::size_t>(c)]))
                note(tag + ": baseColorFactor differs");
        if (!near(pbr.metallic_factor, source.metallic_factor)) note(tag + ": metallicFactor differs");
        if (!near(pbr.roughness_factor, source.roughness_factor)) note(tag + ": roughnessFactor differs");
        const cgltf_alpha_mode mode = source.alpha_mode == AlphaMode::mask    ? cgltf_alpha_mode_mask
                                      : source.alpha_mode == AlphaMode::blend ? cgltf_alpha_mode_blend
                                                                              : cgltf_alpha_mode_opaque;
        if (file.alpha_mode != mode) note(tag + ": alphaMode differs");
        if (source.alpha_mode == AlphaMode::mask && !near(file.alpha_cutoff, source.alpha_cutoff))
            note(tag + ": alphaCutoff differs");
        if (static_cast<bool>(file.double_sided) != source.double_sided) note(tag + ": doubleSided differs");
        const auto bind = [&](const char* role, const cgltf_texture_view& view, const std::string& png) {
            if (png.empty()) {
                if (view.texture) note(tag + ": " + role + " bound but the source has none");
                return;
            }
            if (!view.texture || !view.texture->image) {
                note(tag + ": " + role + " not bound");
                return;
            }
            if (view.texcoord != 0 || view.has_transform) note(tag + ": " + role + " uses another TEXCOORD or a transform");
            const cgltf_image& image = *view.texture->image;
            MaterialBinding b;
            b.material = static_cast<std::uint32_t>(i);
            b.material_name = source.name;
            b.role = role;
            b.texture = static_cast<std::int64_t>(view.texture - raw->textures);
            b.image = static_cast<std::int64_t>(&image - raw->images);
            b.mime_type = image.mime_type ? image.mime_type : "";
            if (b.mime_type != "image/png") note(tag + ": " + role + " image mimeType is not image/png");
            if (image.uri || !image.buffer_view || !image.buffer_view->buffer->data) {
                note(tag + ": " + role + " image is not embedded in a bufferView");
            } else {
                const auto* start = static_cast<const char*>(image.buffer_view->buffer->data) + image.buffer_view->offset;
                const std::string_view embedded(start, image.buffer_view->size);
                b.bytes = embedded.size();
                b.image_sha256 = assembly::sha256_hex(embedded);
                if (b.image_sha256 != assembly::sha256_hex(png))
                    note(tag + ": " + role + " image bytes differ from the source PNG");
            }
            report.bindings.push_back(std::move(b));
        };
        bind("base_color", pbr.base_color_texture, source.base_color_png);
        bind("normal", file.normal_texture, source.normal_png);
        bind("orm", pbr.metallic_roughness_texture, source.orm_png);
        bind("occlusion", file.occlusion_texture, source.orm_png);
        if (!source.orm_png.empty() && pbr.metallic_roughness_texture.texture &&
            pbr.metallic_roughness_texture.texture != file.occlusion_texture.texture)
            note(tag + ": occlusion and metallicRoughness use different textures");
    }
    for (cgltf_size m = 0; m < raw->meshes_count; ++m)
        for (cgltf_size p = 0; p < raw->meshes[m].primitives_count; ++p) {
            const cgltf_primitive& prim = raw->meshes[m].primitives[p];
            if (!prim.material) {
                if (!materials.empty()) note("a primitive has no material");
                continue;
            }
            const auto index = static_cast<std::size_t>(prim.material - raw->materials);
            if (index < materials.size() &&
                (!materials[index].base_color_png.empty() || !materials[index].normal_png.empty() ||
                 !materials[index].orm_png.empty()) &&
                !attribute(prim, cgltf_attribute_type_texcoord, 0))
                note("a primitive of material '" + materials[index].name + "' is textured but has no TEXCOORD_0");
            if (index < materials.size() && !materials[index].normal_png.empty() &&
                !attribute(prim, cgltf_attribute_type_tangent, 0))
                note("a primitive of material '" + materials[index].name + "' has a normal map but no TANGENT");
        }
    report.ok = report.mismatches.empty();
    return report;
}

} // namespace uzasset
