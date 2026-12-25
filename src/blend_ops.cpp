// export.blend: a source document as a .blend, without Blender. The writer is in blend_write.cpp; here are the files, the
// paths of the pictures, the reading back and the report.
#include "uzasset/assembly.hpp"
#include "uzasset/blend_file.hpp"
#include "uzasset/blend_write.hpp"
#include "uzasset/operation_families.hpp"

#include <fstream>
#include <set>
#include <stdexcept>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

fs::path utf8_path(const std::string& text) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size())); }

std::string utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the source file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the source file");
    return bytes;
}

void check_file_name(const std::string& name) {
    bool good = !name.empty();
    for (const char c : name) good = good && static_cast<unsigned char>(c) >= 32 && std::string_view("<>:\"/\\|?*").find(c) == std::string_view::npos;
    if (!good) throw std::invalid_argument("Not usable as a file name: " + name);
}

// What was written, counted from the bytes by the reader and laid beside the document.
Json read_back(const std::string& bytes, const fbx::Scene& scene, const blend::Written& made, bool& pass) {
    const blend::File file(bytes);
    Json wrong = Json::array(), counts = Json::object();
    for (const std::string& fault : file.faults()) {
        if (wrong.size() < 20) wrong.push_back(fault);
        pass = false;
    }
    const auto same = [&](const char* what, std::size_t have, std::size_t want) {
        counts[what] = have;
        if (have == want) return;
        wrong.push_back(std::string(what) + ": " + std::to_string(have) + " instead of " + std::to_string(want));
        pass = false;
    };
    const auto rows = [&](std::string_view structure) {
        std::size_t n = 0;
        for (const blend::Block& b : file.blocks())
            if (b.code == "DATA" && file.dna().structures[static_cast<std::size_t>(b.structure)].name == structure) n += b.count;
        return n;
    };
    std::size_t vertices = 0, polygons = 0, corners = 0, weights = 0, want_vertices = 0, want_polygons = 0, want_corners = 0, want_weights = 0;
    for (const blend::Block* m : file.with_code("ME")) {
        vertices += static_cast<std::size_t>(file.number(*m, "totvert"));
        polygons += static_cast<std::size_t>(file.number(*m, "totpoly"));
        corners += static_cast<std::size_t>(file.number(*m, "totloop"));
    }
    weights = rows("MDeformWeight");
    for (const fbx::Mesh& m : scene.meshes) {
        want_vertices += m.positions.size();
        want_polygons += m.face_count();
        want_corners += m.corners.size();
        if (m.skin) want_weights += m.skin->weights.size();
    }
    same("objects", file.with_code("OB").size(), scene.meshes.size() + !scene.bones.empty());
    same("meshes", file.with_code("ME").size(), scene.meshes.size());
    same("vertices", vertices, want_vertices);
    same("polygons", polygons, want_polygons);
    same("corners", corners, want_corners);
    same("weights", weights, want_weights);
    same("materials", file.with_code("MA").size(), scene.materials.size());
    same("images", file.with_code("IM").size(), made.images);
    same("bones", rows("Bone"), scene.bones.size());
    same("actions", file.with_code("AC").size(), scene.clips.size());
    same("keys", rows("BezTriple"), made.keys);
    return {{"ok", wrong.empty()}, {"counts", counts}, {"mismatches", wrong}};
}

Result run_blend(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("export.blend requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path input = sources.at("input");
    std::string bytes = bytes_of(input);
    Json source_files = Json::array({{{"path", utf8(input)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}}});
    const fbx::Scene scene = fbx::parse_scene(bytes);
    bytes = {};
    check_file_name(scene.name);

    const bool relative = p.at("relative_pictures").get<bool>();
    const fs::path home = fs::absolute(input).parent_path();
    std::set<std::string> missing;
    blend::Options options;
    options.compress = !p.at("uncompressed").get<bool>();
    options.picture = [&](const std::string& map) {
        const fs::path file = (home / utf8_path(map)).lexically_normal();
        const bool found = fs::is_regular_file(file);
        if (!found) missing.insert(map);
        // A picture that is not there (a job sees only a copy of the document) keeps the name the document gives it.
        return relative || !found ? "//" + map : utf8(file);
    };
    blend::Written made = blend::write_blend(scene, options);

    bool pass = true;
    Json verification = read_back(made.bytes, scene, made, pass);
    const std::string name = scene.name + ".blend";
    std::vector<fs::path> written;
    fs::create_directories(out);  // also for a report that says why there is no file
    if (pass) {
        const fs::path path = out / utf8_path(name);
        std::ofstream stream(path, std::ios::binary);
        stream.write(made.bytes.data(), static_cast<std::streamsize>(made.bytes.size()));
        stream.close();
        if (!stream) throw std::runtime_error("Cannot write " + name);
        written.push_back(path);
    }
    verification["sha256"] = assembly::sha256_hex(made.bytes);

    Json report = {{"schema_version", 1}, {"operation", "export.blend"}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}};
    report["coordinate_contract"] = {{"units", "metres"}, {"frame", "right-handed Z-up, front toward -Y, as in the document"}, {"uv", "V from the bottom, as in the document"}};
    report["options"] = {{"uncompressed", !options.compress}, {"relative_pictures", relative}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", scene.name}, {"meshes", scene.meshes.size()}, {"materials", scene.materials.size()}, {"images", made.images}, {"bones", scene.bones.size()},
                         {"clips", scene.clips.size()}, {"keys", made.keys}, {"bytes", made.bytes.size()}, {"bytes_unpacked", made.plain_bytes}};
    report["verification"] = std::move(verification);
    report["missing_pictures"] = missing;
    report["notes"] = made.notes;
    report["files"] = pass ? Json::array({name}) : Json::array();
    report["limitations"] = {
        "Pictures are named, not packed. Absolute paths by default; with relative_pictures, and for a picture that was not found, the way that the document gives, which is right "
        "when the .blend lies in the folder of the document. The job service works on a copy of the document alone, so its .blend always has such paths.",
        "Tangents and the occlusion channel of an ORM map have no place in a mesh or a Principled material of Blender and are left out.",
        "Counted by a reader of its own. How Blender reads the file is checked in Blender, not by this report."};
    return {std::move(report), std::move(written), pass};
}

} // namespace

Family blend_family() {
    return {{{"export.blend", 1, {"input"},
              {boolean_parameter("uncompressed", "--uncompressed", "Write the .blend without packing it (gzip)"),
               boolean_parameter("relative_pictures", "--relative-pictures", "Name the pictures as the document does, for a .blend that will lie in the folder of the document, instead of by absolute paths")},
              {"export", "writes_outputs", "read_only_sources", "native_worker_process"}, true,
              "A .blend of Blender 5 from a uzasset.source/2 document, written without Blender: <name>.blend with objects, meshes, UV and colour layers, normals, "
              "attributes, materials with their pictures, skeleton, weights, custom values on objects and meshes, and one action per clip",
              {"uzsource"}}},
            &run_blend};
}

} // namespace uzasset::ops
