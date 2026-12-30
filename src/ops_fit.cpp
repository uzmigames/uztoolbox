// One mesh of a piece of equipment on every body (docs/fitting.md).
// fit.ties: a piece holds on to the fitting body it was made on. fit.shape: its shape, weights and bones on other bodies, and all of them as morphs.
#include "uzasset/fitting.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/source_ops.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
using fbx::Attribute;
using fitting::Triangle;
using fitting::Vec;

constexpr const char* kTiesName = "fit_ties";  // property of the piece in a ties document: how many places for each point

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

void known(const Json& object, const std::string& where, const std::set<std::string>& names) {
    if (!object.is_object()) refuse(where + " must be an object");
    for (const auto& item : object.items())
        if (!names.contains(item.key())) refuse(where + " does not know " + item.key());
}

std::string text(const Json& object, const std::string& where, const char* name, const std::string& fallback) {
    if (!object.contains(name)) return fallback;
    if (!object.at(name).is_string() || object.at(name).get<std::string>().empty()) refuse(where + "." + name + " must be a text");
    return object.at(name).get<std::string>();
}

double number(const Json& object, const std::string& where, const char* name, double fallback, double least, double most) {
    if (!object.contains(name)) return fallback;
    const double v = object.at(name).is_number() ? object.at(name).get<double>() : NAN;
    if (!(v >= least && v <= most)) refuse(where + "." + name + " is out of its range");
    return v;
}

const fbx::Mesh& named(const fbx::Scene& scene, const std::string& name, const std::string& where) {
    if (name.empty() && scene.meshes.size() == 1) return scene.meshes.front();
    if (name.empty()) refuse(where + " has several meshes: name one");
    for (const fbx::Mesh& m : scene.meshes)
        if (m.name == name || m.node == name) return m;
    refuse(where + " has no mesh " + name);
}

const Attribute* attribute(const fbx::Mesh& mesh, const std::string& name, Attribute::Domain domain) {
    for (const Attribute& a : mesh.attributes)
        if (a.name == name && a.domain == domain) return &a;
    return nullptr;
}

// Polygons as fans; faces: only those with 1.
std::vector<Triangle> triangles_of(const fbx::Mesh& mesh, const Attribute* faces = nullptr) {
    std::vector<Triangle> out;
    for (std::size_t f = 0; f < mesh.face_count(); ++f) {
        if (faces && faces->values[f] == 0) continue;
        const std::uint32_t first = mesh.face_offsets[f];
        for (std::uint32_t c = first + 2; c < mesh.face_offsets[f + 1]; ++c) out.push_back({mesh.corners[first], mesh.corners[c - 1], mesh.corners[c]});
    }
    if (out.empty()) refuse("mesh " + mesh.name + " has no triangle to use");
    return out;
}

std::string checksum(const std::vector<Triangle>& triangles) {
    return assembly::sha256_hex(std::string(reinterpret_cast<const char*>(triangles.data()), triangles.size() * sizeof(Triangle)));
}

std::string column(const char* name, std::uint32_t k) { return std::string(name) + (k < 10 ? "0" : "") + std::to_string(k); }

fitting::Piece piece_of(const fbx::Mesh& mesh, const std::string& group, const std::string& stiffness, bool must_have) {
    fitting::Piece piece{mesh.positions, triangles_of(mesh), std::vector<int>(mesh.positions.size(), -1), std::vector<double>(mesh.positions.size(), 0)};
    const auto values = [&](const std::string& name) {
        const Attribute* a = attribute(mesh, name, Attribute::Domain::vertex);
        if (!a && must_have) refuse("mesh " + mesh.name + " has no attribute " + name + " on its points");
        return a;
    };
    if (const Attribute* a = values(group)) std::transform(a->values.begin(), a->values.end(), piece.group.begin(), [](double v) { return static_cast<int>(v); });
    if (const Attribute* a = values(stiffness)) piece.stiffness = a->values;
    return piece;
}

Json read_json(const fs::path& path, const char* role, Json& source_files) {
    Json file = Json::parse(read_source(path, role, source_files));
    if (!file.is_object()) refuse(std::string(role) + " must be an object");
    return file;
}

Json header(const char* operation, Json source_files, const Json& options) { return {{"operation", operation}, {"source_files", std::move(source_files)}, {"options", options}}; }

void write_scene(const fs::path& path, const fbx::Scene& scene) {
    const std::string bytes = fbx::serialize_scene(scene);
    write_file(path, bytes.data(), bytes.size());
}

Result run_ties(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("fit.ties", out);
    Json source_files = Json::array();
    const fbx::Scene input = read_scene(sources.at("input"), "input", source_files), carrier = read_scene(sources.at("body"), "body", source_files);
    const Json how = read_json(sources.at("how"), "how", source_files);
    known(how, "how", {"mesh", "body", "group", "stiffness", "leave_out"});
    fbx::Mesh mesh = named(input, text(how, "how", "mesh", ""), "input");
    fbx::Mesh body = named(carrier, text(how, "how", "body", ""), "body");
    if (!body.skin) refuse("the fitting body has no weights");
    if (body.name == mesh.name || body.node == mesh.node) refuse("the piece and the fitting body have the same name");
    const fitting::Piece piece = piece_of(mesh, text(how, "how", "group", "group"), text(how, "how", "stiffness", "stiffness"), how.contains("group") || how.contains("stiffness"));
    const int groups = piece.groups();

    // A point of the fitting body belongs to the bone that holds it most.
    const Json left_out = how.contains("leave_out") ? how.at("leave_out") : Json{"head", "thumb", "index", "middle", "ring", "pinky"};
    if (!left_out.is_array()) refuse("how.leave_out must be a list of bones");
    std::vector<std::uint8_t> bone_allowed(carrier.bones.size(), 1), allowed(body.positions.size(), 1);
    for (const Json& name : left_out) {
        if (!name.is_string() || name.get<std::string>().empty()) refuse("how.leave_out must be a list of bones");
        const std::string start = name.get<std::string>();
        bool found = false;
        for (std::size_t b = 0; b < carrier.bones.size(); ++b)
            if (carrier.bones[b].name == start || carrier.bones[b].name.starts_with(start + "_")) bone_allowed[b] = 0, found = true;
        if (!found && how.contains("leave_out")) refuse("how.leave_out: the fitting body has no bone " + start);
    }
    for (std::size_t v = 0; v < allowed.size(); ++v) {
        double most = -1;
        for (std::uint32_t k = body.skin->offsets[v]; k < body.skin->offsets[v + 1]; ++k)
            if (body.skin->weights[k].weight > most) most = body.skin->weights[k].weight, allowed[v] = bone_allowed[body.skin->weights[k].bone];
    }
    const std::vector<Triangle> triangles = triangles_of(body);
    const auto near = p.at("near").get<std::uint32_t>();
    const fitting::Ties ties = fitting::tie(piece.points, body.positions, triangles, allowed, near, p.at("threads").get<unsigned>());

    fbx::Scene made;
    made.name = mesh.name;
    made.materials = input.materials;
    made.bones = carrier.bones;
    mesh.skin.reset();
    mesh.morphs.clear();
    std::erase_if(mesh.attributes, [](const Attribute& a) { return a.name == "group" || a.name == "stiffness" || a.name.starts_with("tie_"); });
    mesh.attributes.push_back({"group", Attribute::Domain::vertex, Attribute::Kind::whole, {piece.group.begin(), piece.group.end()}});
    mesh.attributes.push_back({"stiffness", Attribute::Domain::vertex, Attribute::Kind::real, piece.stiffness});
    for (std::uint32_t k = 0; k < near; ++k) {
        Attribute place{column("tie_place_", k), Attribute::Domain::vertex, Attribute::Kind::whole, {}}, share{column("tie_share_", k), Attribute::Domain::vertex, Attribute::Kind::real, {}};
        for (std::size_t v = k; v < ties.places.size(); v += near) place.values.push_back(ties.places[v]), share.values.push_back(ties.shares[v]);
        mesh.attributes.push_back(std::move(place)), mesh.attributes.push_back(std::move(share));
    }
    mesh.properties[kTiesName] = std::to_string(near);
    body.materials.clear();
    body.face_materials.clear();
    std::vector<double> reach;
    for (std::size_t v = 0; v < piece.points.size(); ++v) {
        double least = 1e300;
        for (std::size_t k = v * near; k < (v + 1) * near; ++k) {
            const Vec &a = piece.points[v], &b = body.positions[ties.places[k]];
            least = std::min(least, std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]));
        }
        reach.push_back(least * 1000);
    }
    std::map<int, std::size_t> sizes;
    for (const int g : piece.group) ++sizes[g];
    Json counts = Json::object();
    for (const auto& [g, n] : sizes) counts[g < 0 ? "soft" : std::to_string(g)] = n;
    const std::string body_name = body.name;
    const std::size_t body_points = body.positions.size();
    made.meshes.push_back(std::move(mesh));
    made.meshes.push_back(std::move(body));
    fs::create_directories(out);
    write_scene(out / "ties.uzsource", made);
    Json report = header("fit.ties", std::move(source_files), p);
    report["diagnostics_pass"] = true;
    report["summary"] = {{"mesh", made.meshes[0].name}, {"points", piece.points.size()}, {"stiff_groups", groups}, {"points_by_group", counts}, {"left_out", left_out}, {"nearest_place_mm", spread(reach)},
                         {"fitting_body", {{"mesh", body_name}, {"points", body_points}, {"triangles", triangles.size()}, {"triangles_sha256", checksum(triangles)}}}};
    report["files"] = {"ties.uzsource"};
    return {std::move(report), {out / "ties.uzsource"}, true};
}

struct Body {
    std::string name, file, fit, skin, under_file, under_mesh, under_faces;
};

// A place inside the folder of the JSON; anything else leaves the tree that a job copies.
std::string inside(const Json& object, const std::string& where) {
    std::string s = text(object, where, "file", "");
    std::replace(s.begin(), s.end(), '\\', '/');
    std::string out, part;
    if (s.empty() || s.front() == '/' || s.find(':') != std::string::npos || s.find('\0') != std::string::npos) throw SourceTreeEscape(where + ".file is missing, absolute or names a drive");
    for (const char c : s + "/") {
        if (c != '/') {
            part += c;
            continue;
        }
        if (part == "..") throw SourceTreeEscape(where + ".file has a '..'");
        if (!part.empty() && part != ".") out += (out.empty() ? "" : "/") + part;
        part.clear();
    }
    if (!out.ends_with(".uzsource")) refuse(where + ".file must be a .uzsource");
    return out;
}

std::vector<Body> bodies_of(const Json& how) {
    known(how, "how", {"clear", "over", "over_soft", "bones", "influences", "bodies"});
    if (!how.contains("bodies") || !how.at("bodies").is_array() || how.at("bodies").empty()) refuse("how.bodies must be a list of bodies");
    std::vector<Body> out;
    std::set<std::string> names{"shapes"};
    for (const Json& b : how.at("bodies")) {
        const std::string where = "how.bodies[" + std::to_string(out.size()) + "]";
        known(b, where, {"name", "file", "fit", "skin", "under"});
        Body body{text(b, where, "name", ""), inside(b, where), text(b, where, "fit", "fit"), text(b, where, "skin", "skin"), {}, {}, {}};
        if (body.name.empty() || body.name.find_first_of("/\\:*?\"<>|.") != std::string::npos) refuse(where + ".name is no file name");
        if (!names.insert(body.name).second) refuse(where + ".name is there twice, or is shapes");
        if (b.contains("under")) {
            const Json& u = b.at("under");
            known(u, where + ".under", {"file", "mesh", "faces"});
            body.under_file = inside(u, where + ".under"), body.under_mesh = text(u, where + ".under", "mesh", ""), body.under_faces = text(u, where + ".under", "faces", "");
        }
        out.push_back(std::move(body));
    }
    return out;
}

std::optional<SourceTree> bodies_tree(const std::string& source, const std::string& input, const std::string& bytes) {
    if (source != "how") return std::nullopt;
    const auto folder = input.rfind('/');
    SourceTree tree{folder == std::string::npos ? "" : input.substr(0, folder), {}};
    std::set<std::string> files;
    for (const Body& b : bodies_of(Json::parse(bytes))) {
        files.insert(b.file);
        if (!b.under_file.empty()) files.insert(b.under_file);
    }
    tree.files.assign(files.begin(), files.end());
    return tree;
}

// Bones by name, for each point of the piece: the soft share from the fitting body, one bone for a stiff group, a strap between the two.
class Weights {
public:
    Weights(const fitting::Piece& piece, const fitting::Ties& ties, const fbx::Mesh& body, const std::vector<fbx::Bone>& bones, const Json& chosen, std::size_t most)
        : bones_(bones), most_(most), group_(piece.group), stiffness_(piece.stiffness), soft_(piece.points.size()) {
        std::vector<std::map<std::uint32_t, double>> of(static_cast<std::size_t>(piece.groups()));
        for (std::size_t v = 0; v < soft_.size(); ++v) {
            for (std::size_t k = v * ties.near; k < (v + 1) * ties.near; ++k)
                for (std::uint32_t w = body.skin->offsets[ties.places[k]]; w < body.skin->offsets[ties.places[k] + 1]; ++w) soft_[v][body.skin->weights[w].bone] += body.skin->weights[w].weight * ties.shares[k];
            if (group_[v] >= 0)
                for (const auto& [bone, w] : soft_[v]) of[static_cast<std::size_t>(group_[v])][bone] += w;
        }
        if (!chosen.is_object()) refuse("how.bones must name a bone for each stiff group");
        for (const auto& all : of) group_bone.push_back(std::max_element(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first);
        for (const auto& item : chosen.items()) {
            std::size_t g = 0;
            while (g < of.size() && std::to_string(g) != item.key()) ++g;
            const auto bone = std::find_if(bones.begin(), bones.end(), [&](const fbx::Bone& b) { return item.value().is_string() && b.name == item.value().get<std::string>(); });
            if (g == of.size()) refuse("how.bones: the piece has no stiff group " + item.key());
            if (bone == bones.end()) refuse("how.bones: the fitting body has no such bone for group " + item.key());
            group_bone[g] = static_cast<std::uint32_t>(bone - bones.begin());
        }
    }

    fbx::Skin skin(const std::vector<std::vector<double>>& mix, const std::vector<fbx::Bone>& on, const std::string& where) const {
        std::map<std::string, std::uint32_t> index;
        for (std::uint32_t b = 0; b < on.size(); ++b) index[on[b].name] = b;
        fbx::Skin out;
        out.offsets.push_back(0);
        for (std::size_t v = 0; v < soft_.size(); ++v) {
            std::map<std::uint32_t, double> all;
            if (group_[v] >= 0) {
                all[group_bone[static_cast<std::size_t>(group_[v])]] = 1;
            } else {
                const double stiff = mix[v].empty() ? 0 : stiffness_[v];
                for (const auto& [bone, w] : soft_[v]) all[bone] += w * (1 - stiff);
                for (std::size_t g = 0; g < mix[v].size(); ++g) all[group_bone[g]] += mix[v][g] * stiff;
            }
            std::vector<std::pair<double, std::uint32_t>> rows;
            for (const auto& [bone, w] : all)
                if (w > 1e-4) rows.emplace_back(w, bone);
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            rows.resize(std::min(rows.size(), most_));
            double sum = 0;
            for (const auto& row : rows) sum += row.first;
            for (const auto& [w, bone] : rows) {
                const auto found = index.find(bones_[bone].name);
                if (found == index.end()) refuse(where + " has no bone " + bones_[bone].name);
                out.weights.push_back({found->second, w / sum});
            }
            out.offsets.push_back(static_cast<std::uint32_t>(out.weights.size()));
        }
        return out;
    }

    std::vector<std::uint32_t> group_bone;

private:
    const std::vector<fbx::Bone>& bones_;
    std::size_t most_;
    std::vector<int> group_;
    std::vector<double> stiffness_;
    std::vector<std::map<std::uint32_t, double>> soft_;
};

Vec turned(const fitting::Mat& m, const Vec& v) { return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]}; }

// The normals of the made piece turn with the surface. Tangents follow from normals and UV and are left to who needs them.
void turn_normals(fbx::Mesh& mesh, const std::vector<fitting::Mat>& turns) {
    for (std::size_t v = 0; v < mesh.vertex_normals.size(); ++v) mesh.vertex_normals[v] = turned(turns[v], mesh.vertex_normals[v]);
    for (std::size_t c = 0; c < mesh.corner_normals.size(); ++c) mesh.corner_normals[c] = turned(turns[mesh.corners[c]], mesh.corner_normals[c]);
    mesh.corner_tangents.clear();
}

// A point is inside when the nearest surface says so and is not farther than 9 cm: beyond that it is the far side of a limb.
Json inside_row(const std::vector<double>& distance, double& share) {
    std::size_t in = 0;
    double deepest = 0;
    std::vector<double> mm;
    for (const double d : distance) {
        mm.push_back(d * 1000);
        if (d < -1e-4 && d > -.09) ++in, deepest = std::max(deepest, -d * 1000);
    }
    share = static_cast<double>(in) / static_cast<double>(distance.size());
    return {{"points_inside", in}, {"deepest_mm", deepest}, {"distance_mm", spread(mm)}};
}

// Share of the points of one stiff part (-1: of the soft points) that lie inside.
double share_inside(const std::vector<double>& distance, const std::vector<int>& group, int which) {
    std::size_t in = 0, all = 0;
    for (std::size_t i = 0; i < distance.size(); ++i)
        if (group[i] == which) ++all, in += distance[i] < -1e-4 && distance[i] > -.09;
    return all ? static_cast<double>(in) / static_cast<double>(all) : 0;
}

// What a stiff part may have inside. A plate is one stiff copy, a layer below it has folds: it cannot be clear of every one. The plate armour accepted
// on five bodies (four plates, six buckles, straps over a tunic) has at most .3 % of a part in the skin, and in the layer below 3.8 % of all stiff
// points, 14.8 % of one part and 1.4 % of the straps; seen from outside nothing shows at rest.
constexpr double kInSkin = .002, kPartInSkin = .01, kStiffInLayer = .05, kPartInLayer = .2, kStrapInLayer = .02, kClothInLayer = .002;

Result run_shape(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("fit.shape", out);
    Json source_files = Json::array();
    const fbx::Scene tied = read_scene(sources.at("ties"), "ties", source_files);
    const Json how = read_json(sources.at("how"), "how", source_files);
    const std::vector<Body> bodies = bodies_of(how);
    if (tied.meshes.size() != 2 || !tied.meshes[0].properties.contains(kTiesName) || !tied.meshes[1].skin) refuse("ties is no document of fit.ties");
    fbx::Mesh made = tied.meshes[0];
    const fbx::Mesh& body = tied.meshes[1];
    const fitting::Piece piece = piece_of(made, "group", "stiffness", true);
    fitting::Ties ties;
    ties.near = static_cast<std::uint32_t>(std::stoul(made.properties.at(kTiesName)));
    if (ties.near < 1 || ties.near > 99) refuse("ties is no document of fit.ties");
    ties.places.resize(piece.points.size() * ties.near), ties.shares.resize(ties.places.size());
    for (std::uint32_t k = 0; k < ties.near; ++k) {
        const Attribute *place = attribute(made, column("tie_place_", k), Attribute::Domain::vertex), *share = attribute(made, column("tie_share_", k), Attribute::Domain::vertex);
        if (!place || !share) refuse("ties is no document of fit.ties");
        for (std::size_t v = 0; v < piece.points.size(); ++v) {
            if (!(place->values[v] >= 0 && place->values[v] < static_cast<double>(body.positions.size()))) refuse("ties: a place is not on its fitting body");
            ties.places[v * ties.near + k] = static_cast<std::uint32_t>(place->values[v]), ties.shares[v * ties.near + k] = share->values[v];
        }
    }
    std::erase_if(made.attributes, [](const Attribute& a) { return a.name.starts_with("tie_"); });
    made.properties.erase(kTiesName);
    const std::vector<Triangle> triangles = triangles_of(body);

    fitting::ShapeOptions options;
    options.clear = number(how, "how", "clear", options.clear, 0, .1), options.over = number(how, "how", "over", options.over, 0, .1), options.over_soft = number(how, "how", "over_soft", options.over_soft, 0, .1);
    options.threads = p.at("threads").get<unsigned>();
    const Weights weights(piece, ties, body, tied.bones, how.contains("bones") ? how.at("bones") : Json::object(), static_cast<std::size_t>(number(how, "how", "influences", 8, 1, 16)));

    fbx::Scene all;  // the made piece, every body one morph
    all.name = made.name;
    all.materials = tied.materials;
    all.bones = tied.bones;
    all.meshes.push_back(made);
    std::vector<fs::path> outputs;
    Json rows = Json::array(), files = Json::array();
    bool pass = true;
    fs::create_directories(out);
    const fs::path folder = sources.at("how").parent_path();
    for (const Body& b : bodies) {
        const auto start = std::chrono::steady_clock::now();
        const fbx::Scene on = read_scene(folder / fs::path(std::u8string(b.file.begin(), b.file.end())), ("body " + b.name).c_str(), source_files);
        const fbx::Mesh &fit = named(on, b.fit, "body " + b.name), &skin_mesh = named(on, b.skin, "body " + b.name);
        if (fit.positions.size() != body.positions.size() || triangles_of(fit) != triangles) refuse("body " + b.name + ": its fitting body is not the one the piece was tied to (other points or another order of triangles)");
        const fitting::Surface skin(skin_mesh.positions, triangles_of(skin_mesh));
        std::optional<fitting::Surface> under;
        if (!b.under_file.empty()) {
            const fbx::Scene layer = read_scene(folder / fs::path(std::u8string(b.under_file.begin(), b.under_file.end())), ("layer under it, " + b.name).c_str(), source_files);
            const fbx::Mesh& m = named(layer, b.under_mesh, "the layer under it on " + b.name);
            const Attribute* faces = b.under_faces.empty() ? nullptr : attribute(m, b.under_faces, Attribute::Domain::face);
            if (!b.under_faces.empty() && !faces) refuse("the layer under it on " + b.name + " has no attribute " + b.under_faces + " on its faces");
            under.emplace(m.positions, triangles_of(m, faces));
        }
        const fitting::Shape shape = fitting::shape(piece, ties, body.positions, fit.positions, triangles, skin, under ? &*under : nullptr, options);

        fbx::Scene worn;
        worn.name = made.name;
        worn.materials = tied.materials;
        worn.bones = on.bones;
        worn.meshes.push_back(made);
        worn.meshes[0].positions = shape.points;
        turn_normals(worn.meshes[0], fitting::turns(piece.points, shape.points, piece.triangles));
        worn.meshes[0].skin = weights.skin(shape.mix, on.bones, "body " + b.name);
        write_scene(out / (b.name + ".uzsource"), worn);
        outputs.push_back(out / (b.name + ".uzsource")), files.push_back(b.name + ".uzsource");
        fbx::Morph morph{b.name, {}};
        for (std::size_t v = 0; v < shape.points.size(); ++v) morph.offsets.push_back({shape.points[v][0] - piece.points[v][0], shape.points[v][1] - piece.points[v][1], shape.points[v][2] - piece.points[v][2]});
        all.meshes[0].morphs.push_back(std::move(morph));
        if (!all.meshes[0].skin) all.meshes[0].skin = weights.skin(shape.mix, tied.bones, "the fitting body");

        Json defects = Json::array(), groups = Json::array();
        double share = 0, bend = 0;
        Json in_skin = inside_row(shape.skin, share);
        in_skin["triangles_left_out"] = skin.left_out();
        if (share > kInSkin) defects.push_back("points in the skin");
        Json in_under;
        if (under) {
            in_under = inside_row(shape.under, share);
            in_under["triangles_left_out"] = under->left_out();
            const bool stiff = !shape.groups.empty();
            std::vector<int> kind(piece.group);
            for (int& g : kind) g = std::min(g, 0);
            const double stiff_share = share_inside(shape.under, kind, 0), soft_share = share_inside(shape.under, kind, -1);
            in_under["stiff_share"] = stiff_share, in_under["soft_share"] = soft_share;
            if (stiff_share > kStiffInLayer) defects.push_back("stiff points in the layer below");
            if (soft_share > (stiff ? kStrapInLayer : kClothInLayer)) defects.push_back("soft points in the layer below");
        }
        for (std::size_t g = 0; g < shape.groups.size(); ++g) {
            const fitting::GroupFit& fitted = shape.groups[g];
            bend = std::max(bend, fitted.bend * 1000);
            const double in_skin_share = share_inside(shape.skin, piece.group, static_cast<int>(g)), in_under_share = under ? share_inside(shape.under, piece.group, static_cast<int>(g)) : 0;
            groups.push_back({{"group", g}, {"bone", tied.bones[weights.group_bone[g]].name}, {"scale_found", fitted.found}, {"scale", fitted.scale}, {"clear", fitted.clear},
                              {"inside_skin", in_skin_share}, {"inside_under", in_under_share}});
            if (in_skin_share > kPartInSkin) defects.push_back("group " + std::to_string(g) + " cannot be brought clear of the skin");
            if (in_under_share > kPartInLayer) defects.push_back("group " + std::to_string(g) + " cannot be brought clear of the layer below");
            if (std::abs(fitted.scale / fitted.found - 1) > .15) defects.push_back("group " + std::to_string(g) + " is clear only more than 15 % away from the scale found");
        }
        if (bend > .01) defects.push_back("a stiff part is bent");
        pass = pass && defects.empty();
        rows.push_back({{"body", b.name}, {"groups", groups}, {"bend_mm", bend}, {"skin", in_skin}, {"under", in_under}, {"edge_length", spread(shape.stretch)}, {"defects", defects},
                        {"seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()}});
    }
    write_scene(out / "shapes.uzsource", all);
    outputs.push_back(out / "shapes.uzsource"), files.push_back("shapes.uzsource");
    Json report = header("fit.shape", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"mesh", made.name}, {"points", piece.points.size()}, {"bodies", bodies.size()}, {"with_defects", std::count_if(rows.begin(), rows.end(), [](const Json& r) { return !r.at("defects").empty(); })}};
    report["bodies"] = std::move(rows);
    report["files"] = std::move(files);
    report["limitations"] = {"Points are brought clear, not faces: between two points a coarse mesh may still cut the skin.", "Measured at rest; a clip is judged in motion."};
    return {std::move(report), std::move(outputs), pass};
}

Result run_fit(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    return operation == "fit.ties" ? run_ties(p, sources, out) : run_shape(p, sources, out);
}

} // namespace

Family fit_family() {
    const std::vector<std::string> notes{"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    std::vector<std::string> with_tree = notes;
    with_tree.push_back("requires_tree_snapshot");
    const Parameter threads = integer_parameter("threads", "--threads", 1, 64, 2, "Threads; the result does not depend on them");
    return {{{"fit.ties", 1, {"input", "body", "how"}, {integer_parameter("near", "--near", 1, 99, 40, "Places of the fitting body that carry each point"), threads}, notes, true,
              "A piece of equipment (input, one mesh, on the body it was made on) holds on to near places of the fitting body (body, the same points on every body, with weights): ties.uzsource, for fit.shape. "
              "how: JSON, all optional: mesh, body (names), group and stiffness (attributes of the points: -1 soft, 0, 1, ... a stiff part; 0 to 1 for a strap), leave_out (bones whose skin carries nothing; head and fingers unless named, [] for a helmet or gloves)",
              {"uzsource", "uzsource", "json"}},
             {"fit.shape", 1, {"ties", "how"}, {threads}, with_tree, true,
              "The tied piece on other bodies: for each body one document with the same points, triangles and UV, its bones and weights, and shapes.uzsource, the made piece with every body as a morph. Stiff parts are moved, turned and scaled as one, then the piece is brought clear of the skin and of the layer below. "
              "how: JSON with bodies [{name, file, fit, skin, under {file, mesh, faces}}], files beside the JSON, and clear, over, over_soft (metres), bones {group: bone}, influences. Points in the skin or below, a bent part or one that cannot be brought clear is a defect (exit code 2)",
              {"uzsource", "json"}, &bodies_tree}},
            &run_fit};
}

} // namespace uzasset::ops
