// Asset operations over the reference package and the rigid assembly:
//   references.readiness  modeling readiness of <creature>/Concept/reference-package.json (read-only)
//   assembly.measure      per-part placement measurements, side, pivot and source-hash checks (read-only)
//   assembly.apply        the derived assembled copy: assembled.glb and placements.json (sources untouched)
//   assembly.evidence     saved multiview evidence: six orthographic depth PNGs of the head revision, per-part
//                         transforms and source hashes, covered-cut checks and source preservation
//
// These sources are trees, not single files: the manifest references images and its contract under
// <creature>/Concept, and an assembly document references its part GLBs by paths relative to its own folder.
// The descriptors carry the capability "requires_tree_snapshot" and a tree enumerator (references_tree,
// assembly_tree): the job service copies the listed files into the job snapshot and the operation runs there.
//
// Frames: the assembly frame is the Blender authoring frame (metres, +Z up, the creature faces -Y; assembly.hpp).
// Part GLBs are glTF +Y up and are converted on load: (x, y, z)_blender = (x, -z, y)_gltf; assembled.glb is
// written back to glTF by the same proper rotation (gltf_write.hpp, SourceBasis::blender_z_up).
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/cli_support.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/references.hpp"

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
namespace asm_ = uzasset::assembly;
namespace refs = uzasset::references;

constexpr const char* kToolVersion = "0.1.0";
constexpr std::uintmax_t kMaxJsonBytes = 16u << 20;
constexpr const char* kTreeSnapshotNote =
    "this operation requires_tree_snapshot: the files it references must sit in their source tree, which the job "
    "service copies into its snapshot";

std::string utf8(const fs::path& path) { return cli::utf8(path.wstring()); }

fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

std::string read_bounded(const fs::path& path, const char* what) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) throw std::invalid_argument(std::string(what) + " is not a readable file");
    const auto size = fs::file_size(path, ec);
    if (ec || size > kMaxJsonBytes) throw std::invalid_argument(std::string(what) + " exceeds 16 MiB or cannot be sized");
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error(std::string("Cannot open ") + what);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) throw std::runtime_error(std::string("Cannot read ") + what);
    return text;
}

Json file_entry(const fs::path& path, const std::string& bytes) {
    return Json::array({{{"path", utf8(path)}, {"bytes", bytes.size()}, {"sha256", asm_::sha256_hex(bytes)}}});
}

Json header(const char* operation, const fs::path& source, const std::string& bytes) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", kToolVersion},
            {"source_files", file_entry(source, bytes)}};
}

Json vec3(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Json bounds_json(const asm_::Bounds& b) { return {{"min", vec3(b.min)}, {"max", vec3(b.max)}}; }
Json transform_json(const asm_::RigidTransform& t) {
    return {{"translation_m", vec3(t.translation_m)},
            {"rotation_wxyz", Json::array({t.rotation.w, t.rotation.x, t.rotation.y, t.rotation.z})},
            {"uniform_scale", t.uniform_scale}};
}

// ---- references.readiness -----------------------------------------------------------------------------------------

Result references_readiness(const fs::path& manifest_arg, const fs::path& recipe_path) {
    const fs::path manifest = fs::absolute(manifest_arg).lexically_normal();
    if (manifest.filename() != "reference-package.json" || manifest.parent_path().filename() != "Concept")
        throw std::invalid_argument(
            "references.readiness expects the creature's <root>/Concept/reference-package.json; got '" +
            utf8(manifest) + "' (" + kTreeSnapshotNote + ")");
    const fs::path root = manifest.parent_path().parent_path();
    const std::string manifest_bytes = read_bounded(manifest, "manifest");
    const std::string recipe_bytes = read_bounded(recipe_path, "recipe");

    refs::ReadinessOptions options;
    options.required_details = refs::required_details_from_recipe(recipe_bytes);  // throws on a malformed list
    const Json recipe = Json::parse(recipe_bytes, nullptr, false);
    const bool from_recipe = recipe.is_object() && recipe.contains("reference_details") &&
                             recipe.at("reference_details").is_array() && !recipe.at("reference_details").empty();
    const refs::ReadinessReport r = refs::check_manifest(root, "Concept/reference-package.json", options);

    Json issues = Json::array();
    std::map<std::string, std::size_t> by_kind;
    for (const refs::Issue& i : r.issues) {
        const std::string kind(refs::to_string(i.kind));
        ++by_kind[kind];
        issues.push_back({{"kind", kind}, {"item", i.item}, {"message", i.message}});
    }
    Json images = Json::object();
    for (const auto& [label, info] : r.images)
        images[label] = {{"format", info.format}, {"width", info.width}, {"height", info.height}};

    Json report = header("references.readiness", manifest, manifest_bytes);
    report["recipe_source_files"] = file_entry(fs::absolute(recipe_path).lexically_normal(), recipe_bytes);
    report["coordinate_contract"] = {{"paths", "relative to the creature root, confined to <root>/Concept"}};
    report["diagnostics_pass"] = r.ready;
    report["ready"] = r.ready;
    report["creature_root"] = utf8(root);
    report["required_details"] = options.required_details;
    report["required_details_source"] = from_recipe ? "recipe reference_details" : "humanoid default (recipe declares none)";
    report["summary"] = {{"issues", r.issues.size()}, {"issues_by_kind", by_kind}, {"labels", r.labels.size()},
                         {"files_hashed", r.hashes.size()}};
    report["issues"] = std::move(issues);
    report["labels"] = r.labels;
    report["hashes"] = r.hashes;
    report["images"] = std::move(images);
    report["limitations"] = {
        "Modeling readiness of the package files only; not artistic acceptance or owner approval.",
        "Declared runner pieces, the canonical registered at init and recorded hashes live in production.json and "
        "are not checked here; run.py references registers the package.",
        "Images are checked structurally; identical pixels in different encodings are not detected."};
    return {std::move(report), {}, r.ready};
}

// ---- assembly ----------------------------------------------------------------------------------------------------

struct LoadedDerivative {
    fs::path path;
    std::string current_sha256;
    IndexedMesh mesh;  // Blender frame, the part's own source frame
};

struct LoadedPart {
    fs::path path;
    std::string current_sha256;
    IndexedMesh mesh;  // Blender frame, the part's own source frame
    std::vector<std::string> limitations;
    std::optional<LoadedDerivative> derivative;  // the recorded covered-anatomy cut, when the part has one
    // The mesh the assembly shows: the derivative when the part has a cut, else the source.
    const IndexedMesh& shown() const { return derivative ? derivative->mesh : mesh; }
};

struct LoadedAssembly {
    fs::path document_path;
    std::string document_bytes;
    asm_::AssemblyDocument document{""};
    std::vector<LoadedPart> parts;  // assembly order
};

bool within(const fs::path& folder, const fs::path& file) {
    const auto f = folder.lexically_normal().native(), p = file.lexically_normal().native();
    return p.size() > f.size() && _wcsnicmp(p.c_str(), f.c_str(), f.size()) == 0 &&
           (p[f.size()] == L'\\' || p[f.size()] == L'/' || f.back() == L'\\');
}

// A part path is relative to the assembly document's folder and must stay inside it.
fs::path resolve_part(const fs::path& folder, const std::string& id, const std::string& value,
                      const char* field = "source_path") {
    auto refuse = [&](const std::string& why) {
        throw std::invalid_argument("part '" + id + "' " + field + " '" + value + "': " + why);
    };
    std::string s = value;
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.empty() || s.front() == '/') refuse("absolute paths are rejected");
    if (s.find(':') != std::string::npos) refuse("drive letters and stream names (':') are rejected");
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t stop = std::min(s.find('/', start), s.size());
        if (stop - start == 2 && s.compare(start, 2, "..") == 0) refuse("'..' segments are rejected");
        start = stop + 1;
    }
    std::string ext = s.size() >= 4 ? s.substr(s.size() - 4) : "";
    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return char(std::tolower(static_cast<unsigned char>(c))); });
    if (ext != ".glb") refuse("only self-contained .glb parts are accepted");
    const fs::path candidate = (folder / utf8_path(s)).lexically_normal();
    std::error_code ec;
    if (!fs::is_regular_file(candidate, ec))
        refuse(std::string("file not found beside the assembly document; ") + kTreeSnapshotNote);
    const fs::path real = fs::canonical(candidate, ec);
    if (ec || !within(fs::canonical(folder), real)) refuse("resolves outside the assembly document's folder");
    return real;
}

// glTF +Y up to the Blender assembly frame: (x, y, z) -> (x, -z, y), a proper rotation.
IndexedMesh to_blender_frame(IndexedMesh mesh) {
    for (Vec3& p : mesh.positions) p = {p.x, -p.z, p.y};
    return mesh;
}

LoadedAssembly load_assembly(const fs::path& document_arg) {
    LoadedAssembly out;
    out.document_path = fs::absolute(document_arg).lexically_normal();
    out.document_bytes = read_bounded(out.document_path, "assembly document");
    out.document = asm_::AssemblyDocument::from_json(out.document_bytes);
    if (out.document.state().parts.empty()) throw std::invalid_argument("The assembly head revision has no parts");
    const fs::path folder = out.document_path.parent_path();
    for (const asm_::PlacedPart& part : out.document.state().parts) {
        LoadedPart lp;
        lp.path = resolve_part(folder, part.record.id, part.record.source_path);
        lp.current_sha256 = asm_::sha256_file(lp.path);
        MeshSource source = load_mesh_source(lp.path);
        lp.mesh = to_blender_frame(std::move(source.mesh));
        lp.limitations = std::move(source.limitations);
        if (part.cut) {
            LoadedDerivative d;
            d.path = resolve_part(folder, part.record.id, part.cut->derivative_path, "cut.derivative_path");
            d.current_sha256 = asm_::sha256_file(d.path);
            d.mesh = to_blender_frame(load_mesh_source(d.path).mesh);
            lp.derivative = std::move(d);
        }
        out.parts.push_back(std::move(lp));
    }
    return out;
}

struct Checks {
    Json parts = Json::array();
    Json side_findings = Json::array();
    asm_::AssemblyMeasurement measurement;
    std::size_t changed_sources{}, pivot_failures{};
    bool pass{};
};

Checks check_assembly(const LoadedAssembly& a, const Json& p) {
    const auto& state = a.document.state();
    std::map<std::string, IndexedMesh> meshes;
    for (std::size_t i = 0; i < state.parts.size(); ++i) meshes[state.parts[i].record.id] = a.parts[i].mesh;
    Checks c;
    c.measurement = asm_::measure_assembly(state, meshes, a.document.convention(), p.at("side_tolerance_m").get<double>());
    asm_::PivotTolerances tol;
    tol.origin_m = p.at("pivot_origin_m").get<double>();
    tol.axis_deg = p.at("pivot_axis_deg").get<double>();
    tol.front_deg = p.at("pivot_front_deg").get<double>();
    tol.section_centre_m = p.at("pivot_section_centre_m").get<double>();
    for (const auto& f : c.measurement.side_findings)
        c.side_findings.push_back({{"part_id", f.part_id}, {"declared", asm_::to_string(f.declared)},
                                   {"centroid_x_m", f.centroid_x_m}, {"issue", f.issue}});
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const asm_::PlacedPart& part = state.parts[i];
        const asm_::PartMeasurement& m = c.measurement.parts[i];
        const bool unchanged = a.parts[i].current_sha256 == part.record.source_sha256;
        c.changed_sources += !unchanged;
        const asm_::PivotReport pivot = asm_::validate_pivot(part.record, a.parts[i].mesh, tol);
        c.pivot_failures += !pivot.passed;
        Json landmarks = Json::object();
        for (const auto& [name, v] : m.landmarks_world) landmarks[name] = vec3(v);
        Json pivot_json{{"rule", asm_::to_string(pivot.rule)}, {"passed", pivot.passed}, {"failures", pivot.failures},
                        {"notes", pivot.notes}};
        if (pivot.anchor_distance_m) pivot_json["anchor_distance_m"] = *pivot.anchor_distance_m;
        if (pivot.axis_error_deg) pivot_json["axis_error_deg"] = *pivot.axis_error_deg;
        if (pivot.section_centre_m)
            pivot_json["section_centre_m"] = Json::array({pivot.section_centre_m->x, pivot.section_centre_m->y});
        const bool side_flagged = std::any_of(c.measurement.side_findings.begin(), c.measurement.side_findings.end(),
                                              [&](const auto& f) { return f.part_id == part.record.id; });
        c.parts.push_back({{"id", part.record.id}, {"source_path", part.record.source_path},
                           {"resolved_path", utf8(a.parts[i].path)}, {"side", asm_::to_string(part.record.side)},
                           {"slot", asm_::to_string(part.record.slot)},
                           {"attachment", {{"socket", part.record.attachment.socket},
                                           {"parent_part", part.record.attachment.parent_part}}},
                           {"transform", transform_json(part.transform)},
                           {"source_hash", {{"recorded_sha256", part.record.source_sha256},
                                            {"current_sha256", a.parts[i].current_sha256}, {"unchanged", unchanged}}},
                           {"triangles", a.parts[i].mesh.triangles.size()},
                           {"world_bounds_m", bounds_json(m.world_bounds)}, {"height_m", m.height_m},
                           {"dimensions_m", vec3(m.dimensions_m)}, {"surface_centroid_m", vec3(m.surface_centroid_m)},
                           {"landmarks_world_m", std::move(landmarks)}, {"side_flagged", side_flagged},
                           {"pivot", std::move(pivot_json)}, {"source_limitations", a.parts[i].limitations}});
    }
    c.pass = c.changed_sources == 0 && c.pivot_failures == 0 && c.side_findings.empty();
    return c;
}

Json assembly_report(const char* operation, const LoadedAssembly& a, const Checks& c, const Json& p) {
    Json report = header(operation, a.document_path, a.document_bytes);
    report["coordinate_contract"] = {
        {"units", "metres"}, {"basis", "Blender authoring frame: right-handed +Z up, the creature faces -Y"},
        {"part_sources", "glTF +Y up, converted on load by (x, y, z) -> (x, -z, y)"},
        {"side_convention", asm_::to_string(a.document.convention())}};
    report["options"] = p;
    report["assembly"] = {{"name", a.document.name()}, {"head_revision", a.document.head()},
                          {"revisions", a.document.revisions().size()}, {"state_sha256", a.document.state_sha256()},
                          {"document_sha256", a.document.document_sha256()}};
    const auto& o = c.measurement.overall;
    report["diagnostics_pass"] = c.pass;
    report["summary"] = {{"parts", c.parts.size()}, {"overall_bounds_m", bounds_json(o)},
                         {"overall_height_m", asm_::height_m(o)}, {"overall_dimensions_m", vec3(asm_::dimensions_m(o))},
                         {"side_findings", c.side_findings.size()}, {"pivot_failures", c.pivot_failures},
                         {"changed_sources", c.changed_sources}};
    report["parts"] = c.parts;
    report["side_findings"] = c.side_findings;
    report["limitations"] = {
        "Placement measurements only: not the assembled-high checkpoint, a ref_match review or panel approval.",
        "Pivot rules are checked on each part's own source frame, as exported; contact, overlap and coverage between "
        "parts are not evaluated."};
    return report;
}

Result assembly_measure(const Json& p, const fs::path& document) {
    const LoadedAssembly a = load_assembly(document);
    const Checks c = check_assembly(a, p);
    return {assembly_report("assembly.measure", a, c, p), {}, c.pass};
}

Result assembly_apply(const Json& p, const fs::path& document, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("assembly.apply requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const LoadedAssembly a = load_assembly(document);
    const auto& state = a.document.state();
    for (std::size_t i = 0; i < state.parts.size(); ++i)
        if (a.parts[i].current_sha256 != state.parts[i].record.source_sha256 ||
            (a.parts[i].derivative && a.parts[i].derivative->current_sha256 != state.parts[i].cut->derivative_sha256))
            throw std::invalid_argument("part '" + state.parts[i].record.id +
                                        "' source or cut derivative changed since it was recorded; the assembly no "
                                        "longer describes it");
    const Checks c = check_assembly(a, p);

    // One material domain per part, in assembly order; UVs kept only when every part has them.
    const bool all_uv = std::all_of(a.parts.begin(), a.parts.end(), [](const LoadedPart& lp) { return lp.shown().corner_uv.has_value(); });
    IndexedMesh combined;
    if (all_uv) combined.corner_uv.emplace();
    std::vector<std::string> names;
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const IndexedMesh placed = asm_::apply(state.parts[i].transform, a.parts[i].shown());
        const auto base = static_cast<std::uint32_t>(combined.positions.size());
        const auto first_triangle = static_cast<std::uint32_t>(combined.triangles.size());
        combined.positions.insert(combined.positions.end(), placed.positions.begin(), placed.positions.end());
        for (std::size_t t = 0; t < placed.triangles.size(); ++t) {
            const auto& tri = placed.triangles[t];
            combined.triangles.push_back({tri[0] + base, tri[1] + base, tri[2] + base});
            combined.material_domain.push_back(static_cast<std::uint32_t>(i));
            combined.source_triangle.push_back(first_triangle + static_cast<std::uint32_t>(t));
            if (all_uv) combined.corner_uv->push_back((*placed.corner_uv)[t]);
        }
        names.push_back(state.parts[i].record.id);
    }
    // The writer writes v_file = 1 - v; our UVs are in the UDIM convention already (load_mesh_source).
    GlbWriteOptions options;
    options.basis = SourceBasis::blender_z_up;
    options.material_names = names;
    options.mesh_name = a.document.name().empty() ? "assembly" : a.document.name();
    options.reload = [](const fs::path& path) { return load_gltf(path).mesh; };

    fs::create_directories(out);
    const GlbWriteResult glb = write_glb(combined, out / "assembled.glb", options);

    Json placements = Json::array();
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const asm_::PlacedPart& part = state.parts[i];
        placements.push_back({{"id", part.record.id}, {"material_domain", i}, {"source_path", part.record.source_path},
                              {"source_sha256", part.record.source_sha256}, {"side", asm_::to_string(part.record.side)},
                              {"slot", asm_::to_string(part.record.slot)}, {"transform", transform_json(part.transform)},
                              {"world_bounds_m", bounds_json(c.measurement.parts[i].world_bounds)}});
        if (part.cut)
            placements.back()["cut"] = {{"derivative_path", part.cut->derivative_path},
                                        {"derivative_sha256", part.cut->derivative_sha256}, {"rule", part.cut->rule},
                                        {"covered_by", part.cut->covered_by}};
    }
    const Json placements_doc{{"schema", "uzasset.placements"}, {"version", 1},
                              {"assembly", {{"name", a.document.name()}, {"head_revision", a.document.head()},
                                            {"state_sha256", a.document.state_sha256()},
                                            {"document_sha256", a.document.document_sha256()}}},
                              {"frame", "Blender authoring frame, metres, +Z up, faces -Y; assembled.glb is glTF +Y up"},
                              {"parts", std::move(placements)}};
    cli::publish_report(out / "placements.json", placements_doc.dump(2, ' ', true) + '\n');

    // Sources untouched: rehash every part after writing.
    std::size_t changed_after = 0;
    Json after = Json::array();
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const std::string now = asm_::sha256_file(a.parts[i].path);
        changed_after += now != state.parts[i].record.source_sha256;
        after.push_back({{"id", state.parts[i].record.id}, {"sha256", now},
                         {"unchanged", now == state.parts[i].record.source_sha256}});
    }

    Json report = assembly_report("assembly.apply", a, c, p);
    report["assembled"] = {{"file", "assembled.glb"}, {"bytes", glb.bytes}, {"triangles", combined.triangles.size()},
                           {"material_domains", glb.layout.primitive_domains.size()}, {"material_names", names},
                           {"uv", all_uv ? "TEXCOORD_0 kept from every part" : "omitted: not every part has TEXCOORD_0"},
                           {"round_trip_verified", glb.round_trip && glb.round_trip->ok},
                           {"sha256", asm_::sha256_file(out / "assembled.glb")}};
    report["sources_after_write"] = std::move(after);
    report["files"] = Json::array({"assembled.glb", "placements.json"});
    const bool pass = c.pass && changed_after == 0;
    report["diagnostics_pass"] = pass;
    report["notes"] = {"A derived copy: part sources are read only and rehashed after writing; normals are not written."};
    return {std::move(report), {out / "assembled.glb", out / "placements.json"}, pass};
}

// ---- assembly.evidence ---------------------------------------------------------------------------------------------

Json cut_report(const asm_::PlacedPart& part, const LoadedPart& lp) {
    const asm_::CutCheck check = asm_::check_cut(lp.mesh, lp.derivative->mesh);
    const bool hash_ok = lp.derivative->current_sha256 == part.cut->derivative_sha256;
    const bool separate = lp.derivative->current_sha256 != lp.current_sha256;
    Json failures = check.failures;
    if (!hash_ok) failures.push_back("the derivative changed since the cut was recorded (SHA-256 differs)");
    if (!separate) failures.push_back("the derivative has the same bytes as the source");
    return {{"derivative_path", part.cut->derivative_path}, {"resolved_path", utf8(lp.derivative->path)},
            {"recorded_sha256", part.cut->derivative_sha256}, {"current_sha256", lp.derivative->current_sha256},
            {"rule", part.cut->rule}, {"covered_by", part.cut->covered_by},
            {"source_triangles", check.source_triangles}, {"derivative_triangles", check.derivative_triangles},
            {"removed_triangles", check.removed_triangles}, {"foreign_triangles", check.foreign_triangles},
            {"deletion_only", check.passed}, {"failures", std::move(failures)},
            {"passed", check.passed && hash_ok && separate}};
}

Result assembly_evidence(const Json& p, const fs::path& document, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument("assembly.evidence requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const LoadedAssembly a = load_assembly(document);
    const auto& state = a.document.state();
    const Checks c = check_assembly(a, p);

    std::vector<IndexedMesh> placed;
    for (std::size_t i = 0; i < state.parts.size(); ++i)
        placed.push_back(asm_::apply(state.parts[i].transform, a.parts[i].shown()));
    asm_::Bounds frame{{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::infinity()},
                       {-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                        -std::numeric_limits<double>::infinity()}};
    for (const IndexedMesh& m : placed) {
        if (m.positions.empty()) continue;
        const asm_::Bounds b = asm_::bounds(m);
        frame.min = {std::min(frame.min.x, b.min.x), std::min(frame.min.y, b.min.y), std::min(frame.min.z, b.min.z)};
        frame.max = {std::max(frame.max.x, b.max.x), std::max(frame.max.y, b.max.y), std::max(frame.max.z, b.max.z)};
    }
    asm_::RasterOptions options;
    options.size_px = p.at("size_px").get<std::uint32_t>();
    options.margin = p.at("margin").get<double>();

    std::size_t cut_failures = 0;
    Json parts = Json::array();
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const asm_::PlacedPart& part = state.parts[i];
        Json entry{{"id", part.record.id}, {"index", i}, {"side", asm_::to_string(part.record.side)},
                   {"slot", asm_::to_string(part.record.slot)}, {"transform", transform_json(part.transform)},
                   {"source_path", part.record.source_path}, {"resolved_path", utf8(a.parts[i].path)},
                   {"source_sha256", {{"recorded", part.record.source_sha256}, {"current", a.parts[i].current_sha256},
                                      {"unchanged", a.parts[i].current_sha256 == part.record.source_sha256}}},
                   {"shown", part.cut ? "cut derivative" : "source"},
                   {"triangles_shown", a.parts[i].shown().triangles.size()}};
        if (part.cut) {
            entry["cut"] = cut_report(part, a.parts[i]);
            cut_failures += !entry["cut"]["passed"].get<bool>();
        }
        parts.push_back(std::move(entry));
    }

    fs::create_directories(out);
    Json views = Json::array();
    std::vector<fs::path> files;
    for (const asm_::EvidenceView view : asm_::kEvidenceViews) {
        const asm_::ViewRaster r = asm_::rasterize_view(placed, view, a.document.convention(), frame, options);
        const std::string png = asm_::encode_depth_png(r);
        const std::string name = std::string(asm_::to_string(view)) + ".png";
        cli::publish_report(out / name, png);
        files.push_back(out / name);
        const asm_::ViewBasis basis = asm_::view_basis(view, a.document.convention());
        Json visible = Json::object();
        for (std::size_t i = 0; i < state.parts.size(); ++i) visible[state.parts[i].record.id] = r.part_pixels[i];
        views.push_back({{"view", asm_::to_string(view)}, {"file", name}, {"bytes", png.size()},
                         {"sha256", asm_::sha256_hex(png)}, {"size_px", r.size_px}, {"pixel_size_m", r.pixel_size_m},
                         {"camera", {{"forward", vec3(basis.forward)}, {"right", vec3(basis.right)}, {"up", vec3(basis.up)}}},
                         {"covered_pixels", r.covered_pixels}, {"visible_pixels_by_part", std::move(visible)}});
    }

    // Source preservation: every independent source (and recorded derivative) rehashed after writing.
    std::size_t changed_after = 0;
    Json after = Json::array();
    for (std::size_t i = 0; i < state.parts.size(); ++i) {
        const std::string now = asm_::sha256_file(a.parts[i].path);
        const bool unchanged = now == state.parts[i].record.source_sha256;
        changed_after += !unchanged;
        Json e{{"id", state.parts[i].record.id}, {"source_sha256", now}, {"unchanged", unchanged}};
        if (a.parts[i].derivative) {
            const std::string d = asm_::sha256_file(a.parts[i].derivative->path);
            e["derivative_sha256"] = d;
            e["derivative_unchanged"] = d == state.parts[i].cut->derivative_sha256;
        }
        after.push_back(std::move(e));
    }

    Json report = assembly_report("assembly.evidence", a, c, p);
    report["frame"] = {{"bounds_m", bounds_json(frame)},
                       {"sphere_centre_m", vec3(Vec3{(frame.min.x + frame.max.x) / 2, (frame.min.y + frame.max.y) / 2,
                                                           (frame.min.z + frame.max.z) / 2})},
                       {"projection", "orthographic, one shared bounding sphere: equal metres per pixel in every view"},
                       {"depth_encoding", "16-bit grey; 0 background, 1 farthest (+radius) .. 65535 nearest (-radius)"}};
    report["evidence_parts"] = std::move(parts);
    report["views"] = std::move(views);
    report["sources_after_write"] = std::move(after);
    report["summary"]["cut_failures"] = cut_failures;
    report["summary"]["changed_sources_after_write"] = changed_after;
    const bool pass = c.pass && cut_failures == 0 && changed_after == 0;
    report["diagnostics_pass"] = pass;
    report["limitations"].push_back(
        "Silhouette and depth only: no shading, materials or ref_match lighting; reviewers judge these images with "
        "the reference, and acceptance is recorded by the runner, not here.");
    report["files"] = Json::array();
    for (const fs::path& f : files) report["files"].push_back(utf8(f.filename()));
    return {std::move(report), files, pass};
}

std::vector<Parameter> assembly_parameters() {
    const asm_::PivotTolerances tol;
    return {number_parameter("side_tolerance_m", "--side-tolerance", 0.0, 10.0, 0.005,
                             "Midline tolerance of the left/right/pair side check in metres"),
            number_parameter("pivot_origin_m", "--pivot-origin", 0.0, 10.0, tol.origin_m,
                             "Pivot anchor landmark distance from the origin in metres"),
            number_parameter("pivot_axis_deg", "--pivot-axis", 0.0, 180.0, tol.axis_deg,
                             "Hand item axis tolerance against +Z in degrees"),
            number_parameter("pivot_front_deg", "--pivot-front", 0.0, 180.0, tol.front_deg,
                             "Hand item front tolerance against -Y in degrees"),
            number_parameter("pivot_section_centre_m", "--pivot-section", 0.0, 10.0, tol.section_centre_m,
                             "Centre of the z = 0 section against the item axis in metres")};
}

// ---- tree enumerators (job snapshots) -----------------------------------------------------------------------------

std::vector<std::string> segments(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t stop = std::min(text.find('/', start), text.size());
        out.push_back(text.substr(start, stop - start));
        start = stop + 1;
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, std::size_t first, std::size_t last) {
    std::string out;
    for (std::size_t i = first; i < last; ++i) out += (out.empty() ? "" : "/") + parts[i];
    return out;
}

// A reference as the operation opens it: '\' read as '/', empty and '.' segments dropped (lexically_normal).
// Absolute paths, drive or stream names and '..' leave the tree.
std::string tree_relative(const std::string& value, const std::string& what) {
    std::string s = value;
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.empty() || s.front() == '/' || s.find(':') != std::string::npos || s.find('\0') != std::string::npos)
        throw SourceTreeEscape(what + " '" + value + "' is absolute, empty or names a drive or stream");
    std::vector<std::string> kept;
    for (const std::string& part : segments(s)) {
        if (part == "..") throw SourceTreeEscape(what + " '" + value + "' has a '..' segment");
        if (!part.empty() && part != ".") kept.push_back(part);
    }
    if (kept.empty()) throw SourceTreeEscape(what + " '" + value + "' names no file");
    return join(kept, 0, kept.size());
}

// references.readiness: the tree is the creature root (the manifest's grandparent); every file the readiness check
// opens is a path inside <root>/Concept, listed as the check resolves it.
std::optional<SourceTree> references_tree(const std::string& source, const std::string& input, const std::string& text) {
    if (source != "manifest") return std::nullopt;
    const std::vector<std::string> parts = segments(input);
    if (parts.size() < 2 || parts[parts.size() - 2] != "Concept" || parts.back() != "reference-package.json")
        throw std::invalid_argument("references.readiness expects the creature's <root>/Concept/reference-package.json; "
                                    "got '" + input + "'");
    const refs::ReferencePackage package = refs::load_package(text).value;
    std::vector<std::pair<std::string, std::string>> named;  // label, path as written
    if (package.canonical) named.emplace_back("canonical", *package.canonical);
    for (const auto& [name, path] : package.equipped) named.emplace_back("equipped:" + name, path);
    for (const auto& [name, path] : package.anatomy) named.emplace_back("anatomy:" + name, path);
    for (const auto& [name, path] : package.details) named.emplace_back("details:" + name, path);
    for (const auto& piece : package.pieces) {
        if (piece.image) named.emplace_back("piece:" + piece.id, *piece.image);
        for (const auto& [name, path] : piece.views) named.emplace_back("piece:" + piece.id + ":" + name, path);
    }
    if (package.contract) named.emplace_back("contract", *package.contract);
    for (const auto& p : package.provenance) {
        if (p.record) named.emplace_back("provenance:" + p.path + ":record", *p.record);
        for (const auto& path : p.inputs) named.emplace_back("provenance:" + p.path + ":input", path);
    }
    SourceTree tree{join(parts, 0, parts.size() - 2), {}};
    for (const auto& [label, path] : named) {
        std::string relative = tree_relative(path, label);
        if (relative.rfind("Concept/", 0) != 0) throw SourceTreeEscape(label + " '" + path + "' is outside <root>/Concept");
        tree.files.push_back(std::move(relative));
    }
    return tree;
}

// assembly.measure / assembly.apply: the tree is the assembly document's folder; the head revision's parts are the
// .glb files the operation loads.
std::optional<SourceTree> assembly_tree(const std::string& source, const std::string& input, const std::string& text) {
    if (source != "assembly") return std::nullopt;
    const asm_::AssemblyDocument document = asm_::AssemblyDocument::from_json(text);
    const std::vector<std::string> parts = segments(input);
    SourceTree tree{join(parts, 0, parts.size() - 1), {}};
    for (const asm_::PlacedPart& part : document.state().parts) {
        std::string relative = tree_relative(part.record.source_path, "part '" + part.record.id + "' source_path");
        std::string ext = relative.size() >= 4 ? relative.substr(relative.size() - 4) : "";
        std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return char(std::tolower(static_cast<unsigned char>(c))); });
        if (ext != ".glb")
            throw std::invalid_argument("part '" + part.record.id + "' source_path: only self-contained .glb parts are accepted");
        tree.files.push_back(std::move(relative));
        if (part.cut) {
            std::string derivative = tree_relative(part.cut->derivative_path, "part '" + part.record.id + "' cut.derivative_path");
            tree.files.push_back(std::move(derivative));
        }
    }
    return tree;
}

std::vector<Parameter> evidence_parameters() {
    std::vector<Parameter> out = assembly_parameters();
    out.push_back(integer_parameter("size_px", "--size", 16, 8192, 512, "Side of each square evidence image in pixels"));
    out.push_back(number_parameter("margin", "--margin", 0.0, 1.0, 0.05,
                                   "Margin around the bounding sphere as a fraction of its diameter, on each side"));
    return out;
}

std::vector<Descriptor> descriptors() {
    std::vector<Descriptor> out{
        {"references.readiness", 1, {"manifest", "recipe"}, {},
         {"references", "diagnostic", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, false,
         "Modeling readiness of <creature>/Concept/reference-package.json against the recipe's reference_details",
         {"json", "json"}, &references_tree},
        {"assembly.measure", 1, {"assembly"}, assembly_parameters(),
         {"assembly", "diagnostic", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, false,
         "Rigid assembly measurements: per-part bounds and landmarks, side, pivot and source-hash checks", {"json"},
         &assembly_tree},
        {"assembly.apply", 1, {"assembly"}, assembly_parameters(),
         {"assembly", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
         "Derived assembled copy: assembled.glb (one material domain per part) and placements.json", {"json"},
         &assembly_tree},
        {"assembly.evidence", 1, {"assembly"}, evidence_parameters(),
         {"assembly", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
         "Saved multiview evidence: six orthographic depth PNGs, transforms, source hashes and covered-cut checks",
         {"json"}, &assembly_tree},
    };
    return out;
}

Result run_family(const std::string& operation, const Json& parameters, const std::map<std::string, fs::path>& sources,
                  const fs::path& output_dir) {
    if (operation == "references.readiness") return references_readiness(sources.at("manifest"), sources.at("recipe"));
    if (operation == "assembly.measure") return assembly_measure(parameters, sources.at("assembly"));
    if (operation == "assembly.apply") return assembly_apply(parameters, sources.at("assembly"), output_dir);
    if (operation == "assembly.evidence") return assembly_evidence(parameters, sources.at("assembly"), output_dir);
    throw std::invalid_argument("assets family has no operation " + operation);
}

} // namespace

Family assets_family() { return {descriptors(), &run_family}; }

} // namespace uzasset::ops
