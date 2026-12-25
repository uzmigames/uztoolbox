// export.fbx: a scene document (fbx_scene.hpp) to binary FBX. Every file is read back with ufbx and compared with the
// scene before the first one is written to the disk.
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

Json check(const Written& file, const fbx::Scene& expected, bool clip, bool& pass) {
    const fbx::File back = fbx::read_fbx(file.bytes);
    const fbx::Difference d = fbx::compare_scenes(expected, back.scene, clip);
    std::vector<std::string> wrong = d.unequal;
    for (const auto& [kind, value] : d.largest)
        if (!(value <= limits().at(kind))) wrong.push_back(kind + " " + std::to_string(value) + " is over the limit");
    if (back.facts.bind_place_mm > limits().at("bone_place_mm") || back.facts.bind_turn_deg > limits().at("bone_turn_deg")) wrong.push_back("the bind matrices do not match the rest pose");
    for (const std::string& w : back.facts.warnings) wrong.push_back("ufbx warns: " + w);
    pass = pass && wrong.empty();
    return {{"file", file.name}, {"bytes", file.bytes.size()}, {"sha256", assembly::sha256_hex(file.bytes)}, {"ok", wrong.empty()}, {"largest_difference", d.largest}, {"mismatches", wrong}};
}

Result export_fbx(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.fbx requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    std::ifstream in(sources.at("input"), std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the scene file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the scene file");
    Json source_files = Json::array({{{"path", utf8(sources.at("input"))}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}}});
    fbx::Scene scene = fbx::parse_scene(bytes);
    bytes = {};

    const fbx::WriteOptions options{p.at("metres").get<bool>()};
    const bool tangents = p.at("tangents").get<bool>(), keep_root = p.at("keep_root").get<bool>();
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
        checks.push_back(check(files.back(), scene, false, pass));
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
    report["options"] = {{"metres", options.metres}, {"tangents", tangents}, {"keep_root", keep_root}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", scene.name}, {"vertices", vertices}, {"polygons", polygons}, {"bones", scene.bones.size()}, {"clips", clips.size()}, {"files", names.size()}, {"bytes", total}};
    report["verification"] = {{"reader", "pinned ufbx 0.14.3"}, {"ok", pass}, {"limits", limits()}, {"files", std::move(checks)}};
    report["files"] = std::move(names);
    report["limitations"] = {
        "Meshes, one skeleton, weights and clips with a key on every frame; no blend shapes, cameras, lights, sockets or levels of detail in one file.",
        "FBX has no roughness and metallic channel that every engine reads: the maps are named, not embedded, and no ORM map is named.",
        "Read back with one reader. How an engine imports the file is checked in the engine, not by this report."};
    return {std::move(report), std::move(written), pass};
}

Result run_fbx(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) { return export_fbx(p, sources, out); }

} // namespace

Family fbx_family() {
    return {{{"export.fbx", 1, {"input"},
              {boolean_parameter("metres", "--metres", "Write metres instead of centimetres"),
               boolean_parameter("tangents", "--tangents", "Write MikkTSpace tangents (needs a UV layer and normals, triangles and quads)"),
               boolean_parameter("keep_root", "--keep-root", "Keep the axes of the bone 'root' instead of turning them to the axes of the world")},
              {"export", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
              "Binary FBX from a uzasset.scene/1 document: <name>.fbx with meshes, UVs, normals, material slots, skeleton and weights, and "
              "A_<name>_<clip>.fbx per clip; every file read back with ufbx and compared before publishing",
              {"uzscene"}}},
            &run_fbx};
}

} // namespace uzasset::ops
