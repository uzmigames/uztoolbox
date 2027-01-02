// Edits of a finished mesh in a source document, and the pictures and numbers to judge them by.
// geometry.clay: the form from fixed cameras, drawn on the processor. geometry.compare: the same mesh before and after an edit.
// geometry.smooth: one region evened, all else as it was. geometry.carry: weights, UV and attributes of an old form onto a new one.
#include "uzasset/clay.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/geometry.hpp"
#include "uzasset/operation_families.hpp"
#include "uzasset/source_ops.hpp"
#include "uzasset/surface_edit.hpp"
#include "uzasset/triangle_tree.hpp"

#include <algorithm>
#include <cmath>
#include <future>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <tuple>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

// {"name": [azimuth, elevation, [x, y, z], width], ...} in the order of the file, alone or under "views". None: the four sides.
std::vector<ClayView> read_views(const std::string& text) {
    using Ordered = nlohmann::ordered_json;
    const Ordered file = Ordered::parse(text);
    const Ordered& views = file.is_object() && file.contains("views") ? file.at("views") : file;
    if (!views.is_object()) throw std::invalid_argument("views must be an object: a name and [azimuth, elevation, [x, y, z], width] for each");
    std::vector<ClayView> out;
    for (const auto& [name, v] : views.items()) {
        const auto number = [](const Ordered& n) { return n.is_number() && std::isfinite(n.get<double>()); };
        if (!v.is_array() || v.size() != 4 || !number(v[0]) || !number(v[1]) || !v[2].is_array() || v[2].size() != 3 || !number(v[2][0]) || !number(v[2][1]) ||
            !number(v[2][2]) || !number(v[3]) || v[3].get<double>() <= 0)
            throw std::invalid_argument("view " + name + " must be [azimuth, elevation, [x, y, z], width], degrees and metres");
        out.push_back({name, v[0].get<double>(), v[1].get<double>(), {v[2][0].get<double>(), v[2][1].get<double>(), v[2][2].get<double>()}, v[3].get<double>()});
    }
    if (out.size() > 64) throw std::invalid_argument("at most 64 views");
    return out;
}

ClayOptions clay_options(const Json& p) {
    ClayOptions o;
    o.size = p.at("size").get<std::uint32_t>();
    o.samples = p.at("samples").get<std::uint32_t>();
    o.grid = p.at("grid").get<double>();
    o.edges = p.at("edges").get<bool>();
    o.backs = p.at("backs").get<bool>();
    return o;
}

std::vector<Parameter> clay_parameters() {
    return {integer_parameter("size", "--size", 32, 4096, 700, "Side of a picture in pixels"),
            integer_parameter("columns", "--columns", 1, 64, 4, "Pictures in a row of the sheet"),
            integer_parameter("samples", "--samples", 1, 4, 2, "Samples per pixel and axis"),
            number_parameter("grid", "--grid", 0.0, 1e6, 0.0, "Metres between the ruler lines, drawn where an axis lies in the picture; 0: none"),
            boolean_parameter("edges", "--edges", "Draw the edges of the polygons"),
            boolean_parameter("backs", "--backs", "A face seen from its back is red")};
}

std::vector<ClayImage> draw_views(const ClayModel& model, const std::vector<ClayView>& views, const ClayOptions& options, const std::string& before_name) {
    std::vector<ClayImage> pictures(views.size());
    for (std::size_t start = 0; start < views.size(); start += 4) {  // four at a time: a picture of 4096 with 4 samples holds much memory
        std::vector<std::future<void>> work;
        for (std::size_t i = start; i < std::min(views.size(), start + 4); ++i)
            work.push_back(std::async(std::launch::async, [&, i] {
                pictures[i] = model.draw(views[i], options);
                const std::uint32_t scale = std::max(1u, options.size / 350);
                clay_label(pictures[i], before_name + views[i].name, 4 * scale, 4 * scale, scale, {240, 240, 240});
            }));
        for (auto& w : work) w.get();
    }
    return pictures;
}

Json view_rows(const std::vector<ClayView>& views, const std::vector<ClayImage>& pictures, std::uint32_t size) {
    Json rows = Json::array();
    for (std::size_t i = 0; i < views.size(); ++i)
        rows.push_back({{"name", views[i].name}, {"view", {views[i].azimuth, views[i].elevation, views[i].at, views[i].width}}, {"mm_per_pixel", views[i].width * 1000 / size},
                        {"covered_pixels", pictures[i].covered}});
    return rows;
}

void write_sheet(const fs::path& path, ClayImage sheet) {
    PreviewRgba8Image image{sheet.width, sheet.height, std::vector<std::uint8_t>(static_cast<std::size_t>(sheet.width) * sheet.height * 4, 255)};
    for (std::size_t i = 0; i < image.rgba.size() / 4; ++i) std::copy_n(sheet.rgb.data() + i * 3, 3, image.rgba.data() + i * 4);
    sheet = {};
    const std::vector<std::uint8_t> png = encode_preview_png_rgba8(image, 3);
    write_file(path, reinterpret_cast<const char*>(png.data()), png.size());
}

Json header(const std::string& operation, Json source_files, Json options) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)},
            {"coordinate_contract", {{"units", "metres"}, {"frame", "z_up, front -Y"}}}, {"options", std::move(options)}};
}

Result run_clay(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.clay", out);
    Json source_files = Json::array();
    const fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    std::vector<ClayView> views = read_views(read_source(sources.at("views"), "views", source_files));
    const ClayModel model(scene);
    if (views.empty()) views = model.sides();
    const ClayOptions options = clay_options(p);
    const std::vector<ClayImage> pictures = draw_views(model, views, options, "");
    std::size_t faces = 0;
    for (const fbx::Mesh& mesh : scene.meshes) faces += mesh.face_count();
    fs::create_directories(out);
    write_sheet(out / "clay.png", clay_sheet(pictures, p.at("columns").get<std::uint32_t>()));
    Json report = header("geometry.clay", std::move(source_files), p);
    const bool pass = std::all_of(pictures.begin(), pictures.end(), [](const ClayImage& i) { return i.covered > 0; });
    report["diagnostics_pass"] = pass;  // a camera that looks past the form is an error of the views
    report["summary"] = {{"name", scene.name}, {"meshes", scene.meshes.size()}, {"faces", faces}, {"views", view_rows(views, pictures, options.size)}};
    report["files"] = {"clay.png"};
    report["limitations"] = {"The form alone: normals come from the faces, by area, not from the document; no material and no map.", "Parallel projection."};
    return {std::move(report), {out / "clay.png"}, pass};
}

std::vector<double> millimetres(std::vector<double> metres) {
    for (double& v : metres) v *= 1000;
    return metres;
}

template <class T, class F> bool same_list(const std::vector<T>& a, const std::vector<T>& b, F&& same) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), same); }

Json unchanged_layers(const fbx::Mesh& a, const fbx::Mesh& b) {
    const bool weights = a.skin.has_value() == b.skin.has_value() &&
                         (!a.skin || (a.skin->offsets == b.skin->offsets && same_list(a.skin->weights, b.skin->weights, [](const fbx::SkinWeight& x, const fbx::SkinWeight& y) { return x.bone == y.bone && x.weight == y.weight; })));
    return {{"uv", same_list(a.uv_layers, b.uv_layers, [](const fbx::UvLayer& x, const fbx::UvLayer& y) { return x.name == y.name && x.values == y.values; })},
            {"weights", weights},
            {"materials", a.materials == b.materials && a.face_materials == b.face_materials},
            {"colors", same_list(a.color_layers, b.color_layers, [](const fbx::ColorLayer& x, const fbx::ColorLayer& y) { return x.name == y.name && x.values == y.values; })},
            {"normals", a.corner_normals == b.corner_normals && a.vertex_normals == b.vertex_normals}};
}

// One mesh before and after: how far every vertex went, inside the region and outside it.
Json compare_mesh(const fbx::Mesh& a, const fbx::Mesh& b, const Region& region, double tolerance, bool layers_may_change, bool& pass) {
    Json row = {{"mesh", a.name}, {"vertices", {a.positions.size(), b.positions.size()}}, {"faces", {a.face_count(), b.face_count()}}};
    const bool polygons = a.positions.size() == b.positions.size() && a.face_offsets == b.face_offsets && a.corners == b.corners;
    row["same_polygons"] = polygons;
    if (!polygons) {
        pass = false;  // no vertex can be followed; the sheet still shows the two
        return row;
    }
    const Json layers = unchanged_layers(a, b);
    row["unchanged"] = layers;
    const std::vector<double> shares = region_shares(a, join_places(a), region);
    struct Side {
        std::size_t vertices{}, moved{}, worst{};
        double most{}, sum{};
        std::vector<double> ways;
    } in, out;
    for (std::size_t v = 0; v < a.positions.size(); ++v) {
        const fbx::Double3 &p = a.positions[v], &q = b.positions[v];
        const double way = std::sqrt((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]));
        Side& side = shares[v] > 0 ? in : out;
        ++side.vertices;
        if (way > tolerance) ++side.moved, side.sum += way, side.ways.push_back(way);
        if (way > side.most) side.most = way, side.worst = v;
    }
    for (const auto& [name, side] : {std::pair<const char*, Side&>{"inside", in}, {"outside", out}})
        row[name] = {{"vertices", side.vertices}, {"moved", side.moved}, {"greatest_mm", side.most * 1000}, {"mean_of_moved_mm", side.moved ? Json(side.sum / static_cast<double>(side.moved) * 1000) : Json(nullptr)},
                     {"way_of_moved_mm", spread(millimetres(side.ways))}, {"farthest", side.most > 0 ? Json{{"vertex", side.worst}, {"at", a.positions[side.worst]}} : Json(nullptr)}};
    row["faces_turned_over"] = count_turned_faces(a, b);
    row["volume_m3"] = {signed_volume(a), signed_volume(b)};
    pass = pass && out.moved == 0 && (layers_may_change || (layers["uv"] == true && layers["weights"] == true && layers["materials"] == true));
    return row;
}

Result run_compare(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.compare", out);
    Json source_files = Json::array(), meshes = Json::array();
    const fbx::Scene before = read_scene(sources.at("before"), "before", source_files), after = read_scene(sources.at("after"), "after", source_files);
    const Region region = parse_region(Json::parse(read_source(sources.at("region"), "region", source_files)));
    std::vector<ClayView> views = read_views(read_source(sources.at("views"), "views", source_files));
    if (before.meshes.size() != after.meshes.size()) throw std::invalid_argument("the two documents have " + std::to_string(before.meshes.size()) + " and " + std::to_string(after.meshes.size()) + " meshes");
    bool pass = true, found = region.mesh.empty();
    for (std::size_t i = 0; i < before.meshes.size(); ++i) {
        const fbx::Mesh &a = before.meshes[i], &b = after.meshes[i];
        if (a.name != b.name) throw std::invalid_argument("mesh " + std::to_string(i) + " is " + a.name + " before and " + b.name + " after");
        found = found || a.name == region.mesh;
        meshes.push_back(compare_mesh(a, b, region, p.at("tolerance").get<double>(), p.at("layers_may_change").get<bool>(), pass));
    }
    if (!found) throw std::invalid_argument("the document has no mesh " + region.mesh);

    const ClayOptions options = clay_options(p);
    const ClayModel old_form(before), new_form(after);
    if (views.empty()) views = old_form.sides();
    const std::vector<ClayImage> one = draw_views(old_form, views, options, "before "), two = draw_views(new_form, views, options, "after ");
    const auto across = std::min<std::size_t>(p.at("columns").get<std::uint32_t>(), views.size());
    std::vector<ClayImage> sheet;  // a row before, under it the same views after
    for (std::size_t row = 0; row < views.size(); row += across)
        for (const auto* side : {&one, &two})
            for (std::size_t i = row; i < row + across; ++i)
                sheet.push_back(i < views.size() ? (*side)[i] : ClayImage{options.size, options.size, std::vector<std::uint8_t>(static_cast<std::size_t>(options.size) * options.size * 3), 0});
    fs::create_directories(out);
    write_sheet(out / "compare.png", clay_sheet(sheet, static_cast<std::uint32_t>(across)));
    Json report = header("geometry.compare", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", before.name}, {"meshes", std::move(meshes)}, {"views", view_rows(views, one, options.size)}};
    report["files"] = {"compare.png"};
    report["limitations"] = {"Vertices are followed by their number: two meshes with other polygons are shown, not measured, and fail.", "Inside is every vertex to which the region, read on the mesh before, gives a share above 0.",
                             "Whether the new form is good is for the eye."};
    return {std::move(report), {out / "compare.png"}, pass};
}

// Pairs of triangles that go through one another, before and after an edit of the same polygons.
Json new_crossings(const fbx::Mesh& before, const fbx::Mesh& after, const JoinedPlaces& places) {
    std::vector<TriangleTree::Triangle> triangles;
    std::vector<std::uint32_t> part(places.size());
    std::iota(part.begin(), part.end(), 0u);
    const auto root = [&](std::uint32_t p) {
        while (part[p] != p) p = part[p] = part[part[p]];
        return p;
    };
    for (std::size_t f = 0; f < before.face_count(); ++f)
        for (std::uint32_t first = before.face_offsets[f], c = first + 2; c < before.face_offsets[f + 1]; ++c) {
            const TriangleTree::Triangle t{places.place[before.corners[first]], places.place[before.corners[c - 1]], places.place[before.corners[c]]};
            if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
            triangles.push_back(t);
            part[root(t[1])] = root(t[0]), part[root(t[2])] = root(t[0]);
        }
    Json row = {{"before", 0}, {"after", 0}, {"new", 0}, {"new_between_parts", 0}, {"new_at", Json::array()}};
    if (triangles.empty()) return row;
    const auto crossings = [&](const fbx::Mesh& mesh) {
        std::vector<float> points;
        for (const std::uint32_t v : places.vertex)
            for (const double c : mesh.positions[v]) points.push_back(static_cast<float>(c));
        return TriangleTree(triangles, points.data()).crossings();
    };
    const auto old = crossings(before), now = crossings(after);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> fresh;
    std::set_difference(now.begin(), now.end(), old.begin(), old.end(), std::back_inserter(fresh));
    std::size_t between = 0;
    for (const auto& [a, b] : fresh) between += root(triangles[a][0]) != root(triangles[b][0]);
    row["before"] = old.size(), row["after"] = now.size(), row["new"] = fresh.size(), row["new_between_parts"] = between;
    for (std::size_t i = 0; i < std::min<std::size_t>(fresh.size(), 10); ++i) row["new_at"].push_back(after.positions[places.vertex[triangles[fresh[i].first][0]]]);  // where to look
    return row;
}

Result run_smooth(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (!sources.count("region") && !(p.at("length_mm").get<double>() > 0)) throw std::invalid_argument("geometry.smooth requires source region; only --length may go without it");
    require_new_folder("geometry.smooth", out);
    Json source_files = Json::array(), meshes = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const Region region = parse_region(sources.count("region") ? Json::parse(read_source(sources.at("region"), "region", source_files)) : Json::parse(R"({"schema":"uzasset.region/1","places":[{"whole":true}]})"));
    SmoothOptions o;
    o.rounds = p.at("rounds").get<std::uint32_t>();
    o.factor = p.at("factor").get<double>();
    o.back = p.at("back").get<double>();
    o.plate = p.at("plate").get<bool>();
    o.along_normal = p.at("along_normal").get<bool>();
    o.limit = p.at("limit").get<double>();
    o.length = p.at("length_mm").get<double>() / 1000;
    o.keep_angle = p.at("keep_angle").get<double>();
    o.free_seams = p.at("free_seams").get<bool>();
    bool pass = false;
    std::string reason;
    for (fbx::Mesh& mesh : scene.meshes) {
        if (!region.mesh.empty() && region.mesh != mesh.name) continue;
        const JoinedPlaces places = join_places(mesh);
        const fbx::Mesh before = o.length > 0 ? mesh : fbx::Mesh{};
        const EditReport r = smooth_region(mesh, places, region_shares(mesh, places, region), o);
        if (o.length > 0) {
            // A length that changes nothing is no result: say why.
            const double far = r.way.empty() ? 0 : *std::max_element(r.way.begin(), r.way.end());
            if (r.length.solved && far >= 1e-6) pass = true;
            else if (!r.in_region) reason += mesh.name + ": no point in the region; ";
            else if (r.length.solved) reason += mesh.name + ": no point moves by a thousandth of a millimetre; ";
            else reason += mesh.name + ": every point in the region is held, as a piece shorter than the length, as a part thinner than it, or at a rim, an edge or a seam; ";
        } else pass = pass || r.in_region;
        meshes.push_back({{"mesh", mesh.name}, {"vertices", mesh.positions.size()}, {"in_region", r.in_region}, {"moved", r.moved}, {"way_mm", spread(millimetres(r.way))},
                          {"faces_turned_over", r.turned_faces}, {"volume_m3", {r.volume_before, r.volume_after}}});
        if (o.length > 0) {
            meshes.back()["held"] = {{"places", r.length.held}, {"rim_edges", r.length.rim_edges}, {"sharp_edges", r.length.sharp_edges}, {"seam_edges", r.length.seam_edges},
                                     {"branching_edges", r.length.branching_edges}, {"small_pieces", r.length.small_pieces},
                                     {"thin_places", r.length.thin_places}, {"thin_parts", r.length.thin.size()}, {"thin_at", Json::array()}};
            for (std::size_t i = 0; i < std::min<std::size_t>(r.length.thin.size(), 10); ++i)
                meshes.back()["held"]["thin_at"].push_back({{"at", r.length.thin[i].at}, {"girth_mm", r.length.thin[i].girth * 1000}, {"places", r.length.thin[i].places}});
            meshes.back()["solver"] = {{"places", r.length.solved}, {"needles", r.length.needles}, {"memory_mb", r.length.factor_bytes >> 20}, {"error_mm", r.length.error * 1000}};
            meshes.back()["crossings"] = new_crossings(before, mesh, places);
        }
    }
    if (meshes.empty()) throw std::invalid_argument("the document has no mesh " + region.mesh);
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    write_file(out / "edited.uzsource", bytes.data(), bytes.size());
    Json report = header("geometry.smooth", std::move(source_files), p);
    report["diagnostics_pass"] = pass;  // a region that holds no point is an error of the region
    if (!pass && !reason.empty()) report["reason"] = reason.substr(0, reason.size() - 2);
    report["summary"] = {{"name", scene.name}, {"meshes", std::move(meshes)}};
    report["files"] = {"edited.uzsource"};
    report["region"] = sources.count("region") ? "given" : "whole document";
    report["limitations"] = {"Vertices outside the region keep their place bit for bit.",
                             o.length > 0 ? "Faces that turn over, the change of volume and new crossings are measured, not judged; each mesh is looked at by itself."
                                          : "Faces that turn over and the change of volume are measured, not judged; a crossing of the skin with itself is not looked for."};
    return {std::move(report), {out / "edited.uzsource"}, pass};
}

Vec3 add(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 mul(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// A mesh as triangles, with the corners and the polygon that each of them came from.
struct Fan {
    IndexedMesh mesh;
    std::vector<std::array<std::uint32_t, 3>> corners;
    std::vector<std::uint32_t> face;
};
Fan fan(const fbx::Mesh& mesh) {
    Fan f;
    for (const auto& p : mesh.positions) f.mesh.positions.push_back({p[0], p[1], p[2]});
    for (std::uint32_t i = 0; i < mesh.face_count(); ++i)
        for (std::uint32_t first = mesh.face_offsets[i], c = first + 2; c < mesh.face_offsets[i + 1]; ++c) {
            f.corners.push_back({first, c - 1, c});
            f.mesh.triangles.push_back({mesh.corners[first], mesh.corners[c - 1], mesh.corners[c]});
            f.face.push_back(i);
        }
    f.mesh.material_domain.assign(f.mesh.triangles.size(), 0);
    return f;
}

std::vector<std::int32_t> parts_of(const fbx::Mesh& mesh) {
    for (const fbx::Attribute& a : mesh.attributes)
        if (a.name == "part" && a.domain == fbx::Attribute::Domain::face) {
            std::vector<std::int32_t> out;
            for (const double v : a.values) out.push_back(static_cast<std::int32_t>(v));
            return out;
        }
    throw std::invalid_argument("--same-part needs the face attribute part, which the mesh " + mesh.name + " does not have");
}

// Which island of the first UV layer every polygon belongs to: polygons that share an edge and its UV.
std::vector<std::int32_t> uv_islands_of(const fbx::Mesh& mesh) {
    std::vector<std::int32_t> root(mesh.face_count());
    std::iota(root.begin(), root.end(), 0);
    const auto find = [&](std::int32_t f) {
        while (root[f] != f) f = root[f] = root[root[f]];
        return f;
    };
    const auto& uv = mesh.uv_layers[0].values;
    using End = std::tuple<double, double, double, double, double>;
    std::map<std::pair<End, End>, std::int32_t> seen;
    for (std::uint32_t f = 0; f < mesh.face_count(); ++f)
        for (std::uint32_t c = mesh.face_offsets[f], e = mesh.face_offsets[f + 1]; c < e; ++c) {
            const auto end = [&](std::uint32_t k) {
                const auto& p = mesh.positions[mesh.corners[k]];
                return End{p[0], p[1], p[2], uv[k][0], uv[k][1]};
            };
            const End a = end(c), b = end(c + 1 < e ? c + 1 : mesh.face_offsets[f]);
            const auto [at, fresh] = seen.try_emplace(a < b ? std::pair{a, b} : std::pair{b, a}, static_cast<std::int32_t>(f));
            if (!fresh) root[find(static_cast<std::int32_t>(f))] = find(at->second);
        }
    for (std::int32_t f = 0; f < static_cast<std::int32_t>(root.size()); ++f) root[f] = find(f);
    return root;
}

struct Carry {
    bool weights{}, uv{}, attributes{}, same_part{};
    std::optional<double> min_cosine, max_distance;
    std::uint32_t influences{8};
    double min_weight{};
};

// Asks for every point the nearest allowed place; a point to which no place is allowed asks the whole surface, and is counted.
struct Asked {
    std::vector<SurfacePlace> places;
    std::size_t lost{}, too_far{};
    std::vector<double> ways;
};
Asked ask(const std::vector<Vec3>& points, const Fan& from, const SurfaceFilter& filter, const Carry& o) {
    Asked a;
    a.places = nearest_places(points, from.mesh, filter);
    std::vector<Vec3> again;
    std::vector<std::size_t> who;
    for (std::size_t i = 0; i < points.size(); ++i)
        if (a.places[i].triangle == UINT32_MAX) again.push_back(points[i]), who.push_back(i);
    if (!again.empty()) {
        const std::vector<SurfacePlace> any = nearest_places(again, from.mesh);
        for (std::size_t i = 0; i < who.size(); ++i) a.places[who[i]] = any[i];
    }
    a.lost = who.size();
    for (const SurfacePlace& s : a.places) {
        a.ways.push_back(s.distance);
        a.too_far += o.max_distance && s.distance > *o.max_distance;
    }
    return a;
}

Json asked_row(const Asked& a) { return {{"asked", a.places.size()}, {"way_mm", spread(millimetres(a.ways))}, {"without_an_allowed_place", a.lost}, {"too_far", a.too_far}}; }

Json carry_mesh(const fbx::Mesh& old, fbx::Mesh& mesh, const Carry& o, bool& pass) {
    const Fan from = fan(old);
    const JoinedPlaces places = join_places(mesh);
    const std::vector<fbx::Double3> normals = smooth_normals(mesh, places);
    std::vector<std::int32_t> old_part, part;
    if (o.same_part) {
        part = parts_of(mesh);
        for (const std::int32_t p : parts_of(old)) old_part.push_back(p);
    }
    const auto by_triangle = [&](const std::vector<std::int32_t>& by_face) {
        std::vector<std::int32_t> out;
        for (const std::uint32_t f : from.face) out.push_back(by_face[f]);
        return out;
    };
    const auto vec = [](const fbx::Double3& p) { return Vec3{p[0], p[1], p[2]}; };
    Json row = {{"mesh", mesh.name}, {"vertices", mesh.positions.size()}, {"faces", mesh.face_count()}};
    const auto note = [&](const char* name, Json r, const Asked& a) {
        pass = pass && !a.lost && !a.too_far;
        row[name] = std::move(r);
    };

    const auto vertex_attribute = [](const fbx::Attribute& a) { return a.domain == fbx::Attribute::Domain::vertex; };
    if (o.weights || (o.attributes && std::any_of(old.attributes.begin(), old.attributes.end(), vertex_attribute))) {
        // A place on the border of two parts asks each of them, and takes the mean.
        std::vector<std::pair<std::uint32_t, std::int32_t>> asks;
        for (std::uint32_t f = 0; f < mesh.face_count(); ++f)
            for (std::uint32_t c = mesh.face_offsets[f]; c < mesh.face_offsets[f + 1]; ++c) asks.push_back({places.place[mesh.corners[c]], o.same_part ? part[f] : 0});
        for (std::uint32_t p = 0; p < places.size(); ++p)
            if (!o.same_part) asks.push_back({p, 0});  // a vertex without a polygon too
        std::sort(asks.begin(), asks.end());
        asks.erase(std::unique(asks.begin(), asks.end()), asks.end());
        std::vector<Vec3> points;
        SurfaceFilter filter;
        for (const auto& [p, group] : asks) {
            points.push_back(vec(mesh.positions[places.vertex[p]]));
            if (o.same_part) filter.point_group.push_back(group);
            if (o.min_cosine) filter.point_normal.push_back(vec(normals[p]));
        }
        if (o.same_part) filter.triangle_group = by_triangle(old_part);
        if (o.min_cosine) filter.min_cosine = *o.min_cosine;
        const Asked a = ask(points, from, filter, o);
        std::vector<std::uint32_t> times(places.size());
        for (const auto& q : asks) ++times[q.first];
        if (o.weights) {
            if (!old.skin) throw std::invalid_argument("the mesh " + old.name + " of `from` has no weights");
            std::vector<std::map<std::uint32_t, double>> sum(places.size());
            for (std::size_t i = 0; i < asks.size(); ++i)
                for (int k = 0; k < 3; ++k) {
                    const std::uint32_t v = from.mesh.triangles[a.places[i].triangle][k];
                    if (a.places[i].share[k] > 0)
                        for (std::uint32_t w = old.skin->offsets[v]; w < old.skin->offsets[v + 1]; ++w)
                            sum[asks[i].first][old.skin->weights[w].bone] += old.skin->weights[w].weight * a.places[i].share[k] / times[asks[i].first];
                }
            std::size_t empty = 0, most = 0;
            std::vector<std::vector<fbx::SkinWeight>> kept(places.size());
            for (std::size_t p = 0; p < sum.size(); ++p) {
                std::vector<fbx::SkinWeight> all;
                for (const auto& [bone, w] : sum[p])
                    if (w > 0 && w >= o.min_weight) all.push_back({bone, w});
                std::stable_sort(all.begin(), all.end(), [](const fbx::SkinWeight& x, const fbx::SkinWeight& y) { return x.weight > y.weight; });
                if (all.size() > o.influences) all.resize(o.influences);
                double whole = 0;
                for (const fbx::SkinWeight& w : all) whole += w.weight;
                for (fbx::SkinWeight& w : all) w.weight /= whole;
                std::sort(all.begin(), all.end(), [](const fbx::SkinWeight& x, const fbx::SkinWeight& y) { return x.bone < y.bone; });
                empty += all.empty();
                most = std::max(most, all.size());
                kept[p] = std::move(all);
            }
            fbx::Skin skin;
            skin.offsets.push_back(0);
            for (const std::uint32_t p : places.place) {
                skin.weights.insert(skin.weights.end(), kept[p].begin(), kept[p].end());
                skin.offsets.push_back(static_cast<std::uint32_t>(skin.weights.size()));
            }
            mesh.skin = std::move(skin);
            Json r = asked_row(a);
            r["places_without_weight"] = empty, r["most_influences"] = most;
            pass = pass && !empty;
            note("weights", std::move(r), a);
        }
        if (o.attributes) {
            for (const fbx::Attribute& from_layer : old.attributes) {
                if (!vertex_attribute(from_layer)) continue;
                std::vector<double> at(places.size());
                std::vector<double> best(places.size(), -1);
                for (std::size_t i = 0; i < asks.size(); ++i) {
                    const auto& t = from.mesh.triangles[a.places[i].triangle];
                    const auto& s = a.places[i].share;
                    if (from_layer.kind == fbx::Attribute::Kind::real)
                        for (int k = 0; k < 3; ++k) at[asks[i].first] += from_layer.values[t[k]] * s[k] / times[asks[i].first];
                    else {  // a number that names something is not mixed: the corner with the greatest share says it
                        const auto k = static_cast<std::size_t>(std::max_element(s.begin(), s.end()) - s.begin());
                        if (s[k] > best[asks[i].first]) best[asks[i].first] = s[k], at[asks[i].first] = from_layer.values[t[k]];
                    }
                }
                fbx::Attribute made{from_layer.name, from_layer.domain, from_layer.kind, {}};
                for (const std::uint32_t p : places.place) made.values.push_back(at[p]);
                std::erase_if(mesh.attributes, [&](const fbx::Attribute& x) { return x.name == made.name; });
                mesh.attributes.push_back(std::move(made));
            }
            note("vertex_attributes", asked_row(a), a);
        }
    }

    if (o.uv || o.attributes) {
        // A polygon asks with its middle, for its attributes and for the island of the UV that all of its corners then stay on.
        std::vector<Vec3> middles;
        SurfaceFilter filter;
        for (std::uint32_t f = 0; f < mesh.face_count(); ++f) {
            const std::uint32_t first = mesh.face_offsets[f], end = mesh.face_offsets[f + 1];
            fbx::Double3 m{};
            Vec3 n{};
            for (std::uint32_t c = first; c < end; ++c)
                for (int k = 0; k < 3; ++k) m[k] += mesh.positions[mesh.corners[c]][k] / (end - first);
            middles.push_back(vec(m));
            const Vec3 a = vec(mesh.positions[mesh.corners[first]]);
            for (std::uint32_t c = first + 2; c < end; ++c)
                n = add(n, cross(sub(vec(mesh.positions[mesh.corners[c - 1]]), a), sub(vec(mesh.positions[mesh.corners[c]]), a)));
            if (o.min_cosine) filter.point_normal.push_back(mul(n, 1 / std::max(std::sqrt(dot(n, n)), 1e-300)));
        }
        if (o.min_cosine) filter.min_cosine = *o.min_cosine;
        if (o.same_part) filter.point_group = part, filter.triangle_group = by_triangle(old_part);
        const Asked a = ask(middles, from, filter, o);
        if (o.attributes) {
            for (const fbx::Attribute& from_layer : old.attributes) {
                if (vertex_attribute(from_layer) || (o.same_part && from_layer.name == "part")) continue;
                fbx::Attribute made{from_layer.name, from_layer.domain, from_layer.kind, {}};
                for (const SurfacePlace& s : a.places) made.values.push_back(from_layer.values[from.face[s.triangle]]);
                std::erase_if(mesh.attributes, [&](const fbx::Attribute& x) { return x.name == made.name; });
                mesh.attributes.push_back(std::move(made));
            }
            note("face_attributes", asked_row(a), a);
        }
        if (o.uv) {
            if (old.uv_layers.empty()) throw std::invalid_argument("the mesh " + old.name + " of `from` has no UV");
            const std::vector<std::int32_t> island = uv_islands_of(old);
            SurfaceFilter on_island;
            on_island.triangle_group = by_triangle(island);
            // An island can meet itself at a seam, where a corner is as near to one side as to the other: a point a hundredth of the
            // way to the middle of the polygon finds the triangle, the corner itself the place on it.
            std::vector<Vec3> corners, inside;
            for (std::uint32_t f = 0; f < mesh.face_count(); ++f)
                for (std::uint32_t c = mesh.face_offsets[f]; c < mesh.face_offsets[f + 1]; ++c) {
                    corners.push_back(vec(mesh.positions[mesh.corners[c]]));
                    inside.push_back(add(corners.back(), mul(sub(middles[f], corners.back()), 0.01)));
                    on_island.point_group.push_back(island[from.face[a.places[f].triangle]]);
                }
            const std::vector<SurfacePlace> sides = nearest_places(inside, from.mesh, on_island);
            SurfaceFilter on_triangle;
            for (const SurfacePlace& s : sides) on_triangle.point_group.push_back(static_cast<std::int32_t>(s.triangle));
            on_triangle.triangle_group.resize(from.mesh.triangles.size());
            std::iota(on_triangle.triangle_group.begin(), on_triangle.triangle_group.end(), 0);
            const Asked b = ask(corners, from, on_triangle, o);
            mesh.uv_layers.clear();
            for (const fbx::UvLayer& layer : old.uv_layers) {
                fbx::UvLayer made{layer.name, {}};
                for (const SurfacePlace& s : b.places) {
                    fbx::Double2 at{};
                    for (int k = 0; k < 3; ++k)
                        for (int i = 0; i < 2; ++i) at[i] += layer.values[from.corners[s.triangle][k]][i] * s.share[k];
                    made.values.push_back(at);
                }
                mesh.uv_layers.push_back(std::move(made));
            }
            const auto area = [](const std::vector<fbx::Double2>& uv, std::uint32_t first, std::uint32_t end) {
                double sum = 0;
                for (std::uint32_t c = first; c < end; ++c) {
                    const auto &p = uv[c], &q = uv[c + 1 < end ? c + 1 : first];
                    sum += p[0] * q[1] - p[1] * q[0];
                }
                return sum / 2;
            };
            std::size_t flat = 0, over = 0;
            for (std::uint32_t f = 0; f < mesh.face_count(); ++f) {
                const std::uint32_t g = from.face[a.places[f].triangle];
                const double is = area(mesh.uv_layers[0].values, mesh.face_offsets[f], mesh.face_offsets[f + 1]), was = area(old.uv_layers[0].values, old.face_offsets[g], old.face_offsets[g + 1]);
                flat += std::abs(is) < 1e-12;
                over += std::abs(is) >= 1e-12 && is * was < 0;
            }
            Json r = asked_row(b);
            r["faces_without_uv_area"] = flat, r["faces_turned_over"] = over;
            pass = pass && !flat && !over;
            note("uv", std::move(r), b);
        }
    }
    return row;
}

Result run_carry(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    require_new_folder("geometry.carry", out);
    Carry o;
    o.weights = p.at("weights").get<bool>(), o.uv = p.at("uv").get<bool>(), o.attributes = p.at("attributes").get<bool>(), o.same_part = p.at("same_part").get<bool>();
    if (!p.at("min_cosine").is_null()) o.min_cosine = p.at("min_cosine").get<double>();
    if (!p.at("max_distance").is_null()) o.max_distance = p.at("max_distance").get<double>();
    o.influences = p.at("influences").get<std::uint32_t>(), o.min_weight = p.at("min_weight").get<double>();
    if (!o.weights && !o.uv && !o.attributes) throw std::invalid_argument("nothing to carry: ask for --weights, --uv or --attributes");
    Json source_files = Json::array(), meshes = Json::array();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    const fbx::Scene old = read_scene(sources.at("from"), "from", source_files);
    if (o.weights) {
        const auto same = [](const fbx::Bone& a, const fbx::Bone& b) { return a.name == b.name && a.parent == b.parent; };
        if (scene.bones.empty()) scene.bones = old.bones;
        else if (!std::equal(scene.bones.begin(), scene.bones.end(), old.bones.begin(), old.bones.end(), same)) throw std::invalid_argument("the two documents have other bones");
    }
    bool pass = true;
    for (fbx::Mesh& mesh : scene.meshes) {
        const fbx::Mesh* source = scene.meshes.size() == 1 && old.meshes.size() == 1 ? old.meshes.data() : nullptr;
        for (const fbx::Mesh& m : old.meshes)
            if (!source && m.name == mesh.name) source = &m;
        if (!source) throw std::invalid_argument("`from` has no mesh " + mesh.name);
        meshes.push_back(carry_mesh(*source, mesh, o, pass));
    }
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    write_file(out / "carried.uzsource", bytes.data(), bytes.size());
    Json report = header("geometry.carry", std::move(source_files), p);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"name", scene.name}, {"meshes", std::move(meshes)}};
    report["files"] = {"carried.uzsource"};
    report["limitations"] = {"Every point asks the nearest allowed place of the old surface: right while the new form lies closer to its own place than to another one.",
                             "UV is carried inside one island; where the new form has a polygon across an old seam, or past the border of the island, it is stretched. uv.audit judges the result."};
    return {std::move(report), {out / "carried.uzsource"}, pass};
}

Result run_edit(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (operation == "geometry.carry") return run_carry(p, sources, out);
    if (operation == "geometry.smooth") return run_smooth(p, sources, out);
    if (operation == "geometry.compare") return run_compare(p, sources, out);
    return run_clay(p, sources, out);
}

} // namespace

Family surface_edit_family() {
    const std::vector<std::string> notes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    std::vector<Parameter> compare = clay_parameters();
    compare.push_back(number_parameter("tolerance", "--tolerance", 0.0, 1e6, 1e-6, "A vertex that went no farther than this did not move, in metres"));
    compare.push_back(boolean_parameter("layers_may_change", "--layers-may-change", "Other UV, weights or materials are reported and do not fail"));
    return {{{"geometry.clay", 1, {"input", "views"}, clay_parameters(), notes, true,
              "Pictures of the form in plain clay from fixed cameras, on the processor, in one sheet clay.png. views: a JSON object, for each name [azimuth, elevation, [x, y, z], width] in degrees "
              "and metres, azimuth 0 the front (-Y) and 90 the left side (+X); an empty object: the four sides of the whole",
              {"uzsource", "json"}},
             {"geometry.compare", 1, {"before", "after", "region", "views"}, std::move(compare), notes, true,
              "The same mesh before and after an edit: how far its vertices went inside the region, that none outside it moved and that polygons, UV, weights and materials are the same (exit code 2 when not), "
              "and both in clay from the same cameras in compare.png. region: JSON, uzasset.region/1; views: as geometry.clay",
              {"uzsource", "uzsource", "json", "json"}},
             {"geometry.smooth", 1, {"input", "region"},
              {integer_parameter("rounds", "--rounds", 0, 100000, 40, "How often every point goes toward the mean of its neighbours"),
               number_parameter("factor", "--factor", 0.0, 1.0, 0.5, "How much of the way in a round, where the region is full", true),
               number_parameter("back", "--back", 0.0, 1.1, 0.0, "How much of the way back after each round, a little more than the factor, against shrinking; 0: none"),
               boolean_parameter("plate", "--plate", "Instead of rounds: lay the region new as the sheet of least bending that runs on from the skin round it"),
               boolean_parameter("along_normal", "--along-normal", "A point moves only along its normal"),
               number_parameter("limit", "--limit", 0.0, 1e6, 0.0, "The farthest that a point may go, in metres; 0: no limit"),
               number_parameter("length_mm", "--length", 0.0, 1e6, 0.0, "Instead of rounds: dents and folds shorter than this go and longer ones stay, in millimetres, at any density of the mesh; 0: not this way"),
               number_parameter("keep_angle", "--keep-angle", 0.0, 180.0, 60.0, "With --length: edges whose polygons turn by more than this stay where they are, in degrees; 180: none"),
               boolean_parameter("free_seams", "--free-seams", "With --length: the points on seams of UV and material move with the skin instead of staying")},
              notes, true,
              "One region of a mesh made smooth, with a soft edge: the document again as edited.uzsource, with the same polygons, UV and weights, and every point outside the region where it was. "
              "region: JSON, uzasset.region/1; only with --length may the command line leave it out, for the whole document",
              {"uzsource", "json"}, {}, {"region"}},
             {"geometry.carry", 1, {"input", "from"},
              {boolean_parameter("weights", "--weights", "Carry the weights, and the bones when the input has none"),
               boolean_parameter("uv", "--uv", "Carry every UV layer; the corners of a polygon stay on one island"),
               boolean_parameter("attributes", "--attributes", "Carry the attributes of vertices and polygons"),
               boolean_parameter("same_part", "--same-part", "A point asks only polygons with the same number in the face attribute part, which both documents have"),
               number_parameter("min_cosine", "--min-cosine", -1.0, 1.0, nullptr, "A point asks only faces whose normal agrees with its own by this cosine, such as 0 for the two sides of a thin sheet; default: any"),
               number_parameter("max_distance", "--max-distance", 0.0, 1e6, nullptr, "A place farther than this, in metres, is a defect; default: not judged"),
               integer_parameter("influences", "--influences", 1, 64, 8, "The most bones of a vertex"),
               number_parameter("min_weight", "--min-weight", 0.0, 1.0, 0.0, "A smaller weight is dropped before the rest is brought to 1")},
              notes, true,
              "Weights, UV and attributes of an old form (from) onto a new one (input) with other points, by the nearest place of the old surface: the input again as carried.uzsource",
              {"uzsource", "uzsource"}}},
            &run_edit};
}

} // namespace uzasset::ops
