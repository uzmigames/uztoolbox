// eye.fit: a ball with a cornea, a wet edge and a knob of flesh in the place of the old eye of a head, for every level of detail.
#include "uzasset/assembly.hpp"
#include "uzasset/eye_fit.hpp"
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"
#include "uzasset/operation_families.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>

namespace uzasset::ops {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr double kBindPlaceMm = 0.01, kBindTurnDeg = 0.01;  // as export.fbx takes a file

// How far a written file may lie from what was meant, as in export.fbx.
const std::map<std::string, double> kLimits{{"position_mm", 1e-3}, {"normal_deg", 1e-3}, {"tangent_deg", 1e-3}, {"uv", 1e-9}, {"color", 1e-9},
                                            {"material", 1e-6}, {"weight", 1e-9}, {"bone_place_mm", 1e-3}, {"bone_turn_deg", 1e-4}};

std::string utf8(const fs::path& p) {
    const auto s = p.generic_u8string();
    return {s.begin(), s.end()};
}

fs::path utf8_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

void known(const Json& object, const std::set<std::string>& keys, const std::string& what) {
    if (!object.is_object()) refuse(what + " has to be an object");
    for (const auto& [key, value] : object.items())
        if (!keys.count(key)) refuse(what + ": unknown key '" + key + "'");
}

std::string text_of(const Json& object, const char* key, const std::string& what) {
    if (!object.contains(key) || !object[key].is_string() || object[key].get<std::string>().empty()) refuse(what + ": '" + key + "' has to be a text");
    return object[key].get<std::string>();
}

bool flag_of(const Json& object, const char* key, const std::string& what) {
    if (!object.contains(key)) return false;
    if (!object[key].is_boolean()) refuse(what + ": '" + key + "' has to be true or false");
    return object[key].get<bool>();
}

double number_of(const Json& object, const char* key, const std::string& what, const double* otherwise = nullptr) {
    if (!object.contains(key) && otherwise) return *otherwise;
    if (!object.contains(key) || !object[key].is_number()) refuse(what + ": '" + key + "' has to be a number");
    return object[key].get<double>();
}

fbx::Double3 three_of(const Json& object, const char* key, const std::string& what) {
    if (!object.contains(key) || !object[key].is_array() || object[key].size() != 3 || !std::all_of(object[key].begin(), object[key].end(), [](const Json& v) { return v.is_number(); }))
        refuse(what + ": '" + key + "' has to be three numbers");
    return {object[key][0].get<double>(), object[key][1].get<double>(), object[key][2].get<double>()};
}

fbx::Double3 color_of(const Json& object, const std::string& what) {
    fbx::Double3 c = three_of(object, "color", what);
    for (double& v : c) {
        if (!(v >= 0 && v <= 255)) refuse(what + ": 'color' has to be [red, green, blue], 0 to 255");
        v /= 255;
    }
    return c;
}

struct Manifest {
    std::string name;
    std::vector<std::string> levels;
    std::vector<eye::Ball> eyes;
    eye::Options options;
};

Manifest parse_manifest(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::parse_error& e) {
        refuse(std::string("The manifest is not JSON: ") + e.what());
    }
    known(doc, {"schema", "name", "levels", "eyes", "old_ball", "picture", "materials", "bulge", "lash", "edge", "knob"}, "The manifest");
    if (doc.value("schema", Json()) != "uzasset.eye-fit/1") refuse("The manifest has to say \"schema\": \"uzasset.eye-fit/1\"");
    Manifest m;
    eye::Options& o = m.options;
    m.name = text_of(doc, "name", "The manifest");
    if (m.name.size() > 100 || !std::all_of(m.name.begin(), m.name.end(), [](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_' || c == '-'); }))
        refuse("The name becomes part of the names of files: letters without accents, digits, '_' and '-': '" + m.name + "'");
    if (!doc.contains("levels") || !doc["levels"].is_array() || doc["levels"].empty()) refuse("The manifest names no levels");
    for (const Json& file : doc["levels"]) {
        if (!file.is_string() || file.get<std::string>().empty()) refuse("'levels' has to be a list of files, the finest first");
        m.levels.push_back(file.get<std::string>());
    }

    if (doc.contains("old_ball")) {
        const Json& old = doc["old_ball"];
        known(old, {"slot", "part", "fit"}, "'old_ball'");
        if (old.contains("slot") && old.contains("part")) refuse("'old_ball' is found by its slot or by its part, not by both");
        if (old.contains("slot")) o.find = {eye::Find::By::slot, text_of(old, "slot", "'old_ball'")};
        if (old.contains("part")) o.find = {eye::Find::By::part, text_of(old, "part", "'old_ball'")};
        o.fit_to_old_ball = flag_of(old, "fit", "'old_ball'");
    }
    if (!doc.contains("eyes") || !doc["eyes"].is_array() || doc["eyes"].empty()) refuse("The manifest names no eyes");
    for (const Json& e : doc["eyes"]) {
        known(e, {"id", "middle", "radius", "look", "half_turn"}, "An eye");
        eye::Ball ball;
        ball.id = text_of(e, "id", "An eye");
        const std::string at = "Eye '" + ball.id + "'";
        ball.middle = three_of(e, "middle", at), ball.radius = number_of(e, "radius", at), ball.look = three_of(e, "look", at), ball.half_turn = flag_of(e, "half_turn", at);
        m.eyes.push_back(std::move(ball));
    }

    if (!doc.contains("picture")) refuse("The manifest has no 'picture': share, iris and reach of the settings from which UzPainter paints the eye");
    known(doc["picture"], {"share", "iris", "reach"}, "'picture'");
    o.picture = {number_of(doc["picture"], "share", "'picture'"), number_of(doc["picture"], "iris", "'picture'"), number_of(doc["picture"], "reach", "'picture'", &o.picture.reach)};
    if (!doc.contains("materials")) refuse("The manifest has no 'materials'");
    known(doc["materials"], {"ball", "edge", "knob"}, "'materials'");
    o.ball_material = text_of(doc["materials"], "ball", "'materials'");
    o.edge_material = doc["materials"].contains("edge") ? text_of(doc["materials"], "edge", "'materials'") : o.ball_material + "_Edge";
    o.knob_material = doc["materials"].contains("knob") ? text_of(doc["materials"], "knob", "'materials'") : o.ball_material + "_Knob";
    o.bulge = number_of(doc, "bulge", "The manifest", &o.bulge), o.lash = number_of(doc, "lash", "The manifest", &o.lash);
    if (doc.contains("edge")) {
        known(doc["edge"], {"degrees", "color"}, "'edge'");
        o.edge_degrees = number_of(doc["edge"], "degrees", "'edge'", &o.edge_degrees);
        if (doc["edge"].contains("color")) o.edge_color = color_of(doc["edge"], "'edge'");
    }
    if (doc.contains("knob")) {
        known(doc["knob"], {"size", "color"}, "'knob'");
        o.knob = true;
        if (doc["knob"].contains("size")) o.knob_size = three_of(doc["knob"], "size", "'knob'");
        if (doc["knob"].contains("color")) o.knob_color = color_of(doc["knob"], "'knob'");
    }
    return m;
}

// The job service copies the files into the job, so there they have to lie beside or below the manifest.
std::optional<SourceTree> manifest_tree(const std::string&, const std::string& input, const std::string& text) {
    const auto slash = input.rfind('/');
    SourceTree tree{slash == std::string::npos ? std::string() : input.substr(0, slash), {}};
    for (const std::string& file : parse_manifest(text).levels) {
        bool leaves = file.find_first_of(":\\") != std::string::npos;
        for (std::size_t begin = 0; begin <= file.size();) {
            const std::size_t end = std::min(file.find('/', begin), file.size());
            const std::string part = file.substr(begin, end - begin);
            leaves = leaves || part.empty() || part == "." || part == "..";
            begin = end + 1;
        }
        if (leaves) throw SourceTreeEscape("A file leaves the folder of the manifest: " + file);
        if (std::find(tree.files.begin(), tree.files.end(), file) == tree.files.end()) tree.files.push_back(file);
    }
    return tree;
}

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open " + utf8(path));
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read " + utf8(path));
    return bytes;
}

void write_file(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("Cannot write " + utf8(path.filename()));
}

fbx::Scene read_level(const fs::path& path, const std::string& bytes, const std::string& at, Json& warnings) {
    if (bytes.rfind("Kaydara FBX Binary", 0) != 0) refuse(at + " (" + utf8(path.filename()) + ") is not a binary FBX");
    fbx::File file = fbx::read_fbx(bytes);
    for (const std::string& what : file.facts.not_read) {
        if (what.find("blend shapes") != std::string::npos) refuse(at + " has blend shapes: they would be lost, and the lids would move away from the new edge");
        warnings.push_back(at + ": not carried over: " + what);
    }
    if (!file.scene.clips.empty()) warnings.push_back(at + ": not carried over: its clips");
    file.scene.clips.clear();
    if (file.facts.bind_place_mm > kBindPlaceMm || file.facts.bind_turn_deg > kBindTurnDeg) refuse(at + " (" + utf8(path.filename()) + ") was bound in another pose than its rest pose");
    return std::move(file.scene);
}

Result run_eye(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) refuse("eye.fit requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    auto last = std::chrono::steady_clock::now();
    const auto rounded = [](double v, double steps = 1e3) { return std::round(v * steps) / steps; };
    const auto seconds = [&] {
        const auto now = std::chrono::steady_clock::now();
        const double passed = std::chrono::duration<double>(now - last).count();
        last = now;
        return rounded(passed);
    };
    const auto millimetres = [&](double v) { return rounded(v * 1000); };
    const auto place = [&](const fbx::Double3& v) { return Json{rounded(v[0], 1e6), rounded(v[1], 1e6), rounded(v[2], 1e6)}; };
    const auto bones = [&](const std::map<std::string, double>& list) {
        Json j = Json::object();
        for (const auto& [name, weight] : list) j[name] = rounded(weight, 1e6);
        return j;
    };
    const fs::path& source = sources.at("manifest");
    const std::string text = bytes_of(source);
    const Manifest m = parse_manifest(text);
    Json warnings = Json::array(), tree_files = Json::array();
    std::vector<fbx::Scene> levels;
    for (const std::string& file : m.levels) {
        const fs::path path = source.parent_path() / utf8_path(file);
        const std::string bytes = bytes_of(path);
        tree_files.push_back({{"path", utf8(path)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}});
        levels.push_back(read_level(path, bytes, "Level " + std::to_string(levels.size()), warnings));
    }
    const double read_seconds = seconds();
    const eye::Fitted fitted = eye::fit(levels, m.eyes, m.options);
    for (const std::string& w : fitted.warnings) warnings.push_back(w);
    const double fit_seconds = seconds();

    // Written, read again with ufbx and laid beside what was meant and beside the source, before the first file goes to the disk.
    std::vector<std::pair<std::string, std::string>> files;
    Json checks = Json::array(), level_list = Json::array();
    bool pass = true;
    for (std::size_t l = 0; l < fitted.levels.size(); ++l) {
        const eye::Level& level = fitted.levels[l];
        const std::string name = m.name + (l == 0 ? std::string() : "_LOD" + std::to_string(l)) + ".fbx";
        std::string bytes = fbx::write_mesh_file(level.scene);
        const fbx::File back = fbx::read_fbx(bytes);
        const fbx::Difference d = fbx::compare_scenes(level.scene, back.scene);
        std::vector<std::string> wrong = d.unequal;
        for (const auto& [kind, value] : d.largest)
            if (!(value <= kLimits.at(kind))) wrong.push_back(kind + " " + std::to_string(value) + " is over the limit");
        for (const std::string& w : eye::compare(levels[l], fitted, l, back.scene)) wrong.push_back(w);
        pass = pass && wrong.empty();
        checks.push_back({{"file", name}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}, {"ok", wrong.empty()}, {"largest_difference", d.largest}, {"mismatches", wrong}});
        files.emplace_back(name, std::move(bytes));

        std::size_t before = 0, after = 0, removed = 0;
        for (const fbx::Mesh& mesh : levels[l].meshes) before += mesh.face_count();
        for (const fbx::Mesh& mesh : level.scene.meshes) after += mesh.face_count();
        for (const auto& mesh : level.removed) removed += std::size_t(std::count(mesh.begin(), mesh.end(), true));
        Json ranges = Json::array(), eyes = Json::array(), slots = Json::array();
        for (const fbx::Material& material : level.scene.materials) slots.push_back(material.name);
        for (const eye::Range& r : level.ranges) ranges.push_back({{"object", level.scene.meshes[r.mesh].node}, {"first", r.first}, {"count", r.count}, {"eye", r.eye}, {"piece", r.what}, {"material", r.material}});
        for (const eye::EyeFacts& e : level.eyes) {
            Json opening = Json::array();
            for (const double v : e.opening_deg) opening.push_back(rounded(v, 10));
            eyes.push_back({{"eye", e.eye},
                            {"old_ball", {{"triangles", e.old_triangles}, {"middle", place(e.old_middle)}, {"radius", rounded(e.old_radius, 1e6)}, {"off_a_sphere_mm", millimetres(e.old_worst)}, {"same_weights_everywhere", e.old_rigid}}},
                            {"ball_follows", bones(e.bones)},
                            {"edge_and_knob_follow", bones(e.edge_bones)},
                            {"opening_deg", opening},
                            {"lid_over_ball_mm", {millimetres(e.lid_gap_least), millimetres(e.lid_gap_most)}},
                            {"ball_through_lid", {{"places", e.pokes}, {"of", e.probes}, {"deepest_mm", millimetres(e.poke_deepest)}}}});
            if (e.pokes != 0) warnings.push_back("Level " + std::to_string(l) + ", eye '" + e.eye + "': the ball stands through the lid at " + std::to_string(e.pokes) + " of " + std::to_string(e.probes) + " places, " + std::to_string(millimetres(e.poke_deepest)).substr(0, 5) + " mm at most");
        }
        level_list.push_back({{"file", name}, {"triangles_before", before}, {"triangles_taken_out", removed}, {"triangles_added", after + removed - before}, {"triangles", after},
                              {"bones", level.scene.bones.size()}, {"materials", slots}, {"ranges", ranges}, {"eyes", eyes}});
    }
    const double write_seconds = seconds();

    std::vector<fs::path> written;
    Json names = Json::array();
    if (pass) {
        fs::create_directories(out);
        for (const auto& [name, bytes] : files) {
            write_file(out / utf8_path(name), bytes);
            written.push_back(out / utf8_path(name));
            names.push_back(name);
        }
    }

    Json report = {{"schema_version", 1}, {"operation", "eye.fit"}, {"operation_version", 1}, {"tool_version", "0.1.0"},
                   {"source_files", Json::array({{{"path", utf8(source)}, {"bytes", text.size()}, {"sha256", assembly::sha256_hex(text)}}})}, {"tree_files", std::move(tree_files)}};
    report["coordinate_contract"] = {{"units", "metres; the files hold centimetres"}, {"frame", "right-handed Z-up, front toward -Y; nothing is moved"}};
    report["options"] = p;
    report["name"] = m.name;
    Json balls = Json::array();
    for (const eye::Ball& b : fitted.balls)
        balls.push_back({{"id", b.id}, {"middle", place(b.middle)}, {"radius", rounded(b.radius, 1e6)}, {"look", place(b.look)}, {"half_turn", b.half_turn}, {"iris_width_mm", millimetres(2 * b.radius * m.options.picture.iris)}});
    report["eyes"] = std::move(balls);
    report["size_from"] = m.options.fit_to_old_ball ? "the old ball of the finest level" : "the manifest";
    report["picture"] = {{"share", m.options.picture.share}, {"iris", m.options.picture.iris}, {"reach", m.options.picture.reach}};
    report["shade"] = {{"where", "the first colour layer, red, as it is and not sRGB; green and blue hold the same, alpha is 1"}, {"added_layer", eye::kShadeLayer},
                       {"elsewhere", "white, or what the head already had in its first layer"}, {"engine", "the shade belongs to the lids: when the eye turns, it has to stay with the head"}};
    report["levels"] = std::move(level_list);
    report["seconds"] = {{"read", read_seconds}, {"fit", fit_seconds}, {"write_and_check", write_seconds}};
    report["warnings"] = std::move(warnings);
    report["verification"] = {{"ok", pass}, {"files", std::move(checks)},
                              {"what", "every FBX read again with ufbx: equal to what was meant, and every face of the source that was not taken out equal in points, normals, UVs, colours, material and "
                                       "weights by the name of the bone, in the same order; the bones at the same place; what was taken out lay at the balls"}};
    report["files"] = std::move(names);
    report["diagnostics_pass"] = pass;
    report["limitations"] = {"Binary FBX in and out. Refused: blend shapes, an old ball that is not found, lids that do not close round the ball, weights bound in another pose than the rest pose.",
                             "Edge, knob and shade fit the pose of the file: lids that close need them moved by their bones, and the shade does not change with them.",
                             "The maps are not here: UzPainter.exe eye paints them. Edge and knob have no maps; their materials carry one colour."};
    return {std::move(report), std::move(written), pass};
}

} // namespace

Family eye_family() {
    return {{{"eye.fit", 1, {"manifest"}, {},
              {"geometry", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
              "A good eye put into a head that exists, from a uzasset.eye-fit/1 document: the old ball out; a ball with a cornea and the shade of the lids in its vertex colours, a wet edge "
              "between lid and ball and a knob of flesh at the inner corner in, for every level of detail, as material slots of their own. The rest of the head stays as it is. "
              "The UV fits the picture that UzPainter.exe eye paints. Out: <name>.fbx and <name>_LOD<n>.fbx",
              {"json"}, &manifest_tree}},
            &run_eye};
}

} // namespace uzasset::ops
