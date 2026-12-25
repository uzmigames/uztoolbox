// geometry.thickness and geometry.distance: what a surface measures, written into the source document as an attribute of
// its faces or its vertices.
#include "uzasset/assembly.hpp"
#include "uzasset/bake.hpp"
#include "uzasset/fbx_scene.hpp"
#include "uzasset/geometry.hpp"
#include "uzasset/operation_families.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

std::string utf8(const fs::path& path) {
    const auto text = path.generic_u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

fbx::Scene read_scene(const fs::path& path, const char* role, Json& source_files) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open the source file");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read the source file");
    source_files.push_back({{"source", role}, {"path", utf8(path)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}});
    fbx::Scene scene = fbx::parse_scene(bytes);
    if (scene.meshes.empty()) throw std::invalid_argument(std::string(role) + " has no mesh");
    return scene;
}

Vec3 point(const fbx::Double3& p) { return {p[0], p[1], p[2]}; }

// The polygons of one mesh, cut in a fan, added to the triangles that are there.
void add_triangles(const fbx::Mesh& mesh, IndexedMesh& to) {
    const auto base = static_cast<std::uint32_t>(to.positions.size());
    for (const auto& p : mesh.positions) to.positions.push_back(point(p));
    for (std::size_t f = 0; f < mesh.face_count(); ++f)
        for (std::size_t c = mesh.face_offsets[f] + 2; c < mesh.face_offsets[f + 1]; ++c)
            to.triangles.push_back({base + static_cast<std::uint32_t>(mesh.corners[mesh.face_offsets[f]]), base + static_cast<std::uint32_t>(mesh.corners[c - 1]),
                                    base + static_cast<std::uint32_t>(mesh.corners[c])});
    to.material_domain.assign(to.triangles.size(), 0);
}

void set_attribute(fbx::Mesh& mesh, const char* name, fbx::Attribute::Domain domain, std::vector<double> values) {
    std::erase_if(mesh.attributes, [&](const fbx::Attribute& a) { return a.name == name; });
    mesh.attributes.push_back({name, domain, fbx::Attribute::Kind::real, std::move(values)});
}

Json spread(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const auto at = [&](double q) { return values[static_cast<std::size_t>(q * static_cast<double>(values.size() - 1) + 0.5)]; };
    return {{"min", values.front()}, {"p05", at(0.05)}, {"p50", at(0.5)}, {"p95", at(0.95)}, {"max", values.back()}};
}

// From the middle of every face one ray inward and one outward, to the next surface of the same mesh, seen from either side.
Json thickness(fbx::Mesh& mesh, double offset, double miss) {
    IndexedMesh solid;
    add_triangles(mesh, solid);
    const std::size_t faces = mesh.face_count();
    std::vector<BakeRay> rays(faces * 2);
    for (std::size_t f = 0; f < faces; ++f) {
        const std::size_t first = mesh.face_offsets[f], end = mesh.face_offsets[f + 1];
        const Vec3 a = point(mesh.positions[static_cast<std::size_t>(mesh.corners[first])]);
        Vec3 middle{}, normal{};
        for (std::size_t c = first; c < end; ++c) {
            const Vec3 p = point(mesh.positions[static_cast<std::size_t>(mesh.corners[c])]);
            const Vec3 q = point(mesh.positions[static_cast<std::size_t>(mesh.corners[c + 1 < end ? c + 1 : first])]);
            middle = {middle.x + p.x, middle.y + p.y, middle.z + p.z};
            const Vec3 u{p.x - a.x, p.y - a.y, p.z - a.z}, v{q.x - a.x, q.y - a.y, q.z - a.z};
            normal = {normal.x + u.y * v.z - u.z * v.y, normal.y + u.z * v.x - u.x * v.z, normal.z + u.x * v.y - u.y * v.x};
        }
        const double n = static_cast<double>(end - first), length = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
        middle = {middle.x / n, middle.y / n, middle.z / n};
        // A face without an area keeps a zero direction, which meets nothing.
        if (length > 0.0) normal = {normal.x / length, normal.y / length, normal.z / length};
        for (const double side : {-1.0, 1.0}) {
            const Vec3 d{normal.x * side, normal.y * side, normal.z * side};
            rays[f * 2 + (side > 0.0)] = {{middle.x + d.x * offset, middle.y + d.y * offset, middle.z + d.z * offset}, d, miss};
        }
    }
    const std::vector<BakeRayHit> hits = bake_trace(solid, rays, false);
    std::vector<double> inward(faces), outward(faces);
    std::size_t open_inward = 0, open_outward = 0;
    const auto read = [&](const BakeRayHit& hit, std::size_t& open) {
        if (hit.triangle != UINT32_MAX) return hit.t;
        ++open;
        return miss;
    };
    for (std::size_t f = 0; f < faces; ++f) {
        inward[f] = read(hits[f * 2], open_inward);
        outward[f] = read(hits[f * 2 + 1], open_outward);
    }
    Json row = {{"mesh", mesh.name}, {"faces", faces}, {"thickness_m", spread(inward)}, {"opening_m", spread(outward)},
                {"faces_without_thickness", open_inward}, {"faces_without_opening", open_outward}};
    set_attribute(mesh, "thickness", fbx::Attribute::Domain::face, std::move(inward));
    set_attribute(mesh, "opening", fbx::Attribute::Domain::face, std::move(outward));
    return row;
}

Result run_probe(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    Json source_files = Json::array(), meshes = Json::array(), limitations = Json::array(), options = Json::object();
    fbx::Scene scene = read_scene(sources.at("input"), "input", source_files);
    if (operation == "geometry.thickness") {
        const double offset = p.at("offset").get<double>(), miss = p.at("miss").get<double>();
        options = {{"offset_m", offset}, {"miss_m", miss}};
        for (fbx::Mesh& mesh : scene.meshes) meshes.push_back(thickness(mesh, offset, miss));
        limitations = {"Each mesh is measured against itself only, by one ray at the middle of a face.", "A distance is counted from the start of its ray, the offset away from the face."};
    } else {
        const fbx::Scene other = read_scene(sources.at("against"), "against", source_files);
        IndexedMesh target;
        for (const fbx::Mesh& mesh : other.meshes) add_triangles(mesh, target);
        for (fbx::Mesh& mesh : scene.meshes) {
            std::vector<Vec3> points;
            for (const auto& q : mesh.positions) points.push_back(point(q));
            std::vector<double> d = distances_to_surface(points, target);
            meshes.push_back({{"mesh", mesh.name}, {"vertices", d.size()}, {"distance_m", spread(d)}});
            set_attribute(mesh, "distance", fbx::Attribute::Domain::vertex, std::move(d));
        }
        limitations = {"Vertices are measured, not the middle of the faces; all meshes of the other document count as one surface."};
    }
    const std::string bytes = fbx::serialize_scene(scene);
    fs::create_directories(out);
    const fs::path path = out / "measured.uzsource";
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream) throw std::runtime_error("Cannot write measured.uzsource");

    Json report = {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", "0.1.0"}, {"source_files", std::move(source_files)}};
    report["coordinate_contract"] = {{"units", "metres"}, {"frame", "as in the document"}};
    report["options"] = std::move(options);
    report["diagnostics_pass"] = true;
    report["summary"] = {{"name", scene.name}, {"meshes", std::move(meshes)}};
    report["files"] = {"measured.uzsource"};
    report["limitations"] = std::move(limitations);
    return {std::move(report), {path}, true};
}

} // namespace

Family surface_probe_family() {
    const std::vector<std::string> notes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    return {{{"geometry.thickness", 1, {"input"},
              {number_parameter("offset", "--offset", 0.0, 1.0, 2e-5, "How far from the face a ray starts, in metres"),
               number_parameter("miss", "--miss", 0.0, 1e6, 9.0, "How far a ray goes, in metres; also the value of a face whose ray meets nothing", true)},
              notes, true,
              "How thick a mesh is at every face, and how far the next surface is in front of it: the document again as measured.uzsource, with the face attributes thickness and opening in metres",
              {"uzsource"}},
             {"geometry.distance", 1, {"input", "against"}, {}, notes, true,
              "The distance of every vertex to the nearest point of the surface of another document: the first document again as measured.uzsource, with the vertex attribute distance in metres",
              {"uzsource", "uzsource"}}},
            &run_probe};
}

} // namespace uzasset::ops
