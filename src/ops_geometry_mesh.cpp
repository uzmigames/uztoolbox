// Operation family geometry_mesh: written simplification, the robe-technique layer gate between a high and its
// low, and the search for the smallest layer-safe decimation (AGENTS.override.md -> "Garment low, UV and bake").
#include "uzasset/operation_families.hpp"
#include "uzasset/operations.hpp"

#include "uzasset/cli_support.hpp"
#include "uzasset/geometry.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/layers.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

Json finite_or_null(double value) { return std::isfinite(value) ? Json(value) : Json(nullptr); }
Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
template <class T> T as(const Json& p, const char* name) { return p.at(name).get<T>(); }

// The default 1e6 m is no practical bound; a null default would not survive renormalization.
constexpr double kNoPracticalBound = 1e6;
Parameter error_bound(const char* text) {
    return number_parameter("max_error_m", "--max-error", 0.0, kNoPracticalBound, kNoPracticalBound, text, true);
}
Parameter uv_weight() { return number_parameter("uv_weight", "--uv-weight", 0.0, 1e6, 1.0, "Weight of corner UVs in the simplifier error"); }
Parameter lock_seams() { return boolean_parameter("lock_seams", "--lock-seams", "Lock UV seams and material boundaries instead of collapsing along them"); }
Parameter unlock_borders() { return boolean_parameter("unlock_borders", "--unlock-borders", "Allow open borders to move"); }
Parameter material_layers() {
    return boolean_parameter("material_layers", "--material-layers",
                             "Layers are the high's material domains (colour-ID layers) instead of its connected components");
}
Parameter max_pairs() {
    return integer_parameter("max_pairs_tested", "--max-pairs", 1, 1e9, 2000000, "Narrow-phase pair budget of the layer crossing search");
}
Parameter self_intersections() {
    return boolean_parameter("self_intersections", "--self-intersections",
                             "Count self-intersecting triangle pairs on the source and on every written level");
}
Parameter max_intersection_pairs() {
    return integer_parameter("max_intersection_pairs", "--max-intersection-pairs", 1, 1e9, 2000000,
                             "Narrow-phase pair budget of the self-intersection search");
}
Parameter distance_samples() { return integer_parameter("samples", "--samples", 1, 1e7, 20000, "Surface distance samples per side"); }
Parameter max_overlap_candidates() {
    return integer_parameter("max_overlap_candidates", "--max-overlap-candidates", 1, 1e9, 2000000,
                             "Broad-phase pair budget of the UV overlap search; exhaustion makes the UV gate inconclusive");
}
// The UV legality guard and the under-floor UV gate use the uv.islands texture and local density floor of the LOD check.
Parameter uv_texture() {
    return integer_parameter("uv_texture_px", "--uv-texture", 0, 65536, 4096,
                             "Square texture size in pixels of the UV legality guard and of the under-floor UV count "
                             "(the uv.islands texture); 0 turns both off");
}
Parameter uv_floor() {
    return number_parameter("uv_density_floor_px_cm", "--uv-floor", 0.0, 1e6, 1.0,
                            "Local UV density floor in px/cm (uv.islands --density-floor) every rebuilt triangle must keep", true);
}

std::vector<Descriptor> descriptors() {
    const std::vector<std::string> writes = {"geometry", "writes_outputs", "read_only_sources", "native_worker_process"};
    const std::vector<std::string> reads = {"geometry", "diagnostic", "read_only_sources", "native_worker_process"};
    return {
        {"geometry.simplify", 1, {"input"},
         {number_parameter("target_ratio", "--ratio", 0.0, 1.0, 0.5, "Target triangle ratio in (0, 1]; ignored when target_triangles > 0", true),
          integer_parameter("target_triangles", "--target", 0, 1e9, 0, "Target triangle count; nonzero wins over target_ratio"),
          error_bound("Simplifier error bound in metres; also bounds the measured maximum distance (default 1e6: none)"),
          uv_weight(), unlock_borders(), lock_seams(), distance_samples(), max_overlap_candidates(), uv_texture(), uv_floor(),
          integer_parameter("preview_resolution", "--preview-resolution", 16, 8192, 256,
                            "Pixels along the longer side of each silhouette comparison preview")},
         writes, true,
         "Simplifies one mesh with protected seams and borders and writes simplified.glb with its measured distance, "
         "UV defect counts and silhouette comparison previews"},
        {"geometry.lod_chain", 1, {"input"},
         {{"ratios", "--ratios", ParameterKind::ratios, 0.0, 1.0, true, Json::array({1.0, 0.5, 0.25, 0.125}),
           "LOD triangle ratios, strictly decreasing, each in (0, 1]; a level at ratio 1.0 is the source, reported but not written"},
          error_bound("Measured maximum distance bound in metres for every written level (default 1e6: none)"),
          uv_weight(), unlock_borders(), lock_seams(), distance_samples(), max_overlap_candidates(), uv_texture(), uv_floor(),
          self_intersections(), max_intersection_pairs()},
         writes, true,
         "Writes every level of a cascaded LOD chain (lod<i>.glb) with its measured error against the source and the "
         "topology, UV and self-intersection checks of each level"},
        {"geometry.remesh", 1, {"input"},
         {number_parameter("voxel_size_m", "--voxel", 0.0, 10.0, 0.005, "Lattice cell size in metres (the Blender route: 1.2-8 mm)", true),
          integer_parameter("target_triangles", "--target", 0, 1e9, 0, "Triangle count of the decimated result; 0 keeps the extracted surface"),
          integer_parameter("smooth_iterations", "--smooth", 0, 100, 2, "Laplacian passes after the extraction (the corrective smooth)"),
          number_parameter("smooth_factor", "--smooth-factor", 0.0, 1.0, 0.5, "Fraction moved toward the neighbour mean per pass"),
          boolean_parameter("project_to_source", "--project", "Move the final vertices to their nearest point on the source"),
          boolean_parameter("even_odd", "--even-odd", "Even-odd fill rule (parity) instead of the automatic choice"),
          boolean_parameter("non_zero", "--non-zero", "Non-zero winding fill rule instead of the automatic choice"),
          integer_parameter("max_cells", "--max-cells", 1, 1e12, 268435456, "Lattice cells accepted before refusing (memory bound)"),
          error_bound("Optional caller bound on the measured two-sided maximum distance in metres (default 1e6: none; "
                      "distances are reported, the acceptance contract gates topology and the target here)"),
          boolean_parameter("keep_materials", "--no-materials", "Do not carry the source material domains by nearest surface (CLI flag turns the carry off)"),
          distance_samples(),
          integer_parameter("threads", "--threads", 0, 1024, 0, "Worker threads; 0 uses every hardware thread"),
          integer_parameter("preview_resolution", "--preview-resolution", 16, 8192, 256,
                            "Pixels along the longer side of each silhouette comparison preview")},
         writes, true,
         "Native voxel retopology of a closed solid (lattice classification, marching tetrahedra, Laplacian smooth, "
         "decimation): writes remeshed.glb with its measured distance, topology and silhouette evidence"},
        {"geometry.layers", 1, {"high", "low"},
         {material_layers(), max_pairs(),
          number_parameter("max_source_gap_m", "--max-source-gap", 0.0, 1e3, 0.01,
                           "Only points whose high gap is at most this are thin-sheet gap samples", true),
          number_parameter("min_gap_ratio", "--min-gap-ratio", 0.0, 1.0, 0.5, "Low gap / high gap below this is a collapse", true),
          integer_parameter("gap_samples", "--gap-samples", 1, 1e7, 20000, "Area-weighted gap samples per low layer"),
          integer_parameter("silhouette_resolution", "--silhouette-resolution", 16, 8192, 512, "Silhouette pixels along the longer side")},
         reads, false,
         "Layer gate of a low against its high: cross-layer crossings, collapsed thin-sheet gaps and silhouette difference"},
        {"geometry.layer_search", 1, {"input"},
         {material_layers(), max_pairs(),
          error_bound("Per-layer measured maximum distance bound in metres (default 1e6: none)"),
          integer_parameter("min_triangles", "--min-triangles", 1, 1e9, 1, "Lowest target tried; below the source count"),
          integer_parameter("tolerance_triangles", "--tolerance", 1, 1e9, 1, "The search stops when the pass/fail bracket is this narrow"),
          integer_parameter("samples_per_layer", "--samples", 1, 1e7, 4000, "Distance samples per side for each layer"),
          uv_weight(), unlock_borders(), lock_seams()},
         writes, true,
         "Smallest decimation without cross-layer crossings under an error bound; writes layer_safe.glb and the curve"},
    };
}

SimplifyOptions simplify_options(const Json& p) {
    SimplifyOptions o;
    o.uv_weight = as<double>(p, "uv_weight");
    o.lock_borders = !as<bool>(p, "unlock_borders");
    o.seams = as<bool>(p, "lock_seams") ? SeamPolicy::Lock : SeamPolicy::CollapseAlong;
    return o;
}

Json simplify_options_json(const SimplifyOptions& o) {
    return {{"uv_weight", o.uv_weight}, {"lock_borders", o.lock_borders},
            {"seams", o.seams == SeamPolicy::Lock ? "lock" : "collapse_along"}};
}

// geometry.simplify and geometry.lod_chain: the UV legality guard at the uv.islands texture and floor.
void read_uv_guard(const Json& p, SimplifyOptions& o) {
    o.uv_texture_px = as<std::uint32_t>(p, "uv_texture_px");
    o.uv_density_floor_px_cm = as<double>(p, "uv_density_floor_px_cm");
}

void write_uv_guard(const SimplifyOptions& o, Json& options) {
    options["uv_texture_px"] = o.uv_texture_px;
    options["uv_density_floor_px_cm"] = o.uv_density_floor_px_cm;
    options["uv_area_epsilon"] = o.uv_area_epsilon;
}

const char* kUvGuardNote =
    "UV legality guard (uv_texture_px > 0): every triangle the simplifier rebuilt turns the way its oriented corners "
    "agree on (a vertex shared by touching mirrored charts has no orientation and never votes; no agreeing oriented "
    "corner is a refusal), keeps a |UV area| above uv_area_epsilon and a local density (uv.islands Jacobian sigma_min) "
    "of at least uv_density_floor_px_cm at uv_texture_px; an illegal one locks its corners and their source 1-ring and "
    "the simplifier reruns from the original, so a target the locks prevent is reported unmet (target_met false), never "
    "relaxed. Corner UVs are copied from source corners unchanged; the UV gate counts under-floor triangles at the same "
    "texture and floor, and uv_guard_clean (no rejected triangle left) is gated on its own, apart from those counts.";

std::vector<std::uint32_t> layer_labels(const IndexedMesh& mesh, bool by_material) {
    return by_material ? mesh.material_domain : triangle_components(mesh);
}

std::size_t label_count(const std::vector<std::uint32_t>& labels) {
    return std::set<std::uint32_t>(labels.begin(), labels.end()).size();
}

bool topology_clean(const ValidationReport& r) {
    return r.repeated_index_triangles == 0 && r.zero_area_triangles == 0 && r.non_manifold_edges == 0 &&
           r.inconsistent_winding_edges == 0;
}

// UV defects (adoption defect D3: the simplifier can flip, fold, collapse and overlap UV triangles while the geometry
// stays clean) and topology defects are compared by the geometry.hpp helpers: a gate passes only when the comparison
// is conclusive (complete searches on both sides) and nothing was added. A mesh without UVs is not UV-checked.
Json uv_defects_json(const UvDefectCounts& d, std::uint32_t texture_px) {
    if (!d.checked) return nullptr;
    return {{"flipped_triangles", d.flipped}, {"folded_triangles", d.folded}, {"degenerate_uv_triangles", d.degenerate},
            {"under_floor_triangles", texture_px > 0 ? Json(d.under_floor) : Json(nullptr)},
            {"overlap_pairs", d.overlap_pairs}, {"overlap_complete", d.overlap_complete}};
}

Json self_intersections_json(const ValidationReport& r) {
    if (!r.self_intersections_checked) return nullptr;
    return {{"pairs", r.self_intersecting_pairs}, {"pairs_tested", r.intersection_pairs_tested}, {"incomplete", r.self_intersections_incomplete}};
}

Json validation_json(const ValidationReport& r) {
    return {{"triangles", r.triangles}, {"referenced_vertices", r.referenced_vertices}, {"components", r.components.size()},
            {"repeated_index_triangles", r.repeated_index_triangles}, {"zero_area_triangles", r.zero_area_triangles},
            {"boundary_edges", r.boundary_edges}, {"non_manifold_edges", r.non_manifold_edges},
            {"inconsistent_winding_edges", r.inconsistent_winding_edges}, {"surface_area_m2", r.surface_area_m2},
            {"bounds_m", {{"min", vec(r.bounds.min)}, {"max", vec(r.bounds.max)}}}};
}

Json distance_json(const SurfaceDistance& d) {
    auto side = [](const DistanceStats& s) {
        return Json{{"samples", s.samples}, {"max_m", s.max_m}, {"p95_m", s.p95_m}, {"mean_m", s.mean_m}};
    };
    return {{"samples", d.samples}, {"max_m", d.max_m}, {"p95_m", d.p95_m},
            {"source_to_result", side(d.a_to_b)}, {"result_to_source", side(d.b_to_a)}};
}

Json crossings_json(const LayerCrossingReport& r) {
    Json pairs = Json::array();
    for (const LayerPairCount& c : r.per_layer_pair) pairs.push_back({{"a", c.a}, {"b", c.b}, {"pairs", c.pairs}});
    Json layers = Json::array();
    for (const LayerCount& c : r.per_layer) layers.push_back({{"label", c.label}, {"pairs", c.pairs}});
    return {{"triangles", r.triangles}, {"pairs_tested", r.pairs_tested}, {"cross_layer_pairs", r.cross_layer_pairs},
            {"same_layer_pairs", r.same_layer_pairs}, {"incomplete", r.incomplete},
            {"per_layer_pair", std::move(pairs)}, {"per_layer", std::move(layers)}};
}

// Writes the mesh as a GLB that is published only after its reload matches (positions, UVs, domains, order).
// UVs go back to the glTF top-left convention; material names are not carried by the reader.
GlbWriteResult write_mesh(const IndexedMesh& mesh, const fs::path& path, const char* name) {
    GlbWriteOptions o;
    o.mesh_name = name;
    o.reload = [](const fs::path& file) { return load_gltf(file).mesh; };
    return write_glb(mesh, path, o);
}

Json written_json(const GlbWriteResult& w) {
    return {{"name", cli::utf8(w.output.filename().wstring())}, {"bytes", w.bytes},
            {"vertices", w.layout.vertex_count}, {"materials", w.layout.material_count},
            {"round_trip_ok", w.round_trip && w.round_trip->ok}};
}

void create_output_dir(const fs::path& out, const std::string& operation) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    fs::create_directories(out);
}

const char* kWrittenLimitation =
    "The written GLB carries positions, corner UVs and material domains (named domain_<d>); normals, tangents, "
    "skins and material definitions of the source are not written.";

Json silhouette_view_json(const SilhouetteView& v) {
    return {{"direction", vec(v.direction)}, {"pixel_size_m", v.pixel_size_m}, {"width", v.width},
            {"height", v.height}, {"source_pixels", v.source_pixels}, {"low_pixels", v.low_pixels},
            {"difference_pixels", v.difference_pixels}, {"difference_area_m2", v.difference_area_m2},
            {"relative_difference", finite_or_null(v.relative_difference)}};
}

// One PNG per view (silhouette_<i>.png): grey in both, red only in the source (lost), blue only in the result (added).
Json write_silhouette_previews(const SilhouetteReport& sil, const fs::path& out, std::vector<fs::path>& outputs) {
    Json views = Json::array();
    for (std::size_t i = 0; i < sil.views.size(); ++i) {
        const std::string name = "silhouette_" + std::to_string(i) + ".png";
        const std::string png = silhouette_preview_png(sil.views[i]);
        std::ofstream file(out / name, std::ios::binary | std::ios::trunc);
        file.write(png.data(), static_cast<std::streamsize>(png.size()));
        file.close();
        if (!file) throw std::runtime_error("cannot write " + name);
        Json view = silhouette_view_json(sil.views[i]);
        view["preview"] = name;
        views.push_back(std::move(view));
        outputs.push_back(out / name);
    }
    return views;
}

Result geometry_simplify(const Json& p, const fs::path& input, const fs::path& out) {
    SimplifyOptions o = simplify_options(p);
    o.target_ratio = as<double>(p, "target_ratio");
    o.target_triangles = as<std::size_t>(p, "target_triangles");
    o.max_error_m = as<double>(p, "max_error_m");
    read_uv_guard(p, o);
    const auto samples = as<std::size_t>(p, "samples");
    SilhouetteOptions silhouette;
    silhouette.resolution = as<std::uint32_t>(p, "preview_resolution");
    silhouette.keep_masks = true;
    const auto overlap_budget = as<std::uint64_t>(p, "max_overlap_candidates");
    const MeshSource source = load_mesh_source(input);
    const ValidationReport source_check = validate(source.mesh);
    const UvDefectCounts source_uv = uv_defect_counts(source.mesh, overlap_budget, o.uv_texture_px, o.uv_density_floor_px_cm);
    const SimplifyResult r = simplify(source.mesh, o);
    const ValidationReport result_check = validate(r.mesh);
    const UvDefectCounts result_uv = uv_defect_counts(r.mesh, overlap_budget, o.uv_texture_px, o.uv_density_floor_px_cm);
    const SurfaceDistance distance = surface_distance(source.mesh, r.mesh, samples);
    const SilhouetteReport sil = silhouette_difference(source.mesh, r.mesh, silhouette);
    create_output_dir(out, "geometry.simplify");
    const GlbWriteResult written = write_mesh(r.mesh, out / "simplified.glb", "simplified");
    std::vector<fs::path> outputs{written.output};
    Json preview_views = write_silhouette_previews(sil, out, outputs);

    const bool bounded = o.max_error_m < kNoPracticalBound;
    const bool within_bound = distance.max_m <= o.max_error_m;
    const DefectComparison topology = compare_topology_defects(result_check, source_check);
    const DefectComparison uv = compare_uv_defects(result_uv, source_uv);
    const bool no_new_defects = topology.passed();
    const bool uv_ok = uv.passed();
    const bool uv_guard_clean = r.uv_illegal_in_result == 0;  // gated on its own, whatever the aggregate counts say
    const bool pass = r.target_met && within_bound && no_new_defects && uv_ok && uv_guard_clean;
    Json report = report_header("geometry.simplify", 1, source);
    report["limitations"].push_back(kWrittenLimitation);
    report["diagnostics_pass"] = pass;
    Json options = simplify_options_json(o);
    options["target_ratio"] = o.target_ratio;
    options["target_triangles"] = o.target_triangles;
    options["max_error_m"] = o.max_error_m;
    options["samples"] = samples;
    options["max_overlap_candidates"] = overlap_budget;
    write_uv_guard(o, options);
    options["preview_resolution"] = silhouette.resolution;
    report["options"] = std::move(options);
    report["summary"] = {{"source_triangles", r.source_triangles}, {"target_triangles", r.target_triangles},
                         {"result_triangles", r.result_triangles}, {"target_met", r.target_met},
                         {"locked_components", r.locked_components}, {"locked_positions", r.locked_positions}, {"relocked_split_pieces", r.relocked_split_pieces}, {"passes", r.passes}, {"dropped_fin_pairs", r.dropped_fin_pairs},
                         {"uv_illegal_candidates", r.uv_illegal_candidates}, {"uv_illegal_in_result", r.uv_illegal_in_result},
                         {"uv_guard_clean", uv_guard_clean}, {"uv_unoriented_vertices", r.uv_unoriented_vertices},
                         {"simplifier_error_m", r.simplifier_error_m}, {"error_bound_given", bounded},
                         {"measured_within_max_error", within_bound}, {"no_new_topology_defects", no_new_defects},
                         {"topology_check_conclusive", topology.conclusive}, {"no_new_uv_defects", uv_ok},
                         {"uv_check_conclusive", uv.conclusive}};
    report["surface_distance"] = distance_json(distance);
    report["source_validation"] = validation_json(source_check);
    report["result_validation"] = validation_json(result_check);
    report["result_topology_clean"] = topology_clean(result_check);
    report["uv_defects"] = {{"source", uv_defects_json(source_uv, o.uv_texture_px)}, {"result", uv_defects_json(result_uv, o.uv_texture_px)}};
    report["written"] = written_json(written);
    Json files = Json::array({"simplified.glb"});
    for (const Json& v : preview_views) files.push_back(v["preview"]);
    report["silhouette"] = {{"max_relative_difference", finite_or_null(sil.max_relative_difference)},
                            {"max_difference_area_m2", sil.max_difference_area_m2}, {"views", std::move(preview_views)}};
    report["files"] = std::move(files);
    report["notes"] = {"simplifier_error_m is meshoptimizer's estimate; surface_distance is measured on the meshes.",
                       "Pass: target met, measured maximum within max_error_m, no topology defect beyond the source's and, "
                       "with UVs, no flipped, folded, degenerate, under-floor or overlapping UV triangle beyond the source's "
                       "(uv_defects); a capped overlap search makes the UV gate inconclusive and fails it.",
                       "Silhouette previews (CPU orthographic, headless): grey in both, red only in the source (lost), "
                       "blue only in the result (added); the silhouette difference is reported, not gated.",
                       kUvGuardNote};
    if (!bounded)
        report["notes"].push_back("No max_error_m was given (default 1e6 m): the measured distance is reported, not gated; "
                                  "measured_within_max_error is vacuous. Pass --max-error for a bounded run.");
    if (!uv.conclusive)
        report["notes"].push_back("UV check inconclusive: an overlap search ran out of its candidate budget "
                                  "(max_overlap_candidates); the overlap counts are lower bounds.");
    if (!uv_guard_clean)
        report["notes"].push_back("UV legality guard: " + std::to_string(r.uv_illegal_in_result) +
                                  " rejected triangle(s) remain in the result (uv_illegal_in_result): fails on its own.");
    return {std::move(report), std::move(outputs), pass};
}

// Every level of a cascaded LOD chain written as lod<i>.glb (i = position in ratios), each measured against the source
// and checked like geometry.simplify (topology, UV defects, optional self-intersections); ratio 1.0 is the source and is
// reported without a file. Adoption plan: LODs of the delivery mesh are adopted with a gate on every level.
Result geometry_lod_chain(const Json& p, const fs::path& input, const fs::path& out) {
    LodOptions o;
    o.ratios = as<std::vector<double>>(p, "ratios");
    o.samples_per_side = as<std::size_t>(p, "samples");
    o.simplify = simplify_options(p);
    o.simplify.max_error_m = as<double>(p, "max_error_m");
    read_uv_guard(p, o.simplify);
    const std::uint32_t uv_px = o.simplify.uv_texture_px;
    const double uv_floor_px_cm = o.simplify.uv_density_floor_px_cm;
    ValidationOptions check_options;
    check_options.self_intersections = as<bool>(p, "self_intersections");
    check_options.max_intersection_pairs = as<std::size_t>(p, "max_intersection_pairs");
    const auto overlap_budget = as<std::uint64_t>(p, "max_overlap_candidates");
    const bool bounded = o.simplify.max_error_m < kNoPracticalBound;

    const MeshSource source = load_mesh_source(input);
    const ValidationReport source_check = validate(source.mesh, check_options);
    const UvDefectCounts source_uv = uv_defect_counts(source.mesh, overlap_budget, uv_px, uv_floor_px_cm);
    const LodChain chain = build_lod_chain(source.mesh, o);
    create_output_dir(out, "geometry.lod_chain");

    Json levels = Json::array();
    Json files = Json::array();
    std::vector<fs::path> outputs;
    bool all_pass = true, all_conclusive = true;
    std::size_t written_levels = 0;
    for (std::size_t i = 0; i < chain.levels.size(); ++i) {
        const LodLevel& l = chain.levels[i];
        Json level = {{"index", i}, {"ratio", l.ratio}, {"target_triangles", l.result.target_triangles},
                      {"result_triangles", l.result.result_triangles}, {"target_met", l.result.target_met},
                      {"simplifier_error_m", l.result.simplifier_error_m}, {"locked_components", l.result.locked_components},
                      {"locked_positions", l.result.locked_positions}, {"passes", l.result.passes},
                      {"dropped_fin_pairs", l.result.dropped_fin_pairs}, {"uv_illegal_candidates", l.result.uv_illegal_candidates},
                      {"uv_illegal_in_result", l.result.uv_illegal_in_result}, {"uv_guard_clean", l.result.uv_illegal_in_result == 0},
                      {"uv_unoriented_vertices", l.result.uv_unoriented_vertices}, {"surface_distance", distance_json(l.error)}};
        if (l.ratio == 1.0) {
            level["source_level"] = true;
            level["file"] = nullptr;
            level["pass"] = true;
            levels.push_back(std::move(level));
            continue;
        }
        const ValidationReport check = validate(l.result.mesh, check_options);
        const UvDefectCounts uv = uv_defect_counts(l.result.mesh, overlap_budget, uv_px, uv_floor_px_cm);
        const bool within = l.error.max_m <= o.simplify.max_error_m;
        const DefectComparison topology = compare_topology_defects(check, source_check);
        const DefectComparison uv_comparison = compare_uv_defects(uv, source_uv);
        const bool level_pass =
            l.result.target_met && within && topology.passed() && uv_comparison.passed() && l.result.uv_illegal_in_result == 0;
        const std::string name = "lod" + std::to_string(i);
        const GlbWriteResult written = write_mesh(l.result.mesh, out / (name + ".glb"), name.c_str());
        outputs.push_back(written.output);
        files.push_back(name + ".glb");
        ++written_levels;
        level["source_level"] = false;
        level["file"] = name + ".glb";
        level["measured_within_max_error"] = within;
        level["no_new_topology_defects"] = topology.passed();
        level["topology_check_conclusive"] = topology.conclusive;
        level["no_new_uv_defects"] = uv_comparison.passed();
        level["uv_check_conclusive"] = uv_comparison.conclusive;
        level["validation"] = validation_json(check);
        level["self_intersections"] = self_intersections_json(check);
        level["topology_clean"] = topology_clean(check);
        level["uv_defects"] = uv_defects_json(uv, uv_px);
        level["written"] = written_json(written);
        level["pass"] = level_pass;
        all_pass = all_pass && level_pass;
        all_conclusive = all_conclusive && topology.conclusive && uv_comparison.conclusive;
        levels.push_back(std::move(level));
    }
    const bool pass = all_pass && chain.error_non_decreasing && written_levels > 0;

    Json report = report_header("geometry.lod_chain", 1, source);
    report["limitations"].push_back(kWrittenLimitation);
    report["diagnostics_pass"] = pass;
    Json options = simplify_options_json(o.simplify);
    options["ratios"] = o.ratios;
    options["max_error_m"] = o.simplify.max_error_m;
    options["samples"] = o.samples_per_side;
    options["self_intersections"] = check_options.self_intersections;
    options["max_intersection_pairs"] = check_options.max_intersection_pairs;
    options["max_overlap_candidates"] = overlap_budget;
    write_uv_guard(o.simplify, options);
    report["options"] = std::move(options);
    report["summary"] = {{"source_triangles", chain.source_triangles}, {"levels", chain.levels.size()},
                         {"written_levels", written_levels}, {"error_non_decreasing", chain.error_non_decreasing},
                         {"error_bound_given", bounded}, {"all_levels_pass", all_pass}, {"checks_conclusive", all_conclusive}};
    report["source_validation"] = validation_json(source_check);
    report["source_self_intersections"] = self_intersections_json(source_check);
    report["source_uv_defects"] = uv_defects_json(source_uv, uv_px);
    report["levels"] = std::move(levels);
    report["files"] = std::move(files);
    report["notes"] = {"Levels cascade (each from the previous) and are measured against the source; lod<i> is the level at ratios[i].",
                       "Pass: every written level meets its target within max_error_m with no topology, self-intersection or UV "
                       "defect beyond the source's (complete searches only: a capped self-intersection or overlap search makes "
                       "the level inconclusive and fails it), and the measured error never decreases along the chain.",
                       "Judge the LOD transitions at game framing; the written levels carry positions, UVs and domains only.",
                       kUvGuardNote};
    if (!bounded)
        report["notes"].push_back("No max_error_m was given (default 1e6 m): the measured distances are reported, not gated.");
    if (!all_conclusive)
        report["notes"].push_back("A check ran out of its budget (max_intersection_pairs or max_overlap_candidates): its counts are "
                                  "lower bounds and the level fails as inconclusive.");
    return {std::move(report), std::move(outputs), pass};
}

const char* fill_rule_name(FillRule rule) {
    return rule == FillRule::even_odd ? "even_odd" : (rule == FillRule::non_zero ? "non_zero" : "automatic");
}

// Native voxel retopology (phase20 1.3). Pass: a closed manifold result (no boundary, non-manifold or inconsistently
// wound edge, no degenerate triangle), the decimation target met, and the measured two-sided maximum distance within
// max_error_m. The default is the shared 1e6 m sentinel, not a voxel-size bound. Components are reported,
// not gated: hidden parts inside a closed solid are unioned on purpose; digits are counted by run.py count.
Result geometry_remesh(const Json& p, const fs::path& input, const fs::path& out) {
    VoxelRemeshOptions o;
    o.voxel_size_m = as<double>(p, "voxel_size_m");
    o.target_triangles = as<std::size_t>(p, "target_triangles");
    o.smooth_iterations = as<std::uint32_t>(p, "smooth_iterations");
    o.smooth_factor = as<double>(p, "smooth_factor");
    o.project_to_source = as<bool>(p, "project_to_source");
    o.max_cells = as<std::size_t>(p, "max_cells");
    o.threads = as<std::uint32_t>(p, "threads");
    const bool even_odd = as<bool>(p, "even_odd"), non_zero = as<bool>(p, "non_zero");
    if (even_odd && non_zero) throw std::invalid_argument("even_odd and non_zero exclude each other");
    o.fill_rule = even_odd ? FillRule::even_odd : (non_zero ? FillRule::non_zero : FillRule::automatic);
    // Acceptance contract (Kimi/Grok/GPT panel, 2026-11-02, majority C after cross-reading): the remesh stage gates topology
    // and the target; construction counts and the class budget are gated by the pipeline, bake coverage and the game-framing
    // look at their own stages; distances are reported and no voxel-size bound applies. A caller may still pass a bound.
    const double bound = as<double>(p, "max_error_m");
    const bool bounded = bound < kNoPracticalBound;
    const bool carry_materials = !as<bool>(p, "keep_materials");
    const auto samples = as<std::size_t>(p, "samples");
    SilhouetteOptions silhouette;
    silhouette.resolution = as<std::uint32_t>(p, "preview_resolution");
    silhouette.keep_masks = true;

    const MeshSource source = load_mesh_source(input);
    const ValidationReport source_check = validate(source.mesh);
    VoxelRemeshResult r = voxel_remesh(source.mesh, o);
    const bool empty = r.mesh.triangles.empty();
    LayerLabels carried;
    if (!empty && carry_materials) {
        carried = transfer_layer_labels(source.mesh, source.mesh.material_domain, r.mesh);
        r.mesh.material_domain = carried.labels;
    }
    const ValidationReport result_check = empty ? ValidationReport{} : validate(r.mesh);
    std::optional<SurfaceDistance> distance;
    std::optional<SilhouetteReport> sil;
    if (!empty) {
        distance = surface_distance(source.mesh, r.mesh, samples);
        sil = silhouette_difference(source.mesh, r.mesh, silhouette);
    }
    create_output_dir(out, "geometry.remesh");
    std::vector<fs::path> outputs;
    Json files = Json::array();
    Json written = nullptr;
    Json preview_views = Json::array();
    if (!empty) {
        const GlbWriteResult w = write_mesh(r.mesh, out / "remeshed.glb", "remeshed");
        outputs.push_back(w.output);
        files.push_back("remeshed.glb");
        written = written_json(w);
        preview_views = write_silhouette_previews(*sil, out, outputs);
        for (const Json& v : preview_views) files.push_back(v["preview"]);
    }

    const bool closed = !empty && result_check.boundary_edges == 0 && result_check.non_manifold_edges == 0 &&
                        result_check.inconsistent_winding_edges == 0 && result_check.repeated_index_triangles == 0 &&
                        result_check.zero_area_triangles == 0;
    const bool within_bound = distance && distance->max_m <= bound;
    const bool pass = closed && r.target_met && within_bound;
    Json report = report_header("geometry.remesh", 1, source);
    report["limitations"].push_back(kWrittenLimitation);
    report["limitations"].push_back("Closed solids only: thin layered sheets and gaps below the voxel size merge; hidden parts inside "
                                    "a solid are unioned by the non-zero rule. Digits are counted by the construction count, not here.");
    report["diagnostics_pass"] = pass;
    report["options"] = {{"voxel_size_m", o.voxel_size_m}, {"target_triangles", o.target_triangles},
                         {"smooth_iterations", o.smooth_iterations}, {"smooth_factor", o.smooth_factor},
                         {"project_to_source", o.project_to_source}, {"fill_rule", fill_rule_name(o.fill_rule)},
                         {"max_cells", o.max_cells}, {"max_error_m", bound}, {"error_bound_given", bounded},
                         {"carry_materials", carry_materials}, {"samples", samples}, {"threads", o.threads},
                         {"preview_resolution", silhouette.resolution}};
    report["lattice"] = {{"origin_m", vec(r.origin)}, {"cells", {r.cells[0], r.cells[1], r.cells[2]}}, {"corners", r.corners},
                         {"inside_corners", r.inside_corners}, {"disputed_corners", r.disputed_corners},
                         {"surface_cells", r.surface_cells}, {"fill_rule_applied", fill_rule_name(r.fill_rule)}};
    report["summary"] = {{"source_triangles", source.mesh.triangles.size()}, {"source_components", source_check.components.size()},
                         {"extracted_triangles", r.extracted_triangles}, {"extracted_vertices", r.extracted_vertices},
                         {"result_triangles", r.mesh.triangles.size()}, {"result_components", empty ? 0 : result_check.components.size()},
                         {"decimated", r.decimated}, {"target_met", r.target_met}, {"simplify_passes", r.simplify_passes},
                         {"degenerate_triangles_collapsed", r.degenerate_triangles_collapsed},
                         {"degenerate_triangles_kept", r.degenerate_triangles_kept},
                         {"result_closed_manifold", closed}, {"measured_within_max_error", within_bound},
                         {"materials_carried", !empty && carry_materials},
                         {"material_transfer_nearest_max_distance_m", carry_materials && !empty ? Json(carried.nearest_max_distance_m) : Json(nullptr)},
                         {"seconds", r.seconds}};
    report["surface_distance"] = distance ? distance_json(*distance) : Json(nullptr);
    report["source_validation"] = validation_json(source_check);
    report["result_validation"] = empty ? Json(nullptr) : validation_json(result_check);
    report["written"] = written;
    report["silhouette"] = sil ? Json{{"max_relative_difference", finite_or_null(sil->max_relative_difference)},
                                      {"max_difference_area_m2", sil->max_difference_area_m2}, {"views", std::move(preview_views)}}
                               : Json(nullptr);
    report["files"] = std::move(files);
    report["notes"] = {"Pass: a closed manifold result without zero-area triangles and the target met; with an explicit max_error_m "
                       "also the measured two-sided maximum within it. Components, distances and silhouettes are reported, not gated: "
                       "under the acceptance contract (panel, 2026-11-02) construction counts and the class budget are gated by the "
                       "pipeline, bake coverage and the game-framing look at their own stages, and no voxel-size bound applies.",
                       "disputed_corners counts lattice corners where the three axis rays disagreed: an open sheet, a fin or a hole "
                       "shows up there; the majority vote decided them.",
                       "Silhouette previews (CPU orthographic, headless): grey in both, red only in the source (lost), "
                       "blue only in the result (added); the silhouette difference is reported, not gated."};
    if (empty) report["notes"].push_back("The classification produced no closed volume (an open or inside-out source): nothing was written.");
    return {std::move(report), std::move(outputs), pass};
}

Result geometry_layers(const Json& p, const fs::path& high_path, const fs::path& low_path) {
    const bool by_material = as<bool>(p, "material_layers");
    LayerCrossingOptions crossing;
    crossing.max_pairs_tested = as<std::size_t>(p, "max_pairs_tested");
    LayerGapOptions gap;
    gap.max_source_gap_m = as<double>(p, "max_source_gap_m");
    gap.min_ratio = as<double>(p, "min_gap_ratio");
    gap.samples_per_layer = as<std::size_t>(p, "gap_samples");
    SilhouetteOptions silhouette;
    silhouette.resolution = as<std::uint32_t>(p, "silhouette_resolution");

    const MeshSource high = load_mesh_source(high_path);
    const MeshSource low = load_mesh_source(low_path);
    const auto high_labels = layer_labels(high.mesh, by_material);
    const LayerLabels transferred = transfer_layer_labels(high.mesh, high_labels, low.mesh);
    const LayerCrossingReport high_crossings = layer_crossings(high.mesh, high_labels, crossing);
    const LayerCrossingReport low_crossings = layer_crossings(low.mesh, transferred.labels, crossing);
    const LayerGapReport gaps = layer_gaps(high.mesh, high_labels, low.mesh, transferred.labels, gap);
    const SilhouetteReport sil = silhouette_difference(high.mesh, low.mesh, silhouette);

    const bool complete = !low_crossings.incomplete;
    // Adoption defect D5: same-layer (self-intersecting) pairs were reported but never gated; a low that intersects
    // itself more than its high does (the brooches search output: 2,051 pairs against 16) must not pass.
    const bool same_layer_ok = low_crossings.same_layer_pairs <= high_crossings.same_layer_pairs;
    const bool pass = low_crossings.cross_layer_pairs == 0 && complete && gaps.collapsed_samples == 0 && same_layer_ok;
    Json views = Json::array();
    for (const SilhouetteView& v : sil.views) views.push_back(silhouette_view_json(v));

    Json report = report_header("geometry.layers", 1, high);
    report["low_source_files"] = low.files;
    for (const auto& l : low.limitations) report["limitations"].push_back("low: " + l);
    report["limitations"].push_back("Silhouette difference is reported, not gated; judge it against the reference views.");
    report["diagnostics_pass"] = pass;
    report["options"] = {{"layers", by_material ? "material_domains" : "connected_components"},
                         {"max_pairs_tested", crossing.max_pairs_tested}, {"max_source_gap_m", gap.max_source_gap_m},
                         {"min_gap_ratio", gap.min_ratio}, {"gap_samples", gap.samples_per_layer},
                         {"silhouette_resolution", silhouette.resolution}};
    report["summary"] = {{"high_triangles", high.mesh.triangles.size()}, {"low_triangles", low.mesh.triangles.size()},
                         {"layers", label_count(high_labels)}, {"low_layers", label_count(transferred.labels)},
                         {"cross_layer_pairs", low_crossings.cross_layer_pairs}, {"crossings_complete", complete},
                         {"same_layer_pairs_low", low_crossings.same_layer_pairs},
                         {"same_layer_pairs_high", high_crossings.same_layer_pairs}, {"same_layer_within_high", same_layer_ok},
                         {"collapsed_gap_samples", gaps.collapsed_samples},
                         {"max_relative_silhouette_difference", finite_or_null(sil.max_relative_difference)}};
    report["label_transfer"] = {{"by_vertices", transferred.by_vertices}, {"by_nearest", transferred.by_nearest},
                                {"nearest_max_distance_m", transferred.nearest_max_distance_m}};
    report["high_crossings"] = crossings_json(high_crossings);
    report["low_crossings"] = crossings_json(low_crossings);
    report["gaps"] = {{"samples", gaps.samples}, {"thin_samples", gaps.thin_samples}, {"collapsed_samples", gaps.collapsed_samples},
                      {"source_min_gap_m", finite_or_null(gaps.source_min_gap_m)}, {"low_min_gap_m", finite_or_null(gaps.low_min_gap_m)},
                      {"worst_ratio", finite_or_null(gaps.worst_ratio)},
                      {"worst_point", gaps.thin_samples ? vec(gaps.worst_point) : Json(nullptr)},
                      {"worst_layer", gaps.thin_samples ? Json(gaps.worst_layer) : Json(nullptr)},
                      {"worst_other_layer", gaps.thin_samples ? Json(gaps.worst_other_layer) : Json(nullptr)}};
    report["silhouette"] = {{"max_relative_difference", finite_or_null(sil.max_relative_difference)},
                            {"max_difference_area_m2", sil.max_difference_area_m2}, {"views", std::move(views)}};
    report["notes"] = {"Low labels are transferred from the high's layers; high_crossings shows what the source itself has.",
                       "Pass: zero cross-layer crossings on the low, a complete crossing count, no collapsed thin-sheet gap and "
                       "no more same-layer (self-intersecting) pairs on the low than on the high."};
    return {std::move(report), {}, pass};
}

Result geometry_layer_search(const Json& p, const fs::path& input, const fs::path& out) {
    const bool by_material = as<bool>(p, "material_layers");
    const SimplifyOptions simplify_base = simplify_options(p);
    LayerSearchOptions o;
    o.min_triangles = as<std::size_t>(p, "min_triangles");
    o.tolerance_triangles = as<std::size_t>(p, "tolerance_triangles");
    o.max_error_m = as<double>(p, "max_error_m");
    o.samples_per_layer = as<std::size_t>(p, "samples_per_layer");
    o.crossing.max_pairs_tested = as<std::size_t>(p, "max_pairs_tested");

    const MeshSource source = load_mesh_source(input);
    const auto labels = layer_labels(source.mesh, by_material);
    const LayerSearchResult r = search_decimation(source.mesh, labels, simplify_base, o);

    create_output_dir(out, "geometry.layer_search");
    Json chosen = nullptr;
    Json files = Json::array();
    std::vector<fs::path> outputs;
    bool verified = false;
    if (r.found) {
        // The chosen candidate again (simplify is deterministic), rechecked on exactly the written mesh.
        SimplifyOptions s = simplify_base;
        s.target_triangles = r.best_target;
        const SimplifyResult best = simplify(source.mesh, s);
        const auto best_labels = transfer_layer_labels(source.mesh, labels, best.mesh).labels;
        const LayerCrossingReport recheck = layer_crossings(best.mesh, best_labels, o.crossing);
        const ValidationReport check = validate(best.mesh);
        const GlbWriteResult written = write_mesh(best.mesh, out / "layer_safe.glb", "layer_safe");
        verified = best.result_triangles == r.best_triangles && recheck.cross_layer_pairs == 0 && !recheck.incomplete;
        chosen = {{"target_triangles", r.best_target}, {"result_triangles", best.result_triangles},
                  {"simplifier_error_m", best.simplifier_error_m}, {"locked_components", best.locked_components},
                  {"crossings", crossings_json(recheck)}, {"validation", validation_json(check)},
                  {"written", written_json(written)}};
        files.push_back("layer_safe.glb");
        outputs.push_back(written.output);
    }
    Json curve = Json::array();
    for (const LayerSearchPoint& c : r.curve)
        curve.push_back({{"target_triangles", c.target_triangles}, {"result_triangles", c.result_triangles},
                         {"cross_layer_pairs", c.cross_layer_pairs}, {"crossings_incomplete", c.crossings_incomplete},
                         {"error_max_m", finite_or_null(c.error_max_m)}, {"error_p95_m", finite_or_null(c.error_p95_m)},
                         {"passes", c.passes}});
    const bool pass = r.found && r.consistent && verified;
    Json report = report_header("geometry.layer_search", 1, source);
    report["limitations"].push_back(kWrittenLimitation);
    report["limitations"].push_back("The pass predicate is assumed monotone in the target; 'consistent' reports whether the curve agrees.");
    report["diagnostics_pass"] = pass;
    Json options = simplify_options_json(simplify_base);
    options["layers"] = by_material ? "material_domains" : "connected_components";
    options["min_triangles"] = o.min_triangles;
    options["tolerance_triangles"] = o.tolerance_triangles;
    options["max_error_m"] = o.max_error_m;
    options["samples_per_layer"] = o.samples_per_layer;
    options["max_pairs_tested"] = o.crossing.max_pairs_tested;
    report["options"] = std::move(options);
    report["summary"] = {{"source_triangles", source.mesh.triangles.size()}, {"layers", label_count(labels)},
                         {"found", r.found}, {"best_target", r.found ? Json(r.best_target) : Json(nullptr)},
                         {"best_triangles", r.found ? Json(r.best_triangles) : Json(nullptr)},
                         {"consistent", r.consistent}, {"evaluations", r.curve.size()}, {"written_mesh_verified", verified}};
    report["chosen"] = std::move(chosen);
    report["curve"] = std::move(curve);
    report["files"] = std::move(files);
    report["notes"] = {"A point passes when its result reaches the target with zero cross-layer crossings, a complete count and every layer within max_error_m.",
                       "Collapsed thin-sheet gaps are not part of the search; run geometry.layers on the written mesh."};
    return {std::move(report), std::move(outputs), pass};
}

Result run_family(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources,
                  const fs::path& output_dir) {
    if (operation == "geometry.simplify") return geometry_simplify(p, sources.at("input"), output_dir);
    if (operation == "geometry.lod_chain") return geometry_lod_chain(p, sources.at("input"), output_dir);
    if (operation == "geometry.remesh") return geometry_remesh(p, sources.at("input"), output_dir);
    if (operation == "geometry.layers") return geometry_layers(p, sources.at("high"), sources.at("low"));
    if (operation == "geometry.layer_search") return geometry_layer_search(p, sources.at("input"), output_dir);
    throw std::invalid_argument("geometry_mesh family has no operation " + operation);
}

} // namespace

Family geometry_mesh_family() { return {descriptors(), &run_family}; }

} // namespace uzasset::ops
