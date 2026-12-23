// Operation family bake.maps: the full mesh-map set the project paints with in Painter (tangent normal, AO, world
// normal, position, curvature, thickness, colour ID and the miss mask), baked high to low by the bake.hpp kernel in
// one projection pass. bake.normal_ao (operations.cpp) stays the two-map operation; with the same settings its
// Normal and AO bytes equal the ones written here. bake.maps_cage is the same bake with an explicit cage mesh (source
// "cage", the low's topology with moved positions) instead of the averaged-normal cage; it has no cage_extrusion_m.
#include "uzasset/operation_families.hpp"

#include "uzasset/bake.hpp"
#include "uzasset/cli_support.hpp"

#include <system_error>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr const char* kPrefix = "bake";  // files: bake_<udim>_<Map>.png, as bake.normal_ao

struct MapEntry {
    const char* parameter;  // boolean parameter selecting the map
    const char* flag;
    std::uint32_t bit;
    const char* file;       // <Map> in the file name
    const char* encoding;
    const char* meaning;
};

// Order = write order of write_bake_png16.
constexpr MapEntry kMaps[] = {
    {"normal", "--no-normal", kBakeMapNormal, "Normal", "PNG RGB 16-bit",
     "tangent-space normal, MikkTSpace on the low, OpenGL Y+ (green = +V), n * 0.5 + 0.5; miss = (0.5, 0.5, 1)"},
    {"ao", "--no-ao", kBakeMapAO, "AO", "PNG greyscale 16-bit",
     "ambient occlusion, cosine-weighted hemisphere within ao_distance_m, 1 = unoccluded; miss = 1"},
    {"world_normal", "--no-world-normal", kBakeMapWorldNormal, "WorldNormal", "PNG RGB 16-bit",
     "high shading normal in the source glTF axes (Y up, no axis swap), n * 0.5 + 0.5; miss = low interpolated normal"},
    {"position", "--no-position", kBakeMapPosition, "Position", "PNG RGB 16-bit",
     "hit point normalised per axis to the low bounding box (summary.low_bounds_m), flat axis 0.5; miss = low surface point"},
    {"curvature", "--no-curvature", kBakeMapCurvature, "Curvature", "PNG greyscale 16-bit",
     "mean curvature at curvature_radius_m, 0.5 + 0.5 * clamp(k * r, -1, 1): 0.5 flat, above convex, below concave; miss = 0.5"},
    {"thickness", "--no-thickness", kBakeMapThickness, "Thickness", "PNG greyscale 16-bit",
     "mean inward wall distance over a cone, min(d, thickness_max_m) / thickness_max_m; miss = 0"},
    {"id", "--no-id", kBakeMapId, "ID", "PNG RGB 16-bit (exact 8-bit palette * 257)",
     "high material domain through the fixed hue palette (domain 0 = 255,0,0); padding keeps existing IDs; miss = black"},
    {"miss", "--miss", kBakeMapMiss, "Miss", "PNG greyscale 8-bit",
     "255 on texels whose projection ray missed the high, 0 elsewhere"},
    {"noise", "--noise", kBakeMapNoise, "Noise", "PNG greyscale 16-bit",
     "seeded 3D value noise of the hit point at noise_scale_m (first octave cell, metres), noise_octaves octaves, "
     "0..1 mean 0.5, continuous across UV seams; miss = noise at the low surface point"},
};

Parameter map_switch(const MapEntry& m) {
    const bool on = m.bit != kBakeMapMiss && m.bit != kBakeMapNoise;
    return {m.parameter, m.flag, ParameterKind::boolean, 0.0, 0.0, false, on,
            on ? "Bake this map (default true; the CLI flag turns it off)"
               : (m.bit == kBakeMapMiss ? "Bake the 8-bit miss mask (default false)" : "Bake the seeded 3D noise mask (default false)")};
}

std::vector<Descriptor> descriptors() {
    const BakeSettings b;
    std::vector<Parameter> p;
    for (const MapEntry& m : kMaps) p.push_back(map_switch(m));
    const std::vector<Parameter> numbers = {
        integer_parameter("resolution", "--resolution", 8, 16384, b.resolution, "Pixels per UDIM tile side"),
        number_parameter("cage_extrusion_m", "--cage", 0.0, 10.0, b.cage_extrusion_m, "Cage extrusion in metres"),
        number_parameter("ray_distance_m", "--ray", 1e-9, 10.0, b.ray_distance_m, "Ray distance in metres"),
        integer_parameter("ao_samples", "--ao-samples", 1, 4096, b.ao_samples, "Ambient occlusion samples per texel"),
        number_parameter("ao_distance_m", "--ao-distance", 1e-9, 100.0, b.ao_distance_m, "Ambient occlusion distance in metres"),
        number_parameter("curvature_radius_m", "--curvature-radius", 0.0, 10.0, b.curvature_radius_m,
                         "Curvature probe radius in metres", true),
        integer_parameter("thickness_samples", "--thickness-samples", 1, 4096, b.thickness_samples, "Thickness rays per texel"),
        number_parameter("thickness_max_m", "--thickness-max", 0.0, 100.0, b.thickness_max_m,
                         "Thickness distance read as 1.0, in metres", true),
        number_parameter("thickness_cone_deg", "--thickness-cone", 0.0, 89.0, b.thickness_cone_deg,
                         "Thickness ray cone half-angle in degrees"),
        number_parameter("noise_scale_m", "--noise-scale", 0.0, 100.0, b.noise_scale_m,
                         "Noise first-octave lattice cell in metres", true),
        integer_parameter("noise_octaves", "--noise-octaves", 1, 16, b.noise_octaves, "Noise octaves"),
        integer_parameter("padding_px", "--padding", 0, 1024, b.padding_px, "Edge padding in pixels"),
        integer_parameter("seed", "--seed", 0, 4294967295.0, b.seed, "Ambient occlusion, thickness and noise seed"),
        integer_parameter("threads", "--threads", 0, 1024, b.threads, "Worker threads; 0 uses every hardware thread"),
        number_parameter("min_coverage", "--min-coverage", 0.0, 1.0, b.min_coverage, "Per-tile coverage floor"),
        number_parameter("min_scale_ratio", "--min-scale-ratio", 0.0, 1e6, b.min_scale_ratio,
                         "Lowest accepted high/low bounding-box diagonal ratio (unit check)", true),
        number_parameter("max_scale_ratio", "--max-scale-ratio", 0.0, 1e6, b.max_scale_ratio,
                         "Highest accepted high/low bounding-box diagonal ratio (unit check)", true),
        boolean_parameter("averaged_high_normals", "--averaged-high-normals", "Use averaged high normals instead of face normals"),
        boolean_parameter("allow_failed", "--allow-failed", "Write the maps even when the coverage floor fails"),
    };
    p.insert(p.end(), numbers.begin(), numbers.end());
    std::vector<Parameter> with_cage;
    for (const Parameter& q : p)
        if (std::string(q.name) != "cage_extrusion_m") with_cage.push_back(q);
    return {{"bake.maps", 1, {"low", "high"}, std::move(p),
             {"bake", "writes_outputs", "read_only_sources", "cpu_parallel", "native_worker_process"}, true,
             "High-to-low mesh maps for painting (Normal, AO, WorldNormal, Position, Curvature, Thickness, ID, Miss, Noise) per "
             "UDIM tile, 16-bit non-colour PNG (Miss 8-bit)"},
            {"bake.maps_cage", 1, {"low", "high", "cage"}, std::move(with_cage),
             {"bake", "writes_outputs", "read_only_sources", "cpu_parallel", "native_worker_process"}, true,
             "bake.maps through an explicit cage mesh (the low's topology, moved positions): each ray leaves the "
             "interpolated cage point toward the low surface and continues by ray_distance_m; reversed texels are misses"}};
}

template <class T> T as(const Json& p, const char* name) { return p.at(name).get<T>(); }

Json vec(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

Result bake_maps(const Json& p, const fs::path& low_path, const fs::path& high_path, const fs::path* cage_path,
                 const fs::path& out) {
    const std::string operation = cage_path ? "bake.maps_cage" : "bake.maps";
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    BakeSettings s;
    s.maps = 0;
    for (const MapEntry& m : kMaps)
        if (as<bool>(p, m.parameter)) s.maps |= m.bit;
    if (s.maps == 0) throw std::invalid_argument(operation + " needs at least one selected map");
    if (as<double>(p, "min_scale_ratio") > as<double>(p, "max_scale_ratio"))
        throw std::invalid_argument("min_scale_ratio must not exceed max_scale_ratio");
    s.resolution = as<std::uint32_t>(p, "resolution");
    if (!cage_path) s.cage_extrusion_m = as<double>(p, "cage_extrusion_m");
    s.ray_distance_m = as<double>(p, "ray_distance_m");
    s.ao_samples = as<std::uint32_t>(p, "ao_samples");
    s.ao_distance_m = as<double>(p, "ao_distance_m");
    s.curvature_radius_m = as<double>(p, "curvature_radius_m");
    s.thickness_samples = as<std::uint32_t>(p, "thickness_samples");
    s.thickness_max_m = as<double>(p, "thickness_max_m");
    s.thickness_cone_deg = as<double>(p, "thickness_cone_deg");
    s.noise_scale_m = as<double>(p, "noise_scale_m");
    s.noise_octaves = as<std::uint32_t>(p, "noise_octaves");
    s.padding_px = as<std::uint32_t>(p, "padding_px");
    s.seed = as<std::uint64_t>(p, "seed");
    s.threads = as<std::uint32_t>(p, "threads");
    s.min_coverage = as<double>(p, "min_coverage");
    s.min_scale_ratio = as<double>(p, "min_scale_ratio");
    s.max_scale_ratio = as<double>(p, "max_scale_ratio");
    if (as<bool>(p, "averaged_high_normals")) s.high_normals = HighNormalSource::averaged;
    const bool allow_failed = as<bool>(p, "allow_failed");

    const MeshSource low = load_mesh_source(low_path);
    const MeshSource high = load_mesh_source(high_path);
    MeshSource cage;
    if (cage_path) cage = load_mesh_source(*cage_path);
    // Throws on a unit mismatch or a cage topology mismatch before any write.
    const BakeReport r = bake_normal_ao(low.mesh, high.mesh, s, cage_path ? &cage.mesh : nullptr);

    // The directory is new and ours: on a failed coverage floor it stays empty (the report alone goes there), and an
    // I/O error removes it whole, so no partial map set is ever left behind.
    fs::create_directories(out);
    const bool publish = r.passed || allow_failed;
    std::vector<fs::path> files;
    if (publish) {
        try {
            files = write_bake_png16(r, out / kPrefix, allow_failed);
        } catch (...) {
            std::error_code ignore;
            fs::remove_all(out, ignore);
            throw;
        }
    }

    Json selected = Json::array();
    Json contract = Json::object();
    for (const MapEntry& m : kMaps) {
        if (!(s.maps & m.bit)) continue;
        selected.push_back(m.parameter);
        contract[m.file] = {{"file", std::string(kPrefix) + "_<udim>_" + m.file + ".png"}, {"encoding", m.encoding},
                            {"colour_space", "non-colour (linear data), no sRGB/gAMA chunk"}, {"meaning", m.meaning}};
    }
    Json tiles = Json::array();
    for (const TileBake& t : r.tiles) {
        Json tile = {{"udim", t.udim}, {"resolution", t.resolution}, {"inside", t.inside}, {"hits", t.hits},
                     {"misses", t.misses}, {"padded", t.padded}, {"coverage", t.coverage}, {"passed", t.passed}};
        if (s.maps & kBakeMapNormal) {
            tile["normal_deviation_mean_deg"] = t.normal_deviation_mean_deg;
            tile["normal_deviation_max_deg"] = t.normal_deviation_max_deg;
        }
        if (s.maps & kBakeMapAO) tile["ao_mean"] = t.ao_mean;
        if (cage_path) tile["cage_reversed"] = t.cage_reversed;
        tiles.push_back(std::move(tile));
    }
    Json written = Json::array();
    for (const fs::path& f : files) written.push_back(cli::utf8(f.filename().wstring()));

    Json report = report_header(operation, 1, low);
    for (const auto& note : high.limitations) report["limitations"].push_back("high: " + note);
    for (const auto& note : cage.limitations) report["limitations"].push_back("cage: " + note);
    report["limitations"].push_back("Diagnostic bake; not a production, artistic or owner approval.");
    report["high_source_files"] = high.files;
    report["settings"] = {{"maps", selected}, {"resolution", s.resolution}, {"cage_extrusion_m", s.cage_extrusion_m},
                          {"ray_distance_m", s.ray_distance_m},
                          {"high_normals", s.high_normals == HighNormalSource::face ? "face" : "averaged"},
                          {"ao_samples", s.ao_samples}, {"ao_distance_m", s.ao_distance_m},
                          {"curvature_radius_m", s.curvature_radius_m}, {"thickness_samples", s.thickness_samples},
                          {"thickness_max_m", s.thickness_max_m}, {"thickness_cone_deg", s.thickness_cone_deg},
                          {"noise_scale_m", s.noise_scale_m}, {"noise_octaves", s.noise_octaves},
                          {"seed", s.seed}, {"padding_px", s.padding_px}, {"min_coverage", s.min_coverage},
                          {"min_scale_ratio", s.min_scale_ratio}, {"max_scale_ratio", s.max_scale_ratio},
                          {"allow_failed", allow_failed}};
    if (cage_path) {
        report["settings"].erase("cage_extrusion_m");
        report["cage_source_files"] = cage.files;
        report["cage"] = {{"mode", "explicit_mesh"}, {"triangles", cage.mesh.triangles.size()},
                          {"positions", cage.mesh.positions.size()}, {"reversed_texels", r.cage_reversed},
                          {"ray", "from the interpolated cage point toward the low surface point, up to the gap + ray_distance_m"}};
    }
    report["diagnostics_pass"] = r.passed;
    report["summary"] = {{"inside", r.inside}, {"hits", r.hits}, {"misses", r.misses}, {"coverage", r.coverage},
                         {"tiles", r.tiles.size()}, {"maps_published", publish}, {"seconds", r.seconds},
                         {"low_bounds_m", {{"min", vec(r.low_min)}, {"max", vec(r.low_max)}}}};
    report["scale_check"] = {{"high_low_diagonal_ratio", r.scale_ratio}, {"low_diagonal_m", r.low_diagonal_m},
                             {"high_diagonal_m", r.high_diagonal_m}, {"accepted_range", {s.min_scale_ratio, s.max_scale_ratio}},
                             {"passed", true}};
    report["tiles"] = std::move(tiles);
    report["files"] = std::move(written);
    report["map_contract"] = std::move(contract);
    report["bake_contract"] = kBakeContract;
    if (!publish)
        report["notes"] = {"Coverage floor failed: no map was written (allow_failed publishes them, flagged by this report)."};
    return {std::move(report), std::move(files), r.passed};
}

Result run_family(const std::string& operation, const Json& parameters, const std::map<std::string, fs::path>& sources,
                  const fs::path& output_dir) {
    if (operation == "bake.maps") return bake_maps(parameters, sources.at("low"), sources.at("high"), nullptr, output_dir);
    if (operation == "bake.maps_cage")
        return bake_maps(parameters, sources.at("low"), sources.at("high"), &sources.at("cage"), output_dir);
    throw std::invalid_argument("bake.maps family cannot run " + operation);
}

} // namespace

Family bake_maps_family() { return {descriptors(), &run_family}; }

} // namespace uzasset::ops
