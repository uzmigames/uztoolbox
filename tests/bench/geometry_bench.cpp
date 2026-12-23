// Representative decimation benchmark (phase20 1.1): one candidate run per process, so the peak working set is the
// run's own. Reads a GLB copy (never an original asset), welds it like the operations do (load_gltf_udim + exact
// weld), runs one candidate and prints one JSON object: time, memory, measured error and preservation.
//
//   geometry_bench <input.glb> <candidate> <ratio> [samples_per_side=20000] [silhouette_resolution=256]
//
// Candidates (all from the pinned meshoptimizer 0.21 sources; nothing else is linked):
//   simplify        uzasset::simplify: meshopt_simplifyWithAttributes, locked borders, collapse along UV seams and
//                   material boundaries, small components locked instead of vanishing (the adopted method).
//   simplify_lock   the same with UV seams and material boundaries locked.
//   sloppy          meshopt_simplifySloppy (vertex clustering, no topology or attribute preservation): measured as a
//                   rejected candidate. Its triangles keep source positions; materials are not carried.
//
// Run by tests/bench/run_geometry_bench.ps1, which copies the assets, hashes them and writes the report JSON.
#include "uzasset/geometry.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/layers.hpp"

#include <meshoptimizer.h>
#include <nlohmann/json.hpp>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <cmath>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace uzasset;
using Json = nlohmann::json;

namespace {

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// Progress on stderr (stdout carries only the result JSON): phase name and seconds since the process started.
const auto kProcessStart = std::chrono::steady_clock::now();
void trace(const char* phase) { std::cerr << phase << ' ' << seconds_since(kProcessStart) << " s" << std::endl; }

std::uint64_t peak_working_set() {
    PROCESS_MEMORY_COUNTERS c{};
    c.cb = sizeof c;
    return GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c) ? static_cast<std::uint64_t>(c.PeakWorkingSetSize) : 0;
}

Json validation_json(const ValidationReport& r) {
    return {{"triangles", r.triangles}, {"referenced_vertices", r.referenced_vertices}, {"components", r.components.size()},
            {"repeated_index_triangles", r.repeated_index_triangles}, {"zero_area_triangles", r.zero_area_triangles},
            {"boundary_edges", r.boundary_edges}, {"non_manifold_edges", r.non_manifold_edges},
            {"inconsistent_winding_edges", r.inconsistent_winding_edges}, {"surface_area_m2", r.surface_area_m2},
            {"bounds_m", {{"min", {r.bounds.min.x, r.bounds.min.y, r.bounds.min.z}}, {"max", {r.bounds.max.x, r.bounds.max.y, r.bounds.max.z}}}}};
}

std::size_t distinct(const std::vector<std::uint32_t>& v) { return std::set<std::uint32_t>(v.begin(), v.end()).size(); }

// meshopt_simplifySloppy on the welded positions. Positions stay the source's; material and UV are not carried.
IndexedMesh sloppy(const IndexedMesh& src, double ratio, double& error_m) {
    std::vector<float> xyz(src.positions.size() * 3);
    for (std::size_t i = 0; i < src.positions.size(); ++i) {
        xyz[i * 3] = static_cast<float>(src.positions[i].x);
        xyz[i * 3 + 1] = static_cast<float>(src.positions[i].y);
        xyz[i * 3 + 2] = static_cast<float>(src.positions[i].z);
    }
    std::vector<unsigned int> indices;
    indices.reserve(src.triangles.size() * 3);
    for (const auto& t : src.triangles) indices.insert(indices.end(), t.begin(), t.end());
    const std::size_t target = static_cast<std::size_t>(std::llround(static_cast<double>(src.triangles.size()) * ratio)) * 3;
    std::vector<unsigned int> out(indices.size());
    float error = 0.0f;
    out.resize(meshopt_simplifySloppy(out.data(), indices.data(), indices.size(), xyz.data(), src.positions.size(), sizeof(float) * 3,
                                      target, 1e30f, &error));
    error_m = static_cast<double>(error) * static_cast<double>(meshopt_simplifyScale(xyz.data(), src.positions.size(), sizeof(float) * 3));
    IndexedMesh m;
    m.positions = src.positions;
    for (std::size_t i = 0; i + 2 < out.size(); i += 3) m.triangles.push_back({out[i], out[i + 1], out[i + 2]});
    m.material_domain.assign(m.triangles.size(), 0);
    m.source_triangle.assign(m.triangles.size(), kNoSourceTriangle);
    return m;
}

// Non-manifold diagnosis of a result: edges by use count (3, 4, more) and triangles repeating another's position set
// (either winding), to tell folded duplicate sheets from fans of three or more distinct triangles.
Json non_manifold_json(const IndexedMesh& m) {
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> uses;
    std::map<std::array<std::uint32_t, 3>, std::size_t> sets;
    for (const auto& t : m.triangles) {
        for (int k = 0; k < 3; ++k) ++uses[std::minmax(t[k], t[(k + 1) % 3])];
        std::array<std::uint32_t, 3> key = t;
        std::sort(key.begin(), key.end());
        ++sets[key];
    }
    std::size_t three = 0, four = 0, more = 0, duplicate = 0;
    for (const auto& [e, n] : uses) three += n == 3, four += n == 4, more += n > 4;
    for (const auto& [k, n] : sets) duplicate += n > 1 ? n : 0;
    return {{"edges_used_3", three}, {"edges_used_4", four}, {"edges_used_more", more}, {"triangles_in_duplicate_sets", duplicate}};
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        std::cerr << "usage: geometry_bench <input.glb> <simplify|simplify_lock|sloppy> <ratio> [samples] [silhouette_resolution]\n";
        return 2;
    }
    try {
        const std::filesystem::path input = argv[1];
        std::string candidate;
        for (const wchar_t* c = argv[2]; *c; ++c) candidate.push_back(*c < 128 ? static_cast<char>(*c) : '?');
        const double ratio = std::stod(argv[3]);
        const std::size_t samples = argc > 4 ? std::stoull(argv[4]) : 20000;
        const std::uint32_t resolution = argc > 5 ? static_cast<std::uint32_t>(std::stoul(argv[5])) : 256;
        if (candidate != "simplify" && candidate != "simplify_lock" && candidate != "sloppy") throw std::invalid_argument("unknown candidate");

        auto start = std::chrono::steady_clock::now();
        const IndexedMesh src = weld(load_gltf_udim(input).mesh);
        trace("loaded");
        const double load_s = seconds_since(start);
        const std::uint64_t peak_after_load = peak_working_set();
        const ValidationReport source_check = validate(src);
        trace("validated source");
        std::cerr << "source triangles " << src.triangles.size() << ", components " << source_check.components.size() << std::endl;

        Json run;
        IndexedMesh result;
        start = std::chrono::steady_clock::now();
        if (candidate == "sloppy") {
            double error_m = 0.0;
            result = sloppy(src, ratio, error_m);
            run = {{"simplifier_error_m", error_m}, {"target_met", true}, {"locked_components", 0}, {"passes", 1}};
        } else {
            SimplifyOptions o;
            o.target_ratio = ratio;
            o.seams = candidate == "simplify_lock" ? SeamPolicy::Lock : SeamPolicy::CollapseAlong;
            SimplifyResult r = simplify(src, o);
            run = {{"simplifier_error_m", r.simplifier_error_m}, {"target_met", r.target_met},
                   {"locked_components", r.locked_components.size()}, {"passes", r.passes}, {"dropped_fin_pairs", r.dropped_fin_pairs}};
            result = std::move(r.mesh);
        }
        trace("candidate run");
        run["run_s"] = seconds_since(start);
        const std::uint64_t peak_after_run = peak_working_set();

        start = std::chrono::steady_clock::now();
        const ValidationReport result_check = validate(result);
        trace("validated result");
        const SurfaceDistance d = surface_distance(src, result, samples);
        trace("distance");
        SilhouetteOptions so;
        so.resolution = resolution;
        const SilhouetteReport sil = silhouette_difference(src, result, so);
        trace("silhouette");
        // Layers = source connected components carried to the result (exact by shared positions, else nearest).
        const auto source_layers = triangle_components(src);
        trace("source components");
        const LayerLabels carried = transfer_layer_labels(src, source_layers, result);
        trace("labels carried");
        const LayerCrossingReport source_crossings = layer_crossings(src, source_layers);
        trace("source crossings");
        const LayerCrossingReport crossings = layer_crossings(result, carried.labels);
        trace("result crossings");
        const double measure_s = seconds_since(start);

        const bool carries_materials = candidate != "sloppy";
        Json out = {
            {"candidate", candidate}, {"ratio", ratio}, {"load_s", load_s}, {"measure_s", measure_s},
            {"peak_working_set_bytes_after_load", peak_after_load}, {"peak_working_set_bytes", peak_after_run},
            {"run", run},
            {"source", validation_json(source_check)},
            {"source_materials", distinct(src.material_domain)},
            {"source_has_uv", src.corner_uv.has_value()},
            {"result", validation_json(result_check)},
            {"result_non_manifold", non_manifold_json(result)},
            {"result_materials", carries_materials ? Json(distinct(result.material_domain)) : Json(nullptr)},
            {"result_has_uv", result.corner_uv.has_value()},
            {"distance", {{"samples", d.samples}, {"max_m", d.max_m}, {"p95_m", d.p95_m},
                          {"source_to_result_mean_m", d.a_to_b.mean_m}, {"result_to_source_mean_m", d.b_to_a.mean_m}}},
            {"silhouette", {{"resolution", resolution}, {"views", sil.views.size()},
                            {"max_relative_difference", std::isfinite(sil.max_relative_difference) ? Json(sil.max_relative_difference) : Json(nullptr)},
                            {"max_difference_area_m2", sil.max_difference_area_m2}}},
            {"layers", {{"source_layers", distinct(source_layers)}, {"result_layers", distinct(carried.labels)},
                        {"carried_by_vertices", carried.by_vertices}, {"carried_by_nearest", carried.by_nearest},
                        {"source_cross_layer_pairs", source_crossings.cross_layer_pairs}, {"source_incomplete", source_crossings.incomplete},
                        {"result_cross_layer_pairs", crossings.cross_layer_pairs}, {"result_incomplete", crossings.incomplete}}}};
        std::cout << out.dump() << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cout << Json{{"error", e.what()}}.dump() << '\n';
        return 1;
    }
}
