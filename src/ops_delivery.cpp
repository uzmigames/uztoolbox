// Delivery operation family: delivery.consolidate reads a uzasset.delivery-manifest/1 document (its pieces' meshes,
// uzasset.skin-weights/1 weights, inline materials with PNGs, the uzasset.skeleton/1 skeleton, sockets, collision parts,
// LOD ratios and delivery texture sizes) and writes the derived creature delivery through delivery.hpp: SKM_<name>.glb
// (one combined skinned mesh, merged material sections, sockets), SKM_<name>_LOD<n>.glb, UCX_SKM_<name>_<NN>.glb and
// SKM_<name>.lineage.json. Every GLB is published only after its reimport verification; the sources are only read.
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/delivery.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_skin_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/rig.hpp"

#include <cgltf.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace uzasset::ops {
namespace {

// A cooked file name as the receipt gives it: one plain relative name, no drive, parent or NUL.
bool plain_relative_file(const std::string& path) {
    return !path.empty() && path.find("..") == std::string::npos && path.find(':') == std::string::npos && path.front() != '/' &&
           path.front() != '\\' && path.find('\0') == std::string::npos;
}

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr const char* kManifestSchema = "uzasset.delivery-manifest/1";
constexpr std::uint64_t kMaxJsonBytes = 64ull << 20;
constexpr std::uint64_t kMaxPngBytes = 256ull << 20;
constexpr std::uint64_t kMaxMeshBytes = 1ull << 30;

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string read_bytes(const fs::path& path, std::uint64_t limit) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::invalid_argument("Cannot open: " + utf8(path));
    const auto size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > limit)
        throw std::invalid_argument("File must be 1 byte to " + std::to_string(limit >> 20) + " MiB: " + utf8(path));
    std::string text(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(text.data(), size)) throw std::runtime_error("Cannot read: " + utf8(path));
    return text;
}

Json file_record(const std::string& relative, const std::string& bytes) {
    return {{"path", relative}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}};
}

bool valid_name(const std::string& s) {
    return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-';
    });
}

// A manifest path: relative, '/'-separated after reading '\' as '/', no '..', drive, stream or empty name, with one
// of the given extensions (any case). Throws SourceTreeEscape for a path that leaves the manifest folder.
std::string relative_path(const std::string& value, const std::string& what, std::initializer_list<const char*> extensions) {
    std::string s = value;
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.empty() || s.front() == '/' || s.find(':') != std::string::npos || s.find('\0') != std::string::npos)
        throw SourceTreeEscape(what + " '" + value + "' is absolute, empty or names a drive or stream");
    std::string out, part;
    auto flush = [&] {
        if (part == "..") throw SourceTreeEscape(what + " '" + value + "' has a '..' segment");
        if (!part.empty() && part != ".") out += (out.empty() ? "" : "/") + part;
        part.clear();
    };
    for (const char c : s) {
        if (c == '/') flush();
        else part.push_back(c);
    }
    flush();
    if (out.empty()) throw SourceTreeEscape(what + " '" + value + "' names no file");
    std::string lower = out;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](char c) { return char(std::tolower(static_cast<unsigned char>(c))); });
    for (const char* ext : extensions) {
        const std::string e = ext;
        if (lower.size() > e.size() && lower.compare(lower.size() - e.size(), e.size(), e) == 0) return out;
    }
    throw std::invalid_argument(what + " '" + value + "' has an unexpected file type");
}

rig::Mat4 matrix16(const Json& value, const std::string& what) {
    if (!value.is_array() || value.size() != 16) throw std::invalid_argument(what + " must be 16 numbers (row-major)");
    rig::Mat4 m{};
    for (std::size_t i = 0; i < 16; ++i) {
        if (!value[i].is_number()) throw std::invalid_argument(what + " must be 16 numbers (row-major)");
        m[i] = value[i].get<double>();
    }
    return m;
}

struct ImageRef {
    std::uint32_t domain{};
    TextureRole role{};
    std::string path;
};

struct PieceEntry {
    std::string name, mesh, weights;
    rig::Mat4 placement{rig::kIdentity};
    std::vector<GlbMaterial> materials;
    std::vector<ImageRef> images;
};

struct AtlasDecl {
    std::string name;
    std::vector<std::string> materials;  // combined section names
    double min_border_texels{4.0};
};

struct Manifest {
    std::string name, skeleton;
    bool z_up{}, preserve_normals{};
    std::vector<PieceEntry> pieces;
    std::vector<delivery::Socket> sockets;
    std::vector<delivery::CollisionPart> collision;
    std::vector<double> lod_ratios{1.0};
    delivery::TextureDelivery textures;
    std::vector<AtlasDecl> atlas;
};

void known_keys(const Json& object, std::initializer_list<const char*> keys, const std::string& what) {
    for (const auto& [key, value] : object.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return key == k; }))
            throw std::invalid_argument(what + " has an unknown field: " + key);
}

GlbMaterial parse_material(const Json& entry, std::uint32_t& domain, std::vector<ImageRef>& images, const std::string& what) {
    if (!entry.is_object()) throw std::invalid_argument(what + " materials must be objects");
    known_keys(entry, {"domain", "name", "base_color", "normal", "orm", "base_color_factor", "metallic_factor",
                       "roughness_factor", "alpha_mode", "alpha_cutoff", "double_sided"}, what + " material");
    if (!entry.contains("domain") || !entry.at("domain").is_number_unsigned()) throw std::invalid_argument(what + " material domain must be a count");
    domain = static_cast<std::uint32_t>(std::min<std::uint64_t>(entry.at("domain").get<std::uint64_t>(), 0xffffffffu));
    GlbMaterial m;
    if (!entry.contains("name") || !entry.at("name").is_string() || entry.at("name").get<std::string>().empty())
        throw std::invalid_argument(what + " material name must be a nonempty string");
    m.name = entry.at("name").get<std::string>();
    auto number = [&](const char* key, double& target) {
        if (!entry.contains(key)) return;
        if (!entry.at(key).is_number()) throw std::invalid_argument(what + " " + key + " must be a number");
        target = entry.at(key).get<double>();
    };
    if (entry.contains("base_color_factor")) {
        const Json& f = entry.at("base_color_factor");
        if (!f.is_array() || f.size() != 4) throw std::invalid_argument(what + " base_color_factor must be 4 numbers");
        for (std::size_t c = 0; c < 4; ++c) {
            if (!f[c].is_number()) throw std::invalid_argument(what + " base_color_factor must be 4 numbers");
            m.base_color_factor[c] = f[c].get<double>();
        }
    }
    number("metallic_factor", m.metallic_factor);
    number("roughness_factor", m.roughness_factor);
    number("alpha_cutoff", m.alpha_cutoff);
    if (entry.contains("alpha_mode")) {
        const std::string mode = entry.at("alpha_mode").is_string() ? entry.at("alpha_mode").get<std::string>() : "";
        if (mode == "OPAQUE") m.alpha_mode = AlphaMode::opaque;
        else if (mode == "MASK") m.alpha_mode = AlphaMode::mask;
        else if (mode == "BLEND") m.alpha_mode = AlphaMode::blend;
        else throw std::invalid_argument(what + " alpha_mode must be OPAQUE, MASK or BLEND");
    }
    if (entry.contains("double_sided")) {
        if (!entry.at("double_sided").is_boolean()) throw std::invalid_argument(what + " double_sided must be a boolean");
        m.double_sided = entry.at("double_sided").get<bool>();
    }
    const std::pair<const char*, TextureRole> roles[] = {
        {"base_color", TextureRole::base_color}, {"normal", TextureRole::normal}, {"orm", TextureRole::orm}};
    for (const auto& [key, role] : roles)
        if (entry.contains(key)) {
            if (!entry.at(key).is_string()) throw std::invalid_argument(what + " " + key + " must be a path string");
            images.push_back({domain, role, relative_path(entry.at(key).get<std::string>(), what + " " + m.name + " " + key, {".png"})});
        }
    return m;
}

// uzasset.delivery-manifest/1:
// {"schema": "uzasset.delivery-manifest/1", "name": "Horse", "z_up": true, "preserve_normals": false,
//  "skeleton": "skeleton.json",
//  "pieces": [{"name": "body", "mesh": "body.glb", "weights": "body.weights.json", "placement": [16 numbers],
//              "materials": [{"domain": 0, "name": "MI_Body", "base_color": "T_Body_BC.png", ...}]}],
//  "sockets": [{"name": "hand_r_grip", "bone": "hand_r", "transform": [16 numbers]}],
//  "collision": [{"name": "torso", "pieces": ["body"], "bone": "spine"}],
//  "lod_ratios": [1.0, 0.5, 0.25],
//  "textures": {"max_side": 2048, "normal_bit_depth": 8, "orm_bit_depth": 8},
//  "atlas": [{"name": "MI_Creature", "materials": ["MI_Body", "MI_Staff"], "min_border_texels": 4}]}
// Paths are relative to the manifest folder; matrices are row-major in the skeleton's frame. Materials follow the
// uzasset.material-manifest/1 entry format, inline so the job service can snapshot every referenced file.
Manifest parse_manifest(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::exception& e) {
        throw std::invalid_argument(std::string("Delivery manifest parse error: ") + e.what());
    }
    const std::string what = "Delivery manifest";
    if (!doc.is_object() || doc.value("schema", std::string{}) != kManifestSchema)
        throw std::invalid_argument(what + " schema must be " + kManifestSchema);
    known_keys(doc, {"schema", "name", "z_up", "preserve_normals", "skeleton", "pieces", "sockets", "collision",
                     "lod_ratios", "textures", "atlas"}, what);
    Manifest m;
    try {
        m.name = doc.at("name").get<std::string>();
        m.skeleton = relative_path(doc.at("skeleton").get<std::string>(), "skeleton", {".json"});
        m.z_up = doc.value("z_up", false);
        m.preserve_normals = doc.value("preserve_normals", false);
        if (!doc.at("pieces").is_array() || doc.at("pieces").empty()) throw std::invalid_argument(what + " needs pieces");
        for (const Json& p : doc.at("pieces")) {
            known_keys(p, {"name", "mesh", "weights", "placement", "materials"}, what + " piece");
            PieceEntry piece;
            piece.name = p.at("name").get<std::string>();
            const std::string pw = "piece " + piece.name;
            piece.mesh = relative_path(p.at("mesh").get<std::string>(), pw + " mesh", {".glb", ".gltf"});
            piece.weights = relative_path(p.at("weights").get<std::string>(), pw + " weights", {".json"});
            if (p.contains("placement")) piece.placement = matrix16(p.at("placement"), pw + " placement");
            if (!p.at("materials").is_array() || p.at("materials").empty())
                throw std::invalid_argument(pw + " needs a nonempty materials array");
            piece.materials.resize(p.at("materials").size());
            std::vector<bool> seen(piece.materials.size());
            for (const Json& entry : p.at("materials")) {
                std::uint32_t domain = 0;
                auto material = parse_material(entry, domain, piece.images, pw);
                if (domain >= piece.materials.size() || seen[domain])
                    throw std::invalid_argument(pw + " material domains must be 0..n-1, each once");
                seen[domain] = true;
                piece.materials[domain] = std::move(material);
            }
            m.pieces.push_back(std::move(piece));
        }
        if (doc.contains("sockets"))
            for (const Json& s : doc.at("sockets")) {
                known_keys(s, {"name", "bone", "transform"}, what + " socket");
                m.sockets.push_back({s.at("name").get<std::string>(), s.at("bone").get<std::string>(),
                                     matrix16(s.at("transform"), "socket transform")});
            }
        if (doc.contains("collision"))
            for (const Json& c : doc.at("collision")) {
                known_keys(c, {"name", "pieces", "bone"}, what + " collision part");
                m.collision.push_back({c.at("name").get<std::string>(), c.at("pieces").get<std::vector<std::string>>(),
                                       c.at("bone").get<std::string>()});
            }
        if (doc.contains("lod_ratios")) m.lod_ratios = doc.at("lod_ratios").get<std::vector<double>>();
        if (doc.contains("textures")) {
            const Json& t = doc.at("textures");
            known_keys(t, {"max_side", "normal_bit_depth", "orm_bit_depth"}, what + " textures");
            m.textures.max_side = t.value("max_side", m.textures.max_side);
            m.textures.normal_bit_depth = t.value("normal_bit_depth", m.textures.normal_bit_depth);
            m.textures.orm_bit_depth = t.value("orm_bit_depth", m.textures.orm_bit_depth);
        }
        if (doc.contains("atlas"))
            for (const Json& a : doc.at("atlas")) {
                known_keys(a, {"name", "materials", "min_border_texels"}, what + " atlas group");
                AtlasDecl decl;
                decl.name = a.at("name").get<std::string>();
                decl.materials = a.at("materials").get<std::vector<std::string>>();
                decl.min_border_texels = a.value("min_border_texels", decl.min_border_texels);
                m.atlas.push_back(std::move(decl));
            }
    } catch (const Json::exception& e) {
        throw std::invalid_argument(what + " field error: " + e.what());
    }
    if (!valid_name(m.name)) throw std::invalid_argument(what + " name must be [A-Za-z0-9_.-], 1..128 characters");
    if (m.lod_ratios.empty() || m.lod_ratios.front() != 1.0)
        throw std::invalid_argument(what + " lod_ratios must start at 1.0 (LOD0 is the combined mesh)");
    for (std::size_t i = 1; i < m.lod_ratios.size(); ++i)
        if (!(m.lod_ratios[i] > 0.0 && m.lod_ratios[i] < m.lod_ratios[i - 1]))
            throw std::invalid_argument(what + " lod_ratios must decrease strictly within (0, 1]");
    if (m.lod_ratios.size() > 8) throw std::invalid_argument(what + " lists at most 8 LODs");
    return m;
}

// The job service snapshots every file the manifest references, relative to its folder.
std::optional<SourceTree> manifest_tree(const std::string& source, const std::string& input, const std::string& text) {
    if (source != "manifest") return std::nullopt;
    const auto slash = input.rfind('/');
    SourceTree tree{slash == std::string::npos ? std::string() : input.substr(0, slash), {}};
    const Manifest m = parse_manifest(text);
    auto add = [&](const std::string& path) {
        if (std::find(tree.files.begin(), tree.files.end(), path) == tree.files.end()) tree.files.push_back(path);
    };
    add(m.skeleton);
    for (const auto& piece : m.pieces) {
        add(piece.mesh);
        add(piece.weights);
        for (const auto& image : piece.images) add(image.path);
    }
    return tree;
}

// The uzasset.skin-weights/1 document written by rig.weights (rig::parse_weights_document), bound to its mesh file hash
// and frame.
rig::VertexWeights parse_weights(const std::string& text, const rig::Skeleton& skeleton, const std::string& mesh_sha,
                                 const char* frame, std::size_t vertices, const std::string& what) {
    rig::WeightsDocument doc;
    try {
        doc = rig::parse_weights_document(text, skeleton);
    } catch (const std::invalid_argument& e) {
        throw std::invalid_argument(what + ": " + e.what());
    }
    auto fail = [&](const std::string& m) { throw std::invalid_argument(what + " weights " + m); };
    if (doc.mesh_sha256 != mesh_sha) fail("belong to another mesh (mesh_sha256 differs)");
    if (doc.mesh_frame != frame) fail(std::string("were computed in another frame; expected ") + frame);
    if (doc.weights.size() != vertices)
        fail("list " + std::to_string(doc.weights.size()) + " vertices; the mesh has " + std::to_string(vertices));
    return std::move(doc.weights);
}

// Area-weighted average of the face normals around each welded position, per corner (zero sums are rejected by the
// writer).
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
        for (std::size_t k = 0; k < 3; ++k) out[t][k] = sum[mesh.triangles[t][k]];
    return out;
}

Json skin_json(const SkinRoundTripReport& v) {
    return {{"ok", v.ok}, {"corners", v.corners}, {"max_uv_error", v.max_uv_error},
            {"max_weight_sum_error", v.max_weight_sum_error}, {"max_bind_error", v.max_bind_error},
            {"max_inverse_bind_error", v.max_inverse_bind_error}, {"max_rest_skin_error_m", v.max_rest_skin_error_m},
            {"joint_component", v.joint_component}, {"mismatches", v.mismatches}};
}

Json delivery_json(const delivery::DeliveryWriteResult& r) {
    Json sockets = Json::array();
    for (const auto& s : r.sockets)
        sockets.push_back({{"name", s.name}, {"bone", s.bone}, {"node", s.node}, {"max_world_error", s.max_world_error}});
    return {{"file", utf8(r.output.filename())}, {"bytes", r.bytes}, {"sha256", assembly::sha256_hex(read_bytes(r.output, 1ull << 31))},
            {"written_vertices", r.layout.vertex_count}, {"primitives", r.layout.primitive_domains.size()},
            {"skin", skin_json(r.skin)}, {"materials_ok", r.materials.ok}, {"images", r.materials.images},
            {"sockets", sockets}};
}

Result consolidate_op(const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("delivery.consolidate requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path manifest_path = sources.at("manifest");
    const std::string manifest_text = read_bytes(manifest_path, kMaxJsonBytes);
    const Manifest manifest = parse_manifest(manifest_text);
    const fs::path folder = manifest_path.parent_path();
    const char* frame = manifest.z_up ? "blender_z_up" : "gltf_y_up";

    // source_files names the manifest alone (the job service binds it to the snapshot hash); every file it references
    // is listed in tree_files, relative to the manifest folder.
    const Json manifest_record = Json::array({file_record(utf8(manifest_path), manifest_text)});
    Json files = Json::array();
    const std::string skeleton_text = read_bytes(folder / from_utf8(manifest.skeleton), kMaxJsonBytes);
    files.push_back(file_record(manifest.skeleton, skeleton_text));
    const rig::Skeleton skeleton = rig::skeleton_from_json(skeleton_text);

    std::vector<delivery::Piece> pieces;
    std::vector<std::string> limitations;
    for (const auto& entry : manifest.pieces) {
        const std::string what = "piece " + entry.name;
        const fs::path mesh_path = folder / from_utf8(entry.mesh);
        MeshSource mesh = load_mesh_source(mesh_path);
        if (mesh.files.size() != 1)
            throw std::invalid_argument(what + " mesh must be self-contained (GLB or embedded buffers): weights bind its hash");
        const std::string mesh_sha = mesh.files.at(0).at("sha256").get<std::string>();
        files.push_back({{"path", entry.mesh}, {"bytes", mesh.files.at(0).at("bytes")}, {"sha256", mesh_sha}});
        for (const auto& l : mesh.limitations) limitations.push_back(entry.name + ": " + l);
        delivery::Piece piece;
        piece.name = entry.name;
        piece.source_sha256 = mesh_sha;
        piece.mesh = std::move(mesh.mesh);
        if (manifest.preserve_normals) {
            auto rich = load_gltf_with_normals(mesh_path);
            if (rich.corner_normals.size() != piece.mesh.triangles.size())
                throw std::invalid_argument(what + " authored normals do not cover its triangles");
            piece.corner_normals = std::move(rich.corner_normals);
        }
        if (manifest.z_up) {  // into the skeleton's Blender frame; the writer turns it back to Y-up exactly
            for (Vec3& v : piece.mesh.positions) v = {v.x, -v.z, v.y};
            if (piece.corner_normals)
                for (auto& corners : *piece.corner_normals)
                    for (Vec3& n : corners) n = {n.x, -n.z, n.y};
        }
        if (!piece.corner_normals) piece.corner_normals = smooth_corner_normals(piece.mesh);
        piece.placement = entry.placement;
        piece.skeleton = skeleton;
        const std::string weights_text = read_bytes(folder / from_utf8(entry.weights), kMaxJsonBytes);
        files.push_back(file_record(entry.weights, weights_text));
        piece.weights = parse_weights(weights_text, skeleton, mesh_sha, frame, piece.mesh.positions.size(), what);
        piece.materials = entry.materials;
        for (const auto& image : entry.images) {
            const fs::path file = folder / from_utf8(image.path);
            if (!fs::is_regular_file(file)) throw std::invalid_argument(what + " missing image '" + image.path + "'");
            std::string bytes = read_bytes(file, kMaxPngBytes);
            GlbMaterial& material = piece.materials[image.domain];
            const std::string label = what + " " + material.name + " " + texture_role_name(image.role);
            check_png_role(inspect_png(bytes), image.role, material.alpha_mode, label);
            files.push_back(file_record(image.path, bytes));
            if (image.role == TextureRole::base_color) material.base_color_png = std::move(bytes);
            else if (image.role == TextureRole::normal) material.normal_png = std::move(bytes);
            else material.orm_png = std::move(bytes);
        }
        pieces.push_back(std::move(piece));
    }

    const auto combined = delivery::consolidate(pieces, skeleton);
    std::vector<GlbMaterial> materials;
    Json material_report = Json::array();
    for (std::size_t i = 0; i < combined.materials.size(); ++i) {
        materials.push_back(delivery::deliver_material(combined.materials[i], manifest.textures));
        Json roles = Json::object();
        const std::pair<const char*, const std::string*> bound[] = {{"base_color", &materials.back().base_color_png},
                                                                    {"normal", &materials.back().normal_png},
                                                                    {"orm", &materials.back().orm_png}};
        for (const auto& [role, png] : bound)
            if (!png->empty()) {
                const auto info = inspect_png(*png);
                roles[role] = {{"width", info.width}, {"height", info.height}, {"bit_depth", info.bit_depth},
                               {"sha256", assembly::sha256_hex(*png)}};
            }
        material_report.push_back({{"name", materials.back().name},
                                   {"alpha_mode", alpha_mode_name(materials.back().alpha_mode)},
                                   {"double_sided", materials.back().double_sided},
                                   {"descriptor_sha256", combined.material_lineage[i].descriptor_sha256},
                                   {"sources", combined.material_lineage[i].sources},
                                   {"delivery_textures", roles}});
    }

    const std::string skm = "SKM_" + manifest.name;
    delivery::DeliveryWriteOptions options;
    options.basis = manifest.z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    options.preserve_normals = true;  // the combined corner normals: authored or smooth per piece
    options.tangents = combined.mesh.corner_uv.has_value();
    options.mesh_name = skm;
    options.sockets = manifest.sockets;
    options.reload_skinned = [](const fs::path& p) { return load_skinned_glb(p); };
    options.verify_materials = [](const fs::path& p, const std::vector<GlbMaterial>& m) { return verify_textured_glb(p, m); };

    // Declared atlas groups, by combined section name, packed at the delivery texture size. Groups may set different
    // borders, so each group is packed by its own call, in declaration order.
    using Normals = std::optional<std::vector<std::array<Vec3, 3>>>;
    IndexedMesh delivered_mesh = combined.mesh;
    Normals delivered_normals = combined.corner_normals;
    std::vector<GlbMaterial> delivered_materials = materials;
    Json atlas_report = Json::array();
    auto apply_atlas = [&](IndexedMesh mesh, Normals normals, std::vector<GlbMaterial> current, Json* record) {
        for (const auto& decl : manifest.atlas) {
            delivery::AtlasGroup group{decl.name, {}};
            for (const auto& name : decl.materials) {
                const auto it = std::find_if(current.begin(), current.end(), [&](const GlbMaterial& m) { return m.name == name; });
                if (it == current.end()) throw std::invalid_argument("atlas group " + decl.name + " names no section " + name);
                group.members.push_back(static_cast<std::uint32_t>(it - current.begin()));
            }
            delivery::AtlasOptions atlas_options;
            atlas_options.min_border_texels = decl.min_border_texels;
            auto packed = delivery::atlas_sections(mesh, normals, current, {group}, atlas_options);
            if (record) {
                Json placements = Json::array();
                for (const auto& p : packed.placements)
                    placements.push_back({{"material", current[p.source_material].name}, {"tile", {p.tile_x, p.tile_y}},
                                          {"grid", {p.columns, p.rows}}, {"min_border_texels", p.min_border_texels}});
                record->push_back({{"name", decl.name}, {"placements", placements}});
            }
            mesh = std::move(packed.mesh);
            normals = std::move(packed.corner_normals);
            current = std::move(packed.materials);
        }
        return std::make_tuple(std::move(mesh), std::move(normals), std::move(current));
    };
    if (!manifest.atlas.empty())
        std::tie(delivered_mesh, delivered_normals, delivered_materials) =
            apply_atlas(combined.mesh, combined.corner_normals, materials, &atlas_report);

    fs::create_directories(out);
    std::vector<fs::path> outputs;
    bool ok = true;
    const auto main = delivery::write_skinned_delivery(delivered_mesh, skeleton, combined.weights, delivered_normals,
                                                       delivered_materials, out / from_utf8(skm + ".glb"), options);
    outputs.push_back(main.output);
    ok = ok && main.skin.ok && main.materials.ok;

    Json lods = Json::array();
    if (manifest.lod_ratios.size() > 1) {
        LodOptions lod_options;
        lod_options.ratios = manifest.lod_ratios;
        const auto chain = delivery::skinned_lods(combined, lod_options);
        for (std::size_t i = 1; i < chain.size(); ++i) {
            const auto& lod = chain[i];
            IndexedMesh lod_mesh = lod.mesh;
            std::vector<GlbMaterial> lod_materials = materials;
            Normals lod_normals = smooth_corner_normals(lod.mesh);
            if (!manifest.atlas.empty())
                std::tie(lod_mesh, lod_normals, lod_materials) = apply_atlas(lod.mesh, lod_normals, materials, nullptr);
            const auto written = delivery::write_skinned_delivery(
                lod_mesh, skeleton, lod.weights, lod_normals, lod_materials,
                out / from_utf8(skm + "_LOD" + std::to_string(i) + ".glb"), options);
            outputs.push_back(written.output);
            ok = ok && written.skin.ok && written.materials.ok;
            Json entry = delivery_json(written);
            entry["lod"] = i;
            entry["ratio"] = lod.ratio;
            entry["triangles"] = lod.mesh.triangles.size();
            entry["target_met"] = lod.target_met;
            entry["distance_to_lod0_m"] = {{"max", lod.error.max_m}, {"p95", lod.error.p95_m}};
            lods.push_back(std::move(entry));
        }
    }

    Json collision = Json::array();
    const auto shapes = delivery::collision_boxes(combined, skeleton, manifest.collision, skm);
    for (const auto& shape : shapes) {
        const auto written = delivery::write_collision(shape, out / from_utf8(shape.mesh_name + ".glb"), options.basis,
                                                       [](const fs::path& p) { return load_gltf(p).mesh; });
        outputs.push_back(written.output);
        ok = ok && written.round_trip && written.round_trip->ok;
        collision.push_back({{"part", shape.name}, {"file", utf8(written.output.filename())}, {"mesh", shape.mesh_name},
                             {"bone", shape.bone},
                             {"box_min", {shape.box.min.x, shape.box.min.y, shape.box.min.z}},
                             {"box_max", {shape.box.max.x, shape.box.max.y, shape.box.max.z}},
                             {"sha256", assembly::sha256_hex(read_bytes(written.output, 1ull << 31))}});
    }

    const fs::path lineage_path = out / from_utf8(skm + ".lineage.json");
    {
        std::ofstream lineage(lineage_path, std::ios::binary);
        lineage << delivery::lineage_json(combined).dump(2) << '\n';
        if (!lineage) throw std::runtime_error("Cannot write " + utf8(lineage_path));
    }
    outputs.push_back(lineage_path);

    Json report = {{"schema_version", 1}, {"operation", "delivery.consolidate"}, {"operation_version", 1},
                   {"tool_version", "0.1.0"}, {"source_files", manifest_record}, {"tree_files", files}};
    report["coordinate_contract"] = {
        {"units", "metres"}, {"source_frame", frame}, {"file_frame", "glTF right-handed Y-up"},
        {"conversion", manifest.z_up ? "Blender Z-up to glTF Y-up by C: (x, y, z) -> (x, z, -y) on positions, normals, "
                                       "binds and sockets (M' = C M C^T)"
                                     : "none"},
        {"uv", kUdimUvContract}};
    report["diagnostics_pass"] = ok;
    Json piece_report = Json::array();
    for (const auto& p : combined.pieces)
        piece_report.push_back({{"name", p.name}, {"source_sha256", p.source_sha256}, {"content_sha256", p.content_sha256},
                                {"first_triangle", p.first_triangle}, {"triangles", p.triangles},
                                {"first_position", p.first_position}, {"positions", p.positions},
                                {"material_map", p.material_map}});
    report["summary"] = {{"name", skm}, {"pieces", piece_report}, {"triangles", combined.mesh.triangles.size()},
                         {"positions", combined.mesh.positions.size()}, {"materials", material_report},
                         {"lineage_sha256", combined.lineage_sha256}, {"skeleton_sha256", combined.skeleton_sha256}};
    report["delivery"] = delivery_json(main);
    report["lods"] = lods;
    report["collision"] = collision;
    report["atlas"] = atlas_report;
    Json names = Json::array();
    for (const auto& o : outputs) names.push_back(utf8(o.filename()));
    report["files"] = names;
    limitations.insert(limitations.end(), {
        "Derived delivery: the pieces are read only; the lineage file records each piece's content hash and "
        "delivery::check_lineage reports a stale derivative after any piece, order or skeleton change.",
        "Pieces are appended, never welded; material sections merge only on equal descriptors (factors, alpha, "
        "double-sided and PNG SHA-256). A declared atlas packs compatible sections texel for texel into a grid; "
        "undeclared sections keep their own textures.",
        "Collision is one axis-aligned box per declared part (UCX_ naming of Unreal static meshes); no convex hull. "
        "For a skeletal mesh the engine's physics asset is authored from these boxes and their bones.",
        "LODs are separate files with smooth area-weighted normals; LOD0 keeps the combined normals.",
        "No FBX, UzEngine cook, animations, morph targets or physics asset; engine import and appearance are not "
        "checked by this report."});
    report["limitations"] = limitations;
    return {std::move(report), outputs, ok};
}

// ---- delivery.cook_uzengine ----------------------------------------------------------------------------------------
// The UzEngine set of one delivery file (panel decision 2026-11-02, Q2 A and Q3 A): `<name>.uzmesh` (UZMS v2, the
// runtime vertex layout, one submesh per material section, converted to the engine's cook space) with `<SK_name>.uzskel`
// for a skinned file, and per material section `<material>_{albedo,normal,orm,emissive}.uztexture` + `<material>.uzmat`
// cooked by UzPainter's `cook-uzengine` from the PNGs embedded in the delivery file (the emissive is the material's
// emissiveTexture at factor 1, or UzPainter's black when the material emits nothing; the height and its depth in centimetres
// of a material with extras.relief become `<material>_height.uztexture` and the `relief` of the .uzmat). Everything is verified before the
// report says so: the mesh and skeleton by this toolbox's validating readers, the textures by the cook receipt and the
// UZTX header rules, the engine headers by their pinned hashes when an engine tree is given. An engine load is not
// performed and is reported as the open gate.

constexpr const char* kCookSchema = "uzasset.uzengine-cook/1";

struct CookConfig {
    fs::path uzpainter_exe;
    std::optional<fs::path> engine_dir;
    std::string skeleton_name;   // default: SK_<name> for SKM_<name>
    int timeout_s{300};
    bool textures{true};
};

// {"schema": "uzasset.uzengine-cook/1", "uzpainter_exe": "E:/.../UzPainter.exe", "engine_dir": "E:/UzmiGames/UzEngine/runtime" (optional),
//  "skeleton_name": "SK_Name" (optional), "timeout_s": 300, "textures": true}
CookConfig parse_cook_config(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::exception& e) {
        throw std::invalid_argument(std::string("Cook document parse error: ") + e.what());
    }
    const std::string what = "Cook document";
    if (!doc.is_object() || doc.value("schema", std::string{}) != kCookSchema) throw std::invalid_argument(what + " schema must be " + kCookSchema);
    known_keys(doc, {"schema", "uzpainter_exe", "engine_dir", "skeleton_name", "timeout_s", "textures"}, what);
    CookConfig c;
    c.textures = doc.value("textures", true);
    if (c.textures) {
        if (!doc.contains("uzpainter_exe") || !doc.at("uzpainter_exe").is_string() || doc.at("uzpainter_exe").get<std::string>().empty())
            throw std::invalid_argument(what + " needs uzpainter_exe (the UzPainter.exe that cooks the textures) or textures: false");
        c.uzpainter_exe = from_utf8(doc.at("uzpainter_exe").get<std::string>());
    }
    if (doc.contains("engine_dir")) {
        if (!doc.at("engine_dir").is_string()) throw std::invalid_argument(what + " engine_dir must be a path string");
        c.engine_dir = from_utf8(doc.at("engine_dir").get<std::string>());
    }
    if (doc.contains("skeleton_name")) {
        c.skeleton_name = doc.at("skeleton_name").is_string() ? doc.at("skeleton_name").get<std::string>() : "";
        if (!valid_name(c.skeleton_name)) throw std::invalid_argument(what + " skeleton_name must be [A-Za-z0-9_.-], 1..128 characters");
    }
    if (doc.contains("timeout_s")) {
        if (!doc.at("timeout_s").is_number_integer() || doc.at("timeout_s").get<int>() < 1 || doc.at("timeout_s").get<int>() > 3600)
            throw std::invalid_argument(what + " timeout_s must be 1..3600");
        c.timeout_s = doc.at("timeout_s").get<int>();
    }
    return c;
}

// The materials of a delivery GLB and the PNG bytes it embeds, read with the pinned cgltf (the same binding walk as
// verify_textured_glb: material -> texture -> image -> bufferView of mimeType image/png).
struct DeliveryMaterial {
    std::string name;
    std::string alpha_mode;   // OPAQUE | MASK | BLEND
    double alpha_cutoff{0.5}; // the file's alphaCutoff (glTF default 0.5); meaningful for MASK
    bool double_sided{};
    std::string base_color_png, normal_png, orm_png;  // bytes; empty when unbound
    std::string emissive_png;                         // bytes; empty when the material emits nothing (no texture or factor 0)
    std::string height_png;                           // bytes; empty when the material has no relief (extras.relief, Pipeline/panel/relief.py)
    double height_cm{};                               // from its white down to its black
    bool emissive_scaled{};                           // a factor other than 0 or 1: the cook has no factor, so it is refused
};
struct DeliveryGlbInfo {
    std::string mesh_name, skin_name;
    bool skinned{};
    std::vector<DeliveryMaterial> materials;
};

DeliveryGlbInfo read_delivery_glb(const fs::path& path) {
    const std::string bytes = read_bytes(path, kMaxMeshBytes);
    require_bounded_gltf_json(bytes.data(), bytes.size());
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &raw) != cgltf_result_success) throw std::invalid_argument("Delivery file is not a valid GLB");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, nullptr) != cgltf_result_success) throw std::invalid_argument("Delivery file buffers cannot be loaded (external buffers are refused)");
    DeliveryGlbInfo info;
    if (raw->meshes_count != 1) throw std::invalid_argument("Delivery file must hold exactly one mesh");
    info.mesh_name = raw->meshes[0].name ? raw->meshes[0].name : "";
    for (cgltf_size n = 0; n < raw->nodes_count; ++n)
        if (raw->nodes[n].mesh == &raw->meshes[0] && raw->nodes[n].name && *raw->nodes[n].name) info.mesh_name = raw->nodes[n].name;
    info.skinned = raw->skins_count == 1;
    if (raw->skins_count > 1) throw std::invalid_argument("Delivery file holds more than one skin");
    if (info.skinned && raw->skins[0].name) info.skin_name = raw->skins[0].name;
    auto image_bytes = [&](const cgltf_texture_view& view) -> std::string {
        if (!view.texture || !view.texture->image) return {};
        const cgltf_image* image = view.texture->image;
        if (!image->buffer_view || !image->buffer_view->buffer || !image->buffer_view->buffer->data) throw std::invalid_argument("Delivery image is not an embedded bufferView");
        if (!image->mime_type || std::string(image->mime_type) != "image/png") throw std::invalid_argument("Delivery image is not image/png");
        const auto* start = static_cast<const char*>(image->buffer_view->buffer->data) + image->buffer_view->offset;
        return std::string(start, image->buffer_view->size);
    };
    for (cgltf_size m = 0; m < raw->materials_count; ++m) {
        const cgltf_material& mat = raw->materials[m];
        DeliveryMaterial out;
        out.name = mat.name ? mat.name : ("material_" + std::to_string(m));
        out.alpha_mode = mat.alpha_mode == cgltf_alpha_mode_mask ? "MASK" : mat.alpha_mode == cgltf_alpha_mode_blend ? "BLEND" : "OPAQUE";
        {   // cgltf stores the cutoff as float: its shortest round-trip decimal is the value the file wrote (0.333, not 0.33300000429)
            char text[32];
            const auto written = std::to_chars(text, text + sizeof text, static_cast<float>(mat.alpha_cutoff));
            out.alpha_cutoff = std::strtod(std::string(text, written.ptr).c_str(), nullptr);
        }
        out.double_sided = mat.double_sided != 0;
        if (mat.has_pbr_metallic_roughness) {
            out.base_color_png = image_bytes(mat.pbr_metallic_roughness.base_color_texture);
            out.orm_png = image_bytes(mat.pbr_metallic_roughness.metallic_roughness_texture);
        }
        out.normal_png = image_bytes(mat.normal_texture);
        if (mat.emissive_texture.texture) {
            const float strength = mat.has_emissive_strength ? mat.emissive_strength.emissive_strength : 1.0f;
            const auto every = [&](float value) { return std::all_of(mat.emissive_factor, mat.emissive_factor + 3, [&](float f) { return f * strength == value; }); };
            if (every(1.0f)) out.emissive_png = image_bytes(mat.emissive_texture);
            else out.emissive_scaled = !every(0.0f);
        }
        if (const Json extras = mat.extras.data ? Json::parse(mat.extras.data, nullptr, false) : Json(); extras.is_object() && extras.contains("relief")) {
            const Json& relief = extras.at("relief");
            const auto number = [&](const char* key, double other) { return relief.is_object() && relief.contains(key) && relief.at(key).is_number() ? relief.at(key).get<double>() : other; };
            const double at = number("height", -1);
            out.height_cm = number("depth", 0);
            if (at < 0 || at >= static_cast<double>(raw->textures_count) || !(out.height_cm > 0) || number("channel", 0) != 0)
                throw std::invalid_argument("Material '" + out.name + "' tells of a relief without a picture in its first channel or without a depth above zero");
            cgltf_texture_view view{};
            view.texture = &raw->textures[static_cast<std::size_t>(at)];
            out.height_png = image_bytes(view);
        }
        info.materials.push_back(std::move(out));
    }
    if (info.materials.empty()) throw std::invalid_argument("Delivery file has no materials");
    return info;
}

std::string strip_prefix(const std::string& name) {
    for (const char* prefix : {"SKM_", "SK_", "SM_"})
        if (name.rfind(prefix, 0) == 0 && name.size() > std::char_traits<char>::length(prefix)) return name.substr(std::char_traits<char>::length(prefix));
    return name;
}

Result cook_uzengine_op(const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("delivery.cook_uzengine requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path mesh_path = sources.at("mesh");
    const std::string cook_text = read_bytes(sources.at("cook"), kMaxJsonBytes);
    const CookConfig config = parse_cook_config(cook_text);
    const std::string mesh_bytes = read_bytes(mesh_path, kMaxMeshBytes);
    const std::string mesh_sha = assembly::sha256_hex(mesh_bytes);
    const DeliveryGlbInfo glb = read_delivery_glb(mesh_path);
    if (glb.mesh_name.empty()) throw std::invalid_argument("Delivery file names no mesh node; the engine files take its name");
    std::string base = glb.mesh_name;
    for (char& c : base)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos) c = '_';
    const std::string skeleton_name = !config.skeleton_name.empty() ? config.skeleton_name
                                      : (!glb.skin_name.empty() ? glb.skin_name : "SK_" + strip_prefix(base));
    for (const auto& m : glb.materials)
        if (!valid_name(m.name)) throw std::invalid_argument("Material name '" + m.name + "' is not a file-name stem [A-Za-z0-9_.-]");

    // 1. The engine mesh (and skeleton) from the verified delivery file, converted to the engine's cook space.
    delivery::UzMeshConversion stats;
    delivery::UzMeshDocument doc;
    std::vector<delivery::UzSkelBone> bones;
    Json skin_source;
    if (glb.skinned) {
        const SkinnedGlbFile file = load_skinned_glb(mesh_path);
        delivery::UzSkelConversion skel_stats;
        bones = delivery::uzskel_from_joints(file.joints, &skel_stats);
        doc = delivery::uzmesh_from_skinned_glb(file, skeleton_name + ".uzskel", &stats);
        skin_source = {{"joints", file.joints.size()}, {"influence_sets", file.influence_sets}, {"joint_component", file.joint_component},
                       {"mesh_node_identity", file.mesh_node_identity},
                       {"bind_source", "inverse of each joint's inverseBindMatrices entry (the skin's definition); the joint nodes' current pose is not the bind"},
                       {"posed_joints", skel_stats.posed_joints}, {"max_pose_vs_bind", skel_stats.max_pose_vs_bind},
                       {"joints_under_non_joint_parent", skel_stats.joints_under_non_joint_parent},
                       {"bind_preservation", {{"max_rotation_error", skel_stats.max_recomposition_rotation_error},
                                              {"max_translation_error_cm", skel_stats.max_recomposition_translation_error_cm},
                                              {"tolerance", "1e-5 rotation, 1e-3 cm translation; the engine recomposes the bind from the stored TRS"}}}};
    } else {
        const RichStaticMesh rich = load_gltf_with_normals(mesh_path);
        doc = delivery::uzmesh_from_static_glb(rich.loaded.mesh, rich.corner_normals, &stats);
    }
    if (doc.submeshes.size() != glb.materials.size())
        throw std::invalid_argument("The delivery file uses " + std::to_string(doc.submeshes.size()) + " material sections but declares " +
                                    std::to_string(glb.materials.size()) + " materials");
    const std::string uzmesh_bytes = delivery::encode_uzmesh(doc);
    const delivery::UzMeshDocument reread = delivery::decode_uzmesh(uzmesh_bytes);  // the engine's validation rules on the bytes written
    bool mesh_ok = reread.vertices.size() == doc.vertices.size() && reread.indices == doc.indices && reread.skinned == doc.skinned &&
                   reread.skeleton_path == doc.skeleton_path && reread.submeshes.size() == doc.submeshes.size();
    for (std::size_t i = 0; mesh_ok && i < doc.vertices.size(); ++i)
        mesh_ok = std::memcmp(&reread.vertices[i], &doc.vertices[i], sizeof(delivery::UzVertex)) == 0;
    for (std::size_t i = 0; mesh_ok && i < doc.submeshes.size(); ++i)
        mesh_ok = reread.submeshes[i].index_offset == doc.submeshes[i].index_offset && reread.submeshes[i].index_count == doc.submeshes[i].index_count &&
                  reread.submeshes[i].material_index == doc.submeshes[i].material_index;
    std::string uzskel_bytes;
    bool skeleton_ok = !glb.skinned;
    if (glb.skinned) {
        for (const auto& bone : bones)
            if (bone.parent >= 0 && bone.parent >= static_cast<int>(bones.size())) throw std::invalid_argument("bone parent out of range");
        uzskel_bytes = delivery::encode_uzskel(bones);
        const auto reread_bones = delivery::decode_uzskel(uzskel_bytes);
        skeleton_ok = reread_bones.size() == bones.size();
        for (std::size_t i = 0; skeleton_ok && i < bones.size(); ++i)
            skeleton_ok = reread_bones[i].name == bones[i].name && reread_bones[i].parent == bones[i].parent &&
                          reread_bones[i].translation == bones[i].translation && reread_bones[i].rotation == bones[i].rotation;
        for (const auto& v : doc.vertices)
            for (std::size_t s = 0; s < 4; ++s)
                if (v.bone_weights[s] > 0 && v.bone_indices[s] >= bones.size()) skeleton_ok = false;
    }

    // 2. The engine contract pins, checked against the engine tree when one is given.
    Json pins = Json::array();
    for (const auto& pin : delivery::uzengine_header_pins()) pins.push_back({{"path", pin.relative_path}, {"sha256", pin.sha256}, {"bytes", pin.bytes}});
    Json handshake{{"commit", delivery::kUzEngineContractCommit}, {"pins", pins}, {"checked", false}, {"drift", nullptr},
                   {"formats", {{"uzmesh", "UZMS v2, vertex 48 B static / 56 B skinned (flag 0x1), 64-byte aligned, skeleton path appended"},
                                {"uzskel", "UZSK v1 binary, bone name + int16 parent + local bind TRS, at most 256 bones"},
                                {"uztexture", "UZTX v1, BC7/BC5/BC4 or RGBA8 mip chain, sRGB flag bit 0"},
                                {"uzmat", "JSON material graph version 1 (PBROutput + TextureSample), as UzPainter writes it"}}}};
    bool contract_ok = true;
    if (config.engine_dir) {
        const auto check = delivery::check_engine_headers(*config.engine_dir);
        Json headers = Json::array();
        for (const auto& h : check.headers)
            headers.push_back({{"path", h.relative_path}, {"present", h.present}, {"pinned_sha256", h.pinned_sha256}, {"actual_sha256", h.actual_sha256}, {"matches", h.matches}});
        handshake["checked"] = true;
        handshake["engine_dir"] = utf8(*config.engine_dir);
        handshake["engine_commit"] = check.engine_commit;
        handshake["drift"] = check.drift;
        if (check.drift) handshake["refusal"] = delivery::describe_engine_drift(check);
        handshake["headers"] = headers;
        contract_ok = !check.drift;
    }

    // 3. Files: mesh, skeleton, then the textures cooked by UzPainter from the embedded PNGs of each material.
    fs::create_directories(out);
    std::vector<fs::path> outputs;
    const fs::path uzmesh_path = out / from_utf8(base + ".uzmesh");
    { std::ofstream f(uzmesh_path, std::ios::binary); f.write(uzmesh_bytes.data(), static_cast<std::streamsize>(uzmesh_bytes.size())); if (!f) throw std::runtime_error("Cannot write " + utf8(uzmesh_path)); }
    outputs.push_back(uzmesh_path);
    if (glb.skinned) {
        const fs::path uzskel_path = out / from_utf8(skeleton_name + ".uzskel");
        std::ofstream f(uzskel_path, std::ios::binary);
        f.write(uzskel_bytes.data(), static_cast<std::streamsize>(uzskel_bytes.size()));
        if (!f) throw std::runtime_error("Cannot write " + utf8(uzskel_path));
        outputs.push_back(uzskel_path);
    }
    Json materials = Json::array();
    bool textures_ok = true;  // textures: false cooks the mesh and skeleton only; the report says the textures were not run
    std::string cooker_sha;
    if (config.textures) cooker_sha = assembly::sha256_hex(read_bytes(config.uzpainter_exe, 1ull << 31));
    for (std::size_t i = 0; i < glb.materials.size(); ++i) {
        const DeliveryMaterial& m = glb.materials[i];
        Json entry{{"name", m.name}, {"alpha_mode", m.alpha_mode}, {"double_sided", m.double_sided}, {"submesh", i}};
        Json images = Json::object();
        const std::pair<const char*, const std::string*> roles[] = {{"base_color", &m.base_color_png}, {"normal", &m.normal_png}, {"orm", &m.orm_png}, {"emissive", &m.emissive_png}, {"height", &m.height_png}};
        for (const auto& [role, png] : roles)
            if (!png->empty()) {
                const auto info = inspect_png(*png);
                images[role] = {{"sha256", assembly::sha256_hex(*png)}, {"width", info.width}, {"height", info.height}, {"bit_depth", info.bit_depth}};
            }
        if (!m.height_png.empty()) images["height"]["depth_cm"] = m.height_cm;
        entry["embedded_images"] = images;
        if (!config.textures) {
            entry["cook"] = "not run (textures: false)";
            materials.push_back(std::move(entry));
            continue;
        }
        if (m.base_color_png.empty() || m.normal_png.empty() || m.orm_png.empty()) {
            entry["cook"] = "refused: cook-uzengine needs base colour, normal and ORM; this material binds " + std::to_string(images.size() - images.count("emissive") - images.count("height")) + " of them";
            textures_ok = false;
            materials.push_back(std::move(entry));
            continue;
        }
        if (m.emissive_scaled) {
            entry["cook"] = "refused: the emissive factor is neither 0 nor 1 and cook-uzengine takes no factor";
            textures_ok = false;
            materials.push_back(std::move(entry));
            continue;
        }
        // The PNGs the file embeds, written as given (bytes unchanged, hashes recorded) for the cook's input contract.
        const fs::path staging = out / from_utf8("." + m.name + "-png");
        fs::create_directories(staging);
        delivery::CookTextures textures;
        textures.albedo = staging / "albedo.png";
        textures.normal = staging / "normal.png";
        textures.orm = staging / "orm.png";
        std::vector<std::pair<const fs::path*, const std::string*>> writes{{&textures.albedo, &m.base_color_png}, {&textures.normal, &m.normal_png}, {&textures.orm, &m.orm_png}};
        if (!m.emissive_png.empty()) {
            textures.emissive = staging / "emissive.png";
            writes.push_back({&textures.emissive, &m.emissive_png});
        }
        if (!m.height_png.empty()) {
            textures.height = staging / "height.png";
            textures.height_cm = m.height_cm;
            writes.push_back({&textures.height, &m.height_png});
        }
        for (const auto& [path, png] : writes) {
            std::ofstream f(*path, std::ios::binary);
            f.write(png->data(), static_cast<std::streamsize>(png->size()));
            if (!f) throw std::runtime_error("Cannot write " + utf8(*path));
        }
        const auto cooked = delivery::cook_uzengine_textures(config.uzpainter_exe, m.name, out, textures, std::chrono::seconds(config.timeout_s));
        std::error_code ec;
        fs::remove_all(staging, ec);
        Json files = Json::array();
        bool material_ok = cooked.verified;
        for (const auto& f : cooked.files) {
            Json file{{"path", f.path}, {"format", f.format}, {"bytes", f.bytes}, {"sha256", f.sha256}, {"verified", f.verified},
                      {"mismatches", f.mismatches}, {"receipt", f.receipt_entry}};
            if (f.format == "uzmat" && f.verified && plain_relative_file(f.path)) {
                // The delivery's two-sidedness and MASK cutoff on UzPainter's verified graph (delivery::derive_uzmat). The
                // file entry keeps UzPainter's receipt hash in sha256; final_sha256 is the file the set ships.
                const fs::path path = out / from_utf8(f.path);
                const std::string original = read_bytes(path, kMaxJsonBytes);
                const auto derivation = delivery::derive_uzmat(original, m.alpha_mode, m.double_sided, m.alpha_cutoff);
                Json contract{{"rule", "panel 2026-11-02 option B: twoSided and, for MASK, PBROutput floatParams.alphaClipThreshold "
                                       "come from the delivery material; any other difference refuses the material"},
                              {"delivery", {{"alpha_mode", m.alpha_mode}, {"alpha_cutoff", m.alpha_mode == "MASK" ? Json(m.alpha_cutoff) : Json()},
                                            {"double_sided", m.double_sided}}},
                              {"uzpainter", derivation.uzpainter}, {"uzpainter_sha256", f.sha256},
                              {"changed", derivation.changed}, {"mismatches", derivation.mismatches}};
                if (assembly::sha256_hex(original) != f.sha256) {
                    contract["mismatches"].push_back("the .uzmat changed after its verification");
                } else if (derivation.mismatches.empty() && !derivation.changed.empty()) {
                    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
                    stream.write(derivation.bytes.data(), static_cast<std::streamsize>(derivation.bytes.size()));
                    if (!stream) throw std::runtime_error("Cannot write " + utf8(path));
                }
                const std::string shipped = read_bytes(path, kMaxJsonBytes);
                contract["final_sha256"] = assembly::sha256_hex(shipped);
                contract["final_bytes"] = shipped.size();
                contract["ok"] = contract["mismatches"].empty() && (derivation.changed.empty() ? shipped == original : shipped == derivation.bytes);
                file["final_sha256"] = contract["final_sha256"];
                file["final_bytes"] = shipped.size();
                material_ok = material_ok && contract["ok"].get<bool>();
                entry["uzmat_contract"] = contract;
            }
            files.push_back(std::move(file));
            if (f.verified && plain_relative_file(f.path)) outputs.push_back(out / from_utf8(f.path));
        }
        entry["cook"] = {{"verified", cooked.verified}, {"exit_code", cooked.exit_code}, {"timed_out", cooked.timed_out}, {"seconds", cooked.seconds},
                         {"mismatches", cooked.mismatches}, {"stderr", cooked.stderr_text.substr(0, 2000)}, {"receipt", cooked.receipt}, {"files", files}};
        textures_ok = textures_ok && material_ok;
        materials.push_back(std::move(entry));
    }

    const bool ok = mesh_ok && skeleton_ok && textures_ok && contract_ok;
    Json report = {{"schema_version", 1}, {"operation", "delivery.cook_uzengine"}, {"operation_version", 1}, {"tool_version", "0.1.0"},
                   {"source_files", Json::array({{{"path", utf8(mesh_path)}, {"bytes", mesh_bytes.size()}, {"sha256", mesh_sha}},
                                                 {{"path", utf8(sources.at("cook"))}, {"bytes", cook_text.size()}, {"sha256", assembly::sha256_hex(cook_text)}}})}};
    report["coordinate_contract"] = {
        {"units", "centimetres (metres x 100)"},
        {"source_frame", "glTF right-handed Y-up metres (the delivery file)"},
        {"engine_frame", "UzEngine cook space, the rule of the engine's own glTF importer (runtime/tools/uzmesh.cpp): X = z, Y = -x, Z = y"},
        {"winding", "index order kept: the improper axis map turns glTF's counter-clockwise front faces into the engine's clockwise ones"},
        {"uv", "TEXCOORD_0 kept as stored (top-left origin, the engine's convention)"},
        {"normals", "the file's per-corner normals, axis-mapped"},
        {"tangents", "regenerated by the pinned MikkTSpace on the converted stream, as the engine's importers do; the file's TANGENT is not carried"},
        {"skin", "the four largest influences per vertex, renormalised to uint8 summing to 255 (the engine's PackBoneWeights rule); bone index == joint index"},
        {"skeleton", "local bind TRS per joint (parent^-1 x world, conjugated into the engine frame, translation in centimetres), unit quaternion x y z w, scale 1"}};
    report["engine_contract"] = handshake;
    report["mesh"] = {{"file", utf8(uzmesh_path.filename())}, {"bytes", uzmesh_bytes.size()}, {"sha256", assembly::sha256_hex(uzmesh_bytes)},
                      {"skinned", doc.skinned}, {"vertices", doc.vertices.size()}, {"indices", doc.indices.size()}, {"triangles", stats.triangles},
                      {"corners", stats.corners}, {"submeshes", doc.submeshes.size()}, {"vertex_stride", doc.skinned ? 56 : 48},
                      {"index_stride", doc.vertices.size() <= 65535 ? 2 : 4}, {"skeleton_path", doc.skeleton_path},
                      {"reread_ok", mesh_ok}, {"skin_source", skin_source},
                      {"weights", {{"max_influences_seen", stats.max_influences_seen}, {"corners_pruned", stats.corners_pruned},
                                   {"max_dropped_weight", stats.max_dropped_weight}, {"max_quantisation_error", stats.max_quantisation_error}}}};
    Json submeshes = Json::array();
    for (const auto& s : doc.submeshes)
        submeshes.push_back({{"material_index", s.material_index}, {"material", s.material_index < glb.materials.size() ? glb.materials[s.material_index].name : ""},
                             {"index_offset", s.index_offset}, {"index_count", s.index_count}});
    report["mesh"]["submeshes_table"] = submeshes;
    if (glb.skinned) {
        Json bone_list = Json::array();
        for (const auto& b : bones) bone_list.push_back({{"name", b.name}, {"parent", b.parent}, {"translation_cm", b.translation}, {"rotation_xyzw", b.rotation}});
        report["skeleton"] = {{"file", skeleton_name + ".uzskel"}, {"bytes", uzskel_bytes.size()}, {"sha256", assembly::sha256_hex(uzskel_bytes)},
                              {"bones", bones.size()}, {"reread_ok", skeleton_ok}, {"bone_table", bone_list}};
    }
    report["textures"] = {{"requested", config.textures},
                          {"cooker", config.textures ? Json{{"exe", utf8(config.uzpainter_exe)}, {"sha256", cooker_sha}, {"verb", "cook-uzengine"}, {"normal_convention", "opengl"}} : Json("not run")},
                          {"materials", materials}, {"ok", config.textures ? Json(textures_ok) : Json("not requested")}};
    report["diagnostics_pass"] = ok;
    Json names = Json::array();
    for (const auto& o : outputs) names.push_back(utf8(o.filename()));
    report["files"] = names;
    report["limitations"] = {
        "Engine files follow the UzEngine runtime headers pinned by SHA-256 (engine_contract); a pin match proves agreement with those headers, "
        "not an engine load, which stays an explicit external gate (uzengine.exe loading the set in a test scene).",
        "The engine docs describe a JSON .uzskeleton; the engine code implements the binary .uzskel written here.",
        "TANGENT is regenerated in engine space by the pinned MikkTSpace, as the engine's own importers do; shading parity of the DirectX-convention "
        "normal map cooked by UzPainter against this basis is an engine-render check.",
        "Influences beyond four per vertex are dropped (the engine's vertex holds four); the report counts the pruned corners and the largest dropped weight.",
        "The textures are UzPainter's native UzEngine preset (BC7/BC5/BC4 via its pinned encoder); this toolbox verifies receipts and headers and "
        "does not decode the compressed blocks.",
        "Through the job service the cook child runs inside the worker's job object and its 512 MiB per-process memory limit; a 4K texture set "
        "through the service is not measured here (the CLI path has no such limit).",
        "One LOD per file: cook each SKM_<name>_LOD<n>.glb separately; no animation, morph target, physics asset or pak."};
    return {std::move(report), outputs, ok};
}

Result run_delivery(const std::string& operation, const Json&, const std::map<std::string, fs::path>& sources,
                    const fs::path& output_dir) {
    if (operation == "delivery.consolidate") return consolidate_op(sources, output_dir);
    if (operation == "delivery.cook_uzengine") return cook_uzengine_op(sources, output_dir);
    throw std::invalid_argument("Not a delivery operation: " + operation);
}

std::vector<Descriptor> descriptors() {
    return {
        {"delivery.consolidate", 1, {"manifest"}, {},
         {"delivery", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
         "Derived creature delivery from a uzasset.delivery-manifest/1 document: the pieces (mesh, skin weights, inline "
         "materials with PNGs) appended into one combined skinned SKM_<name>.glb over one skeleton, with material "
         "sections merged only on identical descriptors, delivery-size textures, sockets as joint children, skinned "
         "LOD files, UCX_ collision boxes and a lineage file; every GLB verified by reimport before publishing",
         {"json"}, &manifest_tree},
        {"delivery.cook_uzengine", 1, {"mesh", "cook"}, {},
         {"delivery", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
         "UzEngine set of one delivery GLB (SKM_/SM_ as written by delivery.consolidate or the export operations): "
         "<name>.uzmesh (UZMS v2, runtime vertex layout, one submesh per material section, engine cook space) with "
         "<SK_name>.uzskel for a skinned file, and per material the .uztexture set and .uzmat cooked by UzPainter's "
         "cook-uzengine from the embedded PNGs; a uzasset.uzengine-cook/1 document names the UzPainter executable and "
         "optionally the engine tree whose pinned format headers are checked for drift; every file verified by the "
         "toolbox's readers and the cook receipt; an engine load stays the open gate",
         {"glb", "json"}},
    };
}

} // namespace

Family delivery_family() { return {descriptors(), &run_delivery}; }

} // namespace uzasset::ops
