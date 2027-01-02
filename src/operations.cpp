#include "uzasset/operations.hpp"
#include "uzasset/operation_families.hpp"

#include "uzasset/bake.hpp"
#include "uzasset/cli_support.hpp"
#include "uzasset/geometry.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/indexed_mesh.hpp"
#include "uzasset/inspection.hpp"
#include "uzasset/uv_islands.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr double kUnbounded = std::numeric_limits<double>::infinity();

Parameter integer(const char* name, const char* flag, double minimum, double maximum, Json fallback, const char* text) {
    return integer_parameter(name, flag, minimum, maximum, std::move(fallback), text);
}
Parameter number(const char* name, const char* flag, double minimum, double maximum, Json fallback, const char* text,
                 bool exclusive = false) {
    return number_parameter(name, flag, minimum, maximum, std::move(fallback), text, exclusive);
}
Parameter boolean(const char* name, const char* flag, const char* text) { return boolean_parameter(name, flag, text); }

std::vector<Descriptor> build_registry() {
    const InspectionOptions inspect;
    const UvIslandOptions islands;
    const BakeSettings bake;
    return {
        {"asset.inspect", 1, {"input"},
         {integer("texture_width", "--width", 1, 65536, inspect.texture_width, "Texture width in pixels"),
          integer("texture_height", "--height", 1, 65536, inspect.texture_height, "Texture height in pixels"),
          number("density_floor_px_cm", "--density-floor", 0.0, kUnbounded, inspect.density_floor_px_cm,
                 "Area density floor in px/cm", true),
          integer("max_overlap_candidates", "--max-overlap-candidates", 1, 100000000, inspect.max_overlap_candidates,
                  "Bound on broad-phase UV overlap pair visits")},
         {"uv", "diagnostic", "read_only_sources", "native_worker_process"}, false,
         "Per-face UV area density, UDIM validity and overlap diagnostics"},
        {"uv.islands", 1, {"input"},
         {integer("texture_width", "--width", 1, 65536, islands.texture_width, "Texture width in pixels"),
          integer("texture_height", "--height", 1, 65536, islands.texture_height, "Texture height in pixels"),
          number("density_floor_px_cm", "--density-floor", 0.0, 1e6, islands.density_floor_px_cm,
                 "Local density floor in px/cm"),
          number("padding_px", "--padding", 0.0, 65536.0, islands.padding_px, "Island pairs closer than this are reported"),
          number("gap_search_px", "--gap-search", 1e-9, 65536.0, nullptr,
                 "Exact gap search radius in pixels; default max(64, padding_px)")},
         {"uv", "diagnostic", "read_only_sources", "native_worker_process"}, false,
         "UV islands: local density, anisotropy, flips, folds, tile crossing and padding"},
        {"geometry.validate", 1, {"input"},
         {boolean("self_intersections", "--self-intersections", "Run the optional self-intersection search"),
          integer("max_intersection_pairs", "--max-intersection-pairs", 1, 1000000000, 2000000,
                  "Narrow-phase pair budget of the self-intersection search")},
         {"geometry", "diagnostic", "read_only_sources", "native_worker_process"}, false,
         "Topology validation: degenerate triangles, non-manifold and inconsistent edges, components"},
        {"geometry.lod", 1, {"input"},
         {{"ratios", "--ratios", ParameterKind::ratios, 0.0, 1.0, true, Json::array({1.0, 0.5, 0.25}),
           "LOD triangle ratios, strictly decreasing, each in (0, 1]"},
          integer("samples", "--samples", 1, 10000000, 20000, "Error samples per side"),
          number("uv_weight", "--uv-weight", 0.0, 1e6, 1.0, "Weight of corner UVs in the simplifier error"),
          boolean("unlock_borders", "--unlock-borders", "Allow open borders to move"),
          boolean("lock_seams", "--lock-seams", "Lock UV seams instead of collapsing along them")},
         {"geometry", "diagnostic", "read_only_sources", "native_worker_process"}, false,
         "Measured LOD chain error; the simplified meshes are not written"},
        {"bake.normal_ao", 1, {"low", "high"},
         {integer("resolution", "--resolution", 8, 16384, bake.resolution, "Pixels per UDIM tile side"),
          number("cage_extrusion_m", "--cage", 0.0, 10.0, bake.cage_extrusion_m, "Cage extrusion in metres"),
          number("ray_distance_m", "--ray", 1e-9, 10.0, bake.ray_distance_m, "Ray distance in metres"),
          integer("ao_samples", "--ao-samples", 0, 4096, bake.ao_samples, "Ambient occlusion samples per texel"),
          number("ao_distance_m", "--ao-distance", 1e-9, 100.0, bake.ao_distance_m, "Ambient occlusion distance in metres"),
          integer("padding_px", "--padding", 0, 1024, bake.padding_px, "Edge padding in pixels"),
          integer("seed", "--seed", 0, 4294967295.0, 1, "Ambient occlusion seed"),
          integer("threads", "--threads", 0, 1024, 0, "Worker threads; 0 uses every hardware thread"),
          number("min_coverage", "--min-coverage", 0.0, 1.0, bake.min_coverage, "Per-tile coverage floor"),
          boolean("averaged_high_normals", "--averaged-high-normals", "Use averaged high normals instead of face normals"),
          boolean("allow_failed", "--allow-failed", "Write the maps even when the coverage floor fails")},
         {"bake", "writes_outputs", "read_only_sources", "cpu_parallel", "native_worker_process"}, true,
         "High-to-low tangent-space normal and ambient occlusion bake to 16-bit PNG per UDIM tile"},
    };
}

[[noreturn]] void fail(ParameterError::Kind kind, const std::string& message) { throw ParameterError(kind, message); }

double checked_number(const Parameter& p, const Json& value) {
    if (p.kind == ParameterKind::integer && !value.is_number_integer())
        fail(ParameterError::Kind::type, p.name + " must be an integer");
    if (!value.is_number()) fail(ParameterError::Kind::type, p.name + " must be a number");
    const double v = value.get<double>();
    if (!std::isfinite(v) || (p.exclusive_minimum ? v <= p.minimum : v < p.minimum) || v > p.maximum)
        fail(ParameterError::Kind::range, p.name + " is out of range");
    return v;
}

template <class T> Json nullable(const std::optional<T>& value) { return value ? Json(*value) : Json(nullptr); }

using Source = MeshSource;
Source load(const fs::path& path) { return load_mesh_source(path); }
Json header(const char* operation, const Source& source) { return report_header(operation, 1, source); }

template <class T> T as(const Json& p, const char* name) { return p.at(name).get<T>(); }

Result asset_inspect(const Json& p, const fs::path& input) {
    InspectionOptions options;
    options.texture_width = as<std::uint32_t>(p, "texture_width");
    options.texture_height = as<std::uint32_t>(p, "texture_height");
    options.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    options.max_overlap_candidates = as<std::uint64_t>(p, "max_overlap_candidates");
    const auto loaded = load_gltf_udim(input);
    const auto report = inspect_uv(loaded.mesh, options);
    Json faces = Json::array();
    for (const auto& face : report.faces) {
        faces.push_back({{"triangle", face.triangle}, {"material_domain", face.material_domain},
            {"area_m2", face.area_m2}, {"signed_uv_area", nullable(face.signed_uv_area)},
            {"density_px_cm", nullable(face.density_px_cm)}, {"udim", nullable(face.udim)},
            {"issues", face.issues}});
    }
    Json overlaps = Json::array();
    for (const auto& pair : report.overlaps)
        overlaps.push_back({{"first", pair.first}, {"second", pair.second}, {"area_uv2", pair.area_uv2}});
    Json sources = Json::array();
    for (const auto& source : loaded.source_files)
        sources.push_back({{"path", source.path}, {"bytes", source.bytes}, {"sha256", source.sha256}});
    auto limitations = loaded.limitations;
    limitations.emplace_back("Diagnostic subset only; not a production, artistic or owner approval.");
    limitations.emplace_back("Area-based density does not establish anisotropic or local minimum texel density.");
    limitations.emplace_back("Island connectivity, padding, stretch, seam design and visual comparison are not evaluated.");
    limitations.emplace_back("Overlap area is per pair, not union occupancy; floating-point clipping is not exact arithmetic.");
    const bool pass = report.overlap_complete && report.overlaps.empty() &&
        std::all_of(report.faces.begin(), report.faces.end(), [](const auto& face) { return face.issues.empty(); });
    Json json{
        {"schema_version", 1}, {"operation", "asset.inspect"}, {"operation_version", 1},
        {"tool_version", "0.1.0"}, {"diagnostics_pass", pass}, {"source_files", sources},
        {"coordinate_contract", {{"units", "metres"}, {"basis", "glTF right-handed Y-up"},
            {"geometry", "evaluated static scene world triangles"}, {"uv", kUdimUvContract}}},
        {"options", {{"texture_width", options.texture_width}, {"texture_height", options.texture_height},
            {"density_floor_px_cm", options.density_floor_px_cm}, {"uv_area_epsilon", options.uv_area_epsilon},
            {"geometry_area_epsilon_m2", options.geometry_area_epsilon_m2},
            {"tile_epsilon", options.tile_epsilon}, {"max_overlap_candidates", options.max_overlap_candidates}}},
        {"uv", {{"faces", std::move(faces)}, {"overlaps", std::move(overlaps)},
            {"overlap_complete", report.overlap_complete}, {"overlap_candidates", report.overlap_candidates}}},
        {"summary", {{"triangles", loaded.mesh.triangles.size()}, {"total_area_m2", report.total_area_m2},
            {"density_evaluated_area_m2", report.density_evaluated_area_m2},
            {"under_floor_area_m2", report.under_floor_area_m2},
            {"minimum_density_px_cm", nullable(report.minimum_density_px_cm)}}},
        {"limitations", limitations}};
    return {std::move(json), {}, pass};
}

Result uv_islands(const Json& p, const fs::path& input) {
    UvIslandOptions o;
    o.texture_width = as<std::uint32_t>(p, "texture_width");
    o.texture_height = as<std::uint32_t>(p, "texture_height");
    o.density_floor_px_cm = as<double>(p, "density_floor_px_cm");
    o.padding_px = as<double>(p, "padding_px");
    o.gap_search_px = as<double>(p, "gap_search_px");
    const Source source = load(input);
    if (!source.mesh.corner_uv) throw std::invalid_argument("The source has no TEXCOORD_0");
    const UvIslandReport r = analyze_uv_islands(source.mesh, o);

    Json islands = Json::array();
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
        islands.push_back({{"material_domain", i.material_domain}, {"triangles", i.triangles.size()}, {"udims", i.udims},
                           {"crosses_tile_boundary", i.crosses_tile_boundary}, {"invalid_tile", i.invalid_tile},
                           {"uv_area", i.uv_area}, {"area_m2", i.area_m2}, {"mean_density_px_cm", nullable(i.mean_density_px_cm)},
                           {"min_local_density_px_cm", nullable(i.min_local_density_px_cm)},
                           {"max_anisotropy", nullable(i.max_anisotropy)}, {"under_floor_area_m2", i.under_floor_area_m2},
                           {"flipped_triangles", i.flipped_triangles}, {"folded_triangles", i.folded_triangles},
                           {"degenerate_uv_triangles", i.degenerate_uv_triangles},
                           {"tile_border_distance_px", nullable(i.tile_border_distance_px)}});
    }
    Json flagged = Json::array();  // only triangles with a finding, so the report stays bounded on clean meshes
    for (const UvTriangleDiagnostic& t : r.triangles)
        if (t.degenerate_geometry || t.degenerate_uv || t.flipped || t.folded || t.under_floor)
            flagged.push_back({{"triangle", t.triangle}, {"island", t.island}, {"degenerate_geometry", t.degenerate_geometry},
                               {"degenerate_uv", t.degenerate_uv}, {"flipped", t.flipped}, {"folded", t.folded},
                               {"under_floor", t.under_floor}, {"min_density_px_cm", nullable(t.min_density_px_cm)},
                               {"anisotropy", nullable(t.anisotropy)}});
    auto gap = [](const IslandGap& g) {
        return Json{{"material_domain", g.material_domain}, {"udim", g.udim}, {"first_island", g.first_island},
                    {"second_island", g.second_island}, {"distance_px", g.distance_px}};
    };
    Json tiles = Json::array();
    for (const TilePadding& t : r.tile_padding)
        tiles.push_back({{"material_domain", t.material_domain}, {"udim", t.udim}, {"islands", t.islands},
                         {"closest", t.closest ? gap(*t.closest) : Json(nullptr)}});
    Json close = Json::array();
    for (const IslandGap& g : r.close_pairs) close.push_back(gap(g));
    const bool pass = r.padding_complete && r.close_pairs.empty() && flagged.empty() && crossing == 0;

    Json report = header("uv.islands", source);
    report["options"] = {{"texture_width", o.texture_width}, {"texture_height", o.texture_height},
                         {"density_floor_px_cm", o.density_floor_px_cm}, {"padding_px", o.padding_px},
                         {"gap_search_px", o.gap_search_px}};
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"triangles", r.triangles.size()}, {"islands", r.islands.size()}, {"flagged_triangles", flagged.size()},
                         {"flipped_triangles", flipped}, {"folded_triangles", folded}, {"islands_crossing_tiles", crossing},
                         {"under_floor_area_m2", under_floor_m2}, {"min_local_density_px_cm", nullable(min_local)},
                         {"max_anisotropy", nullable(max_aniso)}, {"close_pairs", r.close_pairs.size()},
                         {"padding_complete", r.padding_complete}, {"padding_candidates", r.padding_candidates}};
    report["islands"] = std::move(islands);
    report["flagged_triangles"] = std::move(flagged);
    report["tile_padding"] = std::move(tiles);
    report["close_pairs"] = std::move(close);
    return {std::move(report), {}, pass};
}

Result geometry_validate(const Json& p, const fs::path& input) {
    ValidationOptions o;
    o.self_intersections = as<bool>(p, "self_intersections");
    o.max_intersection_pairs = as<std::size_t>(p, "max_intersection_pairs");
    const Source source = load(input);
    const ValidationReport r = validate(source.mesh, o);
    Json components = Json::array();
    for (const ComponentInfo& c : r.components)
        components.push_back({{"first_triangle", c.first_triangle}, {"triangles", c.triangles}, {"vertices", c.vertices}, {"area_m2", c.area_m2}});
    const bool pass = r.repeated_index_triangles == 0 && r.zero_area_triangles == 0 && r.non_manifold_edges == 0 &&
                      r.inconsistent_winding_edges == 0 && (!r.self_intersections_checked ||
                      (r.self_intersecting_pairs == 0 && !r.self_intersections_incomplete));
    Json report = header("geometry.validate", source);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"triangles", r.triangles}, {"vertices", r.vertices}, {"referenced_vertices", r.referenced_vertices},
                         {"components", r.components.size()}, {"repeated_index_triangles", r.repeated_index_triangles},
                         {"zero_area_triangles", r.zero_area_triangles}, {"edges", r.edges}, {"boundary_edges", r.boundary_edges},
                         {"non_manifold_edges", r.non_manifold_edges}, {"inconsistent_winding_edges", r.inconsistent_winding_edges},
                         {"bounds_m", {{"min", {r.bounds.min.x, r.bounds.min.y, r.bounds.min.z}},
                                       {"max", {r.bounds.max.x, r.bounds.max.y, r.bounds.max.z}}}},
                         {"surface_area_m2", r.surface_area_m2}, {"self_intersections_checked", r.self_intersections_checked},
                         {"self_intersecting_pairs", r.self_intersecting_pairs},
                         {"intersection_pairs_tested", r.intersection_pairs_tested},
                         {"self_intersections_incomplete", r.self_intersections_incomplete}};
    report["components"] = std::move(components);
    report["notes"] = {"Boundary edges are reported, not failed: open borders are valid on generated anatomy and garments."};
    return {std::move(report), {}, pass};
}

Result geometry_lod(const Json& p, const fs::path& input) {
    LodOptions o;
    o.ratios = as<std::vector<double>>(p, "ratios");
    o.samples_per_side = as<std::size_t>(p, "samples");
    o.simplify.uv_weight = as<double>(p, "uv_weight");
    o.simplify.lock_borders = !as<bool>(p, "unlock_borders");
    o.simplify.seams = as<bool>(p, "lock_seams") ? SeamPolicy::Lock : SeamPolicy::CollapseAlong;
    const Source source = load(input);
    const LodChain chain = build_lod_chain(source.mesh, o);
    Json levels = Json::array();
    bool all_met = true;
    for (const LodLevel& l : chain.levels) {
        all_met = all_met && l.result.target_met;
        levels.push_back({{"ratio", l.ratio}, {"target_triangles", l.result.target_triangles},
                          {"triangles", l.result.result_triangles}, {"target_met", l.result.target_met},
                          {"locked_components", l.result.locked_components}, {"passes", l.result.passes},
                          {"simplifier_error_m", l.result.simplifier_error_m},
                          {"error_m", {{"max", l.error.max_m}, {"p95", l.error.p95_m}, {"samples", l.error.samples}}}});
    }
    const bool pass = all_met && chain.error_non_decreasing;
    Json report = header("geometry.lod", source);
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"source_triangles", chain.source_triangles}, {"levels", chain.levels.size()},
                         {"error_non_decreasing", chain.error_non_decreasing}, {"all_targets_met", all_met}};
    report["levels"] = std::move(levels);
    report["notes"] = {"Measured LOD error only; the simplified meshes are not written by this command."};
    return {std::move(report), {}, pass};
}

Result bake_normal_ao_op(const Json& p, const fs::path& low_path, const fs::path& high_path, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("bake.normal_ao requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    BakeSettings s;
    s.resolution = as<std::uint32_t>(p, "resolution");
    s.cage_extrusion_m = as<double>(p, "cage_extrusion_m");
    s.ray_distance_m = as<double>(p, "ray_distance_m");
    s.ao_samples = as<std::uint32_t>(p, "ao_samples");
    s.ao_distance_m = as<double>(p, "ao_distance_m");
    s.padding_px = as<std::uint32_t>(p, "padding_px");
    s.seed = as<std::uint64_t>(p, "seed");
    s.threads = as<std::uint32_t>(p, "threads");
    s.min_coverage = as<double>(p, "min_coverage");
    if (as<bool>(p, "averaged_high_normals")) s.high_normals = HighNormalSource::averaged;
    const Source low = load(low_path);
    const Source high = load(high_path);
    const BakeReport r = bake_normal_ao(low.mesh, high.mesh, s);
    fs::create_directories(out);
    auto files = write_bake_png16(r, out / "bake", as<bool>(p, "allow_failed"));
    Json tiles = Json::array();
    for (const TileBake& t : r.tiles)
        tiles.push_back({{"udim", t.udim}, {"resolution", t.resolution}, {"inside", t.inside}, {"hits", t.hits},
                         {"misses", t.misses}, {"padded", t.padded}, {"coverage", t.coverage},
                         {"normal_deviation_mean_deg", t.normal_deviation_mean_deg},
                         {"normal_deviation_max_deg", t.normal_deviation_max_deg}, {"ao_mean", t.ao_mean}, {"passed", t.passed}});
    Json written = Json::array();
    for (const fs::path& f : files) written.push_back(cli::utf8(f.filename().wstring()));
    Json report = header("bake.normal_ao", low);
    report["high_source_files"] = high.files;
    report["settings"] = {{"resolution", s.resolution}, {"cage_extrusion_m", s.cage_extrusion_m}, {"ray_distance_m", s.ray_distance_m},
                          {"high_normals", s.high_normals == HighNormalSource::face ? "face" : "averaged"},
                          {"ao_samples", s.ao_samples}, {"ao_distance_m", s.ao_distance_m}, {"seed", s.seed},
                          {"padding_px", s.padding_px}, {"min_coverage", s.min_coverage}};
    report["diagnostics_pass"] = r.passed;
    report["summary"] = {{"scale_ratio", r.scale_ratio}, {"low_diagonal_m", r.low_diagonal_m}, {"high_diagonal_m", r.high_diagonal_m},
                         {"inside", r.inside}, {"hits", r.hits}, {"misses", r.misses}, {"coverage", r.coverage},
                         {"seconds", r.seconds}};
    report["tiles"] = std::move(tiles);
    report["files"] = std::move(written);
    report["map_contract"] = {{"normal", "tangent space MikkTSpace, OpenGL Y+, 16-bit, non-colour"},
                              {"ao", "16-bit, non-colour"}};
    return {std::move(report), std::move(files), r.passed};
}

} // namespace

// Every operation family defined in its own file; one line per family (see operation_families.hpp).
const std::vector<Family>& families() {
    static const std::vector<Family> list = {
        uv_family(),
        bake_maps_family(),
        geometry_mesh_family(),
        surface_probe_family(),
        surface_edit_family(),
        surface_work_family(),
        fit_family(),
        contacts_family(),
        assets_family(),
        hair_family(),
        rig_family(),
        export_family(),
        skin_family(),
        material_family(),
        eye_family(),
        fbx_family(),
        blend_family(),
        blend_import_family(),
        production_family(),
        delivery_family(),
    };
    return list;
}

const std::vector<Descriptor>& registry() {
    static const std::vector<Descriptor> operations = [] {
        auto out = build_registry();
        for (const Family& f : families()) out.insert(out.end(), f.descriptors.begin(), f.descriptors.end());
        for (const Descriptor& d : out) {
            if (!d.source_kinds.empty() && d.source_kinds.size() != d.sources.size())
                throw std::logic_error(d.name + ": source_kinds must align with sources");
            for (const std::string& kind : d.source_kinds)
                if (kind != "glb" && kind != "json" && kind != "uzsource" && kind != "fbx" && kind != "blend") throw std::logic_error(d.name + ": unknown source kind " + kind);
        }
        return out;
    }();
    return operations;
}

const std::string& source_kind(const Descriptor& descriptor, std::size_t index) {
    static const std::string glb = "glb";
    if (index >= descriptor.sources.size()) throw std::out_of_range(descriptor.name + ": no source at that index");
    return descriptor.source_kinds.empty() ? glb : descriptor.source_kinds[index];
}

const Descriptor* find(const std::string& name) {
    for (const auto& d : registry())
        if (d.name == name) return &d;
    return nullptr;
}

Json parameters_schema(const Descriptor& descriptor) {
    Json properties = Json::object();
    for (const Parameter& p : descriptor.parameters) {
        Json s;
        switch (p.kind) {
        case ParameterKind::integer:
        case ParameterKind::number:
            s["type"] = p.kind == ParameterKind::integer ? "integer" : "number";
            s[p.exclusive_minimum ? "exclusiveMinimum" : "minimum"] = p.minimum;
            if (std::isfinite(p.maximum)) s["maximum"] = p.maximum;
            break;
        case ParameterKind::boolean: s["type"] = "boolean"; break;
        case ParameterKind::ratios:
            s = {{"type", "array"}, {"minItems", 1},
                 {"items", {{"type", "number"}, {"exclusiveMinimum", p.minimum}, {"maximum", p.maximum}}}};
            break;
        }
        if (!p.default_value.is_null()) s["default"] = p.default_value;
        s["description"] = p.description + " (CLI " + p.flag + ")";
        properties[p.name] = std::move(s);
    }
    return {{"type", "object"}, {"additionalProperties", false}, {"properties", std::move(properties)}};
}

Json registry_json() {
    Json out = Json::array();
    for (const Descriptor& d : registry()) {
        Json kinds = Json::array();
        for (std::size_t i = 0; i < d.sources.size(); ++i) kinds.push_back(source_kind(d, i));
        out.push_back({{"name", d.name}, {"version", d.version}, {"description", d.description}, {"sources", d.sources},
                       {"source_kinds", std::move(kinds)}, {"parameters_schema", parameters_schema(d)},
                       {"capabilities", d.capabilities}, {"writes_outputs", d.writes_outputs}});
        if (!d.optional_sources.empty()) out.back()["optional_sources"] = d.optional_sources;
    }
    return out;
}

Json normalize_parameters(const std::string& operation, const Json& parameters) {
    const Descriptor* d = find(operation);
    if (!d) throw std::invalid_argument("Unknown operation: " + operation);
    if (!parameters.is_object()) fail(ParameterError::Kind::type, "parameters must be an object");
    for (const auto& item : parameters.items())
        if (std::none_of(d->parameters.begin(), d->parameters.end(), [&](const Parameter& p) { return p.name == item.key(); }))
            fail(ParameterError::Kind::unknown, "Unknown parameter: " + item.key());
    Json out = Json::object();
    for (const Parameter& p : d->parameters) {
        // Null counts as not given where the default is null: run() takes parameters that are normalized already.
        if (!parameters.contains(p.name) || (p.default_value.is_null() && parameters.at(p.name).is_null())) {
            out[p.name] = p.default_value;
            continue;
        }
        const Json& value = parameters.at(p.name);
        switch (p.kind) {
        case ParameterKind::integer: {
            checked_number(p, value);
            out[p.name] = value.is_number_unsigned() ? Json(value.get<std::uint64_t>()) : Json(value.get<std::int64_t>());
            break;
        }
        case ParameterKind::number: out[p.name] = checked_number(p, value); break;
        case ParameterKind::boolean:
            if (!value.is_boolean()) fail(ParameterError::Kind::type, p.name + " must be a boolean");
            out[p.name] = value;
            break;
        case ParameterKind::ratios: {
            if (!value.is_array() || value.empty()) fail(ParameterError::Kind::type, p.name + " must be a nonempty array");
            Json list = Json::array();
            double previous = kUnbounded;
            for (const Json& item : value) {
                const double v = checked_number(p, item);
                if (v >= previous) fail(ParameterError::Kind::range, p.name + " must be strictly decreasing");
                previous = v;
                list.push_back(v);
            }
            out[p.name] = std::move(list);
            break;
        }
        }
    }
    if (operation == "uv.islands" && out.at("gap_search_px").is_null())
        out["gap_search_px"] = std::max(UvIslandOptions{}.gap_search_px, out.at("padding_px").get<double>());
    return out;
}

Result run(const std::string& operation, const Json& parameters, const std::map<std::string, fs::path>& sources,
           const fs::path& output_dir) {
    const Descriptor* d = find(operation);
    if (!d) throw std::invalid_argument("Unknown operation: " + operation);
    for (const auto& name : d->sources)
        if (!sources.count(name) && std::find(d->optional_sources.begin(), d->optional_sources.end(), name) == d->optional_sources.end())
            throw std::invalid_argument(operation + " requires source " + name);
    for (const auto& given : sources)
        if (std::find(d->sources.begin(), d->sources.end(), given.first) == d->sources.end()) throw std::invalid_argument(operation + " expects its declared sources");
    const Json p = normalize_parameters(operation, parameters);
    if (operation == "asset.inspect") return asset_inspect(p, sources.at("input"));
    if (operation == "uv.islands") return uv_islands(p, sources.at("input"));
    if (operation == "geometry.validate") return geometry_validate(p, sources.at("input"));
    if (operation == "geometry.lod") return geometry_lod(p, sources.at("input"));
    if (operation == "bake.normal_ao") return bake_normal_ao_op(p, sources.at("low"), sources.at("high"), output_dir);
    for (const Family& f : families())
        for (const Descriptor& fd : f.descriptors)
            if (fd.name == operation) return f.run(operation, p, sources, output_dir);
    throw std::invalid_argument("Registered operation without a runner: " + operation);
}

Parameter integer_parameter(const char* name, const char* flag, double minimum, double maximum, Json fallback,
                            const char* text) {
    return {name, flag, ParameterKind::integer, minimum, maximum, false, std::move(fallback), text};
}
Parameter number_parameter(const char* name, const char* flag, double minimum, double maximum, Json fallback,
                           const char* text, bool exclusive_minimum) {
    return {name, flag, ParameterKind::number, minimum, maximum, exclusive_minimum, std::move(fallback), text};
}
Parameter boolean_parameter(const char* name, const char* flag, const char* text) {
    return {name, flag, ParameterKind::boolean, 0.0, 0.0, false, false, text};
}

MeshSource load_mesh_source(const fs::path& path) {
    auto loaded = load_gltf_udim(path);
    MeshSource out;
    out.mesh = weld(loaded.mesh);
    for (const auto& file : loaded.source_files)
        out.files.push_back({{"path", file.path}, {"bytes", file.bytes}, {"sha256", file.sha256}});
    out.limitations = loaded.limitations;
    if (loaded.has_mirrored_transforms) out.limitations.emplace_back("The scene contains mirrored node transforms.");
    return out;
}

Json report_header(const std::string& operation, int version, const MeshSource& source) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", version}, {"tool_version", "0.1.0"},
            {"source_files", source.files},
            {"coordinate_contract", {{"units", "metres"}, {"basis", "glTF right-handed Y-up"}, {"uv", kUdimUvContract}}},
            {"limitations", source.limitations}};
}

} // namespace uzasset::ops
