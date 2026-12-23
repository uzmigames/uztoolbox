// UV operation family: uv.charts (automatic xatlas charts packed into UDIM tiles at a physical texel density),
// uv.charts_locked (the same with caller-locked seams from a JSON source), uv.floor_repair (local density floor repair
// of an existing layout), uv.charts_floor (uv.charts then uv.floor_repair in memory) and uv.repair (changed-region
// re-charting), each published as a verified GLB with chart, tile,
// density and island-padding evidence; uv.checker (fixed checker PNG evidence per UDIM tile).
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/uv_charts.hpp"
#include "uzasset/uv_checker.hpp"
#include "uzasset/uv_islands.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr const char* kChartedFile = "charted.glb";
constexpr const char* kRepairedFile = "repaired.glb";
constexpr const char* kSeamsSchema = "uzasset.uv-seams/1";
constexpr const char* kChangesSchema = "uzasset.uv-changes/1";
constexpr std::uint64_t kMaxJsonSourceBytes = 64ull << 20;  // the job service's input bound

template <class T> Json nullable(const std::optional<T>& value) { return value ? Json(*value) : Json(nullptr); }
template <class T> T as(const Json& p, const char* name) { return p.at(name).get<T>(); }

std::vector<Parameter> chart_parameters() {
    const UvChartOptions d;
    return {integer_parameter("texture_resolution", "--resolution", 64, 32768, d.texture_resolution,
                            "Square tile side in texels"),
          integer_parameter("padding_px", "--padding", 0, 8191, d.padding_px,
                            "Minimum gap between charts in texels; must stay below a quarter of the tile"),
          number_parameter("target_density_px_cm", "--density", 0.0, 1e6, d.target_density_px_cm,
                           "Physical texel density every chart is scaled to, px/cm", true),
          number_parameter("density_floor_px_cm", "--density-floor", 0.0, 1e6, d.density_floor_px_cm,
                           "No triangle may end below this area density, px/cm; must not exceed the target", true),
          boolean_parameter("per_domain_tile_sets", "--per-domain-tiles",
                            "Each material domain is its own texture set starting at UDIM 1001 (default: one shared set)"),
          integer_parameter("max_tiles_per_set", "--max-tiles", 1, 1000, d.max_tiles_per_set,
                            "Tile limit per set; more makes the result incomplete"),
          integer_parameter("max_density_attempts", "--density-attempts", 1, 16, d.max_density_attempts,
                            "Packings at raised densities allowed to lift distorted triangles to the floor"),
          boolean_parameter("brute_force_packing", "--brute-force", "Exhaustive chart placement: tighter, slower")};
}

// Free-space packing parameters shared by the repairs (defaults of Pipeline/uv/uv_local_floor_blender.py).
std::vector<Parameter> pack_parameters() {
    const UvRepairPackOptions d;
    return {integer_parameter("texture_resolution", "--resolution", 64, 32768, d.texture_resolution, "Square tile side in texels"),
            integer_parameter("padding_px", "--padding", 0, 8191, d.gap_px,
                              "Minimum gap from a moved island to any other island in texels; below a quarter of the tile"),
            integer_parameter("border_px", "--border", 0, 8191, d.border_px, "Texels reserved at the tile borders"),
            integer_parameter("cell_px", "--cell", 1, 2048, d.cell_px, "Occupancy cell of the free-space packer in texels"),
            boolean_parameter("per_domain_tile_sets", "--per-domain-tiles",
                              "Each material domain is its own texture set (default: domains share the tiles)"),
            integer_parameter("max_new_tiles", "--max-new-tiles", 0, 100, d.max_new_tiles,
                              "Tiles that may be opened after the last one for islands that fit no existing tile")};
}

std::vector<Parameter> checker_parameters() {
    const UvCheckerOptions d;
    return {integer_parameter("tile_px", "--tile-px", 16, 8192, d.tile_px, "Square PNG side per UDIM tile in pixels"),
            integer_parameter("cell_px", "--cell", 1, 8192, d.cell_px, "Checker cell side in PNG pixels; must not exceed tile_px"),
            integer_parameter("texture_resolution", "--resolution", 64, 32768, d.texture_resolution,
                              "Texture side the local density floor is measured at"),
            number_parameter("density_floor_px_cm", "--density-floor", 0.0, 1e6, d.density_floor_px_cm,
                             "Triangles whose local density (Jacobian sigma_min) is below this are tinted, px/cm", true)};
}

std::vector<Descriptor> descriptors() {
    const std::vector<std::string> caps{"uv", "writes_outputs", "read_only_sources", "native_worker_process"};
    std::vector<Parameter> locked = chart_parameters();
    locked.push_back(number_parameter("seam_tolerance_m", "--seam-tolerance", 0.0, 0.01, 1e-6,
                                      "A seam endpoint matches the nearest welded position within this distance, metres"));
    const UvFloorRepairOptions f;
    std::vector<Parameter> floor = pack_parameters();
    floor.push_back(number_parameter("density_floor_px_cm", "--density-floor", 0.0, 1e6, f.density_floor_px_cm,
                                     "No surface may stay under this local density (Jacobian sigma_min), px/cm", true));
    floor.push_back(number_parameter("floor_margin", "--floor-margin", 1.0, 2.0, f.floor_margin,
                                     "Islands are lifted to the floor times this margin"));
    floor.push_back(number_parameter("max_scale", "--max-scale", 1.0, 16.0, f.max_scale,
                                     "Island scale cap; triangles still under the floor at the cap are detached"));
    std::vector<Parameter> composed = chart_parameters();
    for (const Parameter& q : pack_parameters())
        if (q.name == "border_px" || q.name == "cell_px" || q.name == "max_new_tiles") composed.push_back(q);
    composed.push_back(floor[floor.size() - 2]);  // floor_margin
    composed.push_back(floor.back());             // max_scale
    composed.push_back(number_parameter("max_stretch_p90", "--max-stretch-p90", 1.0, 100.0, 1.3,
                                        "No material domain's final area-weighted anisotropy p90 may exceed this"));
    const UvRegionRepairOptions r;
    std::vector<Parameter> region = pack_parameters();
    region.push_back(number_parameter("target_density_px_cm", "--density", 0.0, 1e6, r.target_density_px_cm,
                                      "Density the re-charted islands are charted at, px/cm", true));
    region.push_back(number_parameter("density_floor_px_cm", "--density-floor", 0.0, 1e6, r.density_floor_px_cm,
                                      "No re-charted surface may end under this local density, px/cm; must not exceed the target", true));
    return {
        {"uv.charts", 1, {"input"}, chart_parameters(), caps, true,
         "Automatic xatlas UV charts packed into UDIM tiles at a physical density; writes charted.glb"},
        {"uv.charts_locked", 1, {"input", "seams"}, locked, caps, true,
         "uv.charts with caller-locked seams (uzasset.uv-seams/1 edges by endpoint positions), open cuts included; "
         "writes charted.glb",
         {"glb", "json"}},
        {"uv.floor_repair", 1, {"input"}, floor, caps, true,
         "Local density floor repair of a charted GLB: under-floor islands scaled (capped), residual triangles detached, "
         "packed into free space; every other island bitwise kept; writes repaired.glb"},
        {"uv.charts_floor", 1, {"input"}, composed, caps, true,
         "uv.charts, then uv.floor_repair on its layout in memory: one charted.glb only when every triangle holds the local "
         "(Jacobian sigma_min) floor and the chart, overlap and tile gates pass; per-domain density before and after"},
        {"uv.repair", 1, {"mesh", "previous", "changes"}, region, caps, true,
         "Changed-region repair: re-charts only the islands touching the listed changed triangles (uzasset.uv-changes/1) "
         "and packs them into free space; every other island bitwise kept; writes repaired.glb",
         {"glb", "glb", "json"}},
        {"uv.checker", 1, {"input"}, checker_parameters(), caps, true,
         "Fixed UV checker evidence of a mesh with UVs: one RGBA8 checker_<udim>.png per used UDIM tile (checker cells, "
         "outlined triangles, local-floor and flipped tints, transparent where uncovered); evidence only, never artistic "
         "acceptance"},
    };
}

Json gap_json(const IslandGap& g) {
    return {{"material_domain", g.material_domain}, {"udim", g.udim}, {"first_island", g.first_island},
            {"second_island", g.second_island}, {"distance_px", g.distance_px}};
}

// Padding and local-density evidence of analyze_uv_islands on the charted mesh.
Json islands_evidence(const IndexedMesh& mesh, std::uint32_t resolution, double floor, double padding, const char* analyzed) {
    UvIslandOptions io;
    io.texture_width = io.texture_height = resolution;
    io.density_floor_px_cm = floor;
    io.padding_px = padding;
    io.gap_search_px = std::max(io.gap_search_px, io.padding_px);
    const UvIslandReport r = analyze_uv_islands(mesh, io);
    std::size_t crossing = 0, flipped = 0, folded = 0;
    double under_floor_m2 = 0.0;
    std::optional<double> min_local, max_aniso;
    for (const UvIsland& i : r.islands) {
        crossing += i.crosses_tile_boundary || i.invalid_tile;
        flipped += i.flipped_triangles;
        folded += i.folded_triangles;
        under_floor_m2 += i.under_floor_area_m2;
        if (i.min_local_density_px_cm && (!min_local || *i.min_local_density_px_cm < *min_local)) min_local = i.min_local_density_px_cm;
        if (i.max_anisotropy && (!max_aniso || *i.max_anisotropy > *max_aniso)) max_aniso = i.max_anisotropy;
    }
    std::optional<double> min_gap;
    Json tiles = Json::array();
    for (const TilePadding& t : r.tile_padding) {
        if (t.closest && (!min_gap || t.closest->distance_px < *min_gap)) min_gap = t.closest->distance_px;
        tiles.push_back({{"material_domain", t.material_domain}, {"udim", t.udim}, {"islands", t.islands},
                         {"closest", t.closest ? gap_json(*t.closest) : Json(nullptr)}});
    }
    Json close = Json::array();
    for (const IslandGap& g : r.close_pairs) close.push_back(gap_json(g));
    return {{"analyzed", analyzed},
            {"options", {{"texture_width", io.texture_width}, {"texture_height", io.texture_height},
                         {"density_floor_px_cm", io.density_floor_px_cm}, {"padding_px", io.padding_px},
                         {"gap_search_px", io.gap_search_px}}},
            {"islands", r.islands.size()}, {"flipped_triangles", flipped}, {"folded_triangles", folded},
            {"islands_crossing_tiles", crossing}, {"under_floor_area_m2", under_floor_m2},
            {"min_local_density_px_cm", nullable(min_local)}, {"max_anisotropy", nullable(max_aniso)},
            {"min_gap_px", nullable(min_gap)}, {"close_pairs", std::move(close)},
            {"padding_complete", r.padding_complete}, {"padding_candidates", r.padding_candidates},
            {"tile_padding", std::move(tiles)}};
}

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// A JSON source read whole (1 byte to 64 MiB), parsed, its bytes hashed for the report.
Json load_json_source(const fs::path& path, const char* schema, Json& files) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open source: " + utf8(path));
    const auto size = in.tellg();
    if (size <= 0 || static_cast<std::uint64_t>(size) > kMaxJsonSourceBytes)
        throw std::invalid_argument("JSON source must be 1 byte to 64 MiB: " + utf8(path));
    std::string text(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(text.data(), size)) throw std::runtime_error("Cannot read source: " + utf8(path));
    files.push_back({{"path", utf8(path)}, {"bytes", text.size()}, {"sha256", assembly::sha256_hex(text)}});
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::exception& e) {
        throw std::invalid_argument(std::string(schema) + " JSON parse error: " + e.what());
    }
    if (!doc.is_object() || !doc.contains("schema") || doc.at("schema") != schema)
        throw std::invalid_argument(std::string("JSON source must be an object with schema \"") + schema + "\"");
    return doc;
}

// Seam edges by endpoint positions (the source frame: glTF Y-up metres), matched to the nearest welded position.
struct SeamMatch {
    std::vector<std::array<std::uint32_t, 2>> edges;
    double max_distance_m{};
};

SeamMatch match_seams(const Json& doc, const IndexedMesh& mesh, double tolerance) {
    if (!doc.contains("edges") || !doc.at("edges").is_array() || doc.at("edges").empty())
        throw std::invalid_argument("uv-seams: edges must be a non-empty array");
    const auto point = [](const Json& j) {
        if (!j.is_array() || j.size() != 3) throw std::invalid_argument("uv-seams: an endpoint must be [x, y, z]");
        Vec3 v{};
        double* c[3] = {&v.x, &v.y, &v.z};
        for (std::size_t i = 0; i < 3; ++i) {
            if (!j[i].is_number()) throw std::invalid_argument("uv-seams: endpoint coordinates must be numbers");
            *c[i] = j[i].get<double>();
            if (!std::isfinite(*c[i])) throw std::invalid_argument("uv-seams: endpoint coordinates must be finite");
        }
        return v;
    };
    SeamMatch out;
    const auto nearest = [&](const Vec3& q) {
        std::uint32_t best = 0;
        double best_d = std::numeric_limits<double>::infinity();
        for (std::uint32_t i = 0; i < mesh.positions.size(); ++i) {
            const Vec3& p = mesh.positions[i];
            const double d = std::hypot(p.x - q.x, p.y - q.y, p.z - q.z);
            if (d < best_d) {
                best_d = d;
                best = i;
            }
        }
        if (!(best_d <= tolerance)) throw std::invalid_argument("uv-seams: an endpoint has no welded position within seam_tolerance_m");
        out.max_distance_m = std::max(out.max_distance_m, best_d);
        return best;
    };
    for (const Json& e : doc.at("edges")) {
        if (!e.is_array() || e.size() != 2) throw std::invalid_argument("uv-seams: an edge must be [[x, y, z], [x, y, z]]");
        out.edges.push_back({nearest(point(e[0])), nearest(point(e[1]))});
    }
    return out;
}

Json verification_json(const UvRepairVerification& v) {
    return {{"overlaps", v.overlaps}, {"overlap_complete", v.overlap_complete}, {"flipped", v.flipped},
            {"tile_straddles", v.tile_straddles}, {"degenerate_uv", v.degenerate_uv}, {"under_floor_area_m2", v.under_floor_area_m2},
            {"under_floor_area_m2_moved", v.under_floor_area_m2_moved}, {"min_local_density_px_cm", nullable(v.min_local_density_px_cm)},
            {"close_pairs_moved", v.close_pairs_moved}, {"padding_complete", v.padding_complete}, {"passed", v.passed}};
}

UvRepairPackOptions pack_options(const Json& p) {
    UvRepairPackOptions o;
    o.texture_resolution = as<std::uint32_t>(p, "texture_resolution");
    o.gap_px = as<std::uint32_t>(p, "padding_px");
    o.border_px = as<std::uint32_t>(p, "border_px");
    o.cell_px = as<std::uint32_t>(p, "cell_px");
    o.tile_sets = as<bool>(p, "per_domain_tile_sets") ? TileSetMode::per_material_domain : TileSetMode::shared;
    o.max_new_tiles = as<std::uint32_t>(p, "max_new_tiles");
    return o;
}

Json pack_options_json(const UvRepairPackOptions& o) {
    return {{"texture_resolution", o.texture_resolution}, {"padding_px", o.gap_px}, {"border_px", o.border_px}, {"cell_px", o.cell_px},
            {"tile_sets", o.tile_sets == TileSetMode::shared ? "shared" : "per_material_domain"}, {"max_new_tiles", o.max_new_tiles}};
}

struct Published {
    Json glb = nullptr;
    Json files = Json::array();
    std::vector<fs::path> outputs;
    std::optional<IndexedMesh> reloaded;
};

Published publish(const IndexedMesh& mesh, const fs::path& out, const char* name) {
    GlbWriteOptions w;
    w.basis = SourceBasis::gltf_y_up;
    w.mesh_name = fs::path(name).stem().string();
    w.reload = [](const fs::path& path) { return load_gltf(path).mesh; };
    const GlbWriteResult g = write_glb(mesh, out / name, w);
    Published p;
    p.outputs.push_back(g.output);
    p.files.push_back(name);
    p.glb = {{"file", name}, {"bytes", g.bytes}, {"vertices", g.layout.vertex_count}, {"material_count", g.layout.material_count},
             {"primitive_domains", g.layout.primitive_domains}, {"round_trip_ok", g.round_trip && g.round_trip->ok},
             {"round_trip_max_uv_error", g.round_trip ? Json(g.round_trip->max_uv_error) : Json(nullptr)}};
    p.reloaded = load_mesh_source(g.output).mesh;
    return p;
}

Result uv_charts(const std::string& operation, const Json& p, const fs::path& input, const fs::path* seams, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    UvChartOptions o;
    o.texture_resolution = as<std::uint32_t>(p, "texture_resolution");
    o.padding_px = as<std::uint32_t>(p, "padding_px");
    o.target_density_px_cm = as<double>(p, "target_density_px_cm");
    o.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    o.tile_sets = as<bool>(p, "per_domain_tile_sets") ? TileSetMode::per_material_domain : TileSetMode::shared;
    o.max_tiles_per_set = as<std::uint32_t>(p, "max_tiles_per_set");
    o.max_density_attempts = as<std::uint32_t>(p, "max_density_attempts");
    o.brute_force_packing = as<bool>(p, "brute_force_packing");
    if (o.padding_px >= o.texture_resolution / 4) throw std::invalid_argument("padding_px must be below a quarter of the tile");
    if (o.density_floor_px_cm > o.target_density_px_cm)
        throw std::invalid_argument("density_floor_px_cm must not exceed target_density_px_cm");

    const MeshSource source = load_mesh_source(input);
    Json seam_files = Json::array();
    Json seam_report = nullptr;
    if (seams) {
        const double tolerance = as<double>(p, "seam_tolerance_m");
        const SeamMatch matched = match_seams(load_json_source(*seams, kSeamsSchema, seam_files), source.mesh, tolerance);
        o.locked_seam_edges = matched.edges;
        seam_report = {{"edges", matched.edges.size()}, {"tolerance_m", tolerance}, {"max_match_distance_m", matched.max_distance_m}};
    }
    const UvChartResult r = generate_uv_charts(source.mesh, o);
    fs::create_directories(out);

    // Only a complete, verified chart set is published; the evidence is reported either way.
    std::vector<fs::path> files;
    Json written = Json::array();
    Json glb = nullptr;
    Json islands;
    if (r.complete) {
        GlbWriteOptions w;
        w.basis = SourceBasis::gltf_y_up;
        w.mesh_name = "charted";
        w.reload = [](const fs::path& path) { return load_gltf(path).mesh; };
        const GlbWriteResult g = write_glb(r.mesh, out / kChartedFile, w);
        files.push_back(g.output);
        written.push_back(kChartedFile);
        glb = {{"file", kChartedFile}, {"bytes", g.bytes}, {"vertices", g.layout.vertex_count},
               {"material_count", g.layout.material_count}, {"primitive_domains", g.layout.primitive_domains},
               {"round_trip_ok", g.round_trip && g.round_trip->ok},
               {"round_trip_max_uv_error", g.round_trip ? Json(g.round_trip->max_uv_error) : Json(nullptr)}};
        // Island evidence on the published file as a reader sees it, not on the in-memory doubles.
        islands = islands_evidence(load_mesh_source(g.output).mesh, o.texture_resolution, o.density_floor_px_cm, o.padding_px,
                                   kChartedFile);
    } else {
        islands = islands_evidence(r.mesh, o.texture_resolution, o.density_floor_px_cm, o.padding_px, "in_memory_result");
    }

    Json tiles = Json::array();
    for (const UvTileStats& t : r.tiles)
        tiles.push_back({{"tile_set", t.tile_set}, {"udim", t.udim}, {"charts", t.chart_count},
                         {"triangles", t.triangle_count}, {"occupancy", t.occupancy}});
    const UvChartVerification& v = r.verification;
    const bool pass = r.complete && v.passed;

    Json report = report_header(operation, 1, source);
    if (seams) {
        report["seams_source_files"] = std::move(seam_files);
        report["seams"] = std::move(seam_report);
    }
    report["limitations"].push_back("Positions are kept; normals, source material names and other attributes are not "
                                    "written (materials become domain_<d> in domain order).");
    report["limitations"].push_back(seams ? "Locked seams are forced; the remaining cuts are automatic. Visual checker review is not "
                                            "evaluated."
                                          : "Automatic charts only: seam placement and visual checker review are not evaluated.");
    report["options"] = {{"texture_resolution", o.texture_resolution}, {"padding_px", o.padding_px},
                         {"target_density_px_cm", o.target_density_px_cm}, {"density_floor_px_cm", o.density_floor_px_cm},
                         {"tile_sets", o.tile_sets == TileSetMode::shared ? "shared" : "per_material_domain"},
                         {"max_tiles_per_set", o.max_tiles_per_set}, {"max_density_attempts", o.max_density_attempts},
                         {"brute_force_packing", o.brute_force_packing}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"triangles", r.mesh.triangles.size()}, {"charts", r.chart_count}, {"tiles", r.tiles.size()},
                         {"applied_density_px_cm", r.applied_density_px_cm}, {"density_attempts", r.density_attempts},
                         {"split_rounds", r.split_rounds}, {"min_density_px_cm", r.min_density_px_cm},
                         {"mean_density_px_cm", r.mean_density_px_cm}, {"complete", r.complete},
                         {"incomplete_reason", r.incomplete_reason.empty() ? Json(nullptr) : Json(r.incomplete_reason)}};
    report["tiles"] = std::move(tiles);
    report["verification"] = {{"overlaps", v.overlaps}, {"overlap_complete", v.overlap_complete}, {"flipped", v.flipped},
                              {"tile_straddles", v.tile_straddles}, {"degenerate_uv", v.degenerate_uv},
                              {"degenerate_faces", v.degenerate_faces}, {"under_floor_area_m2", v.under_floor_area_m2},
                              {"locked_edges_uncut", v.locked_edges_uncut}, {"passed", v.passed}};
    report["islands"] = std::move(islands);
    report["glb"] = std::move(glb);
    report["files"] = std::move(written);
    return {std::move(report), std::move(files), pass};
}

Result uv_floor_repair(const Json& p, const fs::path& input, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("uv.floor_repair requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    UvFloorRepairOptions o;
    o.pack = pack_options(p);
    o.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    o.floor_margin = as<double>(p, "floor_margin");
    o.max_scale = as<double>(p, "max_scale");
    const MeshSource source = load_mesh_source(input);
    if (!source.mesh.corner_uv) throw std::invalid_argument("uv.floor_repair needs a source with TEXCOORD_0 on every triangle");
    const UvFloorRepairResult r = repair_uv_density_floor(source.mesh, o);
    fs::create_directories(out);
    Published pub;
    if (r.passed) pub = publish(r.mesh, out, kRepairedFile);
    const IndexedMesh& analyzed = pub.reloaded ? *pub.reloaded : r.mesh;
    Json report = report_header("uv.floor_repair", 1, source);
    report["limitations"].push_back("Positions are kept; normals, source material names and other attributes are not written.");
    report["limitations"].push_back("Islands are moved whole (uniform scale, quarter-turn rotations, translation); seams are not "
                                    "re-cut except for detached triangles and the edge-connected pieces left after them.");
    report["options"] = pack_options_json(o.pack);
    report["options"]["density_floor_px_cm"] = o.density_floor_px_cm;
    report["options"]["floor_margin"] = o.floor_margin;
    report["options"]["max_scale"] = o.max_scale;
    report["diagnostics_pass"] = r.passed;
    report["summary"] = {{"triangles", r.mesh.triangles.size()}, {"islands_before", r.islands_before},
                         {"under_floor_area_m2_before", r.under_floor_area_m2_before}, {"moved_islands", r.scaled_islands},
                         {"capped_islands", r.capped_islands}, {"largest_scale", r.largest_scale},
                         {"detached_triangles", r.detached_triangles}, {"charts_split", r.charts_split},
                         {"unrepairable_triangles", r.unrepairable_triangles}, {"overflow", r.overflow}, {"new_tiles", r.new_tiles},
                         {"unplaced", r.unplaced}, {"moved_triangles", r.moved_triangles}, {"kept_triangles", r.kept_triangles},
                         {"passed", r.passed}};
    report["verification"] = verification_json(r.verification);
    report["islands"] = islands_evidence(analyzed, o.pack.texture_resolution, o.density_floor_px_cm, o.pack.gap_px,
                                         pub.reloaded ? kRepairedFile : "in_memory_result");
    report["glb"] = std::move(pub.glb);
    report["files"] = std::move(pub.files);
    return {std::move(report), std::move(pub.outputs), r.passed};
}

// Output triangles whose UVs equal those of the identical triangle (positions in cyclic order, domain) of `previous`.
std::size_t bitwise_matches(const IndexedMesh& out, const IndexedMesh& previous) {
    std::map<std::array<double, 9>, std::vector<std::uint32_t>> index;
    const auto key = [](const IndexedMesh& m, std::uint32_t t) {
        std::array<std::array<double, 3>, 3> p;
        for (int k = 0; k < 3; ++k) {
            const Vec3& v = m.positions[m.triangles[t][k]];
            p[k] = {v.x, v.y, v.z};
        }
        std::sort(p.begin(), p.end());
        return std::array<double, 9>{p[0][0], p[0][1], p[0][2], p[1][0], p[1][1], p[1][2], p[2][0], p[2][1], p[2][2]};
    };
    for (std::uint32_t t = 0; t < previous.triangles.size(); ++t) index[key(previous, t)].push_back(t);
    std::size_t same = 0;
    for (std::uint32_t t = 0; t < out.triangles.size(); ++t) {
        const auto it = index.find(key(out, t));
        if (it == index.end()) continue;
        bool found = false;
        for (std::uint32_t q : it->second) {
            if (previous.material_domain[q] != out.material_domain[t]) continue;
            for (int r = 0; r < 3 && !found; ++r) {
                bool ok = true;
                for (int k = 0; k < 3 && ok; ++k) {
                    const Vec3& a = out.positions[out.triangles[t][k]];
                    const Vec3& b = previous.positions[previous.triangles[q][(k + r) % 3]];
                    const Vec2& ua = (*out.corner_uv)[t][k];
                    const Vec2& ub = (*previous.corner_uv)[q][(k + r) % 3];
                    ok = a.x == b.x && a.y == b.y && a.z == b.z && ua.x == ub.x && ua.y == ub.y;
                }
                found = ok;
            }
            if (found) break;
        }
        same += found;
    }
    return same;
}

Result uv_repair(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("uv.repair requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    UvRegionRepairOptions o;
    o.pack = pack_options(p);
    o.target_density_px_cm = as<double>(p, "target_density_px_cm");
    o.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    if (o.density_floor_px_cm > o.target_density_px_cm)
        throw std::invalid_argument("density_floor_px_cm must not exceed target_density_px_cm");
    const MeshSource mesh = load_mesh_source(sources.at("mesh"));
    const MeshSource previous = load_mesh_source(sources.at("previous"));
    if (!previous.mesh.corner_uv) throw std::invalid_argument("uv.repair needs a previous source with TEXCOORD_0 on every triangle");
    Json change_files = Json::array();
    const Json changes = load_json_source(sources.at("changes"), kChangesSchema, change_files);
    if (!changes.contains("triangles") || !changes.at("triangles").is_array())
        throw std::invalid_argument("uv-changes: triangles must be an array of triangle indices");
    std::vector<std::uint32_t> changed;
    for (const Json& t : changes.at("triangles")) {
        if (!t.is_number_unsigned() || t.get<std::uint64_t>() > UINT32_MAX)
            throw std::invalid_argument("uv-changes: triangle indices must be unsigned 32-bit integers");
        changed.push_back(t.get<std::uint32_t>());
    }
    const UvRegionRepairResult r = repair_uv_changed_region(mesh.mesh, previous.mesh, changed, o);
    fs::create_directories(out);
    Published pub;
    std::optional<std::size_t> kept_after_reload;
    if (r.passed) {
        pub = publish(r.mesh, out, kRepairedFile);
        kept_after_reload = bitwise_matches(*pub.reloaded, previous.mesh);
    }
    const bool pass = r.passed && kept_after_reload && *kept_after_reload >= r.kept_triangles;
    const IndexedMesh& analyzed = pub.reloaded ? *pub.reloaded : r.mesh;
    Json report = report_header("uv.repair", 1, mesh);
    report["previous_source_files"] = previous.files;
    report["changes_source_files"] = std::move(change_files);
    report["limitations"].push_back("Positions are kept; normals, source material names and other attributes are not written.");
    report["limitations"].push_back("Triangle indices of the changes list follow the mesh source as read (primitives in order); "
                                    "unchanged triangles are matched to previous by exact positions.");
    report["limitations"].push_back("Kept islands are not re-gated: their own local density and padding stay as in previous "
                                    "(see verification.under_floor_area_m2 and uv.floor_repair).");
    report["options"] = pack_options_json(o.pack);
    report["options"]["target_density_px_cm"] = o.target_density_px_cm;
    report["options"]["density_floor_px_cm"] = o.density_floor_px_cm;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"triangles", r.mesh.triangles.size()}, {"changed_triangles", r.changed_triangles},
                         {"recharted_triangles", r.recharted_triangles}, {"kept_triangles", r.kept_triangles},
                         {"islands_kept", r.islands_kept}, {"islands_moved", r.islands_moved}, {"new_charts", r.new_charts},
                         {"applied_density_px_cm", r.applied_density_px_cm}, {"density_attempts", r.density_attempts},
                         {"degenerate_faces", r.degenerate_faces}, {"new_tiles", r.new_tiles}, {"unplaced", r.unplaced},
                         {"kept_bitwise_after_reload", kept_after_reload ? Json(*kept_after_reload) : Json(nullptr)},
                         {"passed", pass}};
    report["verification"] = verification_json(r.verification);
    report["islands"] = islands_evidence(analyzed, o.pack.texture_resolution, o.density_floor_px_cm, o.pack.gap_px,
                                         pub.reloaded ? kRepairedFile : "in_memory_result");
    report["glb"] = std::move(pub.glb);
    report["files"] = std::move(pub.files);
    return {std::move(report), std::move(pub.outputs), pass};
}

Json domain_density_json(const std::vector<UvDomainDensity>& domains) {
    Json out = Json::array();
    for (const UvDomainDensity& d : domains)
        out.push_back({{"material_domain", d.material_domain}, {"triangles", d.triangles}, {"area_m2", d.area_m2},
                       {"mean_area_density_px_cm", nullable(d.mean_area_density_px_cm)},
                       {"min_area_density_px_cm", nullable(d.min_area_density_px_cm)},
                       {"min_local_density_px_cm", nullable(d.min_local_density_px_cm)},
                       {"under_floor_triangles", d.under_floor_triangles}, {"under_floor_area_m2", d.under_floor_area_m2},
                       {"anisotropy_p90", nullable(d.anisotropy_p90)}});
    return out;
}

// uv.charts, then uv.floor_repair on its layout in memory; one GLB only when the final layout holds the local floor on
// every triangle and passes the chart, overlap and tile gates.
Result uv_charts_floor(const Json& p, const fs::path& input, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("uv.charts_floor requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    UvChartOptions c;
    c.texture_resolution = as<std::uint32_t>(p, "texture_resolution");
    c.padding_px = as<std::uint32_t>(p, "padding_px");
    c.target_density_px_cm = as<double>(p, "target_density_px_cm");
    c.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    c.tile_sets = as<bool>(p, "per_domain_tile_sets") ? TileSetMode::per_material_domain : TileSetMode::shared;
    c.max_tiles_per_set = as<std::uint32_t>(p, "max_tiles_per_set");
    c.max_density_attempts = as<std::uint32_t>(p, "max_density_attempts");
    c.brute_force_packing = as<bool>(p, "brute_force_packing");
    if (c.padding_px >= c.texture_resolution / 4) throw std::invalid_argument("padding_px must be below a quarter of the tile");
    if (c.density_floor_px_cm > c.target_density_px_cm)
        throw std::invalid_argument("density_floor_px_cm must not exceed target_density_px_cm");
    UvFloorRepairOptions f;
    f.pack = pack_options(p);
    f.density_floor_px_cm = c.density_floor_px_cm;
    f.floor_margin = as<double>(p, "floor_margin");
    f.max_scale = as<double>(p, "max_scale");
    const double max_stretch = as<double>(p, "max_stretch_p90");

    const MeshSource source = load_mesh_source(input);
    const UvChartsFloorResult r = generate_uv_charts_floor(source.mesh, c, f, max_stretch);
    fs::create_directories(out);
    Published pub;
    if (r.passed) pub = publish(r.mesh, out, kChartedFile);
    const IndexedMesh& analyzed = pub.reloaded ? *pub.reloaded : r.mesh;

    Json tiles = Json::array();
    for (const UvTileStats& t : r.tiles)
        tiles.push_back({{"tile_set", t.tile_set}, {"udim", t.udim}, {"islands", t.chart_count}, {"triangles", t.triangle_count},
                         {"occupancy", t.occupancy}});
    const UvChartVerification& cv = r.charts.verification;
    Json report = report_header("uv.charts_floor", 1, source);
    report["limitations"].push_back("Positions are kept; normals, source material names and other attributes are not "
                                    "written (materials become domain_<d> in domain order).");
    report["limitations"].push_back("Automatic charts, then whole-island floor repair (uniform scale, quarter turns, translation, "
                                    "detached triangles): seam placement and visual checker review are not evaluated.");
    report["options"] = pack_options_json(f.pack);
    report["options"]["target_density_px_cm"] = c.target_density_px_cm;
    report["options"]["density_floor_px_cm"] = c.density_floor_px_cm;
    report["options"]["max_tiles_per_set"] = c.max_tiles_per_set;
    report["options"]["max_density_attempts"] = c.max_density_attempts;
    report["options"]["brute_force_packing"] = c.brute_force_packing;
    report["options"]["floor_margin"] = f.floor_margin;
    report["options"]["max_scale"] = f.max_scale;
    report["options"]["max_stretch_p90"] = max_stretch;
    report["diagnostics_pass"] = r.passed;
    Json repair = nullptr;
    if (r.repair)
        repair = {{"islands_before", r.repair->islands_before}, {"moved_islands", r.repair->scaled_islands},
                  {"capped_islands", r.repair->capped_islands}, {"largest_scale", r.repair->largest_scale},
                  {"detached_triangles", r.repair->detached_triangles}, {"charts_split", r.repair->charts_split},
                  {"unrepairable_triangles", r.repair->unrepairable_triangles}, {"overflow", r.repair->overflow},
                  {"new_tiles", r.repair->new_tiles}, {"unplaced", r.repair->unplaced}, {"moved_triangles", r.repair->moved_triangles},
                  {"kept_triangles", r.repair->kept_triangles}, {"passed", r.repair->passed}};
    report["summary"] = {{"triangles", r.mesh.triangles.size()}, {"charts", r.charts.chart_count},
                         {"charts_complete", r.charts.complete}, {"applied_density_px_cm", r.charts.applied_density_px_cm},
                         {"tiles", r.tiles.size()}, {"sets_over_tile_limit", r.sets_over_tile_limit},
                         {"under_floor_triangles_before", r.under_floor_triangles_before},
                         {"under_floor_triangles_after", r.under_floor_triangles_after}, {"fixed_triangles", r.fixed_triangles},
                         {"min_local_density_px_cm", nullable(r.min_local_density_px_cm)}, {"shortfall_px_cm", r.shortfall_px_cm},
                         {"max_anisotropy_p90", nullable(r.max_anisotropy_p90)}, {"domains_over_stretch", r.domains_over_stretch},
                         {"passed", r.passed}, {"refusal", r.refusal.empty() ? Json(nullptr) : Json(r.refusal)}};
    report["density"] = {{"before_repair", domain_density_json(r.before)}, {"after_repair", domain_density_json(r.after)}};
    report["charts_verification"] = {{"overlaps", cv.overlaps}, {"overlap_complete", cv.overlap_complete}, {"flipped", cv.flipped},
                                     {"tile_straddles", cv.tile_straddles}, {"degenerate_uv", cv.degenerate_uv},
                                     {"degenerate_faces", cv.degenerate_faces}, {"under_floor_area_m2", cv.under_floor_area_m2},
                                     {"passed", cv.passed}};
    report["repair"] = std::move(repair);
    report["verification"] = r.repair ? verification_json(r.repair->verification) : Json(nullptr);
    report["tiles"] = std::move(tiles);
    report["islands"] = islands_evidence(analyzed, c.texture_resolution, c.density_floor_px_cm, c.padding_px,
                                         pub.reloaded ? kChartedFile : "in_memory_result");
    report["glb"] = std::move(pub.glb);
    report["files"] = std::move(pub.files);
    return {std::move(report), std::move(pub.outputs), r.passed};
}

// Hex colour of the legend, e.g. #c8c8c8ff.
std::string hex(const Rgba8& c) {
    static const char* digits = "0123456789abcdef";
    std::string out = "#";
    for (std::uint8_t v : c) {
        out += digits[v >> 4];
        out += digits[v & 15];
    }
    return out;
}

// Fixed checker evidence: one RGBA8 PNG per used UDIM tile and a report with per-tile hashes and counts.
Result uv_checker(const Json& p, const fs::path& input, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("uv.checker requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    UvCheckerOptions o;
    o.tile_px = as<std::uint32_t>(p, "tile_px");
    o.cell_px = as<std::uint32_t>(p, "cell_px");
    o.texture_resolution = as<std::uint32_t>(p, "texture_resolution");
    o.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    if (o.cell_px > o.tile_px) throw std::invalid_argument("cell_px must not exceed tile_px");
    const MeshSource source = load_mesh_source(input);
    if (!source.mesh.corner_uv) throw std::invalid_argument("uv.checker needs a source with TEXCOORD_0 on every triangle");
    const UvCheckerResult r = render_uv_checker(source.mesh, o);
    if (r.tiles.empty()) throw std::invalid_argument("uv.checker: no triangle lies in a valid UDIM tile");
    fs::create_directories(out);

    std::vector<fs::path> outputs;
    Json files = Json::array();
    Json tiles = Json::array();
    for (const UvCheckerTile& t : r.tiles) {
        const std::string name = "checker_" + std::to_string(t.udim) + ".png";
        const fs::path path = out / name;
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            if (!file || !file.write(t.png.data(), static_cast<std::streamsize>(t.png.size())) || !file.flush())
                throw std::runtime_error("Cannot write " + utf8(path));
        }
        outputs.push_back(path);
        files.push_back(name);
        tiles.push_back({{"udim", t.udim}, {"file", name}, {"width", t.size}, {"height", t.size}, {"bytes", t.png.size()},
                         {"sha256", assembly::sha256_hex(t.png)}, {"triangles", t.triangles},
                         {"covered_triangles", t.covered_triangles}, {"under_floor_triangles", t.under_floor_triangles},
                         {"flipped_triangles", t.flipped_triangles}, {"covered_pixels", t.covered_pixels},
                         {"covered_fraction", t.covered_fraction}});
    }
    const bool pass = r.under_floor_triangles == 0 && r.flipped_triangles == 0 && r.outside_tiles_triangles == 0;
    Json report = report_header("uv.checker", 1, source);
    report["limitations"].push_back("Evidence only, never artistic acceptance: the checker shows UV layout, stretch and density "
                                    "flags; seam placement and appearance on the model are judged by a reviewer.");
    report["limitations"].push_back("Image row 0 is the top of the tile (v' = tile + 1 in the UDIM convention); a texel is covered "
                                    "when its centre lies in a triangle; overlapping triangles are drawn in mesh order.");
    report["options"] = {{"tile_px", o.tile_px}, {"cell_px", o.cell_px}, {"texture_resolution", o.texture_resolution},
                         {"density_floor_px_cm", o.density_floor_px_cm}, {"edge_px", o.edge_px}};
    report["legend"] = {{"checker_light", hex(kCheckerLight)}, {"checker_dark", hex(kCheckerDark)},
                        {"checker_parity", "cell (floor(x / cell_px) + floor(y / cell_px)) even is light"},
                        {"under_floor_light", hex(kUnderFloorLight)}, {"under_floor_dark", hex(kUnderFloorDark)},
                        {"under_floor", "local density (Jacobian sigma_min at texture_resolution) below density_floor_px_cm"},
                        {"flipped_light", hex(kFlippedLight)}, {"flipped_dark", hex(kFlippedDark)},
                        {"flipped", "negative signed UV area; wins over under_floor"},
                        {"edge", hex(kEdge)}, {"edge_rule", "covered texel centre within edge_px of its triangle's edge"},
                        {"uncovered", hex(kUncovered)}};
    report["acceptance"] = "evidence only, never artistic acceptance";
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"triangles", r.triangles}, {"tiles", r.tiles.size()}, {"under_floor_triangles", r.under_floor_triangles},
                         {"flipped_triangles", r.flipped_triangles}, {"outside_tiles_triangles", r.outside_tiles_triangles}};
    report["tiles"] = std::move(tiles);
    report["files"] = std::move(files);
    return {std::move(report), std::move(outputs), pass};
}

Result run_uv(const std::string& operation, const Json& parameters, const std::map<std::string, fs::path>& sources,
              const fs::path& output_dir) {
    if (operation == "uv.charts") return uv_charts(operation, parameters, sources.at("input"), nullptr, output_dir);
    if (operation == "uv.charts_locked") return uv_charts(operation, parameters, sources.at("input"), &sources.at("seams"), output_dir);
    if (operation == "uv.floor_repair") return uv_floor_repair(parameters, sources.at("input"), output_dir);
    if (operation == "uv.charts_floor") return uv_charts_floor(parameters, sources.at("input"), output_dir);
    if (operation == "uv.repair") return uv_repair(parameters, sources, output_dir);
    if (operation == "uv.checker") return uv_checker(parameters, sources.at("input"), output_dir);
    throw std::invalid_argument("Unknown uv operation: " + operation);
}

} // namespace

Family uv_family() { return {descriptors(), &run_uv}; }

} // namespace uzasset::ops
