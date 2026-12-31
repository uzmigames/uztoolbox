// export.fbx: a scene document (fbx_scene.hpp) to binary FBX. Every file is read back with ufbx and compared with the
// scene before the first one is written to the disk. import.fbx: an FBX to a scene document.
#include "uzasset/assembly.hpp"
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"
#include "uzasset/operation_families.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

// How far a file may lie from its scene when it is read back. Mesh and rest pose are stored as doubles, the keys of a
// clip as floats, whose rounding adds up along a chain of bones.
const std::map<std::string, double>& limits() {
    static const std::map<std::string, double> values = {
        {"position_mm", 1e-3}, {"normal_deg", 1e-3}, {"tangent_deg", 1e-3}, {"uv", 1e-9}, {"color", 1e-9}, {"material", 1e-6}, {"weight", 1e-9},
        {"bone_place_mm", 1e-3}, {"bone_turn_deg", 1e-4}, {"clip_place_mm", 1e-2}, {"clip_turn_deg", 1e-3}, {"clip_scale", 1e-6}};
    return values;
}

// How far the rest pose of a file may lie from the pose its weights were bound in; Blender's files come to 0.002 mm.
constexpr double kBindPlaceMm = 0.01, kBindTurnDeg = 0.01;

struct Written {
    std::string name, bytes;
};

fs::path utf8_path(const std::string& text) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size())); }
std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

void check_file_name(const std::string& name) {
    const bool bad = name.find_first_of("<>:\"/\\|?*") != std::string::npos || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; });
    if (bad) throw std::invalid_argument("Not usable as a file name: " + name);
}

// The mesh name without the prefix of its kind: SKM_AbyssalGoatfiend -> AbyssalGoatfiend.
std::string asset_name(const std::string& name) {
    for (const std::string prefix : {"SKM_", "SK_", "SM_"})
        if (name.size() > prefix.size() && name.rfind(prefix, 0) == 0) return name.substr(prefix.size());
    return name;
}

Json check(const Written& file, const fbx::Scene& expected, bool clip, bool& pass, bool levels = false) {
    const fbx::File back = fbx::read_fbx(file.bytes);
    const fbx::Difference d = fbx::compare_scenes(expected, back.scene, clip);
    std::vector<std::string> wrong = d.unequal;
    for (const auto& [kind, value] : d.largest)
        if (!(value <= limits().at(kind))) wrong.push_back(kind + " " + std::to_string(value) + " is over the limit");
    if (back.facts.bind_place_mm > limits().at("bone_place_mm") || back.facts.bind_turn_deg > limits().at("bone_turn_deg")) wrong.push_back("the bind matrices do not match the rest pose");
    const auto& other = back.facts.not_read;
    if (levels != std::any_of(other.begin(), other.end(), [](const std::string& what) { return what.find("groups of levels") != std::string::npos; })) wrong.push_back("the group of levels of detail");
    for (const std::string& w : back.facts.warnings) wrong.push_back("ufbx warns: " + w);
    pass = pass && wrong.empty();
    return {{"file", file.name}, {"bytes", file.bytes.size()}, {"sha256", assembly::sha256_hex(file.bytes)}, {"ok", wrong.empty()}, {"largest_difference", d.largest}, {"mismatches", wrong}};
}

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the source file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the source file");
    return bytes;
}

Json source_entry(const fs::path& path, const std::string& bytes) {
    return Json::array({{{"path", utf8(path)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}}});
}

Result export_fbx(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.fbx requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    std::string bytes = bytes_of(sources.at("input"));
    Json source_files = source_entry(sources.at("input"), bytes);
    fbx::Scene scene = fbx::parse_scene(bytes);
    bytes = {};

    const fbx::WriteOptions options{p.at("metres").get<bool>(), p.at("levels").get<bool>()};
    const bool tangents = p.at("tangents").get<bool>(), keep_root = p.at("keep_root").get<bool>();
    const std::size_t bones_in_document = scene.bones.size();
    const bool trim_bones = p.at("trim_bones").get<bool>();
    fbx::keep_for_fbx(scene, trim_bones);
    if (!keep_root) fbx::straighten_root(scene);
    if (tangents) fbx::add_tangents(scene);
    check_file_name(scene.name);

    std::vector<Written> files;
    Json checks = Json::array();
    bool pass = true;
    std::size_t vertices = 0, polygons = 0;
    for (const auto& m : scene.meshes) {
        vertices += m.positions.size();
        polygons += m.face_count();
    }
    const std::vector<fbx::Clip> clips = std::move(scene.clips);
    scene.clips.clear();
    if (!scene.meshes.empty()) {
        files.push_back({scene.name + ".fbx", fbx::write_mesh_file(scene, options)});
        const auto bones = scene.bones;
        if (std::none_of(scene.meshes.begin(), scene.meshes.end(), [](const auto& m) { return m.skin.has_value(); })) scene.bones.clear();  // not in the file
        checks.push_back(check(files.back(), scene, false, pass, options.levels));
        scene.bones = bones;
        scene.meshes.clear();
    }
    for (const fbx::Clip& clip : clips) {
        check_file_name(clip.name);
        scene.clips = {clip};
        files.push_back({"A_" + asset_name(scene.name) + "_" + clip.name + ".fbx", fbx::write_clip_file(scene, 0, options)});
        scene.clips[0].name = "Scene";  // the name of the take in the file; the name of the clip is that of the file
        checks.push_back(check(files.back(), scene, true, pass));
    }
    std::size_t total = 0;
    std::vector<fs::path> written;
    Json names = Json::array();
    fs::create_directories(out);  // also for a report that says why there is no file
    if (pass) {
        for (const Written& f : files) {
            const fs::path path = out / utf8_path(f.name);
            std::ofstream stream(path, std::ios::binary);
            stream.write(f.bytes.data(), static_cast<std::streamsize>(f.bytes.size()));
            stream.close();
            if (!stream) throw std::runtime_error("Cannot write " + f.name);
            written.push_back(path);
            names.push_back(f.name);
            total += f.bytes.size();
        }
    }
    Json report = {{"schema_version", 1}, {"operation", "export.fbx"}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}};
    report["coordinate_contract"] = {{"units", options.metres ? "metres (UnitScaleFactor 100)" : "centimetres (UnitScaleFactor 1)"},
                                     {"source_frame", "metres, right-handed Z-up, front toward -Y"},
                                     {"file_frame", "FBX 7.4 binary, Y-up, front toward +Z; points keep their Z-up numbers under objects turned by -90 degrees about X"},
                                     {"uv", "V from the bottom, as in the scene"}};
    report["options"] = {{"metres", options.metres}, {"tangents", tangents}, {"keep_root", keep_root}, {"levels", options.levels}, {"trim_bones", trim_bones}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", scene.name}, {"vertices", vertices}, {"polygons", polygons}, {"bones", scene.bones.size()}, {"bones_left_out", bones_in_document - scene.bones.size()}, {"clips", clips.size()}, {"files", names.size()}, {"bytes", total}};
    report["verification"] = {{"reader", "pinned ufbx 0.14.3"}, {"ok", pass}, {"limits", limits()}, {"files", std::move(checks)}};
    report["files"] = std::move(names);
    report["limitations"] = {
        "Meshes, one skeleton, weights and clips with a key on every frame; no blend shapes, cameras, lights or sockets; levels of detail in one file only for meshes without weights.",
        "FBX has no roughness and metallic channel that every engine reads: the maps are named, not embedded, and no ORM map is named.",
        "Read back with one reader. How an engine imports the file is checked in the engine, not by this report."};
    return {std::move(report), std::move(written), pass};
}

Result import_fbx(const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("import.fbx requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path& source = sources.at("input");
    std::string bytes = bytes_of(source);
    Json source_files = source_entry(source, bytes);
    fbx::File file = fbx::read_fbx(bytes);
    bytes = {};
    fbx::Scene& scene = file.scene;
    const fbx::FileFacts& facts = file.facts;
    if (scene.name.empty()) scene.name = utf8(source.stem());
    check_file_name(scene.name);

    // The weights hold for the rest pose of the scene; a file saved in another pose would come out bent.
    std::vector<std::string> wrong;
    if (facts.bind_place_mm > kBindPlaceMm || facts.bind_turn_deg > kBindTurnDeg)
        wrong.push_back("the skeleton does not stand where the weights were bound: " + std::to_string(facts.bind_place_mm) + " mm, " + std::to_string(facts.bind_turn_deg) + " degrees");
    const std::string document = fbx::serialize_scene(scene);
    const fbx::Difference d = fbx::compare_scenes(scene, fbx::parse_scene(document));
    for (const std::string& w : d.unequal) wrong.push_back("the document: " + w);
    for (const auto& [kind, value] : d.largest)
        if (!(value <= limits().at(kind))) wrong.push_back("the document: " + kind + " " + std::to_string(value) + " is over the limit");

    Json meshes = Json::array(), clips = Json::array();
    std::size_t vertices = 0, polygons = 0;
    for (const fbx::Mesh& m : scene.meshes) {
        vertices += m.positions.size();
        polygons += m.face_count();
        Json slots = Json::array(), uv = Json::array(), colors = Json::array();
        for (const auto i : m.materials) slots.push_back(scene.materials[i].name);
        for (const auto& l : m.uv_layers) uv.push_back(l.name);
        for (const auto& l : m.color_layers) colors.push_back(l.name);
        meshes.push_back({{"object", m.node}, {"mesh", m.name}, {"vertices", m.positions.size()}, {"polygons", m.face_count()}, {"materials", slots}, {"uv", uv}, {"colors", colors},
                          {"tangents", !m.corner_tangents.empty()}, {"weights", m.skin ? m.skin->weights.size() : 0}});
    }
    for (std::size_t i = 0; i < scene.clips.size(); ++i)
        clips.push_back({{"name", scene.clips[i].name}, {"fps", scene.clips[i].fps}, {"frames", scene.clips[i].frames}, {"start_s", facts.clip_starts[i]}});
    fs::create_directories(out);
    std::vector<fs::path> written;
    if (wrong.empty()) {
        const fs::path path = out / utf8_path(scene.name + ".uzsource");
        std::ofstream stream(path, std::ios::binary);
        stream.write(document.data(), static_cast<std::streamsize>(document.size()));
        stream.close();
        if (!stream) throw std::runtime_error("Cannot write the scene file");
        written.push_back(path);
    }
    Json report = {{"schema_version", 1}, {"operation", "import.fbx"}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}};
    report["coordinate_contract"] = {{"units", "metres"}, {"frame", "right-handed Z-up, front toward -Y"}, {"source_unit_metres", facts.unit_metres},
                                     {"placement", "meshes in the world: the objects have no place of their own any more"}};
    report["diagnostics_pass"] = wrong.empty();
    report["summary"] = {{"name", scene.name}, {"vertices", vertices}, {"polygons", polygons}, {"materials", scene.materials.size()}, {"bones", scene.bones.size()}, {"clips", scene.clips.size()}};
    report["meshes"] = std::move(meshes);
    report["clips"] = std::move(clips);
    report["file"] = {{"creator", facts.creator}, {"version", facts.version}, {"fps", facts.fps}, {"top_nodes", facts.top_nodes}, {"curves", facts.curves}, {"keys_between_frames", facts.keys_off_frames},
                      {"rest_scale", facts.rest_scale}, {"bind_place_mm", facts.bind_place_mm}, {"bind_turn_deg", facts.bind_turn_deg}, {"warnings", facts.warnings}};
    report["not_read"] = facts.not_read;
    report["mismatches"] = wrong;
    report["document"] = {{"bytes", document.size()}, {"sha256", assembly::sha256_hex(document)}};
    report["files"] = written.empty() ? Json::array() : Json::array({scene.name + ".uzsource"});
    report["limitations"] = {
        "Read: meshes, UV and colour layers, normals, tangents, material slots with the names of their maps, one skeleton, weights, and clips sampled on every frame.",
        "What the file holds beyond that is named under not_read. The scale of a bone at rest is dropped; rest_scale says how far it was from 1.",
        "Roughness is computed from the shininess of the old material model of FBX; images are named, not copied."};
    return {std::move(report), std::move(written), wrong.empty()};
}

Result run_fbx(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    return operation == "import.fbx" ? import_fbx(sources, out) : export_fbx(p, sources, out);
}

} // namespace

Family fbx_family() {
    return {{{"export.fbx", 1, {"input"},
              {boolean_parameter("metres", "--metres", "Write metres instead of centimetres"),
               boolean_parameter("tangents", "--tangents", "Write MikkTSpace tangents (needs a UV layer and normals, triangles and quads)"),
               boolean_parameter("keep_root", "--keep-root", "Keep the axes of the bone 'root' instead of turning them to the axes of the world"),
               boolean_parameter("levels", "--levels", "The meshes are levels of detail of one object, the finest first: under one group with the name of the scene (no weights)"),
               boolean_parameter("trim_bones", "--trim-bones", "A worn piece: only the bones that carry weight in a mesh of the scene and their parents, in the mesh and in the clips")},
              {"export", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
              "Binary FBX from a uzasset.source/2 document (version 1 is read too): <name>.fbx with meshes, UVs, normals, material slots, skeleton and weights, and "
              "A_<name>_<clip>.fbx per clip; every file read back with ufbx and compared before publishing",
              {"uzsource"}},
             {"import.fbx", 1, {"input"}, {},
              {"import", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
              "An FBX as a uzasset.source/2 document: <first mesh object>.uzsource with meshes in world space, UVs, normals, colours, material slots, "
              "skeleton, weights and clips, in metres and Z-up whatever the axes and the unit of the file",
              {"fbx"}}},
            &run_fbx};
}

} // namespace uzasset::ops
