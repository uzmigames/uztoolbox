// skin.trim: the bones a worn piece uses, and nothing more.
#include "uzasset/assembly.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/skin_trim.hpp"

#include <algorithm>
#include <fstream>
#include <set>

namespace uzasset::ops {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string utf8(const fs::path& p) {
    const auto s = p.generic_u8string();
    return {s.begin(), s.end()};
}

fs::path utf8_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

struct ManifestPiece {
    trim::Piece piece;                // levels empty: the paths lie in `files` as they were written
    std::vector<std::string> files;
};

struct Manifest {
    std::string name;
    std::vector<ManifestPiece> pieces;
};

void check_name(const std::string& name) {
    const bool fine = !name.empty() && name.size() <= 100 && name.front() != '.' && name.back() != '.' &&
                      std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-' || c == '.'; });
    if (!fine) throw std::invalid_argument("A name is a file name of letters, digits, '_', '-' and '.': '" + name + "'");
}

Manifest parse_manifest(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::parse_error& e) {
        throw std::invalid_argument(std::string("The manifest is not JSON: ") + e.what());
    }
    const auto known = [](const Json& object, const std::set<std::string>& keys, const std::string& what) {
        if (!object.is_object()) throw std::invalid_argument(what + " has to be an object");
        for (const auto& [key, value] : object.items())
            if (!keys.count(key)) throw std::invalid_argument(what + ": unknown key '" + key + "'");
    };
    const auto list = [](const Json& object, const char* key) {
        std::vector<std::string> out;
        if (!object.contains(key)) return out;
        if (!object[key].is_array()) throw std::invalid_argument(std::string("'") + key + "' has to be a list of texts");
        for (const Json& v : object[key]) {
            if (!v.is_string() || v.get<std::string>().empty()) throw std::invalid_argument(std::string("'") + key + "' has to be a list of texts");
            out.push_back(v.get<std::string>());
        }
        return out;
    };
    known(doc, {"schema", "name", "pieces"}, "The manifest");
    if (doc.value("schema", Json()) != "uzasset.skin-trim/1") throw std::invalid_argument("The manifest has to say \"schema\": \"uzasset.skin-trim/1\"");
    if (!doc.contains("pieces") || !doc["pieces"].is_array() || doc["pieces"].empty()) throw std::invalid_argument("The manifest names no pieces");
    Manifest m;
    std::set<std::string> names;
    for (const Json& p : doc["pieces"]) {
        known(p, {"name", "levels", "nodes", "keep"}, "A piece");
        if (!p.contains("name") || !p["name"].is_string()) throw std::invalid_argument("A piece has no name");
        ManifestPiece piece;
        piece.piece.name = p["name"].get<std::string>();
        check_name(piece.piece.name);
        if (!names.insert(piece.piece.name).second) throw std::invalid_argument("Two pieces named '" + piece.piece.name + "'");
        piece.files = list(p, "levels");
        if (piece.files.empty()) throw std::invalid_argument("'" + piece.piece.name + "' has no levels");
        piece.piece.nodes = list(p, "nodes");
        piece.piece.keep = list(p, "keep");
        m.pieces.push_back(std::move(piece));
    }
    if (doc.contains("name") && !doc["name"].is_string()) throw std::invalid_argument("'name' has to be a text");
    m.name = doc.value("name", m.pieces.front().piece.name);
    check_name(m.name);
    return m;
}

// The job service copies the files into the job, so there they have to lie beside or below the manifest.
std::optional<SourceTree> manifest_tree(const std::string&, const std::string& input, const std::string& text) {
    const auto slash = input.rfind('/');
    SourceTree tree{slash == std::string::npos ? std::string() : input.substr(0, slash), {}};
    for (const ManifestPiece& piece : parse_manifest(text).pieces)
        for (const std::string& file : piece.files) {
            bool leaves = file.find_first_of(":\\") != std::string::npos;
            for (std::size_t begin = 0; begin <= file.size();) {
                const std::size_t end = std::min(file.find('/', begin), file.size());
                const std::string part = file.substr(begin, end - begin);
                leaves = leaves || part.empty() || part == "." || part == "..";
                begin = end + 1;
            }
            if (leaves) throw SourceTreeEscape("A level leaves the folder of the manifest: " + file);
            if (std::find(tree.files.begin(), tree.files.end(), file) == tree.files.end()) tree.files.push_back(file);
        }
    return tree;
}

void write_file(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("Cannot write " + utf8(path.filename()));
}

Result run_trim(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("skin.trim requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const fs::path& source = sources.at("manifest");
    std::ifstream in(source, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open the manifest");
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Manifest m = parse_manifest(text);

    std::vector<trim::Trimmed> pieces;
    for (ManifestPiece& piece : m.pieces) {
        for (const std::string& file : piece.files) piece.piece.levels.push_back(source.parent_path() / utf8_path(file));
        pieces.push_back(trim::trim_piece(piece.piece));
    }
    const std::vector<trim::Bone> skeleton = trim::unite(pieces);
    Json warnings = Json::array();
    if (skeleton.size() > trim::kEngineBones) {
        const std::string what = std::to_string(skeleton.size()) + " bones together; UzEngine takes " + std::to_string(trim::kEngineBones);
        if (p.at("uzengine").get<bool>()) throw std::invalid_argument(what);
        warnings.push_back(what);
    } else if (skeleton.size() >= trim::kWarnBones) {
        warnings.push_back(std::to_string(skeleton.size()) + " bones together, near the " + std::to_string(trim::kEngineBones) + " that UzEngine takes");
    }

    Json source_files = Json::array({{{"path", utf8(source)}, {"bytes", text.size()}, {"sha256", assembly::sha256_hex(text)}}});
    Json tree_files = Json::array();    // apart from source_files: the job service wants there the manifest alone
    std::map<std::string, Json> hashed;  // several pieces may lie in one file
    std::vector<fs::path> written;
    Json files = Json::array(), list = Json::array();
    fs::create_directories(out);
    for (trim::Trimmed& piece : pieces) {
        Json levels = Json::array(), bones = Json::array();
        for (trim::Level& level : piece.levels) {
            Json& entry = hashed[utf8(level.source)];
            if (entry.is_null()) {
                entry = {{"path", utf8(level.source)}, {"bytes", level.source_bytes}, {"sha256", assembly::sha256_file(level.source)}};
                tree_files.push_back(entry);
            }
            write_file(out / utf8_path(level.file), level.bytes);
            written.push_back(out / utf8_path(level.file));
            files.push_back(level.file);
            if (!level.clips_dropped.empty()) warnings.push_back(level.file + ": " + std::to_string(level.clips_dropped.size()) + " clips move no bone of the piece and are not in it");
            if (!level.clips_shorter.empty()) warnings.push_back(level.file + ": " + std::to_string(level.clips_shorter.size()) + " clips end earlier, their longest track belonged to a bone that is gone");
            levels.push_back({{"file", level.file}, {"source", utf8(level.source)}, {"bytes", level.bytes.size()}, {"sha256", assembly::sha256_hex(level.bytes)},
                              {"vertices", level.vertices}, {"triangles", level.triangles}, {"clips", level.clips}, {"tracks_before", level.tracks_before},
                              {"tracks_after", level.tracks_after}, {"clips_dropped", level.clips_dropped}, {"clips_shorter", level.clips_shorter}});
            level.bytes = {};
        }
        for (const trim::Bone& b : piece.bones) bones.push_back(b.name);
        list.push_back({{"name", piece.name}, {"bones_before", piece.bones_before}, {"bones_with_weight", piece.weighted}, {"bones_after", piece.bones.size()},
                        {"bones", bones}, {"bones_removed", piece.removed}, {"levels", levels}});
    }
    Json table = Json::array();
    for (const trim::Bone& b : skeleton) table.push_back({{"name", b.name}, {"parent", b.parent}, {"rest", b.rest}, {"inverse_bind", b.inverse_bind}});
    const std::string skeleton_file = m.name + ".skeleton.json";
    write_file(out / utf8_path(skeleton_file),
               Json{{"schema", "uzasset.worn-skeleton/1"}, {"name", m.name}, {"matrices", "column-major; rest to the parent, of a root in the scene"}, {"bones", table}}.dump(1) + "\n");
    written.push_back(out / utf8_path(skeleton_file));
    files.push_back(skeleton_file);

    Json report = {{"schema_version", 1}, {"operation", "skin.trim"}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}, {"tree_files", std::move(tree_files)}};
    report["coordinate_contract"] = {{"units", "metres"}, {"frame", "glTF right-handed Y-up, as in the source; nothing is moved"}};
    report["options"] = p;
    report["pieces"] = std::move(list);
    report["together"] = {{"name", m.name}, {"pieces", pieces.size()}, {"bones", skeleton.size()}, {"file", skeleton_file}, {"uzengine_limit", trim::kEngineBones}};
    report["warnings"] = std::move(warnings);
    report["verification"] = {{"ok", true}, {"what", "every written GLB read again and laid beside its source: points, normals, UVs, weights, order of triangles, rest pose and inverse binds equal to the bit, every weight on the bone of the same name"}};
    report["files"] = std::move(files);
    report["diagnostics_pass"] = true;
    report["limitations"] = {
        "The meshes of one piece share one skin. Not supported: compressed or sparse data, pictures outside the file, material variants.",
        "Only bones without weight and their tracks go; near-zero weights still hold their bone.",
        "Cameras, lights, other meshes and unused materials of the source file are not in the result."};
    return {std::move(report), std::move(written), true};
}

} // namespace

Family skin_family() {
    return {{{"skin.trim", 1, {"manifest"},
              {boolean_parameter("uzengine", "--uzengine", "Refuse when the pieces together have more bones than UzEngine takes in one skeleton (256)")},
              {"skin", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
              "Worn pieces with only the bones they use, from a uzasset.skin-trim/1 document: per piece the GLB of every level of detail, "
              "the mesh nodes and the bones that stay without weight. Out: each level with the bones that carry weight in any level, their "
              "parents and the kept ones, only the joint numbers new and the tracks of the other bones gone, and the one skeleton of all "
              "pieces by name; a name with another parent or another rest pose is refused",
              {"json"}, &manifest_tree}},
            &run_trim};
}

} // namespace uzasset::ops
