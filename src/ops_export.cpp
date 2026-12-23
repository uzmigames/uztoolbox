// Export operation family: export.skinned_glb writes SKM_<name>.glb, the static mesh source skinned with a
// uzasset.skeleton/1 skeleton and its uzasset.skin-weights/1 weights (rig.weights), through the GLB writer
// (gltf_write.hpp), and publishes it only after the reimport verification (gltf_skin_import.hpp) passes.
// export.textured_glb writes SM_<name>.glb, the static mesh source with one PBR material per domain from a
// uzasset.material-manifest/1 document and its PNGs (embedded), published only after the material reimport check.
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_skin_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/rig.hpp"

#include <cgltf.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <memory>
#include <string_view>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::uint64_t kMaxJsonSourceBytes = 64ull << 20;  // the job service's input bound
constexpr const char* kMaterialSchema = "uzasset.material-manifest/1";
constexpr std::uint64_t kMaxPngBytes = 256ull << 20;

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

struct JsonSource {
    std::string text;
    Json files = Json::array();
};

std::string read_bytes(const fs::path& path, std::uint64_t limit) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open: " + utf8(path));
    const auto size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > limit)
        throw std::invalid_argument("File must be 1 byte to " + std::to_string(limit >> 20) + " MiB: " + utf8(path));
    std::string text(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(text.data(), size)) throw std::runtime_error("Cannot read: " + utf8(path));
    return text;
}

JsonSource load_json_source(const fs::path& path) {
    JsonSource out;
    out.text = read_bytes(path, kMaxJsonSourceBytes);
    out.files.push_back({{"path", utf8(path)}, {"bytes", out.text.size()}, {"sha256", assembly::sha256_hex(out.text)}});
    return out;
}

const char* frame_name(bool z_up) { return z_up ? "blender_z_up" : "gltf_y_up"; }

// Area-weighted average of the face normals around each welded position, per corner.
std::vector<std::array<Vec3, 3>> smooth_corner_normals(const IndexedMesh& mesh) {
    std::vector<Vec3> sum(mesh.positions.size());
    for (const auto& t : mesh.triangles) {
        const Vec3 &a = mesh.positions[t[0]], &b = mesh.positions[t[1]], &c = mesh.positions[t[2]];
        const Vec3 e1{b.x - a.x, b.y - a.y, b.z - a.z}, e2{c.x - a.x, c.y - a.y, c.z - a.z};
        const Vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
        for (const auto i : t) sum[i] = {sum[i].x + n.x, sum[i].y + n.y, sum[i].z + n.z};
    }
    std::vector<std::array<Vec3, 3>> out(mesh.triangles.size());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
        for (std::size_t k = 0; k < 3; ++k) out[t][k] = sum[mesh.triangles[t][k]];  // the writer normalises and rejects zero
    return out;
}

// The asset name comes from the mesh source's content, so the CLI and the job service (which snapshots the source
// under another file name) agree: the first mesh node of the active scene (depth first), else its mesh. A leading
// SKM_, SK_ or SM_ is not repeated; characters invalid in a Windows file name become '_'.
std::string asset_name(const fs::path& mesh_path) {
    const std::string bytes = read_bytes(mesh_path, 64ull << 20);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    require_bounded_gltf_json(bytes.data(), bytes.size());
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success)
        throw std::invalid_argument("Mesh source is not a valid glTF/GLB");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    std::string name;
    const cgltf_scene* scene = raw->scene ? raw->scene : (raw->scenes_count ? &raw->scenes[0] : nullptr);
    std::vector<const cgltf_node*> stack;
    if (scene)
        for (cgltf_size i = scene->nodes_count; i-- > 0;) stack.push_back(scene->nodes[i]);
    for (std::size_t guard = 0; !stack.empty() && name.empty() && guard < raw->nodes_count + 1; ++guard) {
        const cgltf_node* node = stack.back();
        stack.pop_back();
        if (node->mesh) {
            name = node->name && *node->name ? node->name : (node->mesh->name ? node->mesh->name : "");
            if (name.empty()) break;
        }
        for (cgltf_size i = node->children_count; i-- > 0;) stack.push_back(node->children[i]);
    }
    for (const char* prefix : {"SKM_", "SK_", "SM_"})
        if (name.rfind(prefix, 0) == 0 && name.size() > std::char_traits<char>::length(prefix)) {
            name = name.substr(std::char_traits<char>::length(prefix));
            break;
        }
    if (name.empty())
        throw std::invalid_argument("Mesh source names no mesh node or mesh; the name becomes SKM_<name>.glb");
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos) c = '_';
    return name;
}

// The mesh source's material names by material index (the static importer's material domain is the file's material
// index), so a skinned export without a material manifest keeps the authored names instead of domain_<d>. An unnamed
// material stays empty and the writer falls back to domain_<d> for it.
std::vector<std::string> source_material_names(const fs::path& mesh_path) {
    const std::string bytes = read_bytes(mesh_path, 64ull << 20);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    require_bounded_gltf_json(bytes.data(), bytes.size());
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) throw std::invalid_argument("Mesh source is not a valid glTF/GLB");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    std::vector<std::string> names;
    for (cgltf_size m = 0; m < raw->materials_count; ++m) names.emplace_back(raw->materials[m].name ? raw->materials[m].name : "");
    return names;
}

struct SkinInputs {
    JsonSource skeleton_source, weights_source;
    rig::Skeleton skeleton;
    rig::WeightsDocument weights;
};

// The skeleton and its weights, checked against the mesh source: a valid skeleton, weights bound to the SHA-256 of the
// mesh's only (self-contained) source file, in the declared frame, one entry per welded vertex, passing diagnosis.
SkinInputs load_skin_inputs(const std::map<std::string, fs::path>& sources, const MeshSource& mesh, bool z_up) {
    SkinInputs in;
    in.skeleton_source = load_json_source(sources.at("skeleton"));
    in.weights_source = load_json_source(sources.at("weights"));
    in.skeleton = rig::skeleton_from_json(in.skeleton_source.text);
    rig::SkeletonValidationOptions validation;
    validation.check_mirror = false;
    const auto issues = rig::validate_skeleton(in.skeleton, validation);
    if (!issues.empty())
        throw std::invalid_argument("Invalid skeleton: " + issues.front().code + " " + issues.front().detail + " (" +
                                    std::to_string(issues.size()) + " issues; see rig.validate_skeleton)");
    in.weights = rig::parse_weights_document(in.weights_source.text, in.skeleton);
    const rig::WeightsDocument& weights = in.weights;
    const rig::Skeleton& skeleton = in.skeleton;
    // Weights bind to the SHA-256 of the mesh's only source file: a .gltf with external buffers is refused, since its
    // geometry could change in a .bin while the hashed JSON stays the same.
    if (mesh.files.size() != 1)
        throw std::invalid_argument("Weight operations need a self-contained mesh (GLB or glTF with embedded buffers); "
                                    "mesh_sha256 does not bind external buffers");
    const std::string mesh_sha = mesh.files.at(0).at("sha256").get<std::string>();
    rig::require_weights_for(weights, mesh_sha, frame_name(z_up), mesh.mesh.positions.size());
    rig::WeightOptions limits;
    limits.max_influences = 8;
    const auto d = rig::diagnose_weights(skeleton, weights.weights, limits);
    if (!d.ok())
        throw std::invalid_argument("Weights fail diagnosis: zero_weight " + std::to_string(d.zero_weight.size()) +
                                    ", invalid_bone " + std::to_string(d.invalid_bone.size()) + ", invalid_weight " +
                                    std::to_string(d.invalid_weight.size()) + ", not_normalized " +
                                    std::to_string(d.not_normalized.size()) + ", too_many_influences (> 8) " +
                                    std::to_string(d.too_many_influences.size()));
    return in;
}

// The source's authored per-corner normals in the written file's corner layout, for the exact attribute verifier.
GlbCornerAttributes authored_attributes(const fs::path& path) {
    const auto rich = load_gltf_with_normals(path);
    GlbCornerAttributes attributes;
    for (const auto& corners : rich.corner_normals)
        attributes.normals.push_back({std::array<double, 3>{corners[0].x, corners[0].y, corners[0].z},
                                      std::array<double, 3>{corners[1].x, corners[1].y, corners[1].z},
                                      std::array<double, 3>{corners[2].x, corners[2].y, corners[2].z}});
    attributes.tangents = rich.corner_tangents;
    return attributes;
}

// NORMAL is generated (smooth area-weighted or flat) or, with preserve, the source's authored per-corner normal
// (load_gltf_with_normals: node transforms by the inverse-transpose; a source without normals is refused). The
// returned label goes into the report.
std::string set_normals(GlbWriteOptions& options, bool flat, bool preserve, const IndexedMesh& mesh, const fs::path& source) {
    if (flat && preserve) throw std::invalid_argument("flat_normals and preserve_normals are exclusive");
    if (flat) {
        options.normals = NormalMode::flat;
        return "flat";
    }
    options.normals = NormalMode::provided;
    if (!preserve) {
        options.corner_normals = smooth_corner_normals(mesh);
        return "smooth";
    }
    auto rich = load_gltf_with_normals(source);
    if (rich.corner_normals.size() != mesh.triangles.size())
        throw std::invalid_argument("Authored normals cover " + std::to_string(rich.corner_normals.size()) +
                                    " triangles; the mesh has " + std::to_string(mesh.triangles.size()));
    options.corner_normals = std::move(rich.corner_normals);
    return "authored";
}

// The limitation about normals follows what was written.
void note_normals(Json& report, const std::string& normals) {
    if (normals != "authored") return;
    for (auto& line : report["limitations"])
        if (line.is_string() && line.get<std::string>().find("NORMAL is") != std::string::npos)
            line = "NORMAL is the mesh source's authored per-corner normal (node transforms applied by the "
                   "inverse-transpose) and is verified exactly in the written file; TANGENT is regenerated by the pinned "
                   "MikkTSpace from those normals and the UVs (supplied source tangents are not preserved).";
}

fs::path glb_output(const fs::path& out, const std::string& mesh_name) {
    return out / fs::path(std::u8string(reinterpret_cast<const char8_t*>(mesh_name.data()), mesh_name.size()) + u8".glb");
}

Result skinned_glb_op(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.skinned_glb requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool z_up = p.at("z_up").get<bool>();
    const bool tangents = p.at("tangents").get<bool>();
    const bool flat = p.at("flat_normals").get<bool>();
    const bool preserve = p.at("preserve_normals").get<bool>();
    MeshSource mesh = load_mesh_source(sources.at("mesh"));
    const std::string name = asset_name(sources.at("mesh"));
    if (z_up)  // into the skeleton's frame; the writer turns it back to Y-up exactly ((x, -z, y) -> (x, y, z))
        for (Vec3& v : mesh.mesh.positions) v = {v.x, -v.z, v.y};
    const SkinInputs skin = load_skin_inputs(sources, mesh, z_up);
    const JsonSource& skeleton_source = skin.skeleton_source;
    const JsonSource& weights_source = skin.weights_source;
    const rig::Skeleton& skeleton = skin.skeleton;
    const rig::WeightsDocument& weights = skin.weights;
    if (tangents && !mesh.mesh.corner_uv) throw std::invalid_argument("Tangents need a mesh source with TEXCOORD_0");

    GlbWriteOptions options;
    options.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    const std::string normals = set_normals(options, flat, preserve, mesh.mesh, sources.at("mesh"));
    options.tangents = tangents;
    options.mesh_name = "SKM_" + name;
    options.material_names = source_material_names(sources.at("mesh"));  // the source's names; domain_<d> only for unnamed ones
    options.skin = GlbSkin{skeleton, weights.weights, "SK_" + name};
    options.reload_skinned = [](const fs::path& path) { return load_skinned_glb(path); };

    fs::create_directories(out);
    const fs::path glb_path = glb_output(out, options.mesh_name);
    const GlbWriteResult written = write_glb(mesh.mesh, glb_path, options);
    const SkinRoundTripReport& v = *written.skin_round_trip;
    const std::string glb_sha = assembly::sha256_hex(read_bytes(written.output, 0xFFFFFFFFull));

    Json report = report_header("export.skinned_glb", 1, mesh);
    report["skeleton_source_files"] = skeleton_source.files;
    report["weights_source_files"] = weights_source.files;
    report["coordinate_contract"] = {
        {"units", "metres"},
        {"source_frame", frame_name(z_up)},
        {"file_frame", "glTF right-handed Y-up"},
        {"conversion", z_up ? "Blender Z-up to glTF Y-up by C: (x, y, z) -> (x, z, -y), applied to positions, normals, "
                              "joint binds (B' = C B C^T) and so to joint TRS and inverse binds"
                            : "none: skeleton and mesh already in glTF Y-up"},
        {"uv", "TEXCOORD_0 in the glTF top-left convention (v_file = 1 - v); tangents from the bottom-left source UVs"},
        {"matrices", "inverseBindMatrices float32 column-major; joint nodes hold the local TRS of the bind pose"}};
    report["options"] = {{"z_up", z_up}, {"tangents", tangents}, {"flat_normals", flat}, {"normals", normals}};
    report["diagnostics_pass"] = v.ok;
    report["summary"] = {{"name", options.mesh_name}, {"skin", options.skin->skin_name},
                         {"source_vertices", mesh.mesh.positions.size()}, {"triangles", mesh.mesh.triangles.size()},
                         {"written_vertices", written.layout.vertex_count}, {"primitives", written.layout.primitive_domains.size()},
                         {"joints", written.layout.joint_count}, {"influence_sets", written.layout.influence_sets},
                         {"joint_component", v.joint_component}, {"normals", flat ? "flat" : "smooth (area-weighted)"},
                         {"tangents", tangents ? "MikkTSpace" : "none"}, {"bytes", written.bytes}};
    report["verification"] = {{"reader", "pinned cgltf, cgltf_validate"}, {"ok", v.ok}, {"corners", v.corners},
                              {"max_uv_error", v.max_uv_error}, {"max_weight_sum_error", v.max_weight_sum_error},
                              {"max_bind_error", v.max_bind_error}, {"max_inverse_bind_error", v.max_inverse_bind_error},
                              {"max_rest_skin_error_m", v.max_rest_skin_error_m}, {"tolerance", 1e-5},
                              {"mismatches", v.mismatches}};
    report["files"] = {utf8(glb_path.filename())};
    report["glb_sha256"] = glb_sha;
    report["limitations"] = {
        "Materials are named slots only (no textures or PBR factors).",
        "NORMAL is computed (smooth or flat), not read from the mesh source.",
        "No animations, morph targets, sockets or physics asset; joint scale is 1 (rigid binds).",
        "Verification tolerances are absolute (1e-5) and assume an asset of a few metres around the origin.",
        "Diagnostic subset only; engine import, deformation and appearance are judged by rig.rom, the engine check and "
        "review, not by this report."};
    note_normals(report, normals);
    return {std::move(report), {written.output}, v.ok};
}

// ---- export.textured_glb ------------------------------------------------------------------------------------------

std::vector<std::string> path_segments(const std::string& value) {
    std::vector<std::string> out(1);
    for (const char c : value) {
        if (c == '/') out.emplace_back();
        else out.back().push_back(c);
    }
    return out;
}

// A manifest image path: relative, '/'-separated after reading '\' as '/', no '..', drive, stream or empty name,
// ending in .png (any case). Throws SourceTreeEscape for a path that leaves the manifest folder.
std::string image_relative(const std::string& value, const std::string& what) {
    std::string s = value;
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.empty() || s.front() == '/' || s.find(':') != std::string::npos || s.find('\0') != std::string::npos)
        throw SourceTreeEscape(what + " '" + value + "' is absolute, empty or names a drive or stream");
    std::string out;
    for (const std::string& part : path_segments(s)) {
        if (part == "..") throw SourceTreeEscape(what + " '" + value + "' has a '..' segment");
        if (!part.empty() && part != ".") out += (out.empty() ? "" : "/") + part;
    }
    if (out.empty()) throw SourceTreeEscape(what + " '" + value + "' names no file");
    std::string ext = out.size() >= 4 ? out.substr(out.size() - 4) : "";
    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return char(std::tolower(static_cast<unsigned char>(c))); });
    if (ext != ".png") throw std::invalid_argument(what + " '" + value + "' is not a .png file");
    return out;
}

struct ManifestImage {
    std::uint32_t domain{};
    TextureRole role{};
    std::string path;  // relative to the manifest folder, canonical
};

struct MaterialManifest {
    std::vector<GlbMaterial> materials;  // by domain; PNG bytes filled by load_manifest_images
    std::vector<ManifestImage> images;
};

// uzasset.material-manifest/1:
// {"schema": "uzasset.material-manifest/1", "materials": [{"domain": 0, "name": "MI_Body",
//   "base_color": "T_Body_BC.png", "normal": "T_Body_N.png", "orm": "T_Body_ORM.png",
//   "base_color_factor": [1, 1, 1, 1], "metallic_factor": 1, "roughness_factor": 1,
//   "alpha_mode": "OPAQUE" | "MASK" | "BLEND", "alpha_cutoff": 0.5, "double_sided": false}]}
// Domains are 0..n-1, each once; images and factors are optional (factor defaults are glTF's).
MaterialManifest parse_manifest(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::exception& e) {
        throw std::invalid_argument(std::string("Material manifest parse error: ") + e.what());
    }
    const auto fail = [](const std::string& what) { throw std::invalid_argument("Material manifest " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != kMaterialSchema)
        fail(std::string("schema must be ") + kMaterialSchema);
    for (const auto& [key, value] : doc.items())
        if (key != "schema" && key != "materials") fail("has an unknown field: " + key);
    if (!doc.contains("materials") || !doc.at("materials").is_array() || doc.at("materials").empty())
        fail("needs a nonempty materials array");
    MaterialManifest out;
    out.materials.resize(doc.at("materials").size());
    std::vector<bool> seen(out.materials.size());
    for (const Json& entry : doc.at("materials")) {
        if (!entry.is_object()) fail("materials must be objects");
        static const char* kKeys[] = {"domain", "name", "base_color", "normal", "orm", "base_color_factor",
                                      "metallic_factor", "roughness_factor", "alpha_mode", "alpha_cutoff", "double_sided"};
        for (const auto& [key, value] : entry.items())
            if (std::find_if(std::begin(kKeys), std::end(kKeys), [&](const char* k) { return key == k; }) == std::end(kKeys))
                fail("material has an unknown field: " + key);
        if (!entry.contains("domain") || !entry.at("domain").is_number_unsigned()) fail("material domain must be a count");
        const auto domain = entry.at("domain").get<std::uint64_t>();
        if (domain >= out.materials.size() || seen[domain]) fail("domains must be 0..n-1, each once");
        seen[domain] = true;
        GlbMaterial& m = out.materials[domain];
        if (!entry.contains("name") || !entry.at("name").is_string() || entry.at("name").get<std::string>().empty())
            fail("material name must be a nonempty string");
        m.name = entry.at("name").get<std::string>();
        const auto number = [&](const char* key, double& target) {
            if (!entry.contains(key)) return;
            if (!entry.at(key).is_number()) fail(std::string(key) + " must be a number");
            target = entry.at(key).get<double>();
        };
        if (entry.contains("base_color_factor")) {
            const Json& f = entry.at("base_color_factor");
            if (!f.is_array() || f.size() != 4) fail("base_color_factor must be 4 numbers");
            for (std::size_t c = 0; c < 4; ++c) {
                if (!f[c].is_number()) fail("base_color_factor must be 4 numbers");
                m.base_color_factor[c] = f[c].get<double>();
            }
        }
        number("metallic_factor", m.metallic_factor);
        number("roughness_factor", m.roughness_factor);
        number("alpha_cutoff", m.alpha_cutoff);
        if (entry.contains("alpha_mode")) {
            const Json& a = entry.at("alpha_mode");
            const std::string mode = a.is_string() ? a.get<std::string>() : "";
            if (mode == "OPAQUE") m.alpha_mode = AlphaMode::opaque;
            else if (mode == "MASK") m.alpha_mode = AlphaMode::mask;
            else if (mode == "BLEND") m.alpha_mode = AlphaMode::blend;
            else fail("alpha_mode must be OPAQUE, MASK or BLEND");
        }
        if (entry.contains("double_sided")) {
            if (!entry.at("double_sided").is_boolean()) fail("double_sided must be a boolean");
            m.double_sided = entry.at("double_sided").get<bool>();
        }
        const std::pair<const char*, TextureRole> roles[] = {
            {"base_color", TextureRole::base_color}, {"normal", TextureRole::normal}, {"orm", TextureRole::orm}};
        for (const auto& [key, role] : roles)
            if (entry.contains(key)) {
                if (!entry.at(key).is_string()) fail(std::string(key) + " must be a path string");
                out.images.push_back({static_cast<std::uint32_t>(domain), role,
                                      image_relative(entry.at(key).get<std::string>(), m.name + " " + key)});
            }
    }
    return out;
}

// The job service snapshots the manifest folder's referenced PNGs with the manifest.
std::optional<SourceTree> manifest_tree(const std::string& source, const std::string& input, const std::string& text) {
    if (source != "manifest") return std::nullopt;
    const std::vector<std::string> parts = path_segments(input);
    std::string root;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) root += (root.empty() ? "" : "/") + parts[i];
    SourceTree tree{root, {}};
    for (const ManifestImage& image : parse_manifest(text).images)
        if (std::find(tree.files.begin(), tree.files.end(), image.path) == tree.files.end()) tree.files.push_back(image.path);
    return tree;
}

std::string role_key(TextureRole role) { return texture_role_name(role); }

struct TextureInputs {
    JsonSource manifest_source;
    MaterialManifest manifest;
    fs::path folder;
    Json images = Json::array();
    std::vector<std::string> image_sha;
    bool normal_bound{};
};

// The manifest and its PNGs, read, validated per role and hashed: one material per mesh domain, and TEXCOORD_0 on the
// mesh when any texture is bound.
TextureInputs load_texture_inputs(const std::map<std::string, fs::path>& sources, const MeshSource& mesh) {
    TextureInputs in;
    in.manifest_source = load_json_source(sources.at("manifest"));
    in.manifest = parse_manifest(in.manifest_source.text);
    MaterialManifest& manifest = in.manifest;
    const std::uint32_t domains =
        *std::max_element(mesh.mesh.material_domain.begin(), mesh.mesh.material_domain.end()) + 1;
    if (manifest.materials.size() != domains)
        throw std::invalid_argument("Material manifest lists " + std::to_string(manifest.materials.size()) +
                                    " materials; the mesh has " + std::to_string(domains) + " material domains");
    in.folder = sources.at("manifest").parent_path();
    const fs::path& folder = in.folder;
    for (const ManifestImage& image : manifest.images) {
        GlbMaterial& m = manifest.materials[image.domain];
        const fs::path file = folder / fs::path(std::u8string(reinterpret_cast<const char8_t*>(image.path.data()), image.path.size()));
        const std::string what = m.name + " " + role_key(image.role) + " '" + image.path + "'";
        if (!fs::is_regular_file(file)) throw std::invalid_argument("Missing image: " + what);
        std::string bytes = read_bytes(file, kMaxPngBytes);
        PngInfo info;
        try {
            info = inspect_png(bytes);
            check_png_role(info, image.role, m.alpha_mode, what);
        } catch (const std::invalid_argument& e) {
            throw std::invalid_argument(std::string("Unsupported image ") + what + ": " + e.what());
        }
        const std::string sha = assembly::sha256_hex(bytes);
        in.images.push_back({{"domain", image.domain}, {"material", m.name}, {"role", role_key(image.role)},
                             {"path", image.path}, {"bytes", bytes.size()}, {"sha256", sha}, {"width", info.width},
                             {"height", info.height}, {"bit_depth", info.bit_depth},
                             {"channels", info.color_type == 6 ? "RGBA" : "RGB"},
                             {"color_space", image.role == TextureRole::base_color ? "sRGB" : "linear"}});
        in.image_sha.push_back(sha);
        if (image.role == TextureRole::base_color) m.base_color_png = std::move(bytes);
        else if (image.role == TextureRole::normal) { m.normal_png = std::move(bytes); in.normal_bound = true; }
        else m.orm_png = std::move(bytes);
    }
    if (!manifest.images.empty() && !mesh.mesh.corner_uv)
        throw std::invalid_argument("Bound textures need a mesh source with TEXCOORD_0");
    return in;
}

// The manifest and every PNG still hash as read.
bool texture_sources_preserved(const std::map<std::string, fs::path>& sources, const TextureInputs& in) {
    bool preserved = assembly::sha256_hex(read_bytes(sources.at("manifest"), kMaxJsonSourceBytes)) ==
                     in.manifest_source.files.at(0).at("sha256").get<std::string>();
    for (std::size_t i = 0; i < in.manifest.images.size(); ++i) {
        const auto& rel = in.manifest.images[i].path;
        const fs::path file = in.folder / fs::path(std::u8string(reinterpret_cast<const char8_t*>(rel.data()), rel.size()));
        preserved = preserved && assembly::sha256_hex(read_bytes(file, kMaxPngBytes)) == in.image_sha[i];
    }
    return preserved;
}

Json bindings_json(const MaterialVerificationReport& v) {
    Json bindings = Json::array();
    for (const MaterialBinding& b : v.bindings)
        bindings.push_back({{"material", b.material}, {"name", b.material_name}, {"role", b.role}, {"texture", b.texture},
                            {"image", b.image}, {"mime_type", b.mime_type}, {"bytes", b.bytes}, {"sha256", b.image_sha256}});
    return bindings;
}

Json materials_json(const std::vector<GlbMaterial>& list) {
    Json materials = Json::array();
    for (const GlbMaterial& m : list)
        materials.push_back({{"name", m.name}, {"alpha_mode", alpha_mode_name(m.alpha_mode)},
                             {"alpha_cutoff", m.alpha_mode == AlphaMode::mask ? Json(m.alpha_cutoff) : Json()},
                             {"double_sided", m.double_sided}, {"base_color_factor", m.base_color_factor},
                             {"metallic_factor", m.metallic_factor}, {"roughness_factor", m.roughness_factor}});
    return materials;
}

Result textured_glb_op(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.textured_glb requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool flat = p.at("flat_normals").get<bool>();
    const bool preserve = p.at("preserve_normals").get<bool>();
    MeshSource mesh = load_mesh_source(sources.at("mesh"));
    const std::string name = asset_name(sources.at("mesh"));
    TextureInputs tex = load_texture_inputs(sources, mesh);
    const JsonSource& manifest_source = tex.manifest_source;
    MaterialManifest& manifest = tex.manifest;
    const Json& images = tex.images;
    const bool normal_bound = tex.normal_bound;
    GlbWriteOptions options;
    const std::string normals = set_normals(options, flat, preserve, mesh.mesh, sources.at("mesh"));
    options.tangents = normal_bound;
    options.mesh_name = "SM_" + name;
    options.materials = manifest.materials;
    options.reload = [](const fs::path& path) { return load_gltf(path).mesh; };
    if (normals == "authored") options.reload_attributes = authored_attributes;
    const std::vector<GlbMaterial> expected = manifest.materials;
    options.reload_materials = [expected](const fs::path& path) { return verify_textured_glb(path, expected); };

    fs::create_directories(out);
    const fs::path glb_path = glb_output(out, options.mesh_name);
    const GlbWriteResult written = write_glb(mesh.mesh, glb_path, options);
    const MaterialVerificationReport& v = *written.material_verification;
    const std::string glb_sha = assembly::sha256_hex(read_bytes(written.output, 0xFFFFFFFFull));

    const bool preserved = texture_sources_preserved(sources, tex);
    const Json bindings = bindings_json(v);
    const Json materials = materials_json(manifest.materials);

    Json report = report_header("export.textured_glb", 1, mesh);
    report["manifest_source_files"] = manifest_source.files;
    report["coordinate_contract"] = {
        {"units", "metres"}, {"source_frame", "gltf_y_up"}, {"file_frame", "glTF right-handed Y-up"},
        {"uv", "TEXCOORD_0 in the glTF top-left convention (v_file = 1 - v); tangents from the bottom-left source UVs"},
        {"textures", "baseColor sRGB; normal (OpenGL +Y) and ORM (occlusion R, roughness G, metallic B) linear; the ORM "
                     "image is bound as metallicRoughnessTexture and occlusionTexture"}};
    report["options"] = {{"flat_normals", flat}, {"normals", normals}};
    report["png_rule"] = "base_color: 8-bit RGB or RGBA (RGBA for MASK/BLEND); normal and orm: RGB, 8- or 16-bit";
    report["materials"] = materials;
    report["images"] = images;
    report["bindings"] = bindings;
    report["sources_preserved"] = preserved;
    report["diagnostics_pass"] = v.ok && preserved && written.round_trip && written.round_trip->ok;
    report["summary"] = {{"name", options.mesh_name}, {"triangles", mesh.mesh.triangles.size()},
                         {"written_vertices", written.layout.vertex_count},
                         {"primitives", written.layout.primitive_domains.size()}, {"materials", manifest.materials.size()},
                         {"images", v.images}, {"textures", v.textures}, {"samplers", v.samplers},
                         {"normals", flat ? "flat" : "smooth (area-weighted)"},
                         {"tangents", normal_bound ? "MikkTSpace" : "none"}, {"bytes", written.bytes}};
    report["verification"] = {{"reader", "pinned cgltf, cgltf_validate"}, {"ok", v.ok},
                              {"geometry_round_trip", written.round_trip && written.round_trip->ok},
                              {"factor_tolerance", 1e-6}, {"mismatches", v.mismatches}};
    report["files"] = {utf8(glb_path.filename())};
    report["glb_sha256"] = glb_sha;
    report["limitations"] = {
        "Static mesh only (export.skinned_glb carries skins); PNG pixels are embedded as given, not decoded, resized, "
        "atlased or converted to KTX2.",
        "PNGs are fully decoded by the pinned spng within fixed size limits before embedding.",
        "NORMAL is computed (smooth or flat), not read from the mesh source; the tangent basis is the pinned MikkTSpace.",
        "Diagnostic subset only; engine import and appearance are judged by the engine check and review."};
    if (written.attribute_round_trip)
        report["verification"]["attributes"] = {{"ok", written.attribute_round_trip->ok},
                                                {"corners", written.attribute_round_trip->corners},
                                                {"max_normal_error", written.attribute_round_trip->max_normal_error},
                                                {"max_tangent_error", written.attribute_round_trip->max_tangent_error}};
    note_normals(report, normals);
    return {std::move(report), {written.output}, v.ok && preserved};
}

// ---- export.skinned_textured_glb ----------------------------------------------------------------------------------

Json skin_verification_json(const SkinRoundTripReport& v) {
    return {{"reader", "pinned cgltf, cgltf_validate"}, {"ok", v.ok}, {"corners", v.corners},
            {"max_uv_error", v.max_uv_error}, {"max_weight_sum_error", v.max_weight_sum_error},
            {"max_bind_error", v.max_bind_error}, {"max_inverse_bind_error", v.max_inverse_bind_error},
            {"max_rest_skin_error_m", v.max_rest_skin_error_m}, {"tolerance", 1e-5}, {"mismatches", v.mismatches}};
}

// One SKM_<name>.glb carrying the skin of export.skinned_glb and the materials of export.textured_glb; write_glb
// publishes it only after both the skinned reimport and the material verification of the same staged file pass.
Result skinned_textured_glb_op(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.skinned_textured_glb requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool z_up = p.at("z_up").get<bool>();
    const bool flat = p.at("flat_normals").get<bool>();
    const bool preserve = p.at("preserve_normals").get<bool>();
    MeshSource mesh = load_mesh_source(sources.at("mesh"));
    const std::string name = asset_name(sources.at("mesh"));
    if (z_up)  // into the skeleton's frame; the writer turns it back to Y-up exactly ((x, -z, y) -> (x, y, z))
        for (Vec3& v : mesh.mesh.positions) v = {v.x, -v.z, v.y};
    const SkinInputs skin = load_skin_inputs(sources, mesh, z_up);
    const TextureInputs tex = load_texture_inputs(sources, mesh);

    GlbWriteOptions options;
    options.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    const std::string normals = set_normals(options, flat, preserve, mesh.mesh, sources.at("mesh"));
    options.tangents = tex.normal_bound;  // a normal map needs the MikkTSpace basis
    options.mesh_name = "SKM_" + name;
    options.skin = GlbSkin{skin.skeleton, skin.weights.weights, "SK_" + name};
    options.reload_skinned = [](const fs::path& path) { return load_skinned_glb(path); };
    options.materials = tex.manifest.materials;
    const std::vector<GlbMaterial> expected = tex.manifest.materials;
    options.reload_materials = [expected](const fs::path& path) { return verify_textured_glb(path, expected); };

    fs::create_directories(out);
    const fs::path glb_path = glb_output(out, options.mesh_name);
    const GlbWriteResult written = write_glb(mesh.mesh, glb_path, options);
    const SkinRoundTripReport& sv = *written.skin_round_trip;
    const MaterialVerificationReport& mv = *written.material_verification;
    const std::string glb_sha = assembly::sha256_hex(read_bytes(written.output, 0xFFFFFFFFull));

    // Sources preserved: the mesh, skeleton, weights, manifest and every PNG still hash as read.
    bool preserved = texture_sources_preserved(sources, tex);
    const std::pair<const char*, const Json*> read_sources[] = {
        {"mesh", &mesh.files}, {"skeleton", &skin.skeleton_source.files}, {"weights", &skin.weights_source.files}};
    for (const auto& [key, files] : read_sources)
        preserved = preserved && assembly::sha256_hex(read_bytes(sources.at(key), 0xFFFFFFFFull)) ==
                                     files->at(0).at("sha256").get<std::string>();
    const bool ok = sv.ok && mv.ok && preserved;

    Json report = report_header("export.skinned_textured_glb", 1, mesh);
    report["skeleton_source_files"] = skin.skeleton_source.files;
    report["weights_source_files"] = skin.weights_source.files;
    report["manifest_source_files"] = tex.manifest_source.files;
    report["coordinate_contract"] = {
        {"units", "metres"},
        {"source_frame", frame_name(z_up)},
        {"file_frame", "glTF right-handed Y-up"},
        {"conversion", z_up ? "Blender Z-up to glTF Y-up by C: (x, y, z) -> (x, z, -y), applied to positions, normals, "
                              "joint binds (B' = C B C^T) and so to joint TRS and inverse binds"
                            : "none: skeleton and mesh already in glTF Y-up"},
        {"uv", "TEXCOORD_0 in the glTF top-left convention (v_file = 1 - v); tangents from the bottom-left source UVs"},
        {"matrices", "inverseBindMatrices float32 column-major; joint nodes hold the local TRS of the bind pose"},
        {"textures", "baseColor sRGB; normal (OpenGL +Y) and ORM (occlusion R, roughness G, metallic B) linear; the ORM "
                     "image is bound as metallicRoughnessTexture and occlusionTexture"}};
    report["options"] = {{"z_up", z_up}, {"flat_normals", flat}, {"normals", normals}};
    report["png_rule"] = "base_color: 8-bit RGB or RGBA (RGBA for MASK/BLEND); normal and orm: RGB, 8- or 16-bit";
    report["materials"] = materials_json(tex.manifest.materials);
    report["images"] = tex.images;
    report["bindings"] = bindings_json(mv);
    report["sources_preserved"] = preserved;
    report["diagnostics_pass"] = ok;
    report["summary"] = {{"name", options.mesh_name}, {"skin", options.skin->skin_name},
                         {"source_vertices", mesh.mesh.positions.size()}, {"triangles", mesh.mesh.triangles.size()},
                         {"written_vertices", written.layout.vertex_count}, {"primitives", written.layout.primitive_domains.size()},
                         {"joints", written.layout.joint_count}, {"influence_sets", written.layout.influence_sets},
                         {"joint_component", sv.joint_component}, {"materials", tex.manifest.materials.size()},
                         {"images", mv.images}, {"textures", mv.textures}, {"samplers", mv.samplers},
                         {"normals", flat ? "flat" : "smooth (area-weighted)"},
                         {"tangents", tex.normal_bound ? "MikkTSpace" : "none"}, {"bytes", written.bytes}};
    report["verification"] = {{"skin", skin_verification_json(sv)},
                              {"materials", {{"reader", "pinned cgltf, cgltf_validate"}, {"ok", mv.ok},
                                             {"factor_tolerance", 1e-6}, {"mismatches", mv.mismatches}}}};
    report["files"] = {utf8(glb_path.filename())};
    report["glb_sha256"] = glb_sha;
    report["limitations"] = {
        "NORMAL is generated (smooth area-weighted or flat), not read from the mesh source, and TANGENT is the pinned "
        "MikkTSpace basis of those generated normals: a normal map baked against the source's authored normals can shade "
        "differently until authored corner normals are carried through export.",
        "The mesh source is an unskinned geometry GLB already in the skeleton's frame; this is not an import of an "
        "existing skinned asset.",
        "PNG pixels are embedded as given, not decoded, resized, atlased or converted to KTX2; PNG checks read the "
        "signature and IHDR only.",
        "No animations, morph targets, sockets or physics asset; joint scale is 1 (rigid binds).",
        "Verification tolerances are absolute (1e-5) and assume an asset of a few metres around the origin.",
        "Diagnostic subset only; engine import, deformation and appearance are judged by rig.rom, the engine check and "
        "review, not by this report."};
    note_normals(report, normals);
    return {std::move(report), {written.output}, ok};
}

Result run_export(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources,
                  const fs::path& output_dir) {
    if (operation == "export.skinned_glb") return skinned_glb_op(p, sources, output_dir);
    if (operation == "export.textured_glb") return textured_glb_op(p, sources, output_dir);
    if (operation == "export.skinned_textured_glb") return skinned_textured_glb_op(p, sources, output_dir);
    throw std::invalid_argument("Not an export operation: " + operation);
}

std::vector<Descriptor> descriptors() {
    return {
        {"export.skinned_glb", 1, {"mesh", "skeleton", "weights"},
         {boolean_parameter("z_up", "--z-up",
                            "Skeleton and weights are in Blender Z-up: convert to glTF Y-up (positions, normals, binds)"),
          boolean_parameter("tangents", "--tangents", "Write MikkTSpace TANGENT (needs TEXCOORD_0)"),
          boolean_parameter("flat_normals", "--flat-normals", "Write per-face normals instead of smooth area-weighted ones"),
          boolean_parameter("preserve_normals", "--preserve-normals",
                            "Write the mesh source's authored per-corner NORMAL (node transforms by the inverse-transpose), "
                            "verified exactly; refuses a source without normals")},
         {"export", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
         "Skinned GLB SKM_<name>.glb (name: the mesh source's first mesh node) from a static mesh, a "
         "uzasset.skeleton/1 skeleton and uzasset.skin-weights/1 weights: JOINTS/WEIGHTS, skin SK_<name>, inverse "
         "binds, joint hierarchy, verified by reimport before publishing",
         {"glb", "json", "json"}},
        {"export.textured_glb", 1, {"mesh", "manifest"},
         {boolean_parameter("flat_normals", "--flat-normals", "Write per-face normals instead of smooth area-weighted ones"),
          boolean_parameter("preserve_normals", "--preserve-normals",
                            "Write the mesh source's authored per-corner NORMAL (node transforms by the inverse-transpose), "
                            "verified exactly; refuses a source without normals")},
         {"export", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
         "Textured static GLB SM_<name>.glb (name: the mesh source's first mesh node) with one PBR material per domain "
         "from a uzasset.material-manifest/1 document: embedded PNG baseColor (sRGB), normal and ORM (linear; also the "
         "occlusion texture), factors, alpha mode and double-sided; images validated and hashed, verified by reimport "
         "(bindings and image hashes) before publishing",
         {"glb", "json"}, &manifest_tree},
        {"export.skinned_textured_glb", 1, {"mesh", "skeleton", "weights", "manifest"},
         {boolean_parameter("z_up", "--z-up",
                            "Skeleton and weights are in Blender Z-up: convert to glTF Y-up (positions, normals, binds)"),
          boolean_parameter("flat_normals", "--flat-normals", "Write per-face normals instead of smooth area-weighted ones"),
          boolean_parameter("preserve_normals", "--preserve-normals",
                            "Write the mesh source's authored per-corner NORMAL (node transforms by the inverse-transpose), "
                            "verified exactly; refuses a source without normals")},
         {"export", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
         "Skinned and textured GLB SKM_<name>.glb (name: the mesh source's first mesh node) from a static mesh, a "
         "uzasset.skeleton/1 skeleton, uzasset.skin-weights/1 weights and a uzasset.material-manifest/1 document: skin "
         "SK_<name> with inverse binds and one PBR material per domain with embedded PNGs (TANGENT with a normal map), "
         "published only after both the skinned reimport and the material verification pass",
         {"glb", "json", "json", "json"}, &manifest_tree},
    };
}

} // namespace

Family export_family() { return {descriptors(), &run_export}; }

} // namespace uzasset::ops
