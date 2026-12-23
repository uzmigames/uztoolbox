// Rig operation family: skeleton validation, geodesic skin weights (optionally restricted by bone regions),
// closest-surface weight transfer, range-of-motion execution and ROM evidence (layer coverage, follow, pose
// silhouettes, per-pose GLBs, capability labels), over the rig kernel (rig.hpp) and ROM execution (rom.hpp). Skeleton,
// weights, regions, poses and layers are JSON sources; the mesh is a glTF/GLB source.
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/rig.hpp"
#include "uzasset/rom.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr double kUnbounded = std::numeric_limits<double>::infinity();
constexpr std::uint64_t kMaxJsonSourceBytes = 64ull << 20;  // the job service's input bound
constexpr std::size_t kListed = 64;                          // vertex indices listed per diagnostic (counts stay exact)
constexpr const char* kRegionsSchema = "uzasset.weight-regions/1";
constexpr const char* kTransferRegionsSchema = "uzasset.transfer-regions/1";

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// A JSON source read whole: 1 byte to 64 MiB, its bytes hashed for the report.
struct JsonSource {
    std::string text;
    Json files = Json::array();
};

JsonSource load_json_source(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open source: " + utf8(path));
    const auto size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > kMaxJsonSourceBytes)
        throw std::invalid_argument("JSON source must be 1 byte to 64 MiB: " + utf8(path));
    JsonSource out;
    out.text.resize(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!in.read(out.text.data(), size)) throw std::runtime_error("Cannot read source: " + utf8(path));
    out.files.push_back({{"path", utf8(path)}, {"bytes", out.text.size()}, {"sha256", assembly::sha256_hex(out.text)}});
    return out;
}

Json parse_document(const JsonSource& source, const char* what) {
    try {
        return Json::parse(source.text);
    } catch (const Json::exception& e) {
        throw std::invalid_argument(std::string(what) + " JSON parse error: " + e.what());
    }
}

const char* frame_name(bool z_up) { return z_up ? "blender_z_up" : "gltf_y_up"; }

// The mesh in the frame the skeleton is authored in: glTF Y-up as loaded, or Blender Z-up (x, -z, y).
MeshSource load_mesh(const fs::path& path, bool z_up) {
    MeshSource source = load_mesh_source(path);
    if (z_up)
        for (Vec3& p : source.mesh.positions) p = {p.x, -p.z, p.y};
    return source;
}

// The identity weights are bound to: the SHA-256 of the mesh's only source file. A .gltf with external buffers is
// refused, since its geometry could change in a .bin while the hashed JSON stays the same.
std::string mesh_identity(const MeshSource& mesh) {
    if (mesh.files.size() != 1)
        throw std::invalid_argument("Weight operations need a self-contained mesh (GLB or glTF with embedded buffers); "
                                    "mesh_sha256 does not bind external buffers");
    return mesh.files.at(0).at("sha256").get<std::string>();
}

Json coordinate_contract(bool z_up) {
    return {{"units", "metres"},
            {"mesh_frame", frame_name(z_up)},
            {"mesh_frame_rule", z_up ? "glTF Y-up positions converted to Blender Z-up as (x, -z, y)"
                                     : "glTF right-handed Y-up positions as loaded"},
            {"skeleton", "armature space equal to the mesh frame; matrices row-major 4x4 acting on column vectors"},
            {"vertex_order", "welded positions of the mesh source as UzAsset3D loads it (exact weld, scene order)"}};
}

Json header(const std::string& operation, const Json& source_files) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", "0.1.0"},
            {"source_files", source_files}};
}

rig::Skeleton load_skeleton(const JsonSource& source) { return rig::skeleton_from_json(source.text); }

// compute_skin_weights and run_rom require a structurally valid skeleton (mirror symmetry is not required there).
void require_valid_skeleton(const rig::Skeleton& skeleton) {
    rig::SkeletonValidationOptions o;
    o.check_mirror = false;
    const auto issues = rig::validate_skeleton(skeleton, o);
    if (!issues.empty())
        throw std::invalid_argument("Invalid skeleton: " + issues.front().code + " " + issues.front().detail + " (" +
                                    std::to_string(issues.size()) + " issues; see rig.validate_skeleton)");
}

Json listed(const std::vector<std::uint32_t>& values) {
    Json out = Json::array();
    for (std::size_t i = 0; i < values.size() && i < kListed; ++i) out.push_back(values[i]);
    return out;
}

double distance(const Vec3& a, const Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

// ---- rig.validate_skeleton ----

Result validate_skeleton_op(const Json& p, const fs::path& skeleton_path) {
    const JsonSource source = load_json_source(skeleton_path);
    const rig::Skeleton skeleton = load_skeleton(source);
    rig::SkeletonValidationOptions o;
    o.min_bone_length_m = p.at("min_bone_length_m").get<double>();
    o.bind_tolerance = p.at("bind_tolerance").get<double>();
    o.check_mirror = !p.at("skip_mirror").get<bool>();
    o.mirror_tolerance_m = p.at("mirror_tolerance_m").get<double>();
    const auto issues = rig::validate_skeleton(skeleton, o);

    const int count = static_cast<int>(skeleton.bones.size());
    Json bones = Json::array();
    std::size_t roots = 0, deform = 0;
    for (const rig::Bone& b : skeleton.bones) {
        roots += b.parent == -1;
        deform += b.deform;
        bones.push_back({{"name", b.name},
                         {"parent", b.parent >= 0 && b.parent < count ? Json(skeleton.bones[b.parent].name) : Json(nullptr)},
                         {"deform", b.deform}, {"length_m", distance(b.head, b.tail)}});
    }
    Json listed_issues = Json::array();
    for (const rig::SkeletonIssue& i : issues)
        listed_issues.push_back({{"code", i.code}, {"bone", i.bone},
                                 {"bone_name", i.bone >= 0 && i.bone < count ? Json(skeleton.bones[i.bone].name) : Json(nullptr)},
                                 {"detail", i.detail}});
    const bool pass = issues.empty();
    Json report = header("rig.validate_skeleton", source.files);
    report["coordinate_contract"] = {{"units", "metres"},
                                     {"skeleton", "armature space; matrices row-major 4x4 acting on column vectors"}};
    report["options"] = {{"min_bone_length_m", o.min_bone_length_m}, {"bind_tolerance", o.bind_tolerance},
                         {"check_mirror", o.check_mirror}, {"mirror_tolerance_m", o.mirror_tolerance_m}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"bones", skeleton.bones.size()}, {"roots", roots}, {"deform_bones", deform},
                         {"issues", issues.size()}};
    report["bones"] = std::move(bones);
    report["issues"] = std::move(listed_issues);
    report["limitations"] = {"Structural, bind and mirror checks of the skeleton document only; joint placement against "
                             "the anatomy, roll and deformation quality are not evaluated.",
                             "Diagnostic subset only; not a production, artistic or owner approval."};
    return {std::move(report), {}, pass};
}

// ---- weights document ----

// ---- regions document ----

// "uzasset.weight-regions/1": {"regions": {bone: {"vertices": [i...], "boxes": [{"min": [x,y,z], "max": [x,y,z]}]}}}.
// A named bone may take only the listed vertices and the vertices inside any box (inclusive, mesh frame); bones not
// named are unrestricted.
std::vector<std::vector<std::uint8_t>> parse_regions(const JsonSource& source, const rig::Skeleton& skeleton,
                                                     const IndexedMesh& mesh) {
    const Json doc = parse_document(source, "Regions");
    const auto fail = [](const std::string& what) { throw std::invalid_argument("Regions JSON " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != kRegionsSchema)
        fail(std::string("schema must be ") + kRegionsSchema);
    if (!doc.contains("regions") || !doc.at("regions").is_object() || doc.at("regions").empty())
        fail("needs a nonempty regions object");
    const auto vec3 = [&](const Json& v, const std::string& where) {
        if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
            fail(where + " must be 3 numbers");
        return Vec3{v[0].get<double>(), v[1].get<double>(), v[2].get<double>()};
    };
    const std::size_t n = mesh.positions.size();
    std::vector<std::vector<std::uint8_t>> region(skeleton.bones.size());
    for (const auto& item : doc.at("regions").items()) {
        const auto bone = std::find_if(skeleton.bones.begin(), skeleton.bones.end(),
                                       [&](const rig::Bone& b) { return b.name == item.key(); });
        if (bone == skeleton.bones.end()) fail("names a bone missing from the skeleton: " + item.key());
        if (!bone->deform) fail("names a non-deform bone: " + item.key());
        const Json& spec = item.value();
        if (!spec.is_object()) fail(item.key() + " must be an object");
        for (const auto& field : spec.items())
            if (field.key() != "vertices" && field.key() != "boxes") fail(item.key() + " has an unknown field " + field.key());
        if (!spec.contains("vertices") && !spec.contains("boxes")) fail(item.key() + " needs vertices or boxes");
        std::vector<std::uint8_t> flags(n, 0);
        if (spec.contains("vertices")) {
            if (!spec.at("vertices").is_array()) fail(item.key() + ".vertices must be an array");
            for (const Json& v : spec.at("vertices")) {
                if (!v.is_number_unsigned() || v.get<std::uint64_t>() >= n) fail(item.key() + ".vertices has an index out of range");
                flags[static_cast<std::size_t>(v.get<std::uint64_t>())] = 1;
            }
        }
        if (spec.contains("boxes")) {
            if (!spec.at("boxes").is_array()) fail(item.key() + ".boxes must be an array");
            for (const Json& box : spec.at("boxes")) {
                if (!box.is_object() || !box.contains("min") || !box.contains("max") || box.size() != 2)
                    fail(item.key() + ".boxes entries need exactly min and max");
                const Vec3 lo = vec3(box.at("min"), item.key() + ".min"), hi = vec3(box.at("max"), item.key() + ".max");
                if (lo.x > hi.x || lo.y > hi.y || lo.z > hi.z) fail(item.key() + " has a box with min above max");
                for (std::size_t v = 0; v < n; ++v) {
                    const Vec3& q = mesh.positions[v];
                    if (q.x >= lo.x && q.x <= hi.x && q.y >= lo.y && q.y <= hi.y && q.z >= lo.z && q.z <= hi.z) flags[v] = 1;
                }
            }
        }
        region[static_cast<std::size_t>(bone - skeleton.bones.begin())] = std::move(flags);
    }
    return region;
}

// ---- rig.weights / rig.weights_masked ----

Result weights_op(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources,
                  const fs::path& out) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool z_up = p.at("z_up").get<bool>();
    const MeshSource mesh = load_mesh(sources.at("mesh"), z_up);
    const JsonSource skeleton_source = load_json_source(sources.at("skeleton"));
    const rig::Skeleton skeleton = load_skeleton(skeleton_source);
    require_valid_skeleton(skeleton);
    rig::WeightOptions o;
    o.seed_radius_m = p.at("seed_radius_m").get<double>();
    o.blend_width_m = p.at("blend_width_m").get<double>();
    o.max_influences = p.at("max_influences").get<int>();
    o.min_weight = p.at("min_weight").get<double>();
    std::optional<JsonSource> regions_source;
    if (sources.count("regions")) {
        regions_source = load_json_source(sources.at("regions"));
        o.region = parse_regions(*regions_source, skeleton, mesh.mesh);
    }
    const rig::SkinResult r = rig::compute_skin_weights(mesh.mesh, skeleton, o);
    const bool allow_fallback = p.at("allow_fallback").get<bool>();
    const rig::WeightDiagnostics& d = r.diagnostics;
    const bool pass = d.ok() && (allow_fallback || d.fallback.empty());

    const std::string mesh_sha = mesh_identity(mesh);
    const std::string document = rig::weights_document_json(skeleton, r.weights, mesh_sha, frame_name(z_up));
    fs::create_directories(out);
    const fs::path weights_path = out / "weights.json";
    {
        std::ofstream file(weights_path, std::ios::binary | std::ios::trunc);
        if (!file || !file.write(document.data(), static_cast<std::streamsize>(document.size())) || !file.flush())
            throw std::runtime_error("Cannot write weights.json");
    }

    std::size_t max_used = 0;
    for (const auto& v : r.weights) max_used = std::max(max_used, v.size());
    std::vector<std::size_t> labelled(skeleton.bones.size(), 0);
    for (int label : r.label)
        if (label >= 0) ++labelled[static_cast<std::size_t>(label)];
    Json per_bone = Json::array();
    for (std::size_t b = 0; b < skeleton.bones.size(); ++b) {
        if (!skeleton.bones[b].deform) continue;
        Json entry{{"bone", skeleton.bones[b].name}, {"labelled_vertices", labelled[b]}};
        if (!o.region.empty()) {
            const auto& flags = o.region[b];
            entry["region_vertices"] = flags.empty() ? Json(nullptr)
                                                     : Json(std::count(flags.begin(), flags.end(), std::uint8_t{1}));
        }
        per_bone.push_back(std::move(entry));
    }

    Json report = header(operation, mesh.files);
    report["skeleton_source_files"] = skeleton_source.files;
    if (regions_source) report["regions_source_files"] = regions_source->files;
    report["coordinate_contract"] = coordinate_contract(z_up);
    report["options"] = {{"seed_radius_m", o.seed_radius_m}, {"blend_width_m", o.blend_width_m},
                         {"max_influences", o.max_influences}, {"min_weight", o.min_weight}, {"z_up", z_up},
                         {"allow_fallback", allow_fallback}, {"regions", regions_source.has_value()}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"vertices", mesh.mesh.positions.size()}, {"triangles", mesh.mesh.triangles.size()},
                         {"bones", skeleton.bones.size()},
                         {"deform_bones", std::count_if(skeleton.bones.begin(), skeleton.bones.end(),
                                                        [](const rig::Bone& b) { return b.deform; })},
                         {"max_influences_used", max_used}, {"pruned_vertices", r.pruned_vertices},
                         {"zero_weight", d.zero_weight.size()}, {"invalid_bone", d.invalid_bone.size()},
                         {"invalid_weight", d.invalid_weight.size()}, {"not_normalized", d.not_normalized.size()},
                         {"too_many_influences", d.too_many_influences.size()}, {"outside_region", d.outside_region.size()},
                         {"unreachable", d.unreachable.size()}, {"fallback", d.fallback.size()}};
    report["diagnostics"] = {{"zero_weight", listed(d.zero_weight)}, {"invalid_bone", listed(d.invalid_bone)},
                             {"invalid_weight", listed(d.invalid_weight)}, {"not_normalized", listed(d.not_normalized)},
                             {"too_many_influences", listed(d.too_many_influences)},
                             {"outside_region", listed(d.outside_region)}, {"unreachable", listed(d.unreachable)},
                             {"fallback", listed(d.fallback)}, {"listed_per_kind", kListed}};
    report["bones"] = std::move(per_bone);
    report["files"] = {"weights.json"};
    report["weights_sha256"] = assembly::sha256_hex(document);
    report["weights_schema"] = {
        {"schema", rig::kWeightsSchema},
        {"fields", {{"mesh_sha256", "SHA-256 of the self-contained mesh source file the vertex order belongs to"},
                    {"mesh_frame", "gltf_y_up or blender_z_up: the frame the skeleton was matched in"},
                    {"vertex_order", "welded positions of the mesh source as UzAsset3D loads it"},
                    {"vertex_count", "number of welded vertices"},
                    {"bones", "every skeleton bone name, skeleton order"},
                    {"influences", "per vertex, [bone index into bones, weight] pairs by decreasing weight, sum 1"}}}};
    report["limitations"] = {
        "Geodesic labels over mesh edges with a linear blend at label interfaces; no heat diffusion, bone glow or "
        "transfer from a donor body.",
        "Vertex indices refer to the welded mesh as UzAsset3D loads it; another importer may order vertices differently.",
        "Fallback vertices (components without seeds) take their nearest bone rigidly and fail unless allow_fallback.",
        "Diagnostic subset only; deformation quality is judged by rig.rom and review, not by this report."};
    return {std::move(report), {weights_path}, pass};
}

// ---- rig.weights_transfer ----

// "uzasset.transfer-regions/1": {"regions": [{"name": n, "source_boxes": [{"min": [x,y,z], "max": [x,y,z]}],
// "target_boxes": [...]}]}. A source triangle (by centroid) and a target vertex take the first region, in document
// order, whose boxes contain them (inclusive, mesh frame); outside every region a source triangle is excluded and a
// target vertex stays unmapped.
struct TransferRegions {
    std::vector<std::string> names;
    std::vector<int> source_triangle, target_vertex;
};

TransferRegions parse_transfer_regions(const JsonSource& source, const IndexedMesh& from, const IndexedMesh& to) {
    const Json doc = parse_document(source, "Transfer regions");
    const auto fail = [](const std::string& what) { throw std::invalid_argument("Transfer regions JSON " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != kTransferRegionsSchema)
        fail(std::string("schema must be ") + kTransferRegionsSchema);
    if (!doc.contains("regions") || !doc.at("regions").is_array() || doc.at("regions").empty())
        fail("needs a nonempty regions array");
    const auto vec3 = [&](const Json& v, const std::string& where) {
        if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number())
            fail(where + " must be 3 numbers");
        return Vec3{v[0].get<double>(), v[1].get<double>(), v[2].get<double>()};
    };
    using Boxes = std::vector<std::pair<Vec3, Vec3>>;
    const auto boxes = [&](const Json& region, const char* key, const std::string& name) {
        if (!region.contains(key) || !region.at(key).is_array() || region.at(key).empty())
            fail(name + "." + key + " must be a nonempty array");
        Boxes out;
        for (const Json& box : region.at(key)) {
            if (!box.is_object() || !box.contains("min") || !box.contains("max") || box.size() != 2)
                fail(name + "." + key + " entries need exactly min and max");
            const Vec3 lo = vec3(box.at("min"), name + ".min"), hi = vec3(box.at("max"), name + ".max");
            if (lo.x > hi.x || lo.y > hi.y || lo.z > hi.z) fail(name + " has a box with min above max");
            out.emplace_back(lo, hi);
        }
        return out;
    };
    const auto inside = [](const Boxes& list, const Vec3& q) {
        return std::any_of(list.begin(), list.end(), [&](const auto& b) {
            return q.x >= b.first.x && q.x <= b.second.x && q.y >= b.first.y && q.y <= b.second.y && q.z >= b.first.z &&
                   q.z <= b.second.z;
        });
    };
    TransferRegions out;
    std::vector<Boxes> source_boxes, target_boxes;
    std::set<std::string> seen;
    for (const Json& region : doc.at("regions")) {
        if (!region.is_object() || !region.contains("name") || !region.at("name").is_string() ||
            region.at("name").get<std::string>().empty())
            fail("each region needs a nonempty name");
        const std::string name = region.at("name").get<std::string>();
        if (!seen.insert(name).second) fail("names a region twice: " + name);
        for (const auto& field : region.items())
            if (field.key() != "name" && field.key() != "source_boxes" && field.key() != "target_boxes")
                fail(name + " has an unknown field " + field.key());
        out.names.push_back(name);
        source_boxes.push_back(boxes(region, "source_boxes", name));
        target_boxes.push_back(boxes(region, "target_boxes", name));
    }
    const auto label = [&](const std::vector<Boxes>& lists, const Vec3& q) {
        for (std::size_t r = 0; r < lists.size(); ++r)
            if (inside(lists[r], q)) return static_cast<int>(r);
        return -1;
    };
    for (const auto& tri : from.triangles) {
        const Vec3 a = from.positions[tri[0]], b = from.positions[tri[1]], c = from.positions[tri[2]];
        out.source_triangle.push_back(label(source_boxes, {(a.x + b.x + c.x) / 3.0, (a.y + b.y + c.y) / 3.0,
                                                           (a.z + b.z + c.z) / 3.0}));
    }
    for (const Vec3& q : to.positions) out.target_vertex.push_back(label(target_boxes, q));
    return out;
}

Result weights_transfer_op(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("rig.weights_transfer requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool z_up = p.at("z_up").get<bool>();
    const MeshSource target = load_mesh(sources.at("mesh"), z_up);
    const MeshSource source = load_mesh(sources.at("source_mesh"), z_up);
    const std::string target_sha = mesh_identity(target);
    const JsonSource skeleton_source = load_json_source(sources.at("skeleton"));
    const JsonSource weights_source = load_json_source(sources.at("source_weights"));
    const JsonSource regions_source = load_json_source(sources.at("regions"));
    const rig::Skeleton skeleton = load_skeleton(skeleton_source);
    require_valid_skeleton(skeleton);
    const rig::WeightsDocument weights = rig::parse_weights_document(weights_source.text, skeleton);
    rig::require_weights_for(weights, mesh_identity(source), frame_name(z_up), source.mesh.positions.size(), "Source weights",
                             "source_mesh");
    const TransferRegions regions = parse_transfer_regions(regions_source, source.mesh, target.mesh);
    rig::TransferOptions o;
    o.max_distance_m = p.at("max_distance_m").get<double>();
    o.tie_tolerance_m = p.at("tie_tolerance_m").get<double>();
    o.max_influences = p.at("max_influences").get<int>();
    o.min_weight = p.at("min_weight").get<double>();
    o.skip_degenerate_source = p.at("skip_degenerate_source").get<bool>();
    o.source_triangle_region = regions.source_triangle;
    o.target_vertex_region = regions.target_vertex;
    const rig::TransferResult r = rig::transfer_weights(source.mesh, weights.weights, target.mesh, skeleton, o);
    const rig::WeightDiagnostics& d = r.diagnostics;
    const bool pass = r.ok() && d.ok();

    const std::string document =
        rig::weights_document_json(skeleton, r.weights, target_sha, frame_name(z_up));
    fs::create_directories(out);
    const fs::path weights_path = out / "weights.json";
    {
        std::ofstream file(weights_path, std::ios::binary | std::ios::trunc);
        if (!file || !file.write(document.data(), static_cast<std::streamsize>(document.size())) || !file.flush())
            throw std::runtime_error("Cannot write weights.json");
    }

    double max_found = 0.0;
    std::size_t max_used = 0;
    for (std::size_t v = 0; v < r.weights.size(); ++v) {
        if (!r.weights[v].empty()) max_found = std::max(max_found, r.distance_m[v]);
        max_used = std::max(max_used, r.weights[v].size());
    }
    Json per_region = Json::array();
    for (std::size_t i = 0; i < regions.names.size(); ++i) {
        const int label = static_cast<int>(i);
        per_region.push_back(
            {{"name", regions.names[i]},
             {"source_triangles", std::count(regions.source_triangle.begin(), regions.source_triangle.end(), label)},
             {"target_vertices", std::count(regions.target_vertex.begin(), regions.target_vertex.end(), label)}});
    }

    Json report = header("rig.weights_transfer", target.files);
    report["source_mesh_source_files"] = source.files;
    report["skeleton_source_files"] = skeleton_source.files;
    report["source_weights_source_files"] = weights_source.files;
    report["regions_source_files"] = regions_source.files;
    report["coordinate_contract"] = coordinate_contract(z_up);
    report["transfer_contract"] = {
        {"spaces", "source_mesh and mesh are both in the skeleton's armature space, converted by the same mesh_frame "
                   "rule; no transform is applied between them"},
        {"source_weights", "uzasset.skin-weights/1 bound to source_mesh by mesh_sha256 and mesh_frame, bones by name"},
        {"method", "closest point on the closest allowed source triangle; its barycentric blend of the corner weights"},
        {"regions", "a target vertex takes only source triangles of its own region; outside every region it is unmapped"},
        {"tie_policy", "triangles within tie_tolerance_m of the closest distance tie; the lowest source triangle index wins"},
        {"degenerate_source_policy",
         o.skip_degenerate_source
             ? "zero-area source triangles (|cross| <= 1e-12 x longest squared edge) are excluded from the search and "
               "listed; their corners take weights through adjacent triangles"
             : "a zero-area source triangle refuses the whole input (skip_degenerate_source excludes and lists them)"},
        {"prune", "decreasing weight (equal weights: lower bone index first), keep max_influences, drop under min_weight, "
                  "renormalise to sum 1"}};
    report["options"] = {{"max_distance_m", o.max_distance_m}, {"tie_tolerance_m", o.tie_tolerance_m},
                         {"max_influences", o.max_influences}, {"min_weight", o.min_weight}, {"z_up", z_up},
                         {"skip_degenerate_source", o.skip_degenerate_source}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"vertices", target.mesh.positions.size()}, {"source_vertices", source.mesh.positions.size()},
                         {"source_triangles", source.mesh.triangles.size()},
                         {"skipped_degenerate_source_triangles", r.skipped_degenerate_source.size()},
                         {"bones", skeleton.bones.size()},
                         {"weighted", std::count_if(r.weights.begin(), r.weights.end(),
                                                    [](const auto& w) { return !w.empty(); })},
                         {"unmapped", r.unmapped.size()}, {"too_distant", r.too_distant.size()},
                         {"invalid", r.invalid.size()}, {"pruned_vertices", r.pruned_vertices},
                         {"max_influences_used", max_used}, {"max_weighted_distance_m", max_found},
                         {"zero_weight", d.zero_weight.size()}, {"invalid_bone", d.invalid_bone.size()},
                         {"invalid_weight", d.invalid_weight.size()}, {"not_normalized", d.not_normalized.size()},
                         {"too_many_influences", d.too_many_influences.size()}};
    report["diagnostics"] = {{"unmapped", listed(r.unmapped)}, {"too_distant", listed(r.too_distant)},
                             {"invalid", listed(r.invalid)}, {"zero_weight", listed(d.zero_weight)},
                             {"skipped_degenerate_source_triangles", listed(r.skipped_degenerate_source)},
                             {"listed_per_kind", kListed}};
    report["regions"] = std::move(per_region);
    report["files"] = {"weights.json"};
    report["weights_sha256"] = assembly::sha256_hex(document);
    report["limitations"] = {
        "A new weights candidate only: both meshes, the skeleton and the source weights are read, never changed.",
        "Closest-surface transfer; no geodesic smoothing, no inpainting of unmapped or too-distant vertices (they stay "
        "unweighted and fail the run).",
        "Vertex indices refer to the welded mesh as UzAsset3D loads it; another importer may order vertices differently.",
        "Diagnostic subset only; deformation and garment coverage in motion are judged by rig.rom and review."};
    return {std::move(report), {weights_path}, pass};
}

// ---- rig.rom ----

rig::RomOptions rom_options(const Json& p) {
    rig::RomOptions o;
    o.contact_tol_m = p.at("contact_tol_m").get<double>();
    o.joint_reach_m = p.at("joint_reach_m").get<double>();
    o.self_min_rest_gap_m = p.at("self_min_rest_gap_m").get<double>();
    o.max_self_pair_tests = p.at("max_self_pair_tests").get<std::size_t>();
    o.inversion_angle_deg = p.at("inversion_angle_deg").get<double>();
    o.stretch_limit = p.at("stretch_limit").get<double>();
    o.max_inverted_triangles = p.at("max_inverted_triangles").get<std::size_t>();
    o.max_self_intersections = p.at("max_self_intersections").get<std::size_t>();
    o.max_stretched_edge_fraction = p.at("max_stretched_edge_fraction").get<double>();
    o.max_listed = p.at("max_listed").get<std::size_t>();
    return o;
}

Json rom_options_json(const rig::RomOptions& o, bool quadruped, bool z_up) {
    return {{"quadruped", quadruped}, {"z_up", z_up}, {"contact_tol_m", o.contact_tol_m},
            {"joint_reach_m", o.joint_reach_m}, {"self_min_rest_gap_m", o.self_min_rest_gap_m},
            {"max_self_pair_tests", o.max_self_pair_tests}, {"inversion_angle_deg", o.inversion_angle_deg},
            {"stretch_limit", o.stretch_limit}, {"max_inverted_triangles", o.max_inverted_triangles},
            {"max_self_intersections", o.max_self_intersections},
            {"max_stretched_edge_fraction", o.max_stretched_edge_fraction}, {"max_listed", o.max_listed}};
}

Result rom_op(const Json& p, const std::map<std::string, fs::path>& sources) {
    const bool z_up = p.at("z_up").get<bool>();
    const MeshSource mesh = load_mesh(sources.at("mesh"), z_up);
    const JsonSource skeleton_source = load_json_source(sources.at("skeleton"));
    const JsonSource weights_source = load_json_source(sources.at("weights"));
    const JsonSource poses_source = load_json_source(sources.at("poses"));
    const rig::Skeleton skeleton = load_skeleton(skeleton_source);
    require_valid_skeleton(skeleton);
    const rig::WeightsDocument weights = rig::parse_weights_document(weights_source.text, skeleton);
    const std::string mesh_sha = mesh_identity(mesh);
    rig::require_weights_for(weights, mesh_sha, frame_name(z_up), mesh.mesh.positions.size());
    const rig::PoseSet set = rig::pose_set_from_json(poses_source.text);
    const bool quadruped = p.at("quadruped").get<bool>();
    const std::vector<std::string> required = quadruped ? rig::archetype_pose_set("quadruped").required : set.required;

    const rig::RomOptions o = rom_options(p);
    const rig::RomReport r = rig::run_rom(mesh.mesh, skeleton, weights.weights, required, set, o);
    const bool pass = r.status == "pass";

    Json poses = Json::array();
    for (const rig::PoseEvidence& e : r.poses)
        poses.push_back({{"name", e.name}, {"status", e.status}, {"failed_checks", e.failed_checks},
                         {"new_contacts", e.new_contacts}, {"self_intersections", e.self_intersections},
                         {"inverted_triangles", e.inverted_triangles}, {"stretched_edges", e.stretched_edges}});
    Json report = header("rig.rom", mesh.files);
    report["skeleton_source_files"] = skeleton_source.files;
    report["weights_source_files"] = weights_source.files;
    report["poses_source_files"] = poses_source.files;
    report["coordinate_contract"] = coordinate_contract(z_up);
    report["options"] = rom_options_json(o, quadruped, z_up);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"status", r.status},
                         {"required_from", quadruped ? "archetype quadruped inventory" : "poses file required list"},
                         {"poses_archetype", set.archetype}, {"required", r.required}, {"executed", r.executed},
                         {"missing", r.missing}, {"invalid", r.invalid}, {"extra", r.extra}, {"poses", std::move(poses)}};
    report["rom"] = Json::parse(rig::rom_report_to_json(r));
    report["limitations"] = {
        "Linear blend skinning of the given weights; dual quaternion skinning, corrective shapes and constraints are not "
        "evaluated.",
        "Contacts are evidence, not gated; garment coverage in motion, hair roots and pose renders are produced by "
        "rig.rom_evidence.",
        "The quadruped inventory rotates armature axes authored in Blender Z-up; run it with z_up on a glTF mesh.",
        "Diagnostic subset only; not a production, artistic or owner approval."};
    return {std::move(report), {}, pass};
}

// ---- rig.rom_evidence ----

constexpr const char* kRomLayersSchema = "uzasset.rom-layers/1";

// "uzasset.rom-layers/1": {"layers": [{"name": n, "materials": [domain...]}], "cover": [{"outer": n, "inner": n,
// "reach_m": r}], "follow": [{"layer": n, "bone": b, "kind": "equipment"|"hair", "vertices": [i...]}]}. A triangle
// takes the layer whose materials list its material domain; a domain may belong to one layer only; triangles of
// undeclared domains belong to no layer.
rig::LayerDeclaration parse_rom_layers(const JsonSource& source, const IndexedMesh& mesh, const rig::Skeleton& skeleton) {
    const Json doc = parse_document(source, "ROM layers");
    const auto fail = [](const std::string& what) { throw std::invalid_argument("ROM layers JSON " + what); };
    if (!doc.is_object() || doc.value("schema", std::string{}) != kRomLayersSchema)
        fail(std::string("schema must be ") + kRomLayersSchema);
    for (const auto& field : doc.items())
        if (field.key() != "schema" && field.key() != "layers" && field.key() != "cover" && field.key() != "follow")
            fail("has an unknown field " + field.key());
    if (!doc.contains("layers") || !doc.at("layers").is_array() || doc.at("layers").empty()) fail("needs a nonempty layers array");
    rig::LayerDeclaration out;
    std::map<std::string, int> by_name;
    std::map<std::uint32_t, int> domain_layer;
    for (const Json& layer : doc.at("layers")) {
        if (!layer.is_object() || !layer.contains("name") || !layer.at("name").is_string() || layer.at("name").get<std::string>().empty())
            fail("each layer needs a nonempty name");
        const std::string name = layer.at("name").get<std::string>();
        if (!by_name.emplace(name, static_cast<int>(out.names.size())).second) fail("names a layer twice: " + name);
        if (!layer.contains("materials") || !layer.at("materials").is_array() || layer.at("materials").empty())
            fail(name + ".materials must be a nonempty array of material domains");
        for (const Json& m : layer.at("materials")) {
            if (!m.is_number_unsigned()) fail(name + ".materials must be material domain indices");
            if (!domain_layer.emplace(m.get<std::uint32_t>(), static_cast<int>(out.names.size())).second)
                fail("material domain " + std::to_string(m.get<std::uint32_t>()) + " is in two layers");
        }
        out.names.push_back(name);
    }
    out.triangle_layer.assign(mesh.triangles.size(), -1);
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const std::uint32_t domain = t < mesh.material_domain.size() ? mesh.material_domain[t] : 0;
        const auto found = domain_layer.find(domain);
        if (found != domain_layer.end()) out.triangle_layer[t] = found->second;
    }
    const auto layer_index = [&](const Json& v, const std::string& where) {
        if (!v.is_string() || !by_name.contains(v.get<std::string>())) fail(where + " must name a declared layer");
        return by_name.at(v.get<std::string>());
    };
    if (doc.contains("cover")) {
        if (!doc.at("cover").is_array()) fail("cover must be an array");
        for (const Json& c : doc.at("cover")) {
            if (!c.is_object() || !c.contains("outer") || !c.contains("inner")) fail("each cover entry needs outer and inner");
            rig::CoverPair pair{layer_index(c.at("outer"), "cover.outer"), layer_index(c.at("inner"), "cover.inner"), 0.05};
            if (c.contains("reach_m")) {
                if (!c.at("reach_m").is_number()) fail("cover.reach_m must be a number");
                pair.reach_m = c.at("reach_m").get<double>();
            }
            out.cover.push_back(pair);
        }
    }
    if (doc.contains("follow")) {
        if (!doc.at("follow").is_array()) fail("follow must be an array");
        for (const Json& f : doc.at("follow")) {
            if (!f.is_object() || !f.contains("layer") || !f.contains("bone") || !f.contains("kind"))
                fail("each follow entry needs layer, bone and kind");
            rig::FollowDeclaration d;
            d.layer = layer_index(f.at("layer"), "follow.layer");
            if (!f.at("bone").is_string()) fail("follow.bone must be a bone name");
            const auto bone = std::find_if(skeleton.bones.begin(), skeleton.bones.end(),
                                           [&](const rig::Bone& b) { return b.name == f.at("bone").get<std::string>(); });
            if (bone == skeleton.bones.end()) fail("follow names a bone missing from the skeleton: " + f.at("bone").get<std::string>());
            d.bone = static_cast<int>(bone - skeleton.bones.begin());
            if (!f.at("kind").is_string()) fail("follow.kind must be a string");
            d.kind = f.at("kind").get<std::string>();
            if (f.contains("vertices")) {
                if (!f.at("vertices").is_array()) fail("follow.vertices must be an array");
                for (const Json& v : f.at("vertices")) {
                    if (!v.is_number_unsigned() || v.get<std::uint64_t>() >= mesh.positions.size())
                        fail("follow.vertices has an index out of range");
                    d.vertices.push_back(v.get<std::uint32_t>());
                }
            }
            out.follow.push_back(std::move(d));
        }
    }
    rig::validate_layers(out, mesh, skeleton);
    return out;
}

// File-name-safe pose name: letters, digits, '-' and '_' kept, anything else '_'.
std::string safe_name(const std::string& name) {
    std::string out;
    for (const char c : name)
        out += (std::isalnum(static_cast<unsigned char>(c)) && static_cast<unsigned char>(c) < 128) || c == '-' || c == '_' ? c : '_';
    return out.empty() ? "pose" : out;
}

void write_bytes(const fs::path& path, const std::string& bytes) {
    if (fs::exists(path)) throw std::runtime_error("Output exists; existing files are never overwritten: " + utf8(path));
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file || !file.write(bytes.data(), static_cast<std::streamsize>(bytes.size())) || !file.flush())
        throw std::runtime_error("Cannot write " + utf8(path));
}

// The capability labels of the rig family: what runs natively, what is evidence only and what needs an adapter.
nlohmann::ordered_json capability_labels() {
    const auto entry = [](const char* name, const char* status, const char* detail) {
        nlohmann::ordered_json j;
        j["name"] = name;
        j["status"] = status;
        j["detail"] = detail;
        return j;
    };
    nlohmann::ordered_json doc;
    doc["schema"] = "uzasset.rig-capabilities/1";
    doc["status_values"] = {{"native", "implemented in UzAsset3D and covered by its tests"},
                            {"evidence_only", "measured and reported; a reviewer or gate decides"},
                            {"adapter", "needs an external tool adapter that is not qualified here"},
                            {"unsupported", "not available"}};
    doc["capabilities"] = {
        entry("skeleton_validation", "native", "rig.validate_skeleton: structure, rigid binds (det +1), X = 0 mirror pairs"),
        entry("geodesic_weights", "native", "rig.weights / rig.weights_masked: geodesic labels, linear blend, regions"),
        entry("weight_transfer", "native",
              "rig.weights_transfer: closest-surface barycentric transfer in regions, explicit degenerate-source policy"),
        entry("linear_blend_skinning", "native", "rig.rom / rig.rom_evidence: every pose of the pose set"),
        entry("rom_contacts_intersections_stretch", "native", "rig.rom: new contacts, self-intersections, inversions, stretch"),
        entry("garment_coverage_in_motion", "native",
              "rig.rom_evidence: covered-at-rest inner vertices still covered, poking through or uncovered per pose"),
        entry("equipment_follow", "native", "rig.rom_evidence: rigid follow deviation of declared equipment layers"),
        entry("hair_root_follow", "evidence_only",
              "rig.rom_evidence: listed hair roots against their bone; strand or card dynamics are not simulated"),
        entry("pose_silhouette_png", "native", "rig.rom_evidence: deterministic orthographic layer silhouettes, 8-bit grey"),
        entry("per_pose_glb", "native", "rig.rom_evidence: one static posed GLB per executed pose, reload-verified"),
        entry("animation_glb", "unsupported",
              "the GLB writer has no animation channels; the preview is the per-pose GLB sequence"),
        entry("dual_quaternion_skinning", "unsupported", "only linear blend skinning is evaluated"),
        entry("corrective_shapes_and_constraints", "unsupported", "morph correctives, IK and constraints are not evaluated"),
        entry("control_rig_and_retarget", "adapter", "Blender or Unreal adapters; not qualified by this toolbox"),
        entry("interactive_viewer", "unsupported", "headless outputs only")};
    return doc;
}

Result rom_evidence_op(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("rig.rom_evidence requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const bool z_up = p.at("z_up").get<bool>();
    const MeshSource mesh = load_mesh(sources.at("mesh"), z_up);
    const JsonSource skeleton_source = load_json_source(sources.at("skeleton"));
    const JsonSource weights_source = load_json_source(sources.at("weights"));
    const JsonSource poses_source = load_json_source(sources.at("poses"));
    const JsonSource layers_source = load_json_source(sources.at("layers"));
    const rig::Skeleton skeleton = load_skeleton(skeleton_source);
    require_valid_skeleton(skeleton);
    const rig::WeightsDocument weights = rig::parse_weights_document(weights_source.text, skeleton);
    rig::require_weights_for(weights, mesh_identity(mesh), frame_name(z_up), mesh.mesh.positions.size());
    const rig::LayerDeclaration layers = parse_rom_layers(layers_source, mesh.mesh, skeleton);
    const rig::PoseSet set = rig::pose_set_from_json(poses_source.text);
    const bool quadruped = p.at("quadruped").get<bool>();
    const std::vector<std::string> required = quadruped ? rig::archetype_pose_set("quadruped").required : set.required;
    const rig::RomOptions o = rom_options(p);
    rig::CoverageOptions co;
    co.max_poke_through = p.at("max_poke_through").get<std::size_t>();
    co.follow_tolerance_m = p.at("follow_tolerance_m").get<double>();
    co.max_listed = o.max_listed;
    const auto resolution = p.at("resolution").get<std::uint32_t>();
    const rig::RomReport r = rig::run_rom(mesh.mesh, skeleton, weights.weights, required, set, o);

    // Posed positions of every executed pose, in report order.
    std::vector<std::vector<Vec3>> posed;
    std::vector<std::vector<rig::Mat4>> skinning;
    for (const rig::PoseEvidence& e : r.poses) {
        const auto pose = std::find_if(set.poses.begin(), set.poses.end(), [&](const rig::Pose& x) { return x.name == e.name; });
        skinning.push_back(rig::pose_skinning_matrices(skeleton, *pose));
        posed.push_back(rig::skin_positions(mesh.mesh.positions, weights.weights, skinning.back()));
    }
    const std::vector<rig::OrthoView> views =
        z_up ? std::vector<rig::OrthoView>{{"front", {1, 0, 0}, {0, 0, 1}}, {"side", {0, 1, 0}, {0, 0, 1}}}
             : std::vector<rig::OrthoView>{{"front", {1, 0, 0}, {0, 1, 0}}, {"side", {0, 0, -1}, {0, 1, 0}}};
    std::vector<const std::vector<Vec3>*> all{&mesh.mesh.positions};
    for (const auto& q : posed) all.push_back(&q);
    std::vector<rig::OrthoFrame> frames;
    for (const rig::OrthoView& v : views) frames.push_back(rig::ortho_frame(v, all, resolution));

    fs::create_directories(out);
    std::vector<fs::path> outputs;
    Json files = Json::array();
    Json pose_files = Json::array();
    Json coverage = Json::array();
    bool coverage_pass = true;
    for (std::size_t i = 0; i < r.poses.size(); ++i) {
        const std::string& name = r.poses[i].name;
        const rig::PoseCoverage c =
            rig::measure_pose_coverage(mesh.mesh, posed[i], skinning[i], skeleton, layers, name, co);
        coverage_pass = coverage_pass && c.status == "pass";
        coverage.push_back(Json::parse(rig::pose_coverage_to_json(c)));
        char prefix[8];
        std::snprintf(prefix, sizeof prefix, "%02zu_", i);
        const std::string stem = std::string(prefix) + safe_name(name);
        Json images = Json::array();
        for (std::size_t k = 0; k < views.size(); ++k) {
            const rig::GreyImage img = rig::render_silhouette(mesh.mesh, posed[i], views[k], frames[k], layers.triangle_layer,
                                                              layers.names.size());
            const std::string png = rig::encode_grey_png(img);
            const fs::path path = out / (stem + "_" + views[k].name + ".png");
            write_bytes(path, png);
            outputs.push_back(path);
            files.push_back(stem + "_" + views[k].name + ".png");
            images.push_back({{"view", views[k].name}, {"file", stem + "_" + views[k].name + ".png"},
                              {"width", img.width}, {"height", img.height}, {"sha256", assembly::sha256_hex(png)}});
        }
        IndexedMesh posed_mesh = mesh.mesh;
        posed_mesh.positions = posed[i];
        GlbWriteOptions g;
        g.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
        g.mesh_name = name;
        g.reload = [](const fs::path& file) { return load_gltf(file).mesh; };
        const GlbWriteResult glb = write_glb(posed_mesh, out / (stem + ".glb"), g);
        outputs.push_back(glb.output);
        files.push_back(stem + ".glb");
        pose_files.push_back({{"pose", name}, {"glb", stem + ".glb"}, {"glb_bytes", glb.bytes},
                              {"glb_round_trip_ok", glb.round_trip && glb.round_trip->ok}, {"images", std::move(images)}});
    }
    const std::string capabilities = capability_labels().dump(2) + '\n';
    write_bytes(out / "capabilities.json", capabilities);
    outputs.push_back(out / "capabilities.json");
    files.push_back("capabilities.json");

    const bool rom_pass = r.status == "pass";
    const bool pass = rom_pass && coverage_pass;
    Json frame_list = Json::array();
    for (std::size_t k = 0; k < views.size(); ++k)
        frame_list.push_back({{"view", views[k].name},
                              {"right", {views[k].right.x, views[k].right.y, views[k].right.z}},
                              {"up", {views[k].up.x, views[k].up.y, views[k].up.z}},
                              {"pixel_m", frames[k].pixel_m}, {"width", frames[k].width}, {"height", frames[k].height}});
    Json layer_list = Json::array();
    for (std::size_t l = 0; l < layers.names.size(); ++l)
        layer_list.push_back({{"name", layers.names[l]},
                              {"triangles", std::count(layers.triangle_layer.begin(), layers.triangle_layer.end(), static_cast<int>(l))},
                              {"grey", layers.names.size() <= 1 ? 255 : 255 - (128 * l) / (layers.names.size() - 1)}});

    Json report = header("rig.rom_evidence", mesh.files);
    report["skeleton_source_files"] = skeleton_source.files;
    report["weights_source_files"] = weights_source.files;
    report["poses_source_files"] = poses_source.files;
    report["layers_source_files"] = layers_source.files;
    report["coordinate_contract"] = coordinate_contract(z_up);
    report["options"] = rom_options_json(o, quadruped, z_up);
    report["options"]["resolution"] = resolution;
    report["options"]["max_poke_through"] = co.max_poke_through;
    report["options"]["follow_tolerance_m"] = co.follow_tolerance_m;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"status", !rom_pass ? r.status : coverage_pass ? "pass" : "fail"}, {"rom_status", r.status},
                         {"coverage_pass", coverage_pass}, {"required", r.required}, {"executed", r.executed},
                         {"missing", r.missing}, {"invalid", r.invalid}, {"extra", r.extra},
                         {"pose_files", pose_files.size()}};
    report["layers"] = std::move(layer_list);
    report["coverage"] = std::move(coverage);
    report["render_contract"] = {
        {"method", "CPU orthographic rasterisation at pixel centres with a depth buffer; one frame per view shared by "
                   "the rest mesh and every pose"},
        {"pixels", "8-bit grey PNG, background 0, layer grey 255 - 128 * index / (layers - 1), undeclared 255"},
        {"frames", std::move(frame_list)}};
    report["pose_files"] = std::move(pose_files);
    report["rom"] = Json::parse(rig::rom_report_to_json(r));
    report["capabilities"] = Json::parse(capabilities);
    report["files"] = std::move(files);
    report["limitations"] = {
        "Linear blend skinning of the given weights; coverage signs come from the face normal of the closest outer "
        "triangle, so outer layers need outward normals.",
        "Silhouettes are evidence images, not lit renders or ref_match; per-pose GLBs are static posed meshes, not an "
        "animation.",
        "Hair is measured only at its listed roots; strand and card dynamics are not simulated.",
        "Diagnostic subset only; not a production, artistic or owner approval."};
    return {std::move(report), std::move(outputs), pass};
}

Result run_rig(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources,
               const fs::path& output_dir) {
    if (operation == "rig.validate_skeleton") return validate_skeleton_op(p, sources.at("skeleton"));
    if (operation == "rig.weights" || operation == "rig.weights_masked") return weights_op(operation, p, sources, output_dir);
    if (operation == "rig.weights_transfer") return weights_transfer_op(p, sources, output_dir);
    if (operation == "rig.rom") return rom_op(p, sources);
    if (operation == "rig.rom_evidence") return rom_evidence_op(p, sources, output_dir);
    throw std::invalid_argument("Not a rig operation: " + operation);
}

std::vector<Parameter> weight_parameters() {
    const rig::WeightOptions w;
    return {number_parameter("seed_radius_m", "--seed-radius", 0.0, 10.0, w.seed_radius_m,
                             "A vertex seeds its nearest deform bone within this distance of its segment, metres", true),
            number_parameter("blend_width_m", "--blend-width", 0.0, 10.0, w.blend_width_m,
                             "Total width of the linear blend across each label interface, metres (0: rigid labels)"),
            integer_parameter("max_influences", "--max-influences", 1, 8, w.max_influences, "Influences kept per vertex"),
            number_parameter("min_weight", "--min-weight", 0.0, 0.49, w.min_weight,
                             "Smaller influences are pruned before renormalising"),
            boolean_parameter("allow_fallback", "--allow-fallback",
                              "Pass with vertices weighted by the Euclidean fallback (components without seeds)"),
            boolean_parameter("z_up", "--z-up",
                              "The skeleton is in Blender Z-up: convert mesh positions from glTF Y-up as (x, -z, y)")};
}

std::vector<Parameter> rom_parameters() {
    const rig::RomOptions r;
    return {boolean_parameter("quadruped", "--quadruped",
                            "Require the quadruped archetype inventory instead of the poses file's own required list"),
          boolean_parameter("z_up", "--z-up",
                            "The skeleton is in Blender Z-up: convert mesh positions from glTF Y-up as (x, -z, y)"),
          number_parameter("contact_tol_m", "--contact-tol", 0.0, 1.0, r.contact_tol_m, "Contact distance, metres", true),
          number_parameter("joint_reach_m", "--joint-reach", 0.0, 10.0, r.joint_reach_m,
                           "Triangle pairs this close to their label border at a joint count as articulation, metres"),
          number_parameter("self_min_rest_gap_m", "--self-min-rest-gap", 0.0, 10.0, r.self_min_rest_gap_m,
                           "A crossing counts only between triangles at least this far apart at rest, metres"),
          integer_parameter("max_self_pair_tests", "--max-self-pair-tests", 1, 1e12, r.max_self_pair_tests,
                            "Narrow-phase self-intersection pair bound per pose; reaching it makes the pose incomplete"),
          number_parameter("inversion_angle_deg", "--inversion-angle", 0.0, 180.0, r.inversion_angle_deg,
                           "A triangle normal turned beyond this from its bone's rigid turn is inverted, degrees", true),
          number_parameter("stretch_limit", "--stretch-limit", 0.0, 100.0, r.stretch_limit,
                           "Edge length ratio deviation counted as stretched", true),
          integer_parameter("max_inverted_triangles", "--max-inverted", 0, 1e12, r.max_inverted_triangles,
                            "Inverted triangles allowed per pose"),
          integer_parameter("max_self_intersections", "--max-self-intersections", 0, 1e12, r.max_self_intersections,
                            "Self-intersections allowed per pose"),
          number_parameter("max_stretched_edge_fraction", "--max-stretched-fraction", 0.0, 1.0,
                           r.max_stretched_edge_fraction, "Stretched edge fraction allowed per pose"),
          integer_parameter("max_listed", "--max-listed", 0, 100000, r.max_listed,
                            "Triangle pairs and indices listed per pose (counts stay exact)")};
}

std::vector<Parameter> rom_evidence_parameters() {
    const rig::CoverageOptions c;
    std::vector<Parameter> out = rom_parameters();
    out.push_back(integer_parameter("resolution", "--resolution", 16, 8192, 512,
                                    "Pixels along the longer side of each pose silhouette (one frame per view for every pose)"));
    out.push_back(integer_parameter("max_poke_through", "--max-poke-through", 0, 1e12, c.max_poke_through,
                                    "Covered-at-rest inner vertices allowed in front of their outer layer per pose"));
    out.push_back(number_parameter("follow_tolerance_m", "--follow-tolerance", 0.0, 1.0, c.follow_tolerance_m,
                                   "Largest rigid-follow deviation of equipment and hair roots per pose, metres"));
    return out;
}

std::vector<Descriptor> descriptors() {
    const rig::SkeletonValidationOptions s;
    const rig::TransferOptions t;
    const std::vector<std::string> labels{"rig", "diagnostic", "read_only_sources", "native_worker_process"};
    const std::vector<std::string> writing{"rig", "writes_outputs", "read_only_sources", "native_worker_process"};
    return {
        {"rig.validate_skeleton", 1, {"skeleton"},
         {number_parameter("min_bone_length_m", "--min-bone-length", 0.0, 10.0, s.min_bone_length_m,
                           "Shorter bones are reported, metres", true),
          number_parameter("bind_tolerance", "--bind-tolerance", 0.0, 1.0, s.bind_tolerance,
                           "Orthonormality, affine row and bind translation tolerance", true),
          boolean_parameter("skip_mirror", "--skip-mirror", "Do not check sided bones (.L/.R, _l/_r) for X = 0 mirror symmetry"),
          number_parameter("mirror_tolerance_m", "--mirror-tolerance", 0.0, 10.0, s.mirror_tolerance_m,
                           "Mirror deviation tolerance, metres", true)},
         labels, false, "Skeleton structure, bind matrices and mirror symmetry of a uzasset.skeleton/1 document",
         {"json"}},
        {"rig.weights", 1, {"mesh", "skeleton"}, weight_parameters(), writing, true,
         "Geodesic skin weights with a declared blend width, written as weights.json (uzasset.skin-weights/1), with "
         "zero-weight, fallback, unreachable and outside-region diagnostics",
         {"glb", "json"}},
        {"rig.weights_masked", 1, {"mesh", "skeleton", "regions"}, weight_parameters(), writing, true,
         "rig.weights restricted by per-bone regions (uzasset.weight-regions/1: vertex lists and boxes)",
         {"glb", "json", "json"}},
        {"rig.weights_transfer", 1, {"mesh", "source_mesh", "skeleton", "source_weights", "regions"},
         {number_parameter("max_distance_m", "--max-distance", 0.0, 10.0, t.max_distance_m,
                           "Limit on the distance to the source triangle selected after the deterministic tie (lowest index within "
                           "tie_tolerance_m of the closest); beyond it the vertex is too distant even when another "
                           "triangle is closer, metres",
                           true),
          number_parameter("tie_tolerance_m", "--tie-tolerance", 0.0, 1.0, t.tie_tolerance_m,
                           "Triangles within this of the closest distance tie; the lowest source triangle index wins"),
          integer_parameter("max_influences", "--max-influences", 1, 8, t.max_influences, "Influences kept per vertex"),
          number_parameter("min_weight", "--min-weight", 0.0, 0.49, t.min_weight,
                           "Smaller influences are pruned before renormalising"),
          boolean_parameter("z_up", "--z-up",
                            "The skeleton is in Blender Z-up: convert both meshes from glTF Y-up as (x, -z, y)"),
          boolean_parameter("skip_degenerate_source", "--skip-degenerate-source",
                            "Exclude zero-area (sliver) source triangles from the search and list them in the report, "
                            "instead of refusing the whole input")},
         writing, true,
         "Closest-surface barycentric transfer of uzasset.skin-weights/1 from source_mesh to mesh inside declared regions "
         "(uzasset.transfer-regions/1), written as a new weights.json with unmapped, too-distant and invalid vertices named",
         {"glb", "glb", "json", "json", "json"}},
        {"rig.rom", 1, {"mesh", "skeleton", "weights", "poses"},
         rom_parameters(),
         labels, false,
         "Range-of-motion run: linear blend skinning of the weights through every pose, with contacts, "
         "self-intersections, inversions and stretch per pose and the missing required poses named",
         {"glb", "json", "json", "json"}},
        {"rig.rom_evidence", 1, {"mesh", "skeleton", "weights", "poses", "layers"}, rom_evidence_parameters(), writing, true,
         "rig.rom plus per-pose evidence: declared garment/body coverage (poke-through depth, clearance, openings), "
         "equipment and hair-root follow, orthographic layer silhouette PNGs, one posed GLB per pose and capability labels",
         {"glb", "json", "json", "json", "json"}},
    };
}

} // namespace

Family rig_family() { return {descriptors(), &run_rig}; }

} // namespace uzasset::ops
