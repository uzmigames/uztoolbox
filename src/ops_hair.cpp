// Hair operation family: strand atlas, hair cards against a body, card LOD, textured card delivery and cards in motion
// (phase24 through the shared dispatcher).
// Realistic hair is authored as strand curves and delivered as cards with a strand atlas; it is never generated as
// a fused high. Every operation writes only into its new output directory.
#include "uzasset/operation_families.hpp"

#include "uzasset/assembly.hpp"
#include "uzasset/cli_support.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_skin_import.hpp"
#include "uzasset/gltf_write.hpp"
#include "uzasset/hair.hpp"
#include "uzasset/hair_atlas.hpp"
#include "uzasset/rig.hpp"
#include "uzasset/rom.hpp"

#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr double kUnbounded = std::numeric_limits<double>::infinity();
constexpr std::uint64_t kMaxCurvesBytes = 64ull << 20;  // the job service input limit
constexpr std::uint64_t kMaxSlotsBytes = 4ull << 20;
constexpr std::uint64_t kMaxRigBytes = 64ull << 20;  // skeleton, weights and poses documents
constexpr const char* kToolVersion = "0.1.0";

// A JSON source read once, bounded; the hash covers exactly the bytes that are parsed.
struct JsonSource {
    std::string text;
    Json files = Json::array();
};

JsonSource read_json_source(const fs::path& path, std::uint64_t limit, const char* what) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) throw std::runtime_error(std::string("Cannot read the ") + what + " source");
    if (size == 0 || size > limit)
        throw std::invalid_argument(std::string("The ") + what + " source must be 1 byte to " + std::to_string(limit) + " bytes");
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error(std::string("Cannot open the ") + what + " source");
    JsonSource out;
    out.text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (out.text.size() != size) throw std::runtime_error(std::string("The ") + what + " source changed while it was read");
    out.files.push_back({{"path", cli::utf8(fs::absolute(path).wstring())}, {"bytes", out.text.size()},
                         {"sha256", assembly::sha256_hex(out.text)}});
    return out;
}

Json base_report(const std::string& operation, Json source_files, Json contract, Json limitations) {
    return {{"schema_version", 1}, {"operation", operation}, {"operation_version", 1}, {"tool_version", kToolVersion},
            {"source_files", std::move(source_files)}, {"coordinate_contract", std::move(contract)},
            {"limitations", std::move(limitations)}};
}

void begin_outputs(const std::string& operation, const fs::path& out) {
    if (out.empty()) throw std::invalid_argument(operation + " requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    fs::create_directories(out);
}

std::string with_newline(std::string text) {
    if (text.empty() || text.back() != '\n') text.push_back('\n');
    return text;
}

template <class T> T as(const Json& p, const char* name) { return p.at(name).get<T>(); }

// ---- hair.atlas ----

StrandAtlasOptions atlas_options(const Json& p) {
    StrandAtlasOptions o;
    o.seed = as<std::uint64_t>(p, "seed");
    o.width = as<std::uint32_t>(p, "width");
    o.height = as<std::uint32_t>(p, "height");
    o.slots = as<std::uint32_t>(p, "slots");
    o.columns = as<std::uint32_t>(p, "columns");
    o.padding_px = as<std::uint32_t>(p, "padding_px");
    o.strands_per_slot = as<std::uint32_t>(p, "strands_per_slot");
    o.points_per_strand = as<std::uint32_t>(p, "points_per_strand");
    o.root_width_px = as<double>(p, "root_width_px");
    o.tip_width_fraction = as<double>(p, "tip_width_fraction");
    o.spread = as<double>(p, "spread");
    o.root_stagger = as<double>(p, "root_stagger");
    o.tip_stop = as<double>(p, "tip_stop");
    o.clump_narrowing = as<double>(p, "clump_narrowing");
    o.drift = as<double>(p, "drift");
    o.wave = as<double>(p, "wave");
    o.root_fade = as<double>(p, "root_fade");
    o.tone_jitter = as<double>(p, "tone_jitter");
    o.dilation_px = as<std::uint32_t>(p, "dilation_px");
    return o;
}

Result hair_atlas(const Json& p, const fs::path& out) {
    const StrandAtlasOptions o = atlas_options(p);
    const int bit_depth = as<int>(p, "bit_depth");
    if (bit_depth != 8 && bit_depth != 16) throw std::invalid_argument("bit_depth must be 8 or 16");

    const StrandAtlasPlan plan = plan_strand_atlas(o);
    const StrandAtlasImage image = rasterize_strand_atlas(plan);
    const StrandAtlasDiagnostics d = diagnose_strand_atlas(plan, image);

    begin_outputs("hair.atlas", out);
    std::vector<fs::path> files = write_strand_atlas_png(image, out / "Hair", bit_depth);
    files.push_back(out / "slots.json");
    cli::publish_report(files.back(), with_newline(strand_atlas_slots_to_json(plan)));

    Json written = Json::array();
    for (const fs::path& f : files) written.push_back(cli::utf8(f.filename().wstring()));
    const bool pass = d.transparent_slots.empty() && d.bleeding_slots.empty();
    Json report = base_report("hair.atlas", Json::array(),
        {{"image", "pixels, x right, y down, row 0 at the top of the PNG"}, {"uv", "u = x / width, v = 1 - y / height"},
         {"slots", "root edge at the top of each slot (root_v), tip edge at the bottom (tip_v)"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Procedural strand bundles with a grey root-to-tip ramp; colour comes from painting the cards.",
                     "Maps are straight (not premultiplied) and written without colour-space chunks."}));
    report["options"] = p;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"slots", plan.slots.size()}, {"strands", plan.strands.size()}, {"coverage", d.coverage},
                         {"padding_texels", d.padding_texels}, {"transparent_slots", d.transparent_slots},
                         {"bleeding_slots", d.bleeding_slots}};
    report["diagnostics"] = Json::parse(strand_atlas_diagnostics_to_json(d));
    report["files"] = std::move(written);
    return {std::move(report), std::move(files), pass};
}

// ---- hair.cards ----

// Diagnostic options of hair.cards and hair.cards_glb. support_domain >= 0 declares the support surface (scalp, mane
// crest, tail dock) as the body triangles of that material domain; -1 uses the whole body.
std::vector<std::uint8_t> support_region(const Json& p, const IndexedMesh& body) {
    std::vector<std::uint8_t> region;
    const auto domain = as<std::int64_t>(p, "support_domain");
    if (domain < 0) return region;
    std::size_t selected = 0;
    region.resize(body.triangles.size());
    for (std::size_t t = 0; t < body.triangles.size(); ++t) {
        region[t] = body.material_domain.at(t) == static_cast<std::uint64_t>(domain) ? 1 : 0;
        selected += region[t];
    }
    if (selected == 0) throw std::invalid_argument("support_domain " + std::to_string(domain) + " selects no body triangle");
    return region;
}

HairDiagnosticOptions diagnostic_options(const Json& p, const IndexedMesh& body) {
    HairDiagnosticOptions d;
    d.root_tolerance_m = as<double>(p, "root_tolerance_m");
    d.root_segments_exempt = as<std::uint32_t>(p, "root_segments_exempt");
    d.coverage_radius_m = as<double>(p, "coverage_radius_m");
    d.max_turn_deg = as<double>(p, "max_turn_deg");
    d.support_region = support_region(p, body);
    return d;
}

Json support_summary(const Json& p, const HairDiagnostics& d) {
    return {{"support_domain", p.at("support_domain")}, {"support_triangles", d.support_triangles},
            {"support_area_m2", d.support_area_m2}, {"covered_area_m2", d.covered_area_m2}, {"coverage", d.coverage},
            {"coverage_radius_m", d.coverage_radius_m}};
}

std::vector<AtlasSlot> slots_from_json(const std::string& text) {
    Json j;
    try {
        j = Json::parse(text);
    } catch (const Json::parse_error& e) {
        throw std::invalid_argument(std::string("slots is not JSON: ") + e.what());
    }
    if (!j.is_object() || j.value("schema", std::string{}) != "uzasset.hair_atlas/1" || !j.contains("slots") ||
        !j.at("slots").is_array() || j.at("slots").empty())
        throw std::invalid_argument("slots must be a uzasset.hair_atlas/1 document with at least one slot");
    std::vector<AtlasSlot> out;
    for (const Json& s : j.at("slots")) {
        if (!s.is_object() || s.value("id", Json()) != out.size())
            throw std::invalid_argument("slots entries must be objects with consecutive ids from 0");
        auto value = [&](const char* name) {
            if (!s.contains(name) || !s.at(name).is_number()) throw std::invalid_argument(std::string("slot field ") + name + " must be a number");
            const double v = s.at(name).get<double>();
            if (!std::isfinite(v) || v < 0.0 || v > 1.0) throw std::invalid_argument(std::string("slot field ") + name + " must be in [0, 1]");
            return v;
        };
        out.push_back({value("u_min"), value("u_max"), value("root_v"), value("tip_v")});
    }
    return out;
}

Result hair_cards(const Json& p, const fs::path& curves_path, const fs::path& body_path, const fs::path& slots_path,
                  const fs::path& out) {
    const JsonSource curves_file = read_json_source(curves_path, kMaxCurvesBytes, "curves");
    const JsonSource slots_file = read_json_source(slots_path, kMaxSlotsBytes, "slots");
    HairCurveSet curves = hair_curves_from_json(curves_file.text);
    const std::size_t curve_slots = curves.atlas_slots.size();
    curves.atlas_slots = slots_from_json(slots_file.text);
    for (const HairStrand& s : curves.strands)
        if (s.slot >= 0 && static_cast<std::size_t>(s.slot) >= curves.atlas_slots.size())
            throw std::invalid_argument("A strand names slot " + std::to_string(s.slot) + " beyond the atlas slots");
    const MeshSource body = load_mesh_source(body_path);

    HairCardOptions o;
    o.seed = as<std::uint64_t>(p, "seed");
    o.segments = as<std::uint32_t>(p, "segments");
    o.width_jitter = as<double>(p, "width_jitter");
    const HairDiagnosticOptions dopt = diagnostic_options(p, body.mesh);
    const HairCards cards = build_hair_cards(curves, o, &body.mesh);
    const HairDiagnostics d = diagnose_hair_cards(cards, body.mesh, dopt);

    begin_outputs("hair.cards", out);
    GlbWriteOptions w;
    w.normals = NormalMode::provided;
    w.corner_normals = hair_card_corner_normals(cards.mesh);
    w.material_names = {"hair"};
    w.mesh_name = "hair_cards";
    w.reload = [](const fs::path& path) { return load_gltf(path).mesh; };
    const GlbWriteResult glb = write_glb(cards.mesh, out / "cards.glb", w);

    const std::size_t reversed = d.reversed_cards.size();
    const bool pass = d.rig_ready;
    Json report = base_report("hair.cards", curves_file.files,
        {{"units", "metres"}, {"basis", "glTF right-handed Y-up (curves and body in the same space)"},
         {"uv", "card UVs inside the atlas slots; written as glTF TEXCOORD_0 (v_file = 1 - v)"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Crossings are tested against the body triangles only; cards are not tested against each other.",
                     "The atlas slots of the slots source replace the atlas_slots of the curves document."}));
    for (const auto& limitation : body.limitations) report["limitations"].push_back(limitation);
    report["body_source_files"] = body.files;
    report["slots_source_files"] = slots_file.files;
    report["options"] = p;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"strands", curves.strands.size()}, {"cards", cards.cards.size()},
                         {"triangles", cards.mesh.triangles.size()}, {"atlas_slots", curves.atlas_slots.size()},
                         {"curve_atlas_slots", curve_slots}, {"total_crossings", d.total_crossings},
                         {"reversed_cards", reversed}, {"detached_cards", d.detached_cards.size()},
                         {"max_root_distance_m", d.max_root_distance_m}, {"root_tolerance_m", d.root_tolerance_m},
                         {"tangent_discontinuous_cards", d.tangent_discontinuous_cards.size()},
                         {"rig_ready", d.rig_ready}, {"rig_ready_blockers", d.rig_ready_blockers}};
    report["support"] = support_summary(p, d);
    report["diagnostics"] = Json::parse(hair_diagnostics_to_json(d));
    Json records = Json::array();
    for (const HairCardRecord& r : cards.cards)
        records.push_back({{"group", r.group}, {"root", {r.root.x, r.root.y, r.root.z}}, {"length_m", r.length_m},
                           {"strand_length_m", r.strand_length_m}, {"slot", r.slot}, {"width_scale", r.width_scale},
                           {"first_triangle", r.first_triangle}, {"triangle_count", r.triangle_count}});
    report["cards"] = std::move(records);
    report["glb"] = {{"file", "cards.glb"}, {"bytes", glb.bytes}, {"vertices", glb.layout.vertex_count},
                     {"material", "hair"}, {"round_trip_ok", glb.round_trip && glb.round_trip->ok}};
    report["files"] = Json::array({"cards.glb"});
    return {std::move(report), {glb.output}, pass};
}

// ---- hair.cards_glb ----

std::string file_sha256(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot reopen a source to confirm it is unchanged");
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return assembly::sha256_hex(bytes);
}

// The atlas of hair.atlas and the cards of hair.cards on its slots, delivered as one textured GLB: a double-sided MASK
// material whose base colour is the straight RGBA atlas (colour with its dilation, opacity in alpha).
Result hair_cards_glb(const Json& p, const fs::path& curves_path, const fs::path& body_path, const fs::path& out) {
    const HairDeliveryFormat& contract = require_hair_delivery_format("cards_glb");
    const JsonSource curves_file = read_json_source(curves_path, kMaxCurvesBytes, "curves");
    HairCurveSet curves = hair_curves_from_json(curves_file.text);
    const std::size_t curve_slots = curves.atlas_slots.size();
    const StrandAtlasPlan plan = plan_strand_atlas(atlas_options(p));
    curves.atlas_slots = strand_atlas_uv_slots(plan);
    for (const HairStrand& s : curves.strands)
        if (s.slot >= 0 && static_cast<std::size_t>(s.slot) >= curves.atlas_slots.size())
            throw std::invalid_argument("A strand names slot " + std::to_string(s.slot) + " beyond the atlas slots");
    const MeshSource body = load_mesh_source(body_path);

    HairCardOptions o;
    o.seed = as<std::uint64_t>(p, "card_seed");
    o.segments = as<std::uint32_t>(p, "segments");
    o.width_jitter = as<double>(p, "width_jitter");
    const HairDiagnosticOptions dopt = diagnostic_options(p, body.mesh);
    HairCardGlbOptions gopt;
    gopt.alpha_cutoff = as<double>(p, "alpha_cutoff");
    const HairCards cards = build_hair_cards(curves, o, &body.mesh);
    const HairDiagnostics d = diagnose_hair_cards(cards, body.mesh, dopt);
    const StrandAtlasImage image = rasterize_strand_atlas(plan);
    const StrandAtlasDiagnostics ad = diagnose_strand_atlas(plan, image);
    HairCardAlphaOptions alpha_options;
    alpha_options.opaque_threshold = gopt.alpha_cutoff; // the opaque fraction is what survives the MASK cutoff
    const HairCardAlphaDiagnostics card_alpha = diagnose_card_alpha(cards, plan, image, alpha_options);
    std::string png = encode_strand_atlas_rgba_png(image);
    const std::string png_sha = assembly::sha256_hex(png);

    GlbWriteOptions w = hair_card_glb_options(cards, plan, png, gopt);
    w.reload = [](const fs::path& path) { return load_gltf(path).mesh; };
    const std::vector<GlbMaterial> expected = w.materials;
    w.reload_materials = [expected](const fs::path& path) { return verify_textured_glb(path, expected); };

    begin_outputs("hair.cards_glb", out);
    const fs::path png_path = out / "Hair_BaseColorAlpha.png";
    cli::publish_report(png_path, png);
    const GlbWriteResult glb = write_glb(cards.mesh, out / "hair_cards.glb", w);
    const MaterialVerificationReport& v = *glb.material_verification;
    const bool image_bound = v.bindings.size() == 1 && v.bindings[0].role == "base_color" && v.bindings[0].image_sha256 == png_sha;
    const bool preserved = file_sha256(curves_path) == curves_file.files.at(0).at("sha256").get<std::string>() &&
                           file_sha256(body_path) == body.files.at(0).at("sha256").get<std::string>();

    const std::size_t reversed = d.reversed_cards.size();
    const bool cards_pass = d.rig_ready;
    const bool atlas_pass = ad.transparent_slots.empty() && ad.bleeding_slots.empty() && card_alpha.empty_cards.empty() &&
                            card_alpha.padding_cards.empty();
    const bool delivered = v.ok && image_bound && preserved && glb.round_trip && glb.round_trip->ok;
    Json report = base_report("hair.cards_glb", curves_file.files,
        {{"units", "metres"}, {"basis", "glTF right-handed Y-up (curves and body in the same space)"},
         {"uv", "card UVs inside the atlas slots, root at root_v (top of the slot); glTF TEXCOORD_0 v_file = 1 - v"},
         {"tangents", "MikkTSpace from the bottom-left source UVs, bitangent toward +V (root direction)"},
         {"texture", "Hair_BaseColorAlpha.png: straight (not premultiplied) 8-bit RGBA, sRGB colour, alpha = opacity"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Procedural strand bundles with a grey root-to-tip ramp; colour comes from painting the cards.",
                     "Crossings are tested against the body triangles only; cards are not tested against each other.",
                     "One MASK material: no BLEND sorting, groom, skinning or motion; the engine view is not checked here."}));
    for (const auto& limitation : body.limitations) report["limitations"].push_back(limitation);
    report["body_source_files"] = body.files;
    report["options"] = p;
    report["sources_preserved"] = preserved;
    const bool pass = cards_pass && atlas_pass && delivered;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"strands", curves.strands.size()}, {"cards", cards.cards.size()},
                         {"triangles", cards.mesh.triangles.size()}, {"atlas_slots", plan.slots.size()},
                         {"curve_atlas_slots", curve_slots}, {"total_crossings", d.total_crossings},
                         {"reversed_cards", reversed}, {"detached_cards", d.detached_cards.size()},
                         {"atlas_coverage", ad.coverage}, {"transparent_slots", ad.transparent_slots},
                         {"bleeding_slots", ad.bleeding_slots}, {"empty_alpha_cards", card_alpha.empty_cards},
                         {"padding_alpha_cards", card_alpha.padding_cards},
                         {"tangent_discontinuous_cards", d.tangent_discontinuous_cards.size()},
                         {"rig_ready", d.rig_ready}, {"rig_ready_blockers", d.rig_ready_blockers}};
    report["support"] = support_summary(p, d);
    report["card_diagnostics"] = Json::parse(hair_diagnostics_to_json(d));
    report["card_alpha"] = Json::parse(hair_card_alpha_to_json(card_alpha));
    Json limits = Json::object();
    for (const auto& [name, value] : contract.limits) limits[name] = value;
    report["delivery_contract"] = {{"format", contract.id}, {"limits", std::move(limits)}, {"engine_import_verified", false}};
    report["material"] = {{"name", gopt.material_name}, {"alpha_mode", "MASK"}, {"alpha_cutoff", gopt.alpha_cutoff},
                          {"double_sided", true}, {"metallic_factor", 0.0}, {"roughness_factor", 1.0}};
    report["image"] = {{"file", "Hair_BaseColorAlpha.png"}, {"bytes", png.size()}, {"sha256", png_sha},
                       {"width", plan.width}, {"height", plan.height}, {"channels", "RGBA"}, {"bit_depth", 8}};
    Json bindings = Json::array();
    for (const MaterialBinding& b : v.bindings)
        bindings.push_back({{"material", b.material}, {"name", b.material_name}, {"role", b.role}, {"texture", b.texture},
                            {"image", b.image}, {"mime_type", b.mime_type}, {"bytes", b.bytes}, {"sha256", b.image_sha256}});
    report["bindings"] = std::move(bindings);
    report["verification"] = {{"reader", "pinned cgltf, cgltf_validate"}, {"ok", v.ok}, {"image_bound", image_bound},
                              {"geometry_round_trip", glb.round_trip && glb.round_trip->ok}, {"mismatches", v.mismatches}};
    report["glb"] = {{"file", "hair_cards.glb"}, {"bytes", glb.bytes}, {"vertices", glb.layout.vertex_count},
                     {"sha256", file_sha256(glb.output)}};
    report["files"] = Json::array({"Hair_BaseColorAlpha.png", "hair_cards.glb"});
    return {std::move(report), {png_path, glb.output}, pass};
}

// ---- hair.cards_skinned_glb ----

// The cards of hair.cards_glb skinned to the body's skeleton: every card vertex takes the blended weights of its root
// attachment point (hair_cards_in_motion), the GLB is verified by reimport (skin, materials) and the delivery passes only
// when the cards are rig-ready at rest and every root stays attached without slipping in every pose of the pose set.
Result hair_cards_skinned_glb(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    const HairDeliveryFormat& contract = require_hair_delivery_format("cards_skinned_glb");
    const bool z_up = as<bool>(p, "z_up");
    const fs::path& curves_path = sources.at("curves");
    const fs::path& body_path = sources.at("body");
    const JsonSource curves_file = read_json_source(curves_path, kMaxCurvesBytes, "curves");
    const JsonSource skeleton_file = read_json_source(sources.at("skeleton"), kMaxRigBytes, "skeleton");
    const JsonSource weights_file = read_json_source(sources.at("weights"), kMaxRigBytes, "weights");
    const JsonSource poses_file = read_json_source(sources.at("poses"), kMaxRigBytes, "poses");
    HairCurveSet curves = hair_curves_from_json(curves_file.text);
    const StrandAtlasPlan plan = plan_strand_atlas(atlas_options(p));
    curves.atlas_slots = strand_atlas_uv_slots(plan);
    for (const HairStrand& s : curves.strands)
        if (s.slot >= 0 && static_cast<std::size_t>(s.slot) >= curves.atlas_slots.size())
            throw std::invalid_argument("A strand names slot " + std::to_string(s.slot) + " beyond the atlas slots");
    MeshSource body = load_mesh_source(body_path);
    if (body.files.size() != 1)
        throw std::invalid_argument("hair.cards_skinned_glb needs a self-contained body (GLB or glTF with embedded buffers); "
                                    "mesh_sha256 does not bind external buffers");
    if (z_up) { // into the skeleton's frame; the writer turns it back to Y-up exactly ((x, -z, y) -> (x, y, z))
        for (Vec3& v : body.mesh.positions) v = {v.x, -v.z, v.y};
        for (HairStrand& strand : curves.strands)
            for (Vec3& v : strand.points) v = {v.x, -v.z, v.y};
    }
    const rig::Skeleton skeleton = rig::skeleton_from_json(skeleton_file.text);
    rig::SkeletonValidationOptions validation;
    validation.check_mirror = false;
    const auto issues = rig::validate_skeleton(skeleton, validation);
    if (!issues.empty())
        throw std::invalid_argument("Invalid skeleton: " + issues.front().code + " " + issues.front().detail + " (" +
                                    std::to_string(issues.size()) + " issues; see rig.validate_skeleton)");
    const rig::WeightsDocument weights = rig::parse_weights_document(weights_file.text, skeleton);
    rig::require_weights_for(weights, body.files.at(0).at("sha256").get<std::string>(), z_up ? "blender_z_up" : "gltf_y_up",
                             body.mesh.positions.size(), "Weights", "the body source");
    const rig::PoseSet set = rig::pose_set_from_json(poses_file.text);

    HairCardOptions o;
    o.seed = as<std::uint64_t>(p, "card_seed");
    o.segments = as<std::uint32_t>(p, "segments");
    o.width_jitter = as<double>(p, "width_jitter");
    const HairDiagnosticOptions dopt = diagnostic_options(p, body.mesh);
    HairCardGlbOptions gopt;
    gopt.alpha_cutoff = as<double>(p, "alpha_cutoff");
    const HairCards cards = build_hair_cards(curves, o, &body.mesh);
    const HairDiagnostics d = diagnose_hair_cards(cards, body.mesh, dopt);
    HairMotionOptions m;
    m.support_region = dopt.support_region;
    m.root_tolerance_m = dopt.root_tolerance_m;
    m.stick_tolerance_m = as<double>(p, "stick_tolerance_m");
    const HairMotion motion = hair_cards_in_motion(cards, body.mesh, skeleton, weights.weights, set.poses, m);
    const StrandAtlasImage image = rasterize_strand_atlas(plan);
    const StrandAtlasDiagnostics ad = diagnose_strand_atlas(plan, image);
    HairCardAlphaOptions alpha_options;
    alpha_options.opaque_threshold = gopt.alpha_cutoff;
    const HairCardAlphaDiagnostics card_alpha = diagnose_card_alpha(cards, plan, image, alpha_options);
    std::string png = encode_strand_atlas_rgba_png(image);
    const std::string png_sha = assembly::sha256_hex(png);

    GlbWriteOptions w = hair_card_glb_options(cards, plan, png, gopt);
    w.basis = z_up ? SourceBasis::blender_z_up : SourceBasis::gltf_y_up;
    w.mesh_name = "SKM_Hair";
    w.skin = GlbSkin{skeleton, motion.card_weights, "SK_Hair"};
    w.reload = nullptr;  // a skinned file is read back by reload_skinned
    w.reload_skinned = [](const fs::path& path) { return load_skinned_glb(path); };
    const std::vector<GlbMaterial> expected = w.materials;
    w.reload_materials = [expected](const fs::path& path) { return verify_textured_glb(path, expected); };

    begin_outputs("hair.cards_skinned_glb", out);
    const fs::path png_path = out / "Hair_BaseColorAlpha.png";
    cli::publish_report(png_path, png);
    const fs::path motion_path = out / "hair_motion.json";
    cli::publish_report(motion_path, with_newline(hair_motion_to_json(motion)));
    const GlbWriteResult glb = write_glb(cards.mesh, out / "SKM_Hair.glb", w);
    const MaterialVerificationReport& v = *glb.material_verification;
    const SkinRoundTripReport& skin = *glb.skin_round_trip;
    const bool image_bound = v.bindings.size() == 1 && v.bindings[0].role == "base_color" && v.bindings[0].image_sha256 == png_sha;
    const bool preserved = file_sha256(curves_path) == curves_file.files.at(0).at("sha256").get<std::string>() &&
                           file_sha256(body_path) == body.files.at(0).at("sha256").get<std::string>();
    const bool atlas_pass = ad.transparent_slots.empty() && ad.bleeding_slots.empty() && card_alpha.empty_cards.empty() &&
                            card_alpha.padding_cards.empty();
    const bool delivered = v.ok && image_bound && preserved && skin.ok;
    const bool pass = d.rig_ready && motion.rig_ready && atlas_pass && delivered;

    std::size_t slipped = 0, detached = 0;
    for (const HairPoseMotion& pose : motion.poses) {
        slipped += pose.slipped_cards.size();
        detached += pose.detached_cards.size();
    }
    Json report = base_report("hair.cards_skinned_glb", curves_file.files,
        {{"units", "metres"},
         {"source_frame", z_up ? "blender_z_up (body and strands converted from glTF Y-up as (x, -z, y))" : "gltf_y_up"},
         {"file_frame", "glTF right-handed Y-up"},
         {"uv", "card UVs inside the atlas slots, root at root_v (top of the slot); glTF TEXCOORD_0 v_file = 1 - v"},
         {"skin", "every skeleton bone a joint; each card vertex takes its root attachment's blended body weights"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Procedural strand bundles with a grey root-to-tip ramp; colour comes from painting the cards.",
                     "Cards follow their root rigidly through skinning; strand dynamics are not simulated.",
                     "One MASK material: no BLEND sorting or groom; the engine view is not checked here."}));
    for (const auto& limitation : body.limitations) report["limitations"].push_back(limitation);
    report["body_source_files"] = body.files;
    report["skeleton_source_files"] = skeleton_file.files;
    report["weights_source_files"] = weights_file.files;
    report["poses_source_files"] = poses_file.files;
    report["options"] = p;
    report["sources_preserved"] = preserved;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"strands", curves.strands.size()}, {"cards", cards.cards.size()},
                         {"triangles", cards.mesh.triangles.size()}, {"joints", skeleton.bones.size()},
                         {"poses", motion.poses.size()}, {"rig_ready_at_rest", d.rig_ready},
                         {"rig_ready_in_motion", motion.rig_ready}, {"slipped_card_poses", slipped},
                         {"detached_card_poses", detached},
                         {"rig_ready_blockers", d.rig_ready_blockers}, {"motion_blockers", motion.rig_ready_blockers},
                         {"empty_alpha_cards", card_alpha.empty_cards}, {"padding_alpha_cards", card_alpha.padding_cards}};
    report["support"] = support_summary(p, d);
    Json limits = Json::object();
    for (const auto& [name, value] : contract.limits) limits[name] = value;
    report["delivery_contract"] = {{"format", contract.id}, {"limits", std::move(limits)}, {"engine_import_verified", false}};
    report["verification"] = {{"reader", "pinned cgltf, cgltf_validate"}, {"materials_ok", v.ok}, {"image_bound", image_bound},
                              {"skin_round_trip", skin.ok}, {"material_mismatches", v.mismatches}};
    report["glb"] = {{"file", "SKM_Hair.glb"}, {"bytes", glb.bytes}, {"vertices", glb.layout.vertex_count},
                     {"joints", glb.layout.joint_count}, {"influence_sets", glb.layout.influence_sets},
                     {"sha256", file_sha256(glb.output)}};
    report["files"] = Json::array({"Hair_BaseColorAlpha.png", "hair_motion.json", "SKM_Hair.glb"});
    return {std::move(report), {png_path, motion_path, glb.output}, pass};
}

// ---- hair.lod ----

Result hair_lod(const Json& p, const fs::path& curves_path, const fs::path& out) {
    const JsonSource curves_file = read_json_source(curves_path, kMaxCurvesBytes, "curves");
    const HairCurveSet curves = hair_curves_from_json(curves_file.text);
    HairCardLodOptions o;
    o.card_ratio = as<double>(p, "card_ratio");
    o.source_segments = as<std::uint32_t>(p, "source_segments");
    o.segment_ratio = as<double>(p, "segment_ratio");
    const HairCardLod lod = reduce_hair_cards(curves, o);

    // The bucket widening keeps every group's width-length area; a relative drift above 1e-9 is a defect.
    auto kept = [](double before, double after) { return std::abs(after - before) <= 1e-9 * std::max(1.0, std::abs(before)); };
    bool pass = kept(lod.area_before_m2, lod.area_after_m2);
    for (const auto& [name, g] : lod.groups) pass = pass && kept(g.area_before_m2, g.area_after_m2);

    begin_outputs("hair.lod", out);
    const fs::path file = out / "curves_lod.json";
    cli::publish_report(file, with_newline(hair_curves_to_json(lod.curves)));
    Json report = base_report("hair.lod", curves_file.files, {{"units", "metres"}, {"area", "card width-length area, m^2"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Area excludes the seeded width jitter of the card build.",
                     "A kept strand with slot -1 may draw another atlas slot than its source card."}));
    report["options"] = p;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"strands_before", curves.strands.size()}, {"strands_after", lod.curves.strands.size()},
                         {"segments", lod.segments}, {"area_before_m2", lod.area_before_m2},
                         {"area_after_m2", lod.area_after_m2}};
    report["lod"] = Json::parse(hair_card_lod_to_json(lod));
    report["files"] = Json::array({"curves_lod.json"});
    return {std::move(report), {file}, pass};
}

// ---- hair.contracts ----

// The declared delivery formats: what the toolbox writes (with the limits its operations enforce) and what it refuses.
Result hair_contracts(const fs::path& out) {
    std::size_t implemented = 0;
    for (const HairDeliveryFormat& f : hair_delivery_formats()) implemented += f.implemented ? 1 : 0;
    begin_outputs("hair.contracts", out);
    const fs::path file = out / "hair_delivery_contracts.json";
    cli::publish_report(file, with_newline(hair_delivery_contracts_json()));
    Json report = base_report("hair.contracts", Json::array(), {{"units", "metres"}},
        Json::array({"Declares formats and limits only; no engine import is run or verified.",
                     "Formats marked not_implemented are refused by every operation; groom is declared, not written."}));
    report["diagnostics_pass"] = true;
    report["summary"] = {{"formats", hair_delivery_formats().size()}, {"implemented", implemented},
                         {"not_implemented", hair_delivery_formats().size() - implemented}};
    report["contracts"] = Json::parse(hair_delivery_contracts_json());
    report["files"] = Json::array({"hair_delivery_contracts.json"});
    return {std::move(report), {file}, true};
}

// ---- hair.motion ----

// The cards of hair.cards posed with the body through every pose of a pose set by linear blend skinning (no physics):
// each card follows the blended weights of its root's attachment point on the declared support, and every root must
// stay attached and must not slip. The body weights are the rig.weights document of this body file and frame.
Result hair_motion(const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    const bool z_up = as<bool>(p, "z_up");
    const JsonSource curves_file = read_json_source(sources.at("curves"), kMaxCurvesBytes, "curves");
    const JsonSource skeleton_file = read_json_source(sources.at("skeleton"), kMaxRigBytes, "skeleton");
    const JsonSource weights_file = read_json_source(sources.at("weights"), kMaxRigBytes, "weights");
    const JsonSource poses_file = read_json_source(sources.at("poses"), kMaxRigBytes, "poses");
    HairCurveSet curves = hair_curves_from_json(curves_file.text);
    MeshSource body = load_mesh_source(sources.at("body"));
    if (body.files.size() != 1)
        throw std::invalid_argument("hair.motion needs a self-contained body (GLB or glTF with embedded buffers); "
                                    "mesh_sha256 does not bind external buffers");
    if (z_up) { // the skeleton is in Blender Z-up: body and strands move from glTF Y-up as (x, -z, y), like rig.weights
        for (Vec3& v : body.mesh.positions) v = {v.x, -v.z, v.y};
        for (HairStrand& strand : curves.strands)
            for (Vec3& v : strand.points) v = {v.x, -v.z, v.y};
    }
    const rig::Skeleton skeleton = rig::skeleton_from_json(skeleton_file.text);
    rig::SkeletonValidationOptions validation;
    validation.check_mirror = false;
    const auto issues = rig::validate_skeleton(skeleton, validation);
    if (!issues.empty())
        throw std::invalid_argument("Invalid skeleton: " + issues.front().code + " " + issues.front().detail + " (" +
                                    std::to_string(issues.size()) + " issues; see rig.validate_skeleton)");
    const rig::WeightsDocument weights = rig::parse_weights_document(weights_file.text, skeleton);
    rig::require_weights_for(weights, body.files.at(0).at("sha256").get<std::string>(), z_up ? "blender_z_up" : "gltf_y_up",
                             body.mesh.positions.size(), "Weights", "the body source");
    const rig::PoseSet set = rig::pose_set_from_json(poses_file.text);

    HairCardOptions o;
    o.seed = as<std::uint64_t>(p, "seed");
    o.segments = as<std::uint32_t>(p, "segments");
    o.width_jitter = as<double>(p, "width_jitter");
    const HairCards cards = build_hair_cards(curves, o, &body.mesh);
    HairMotionOptions m;
    m.support_region = support_region(p, body.mesh);
    m.root_tolerance_m = as<double>(p, "root_tolerance_m");
    m.stick_tolerance_m = as<double>(p, "stick_tolerance_m");
    const HairMotion motion = hair_cards_in_motion(cards, body.mesh, skeleton, weights.weights, set.poses, m);

    begin_outputs("hair.motion", out);
    const fs::path file = out / "hair_motion.json";
    const std::string document = with_newline(hair_motion_to_json(motion));
    {
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        if (!stream || !stream.write(document.data(), static_cast<std::streamsize>(document.size())) || !stream.flush())
            throw std::runtime_error("Cannot write hair_motion.json");
    }
    std::size_t slipped = 0, detached = 0;
    Json poses = Json::array();
    for (const HairPoseMotion& pose : motion.poses) {
        slipped += pose.slipped_cards.size();
        detached += pose.detached_cards.size();
        poses.push_back({{"name", pose.pose}, {"slipped_cards", pose.slipped_cards.size()},
                         {"detached_cards", pose.detached_cards.size()}, {"max_posed_offset_m", pose.max_posed_offset_m},
                         {"max_posed_root_distance_m", pose.max_posed_root_distance_m}});
    }
    const bool pass = motion.rig_ready;
    Json report = base_report("hair.motion", curves_file.files,
        {{"units", "metres"},
         {"basis", z_up ? "Blender Z-up: body and strands converted from glTF Y-up as (x, -z, y), skeleton and weights in that frame"
                        : "glTF right-handed Y-up (curves, body, skeleton and weights in the same space)"},
         {"skinning", "linear blend skinning of the body and the cards (rom.hpp); no physics"}},
        Json::array({"Diagnostic subset only; not a production, artistic or owner approval.",
                     "Cards follow their root rigidly through skinning; strand dynamics, collisions and wind are not simulated.",
                     "Every pose of the pose set is executed; the set's required inventory is not enforced here (see rig.rom)."}));
    for (const auto& limitation : body.limitations) report["limitations"].push_back(limitation);
    report["body_source_files"] = body.files;
    report["skeleton_source_files"] = skeleton_file.files;
    report["weights_source_files"] = weights_file.files;
    report["poses_source_files"] = poses_file.files;
    report["options"] = p;
    report["diagnostics_pass"] = pass;
    report["summary"] = {{"cards", cards.cards.size()}, {"poses", motion.poses.size()},
                         {"detached_at_rest", motion.detached_at_rest.size()}, {"slipped_card_poses", slipped},
                         {"detached_card_poses", detached}, {"derived_weights", motion.derived_weights},
                         {"rig_ready", motion.rig_ready}, {"rig_ready_blockers", motion.rig_ready_blockers}};
    report["poses"] = std::move(poses);
    report["files"] = Json::array({"hair_motion.json"});
    return {std::move(report), {file}, pass};
}

Result run_hair(const std::string& operation, const Json& p, const std::map<std::string, fs::path>& sources,
                const fs::path& out) {
    if (operation == "hair.contracts") return hair_contracts(out);
    if (operation == "hair.atlas") return hair_atlas(p, out);
    if (operation == "hair.cards") return hair_cards(p, sources.at("curves"), sources.at("body"), sources.at("slots"), out);
    if (operation == "hair.lod") return hair_lod(p, sources.at("curves"), out);
    if (operation == "hair.cards_glb") return hair_cards_glb(p, sources.at("curves"), sources.at("body"), out);
    if (operation == "hair.motion") return hair_motion(p, sources, out);
    if (operation == "hair.cards_skinned_glb") return hair_cards_skinned_glb(p, sources, out);
    throw std::invalid_argument("Not a hair operation: " + operation);
}

} // namespace

Family hair_family() {
    const StrandAtlasOptions a;
    const HairCardOptions c;
    const HairDiagnosticOptions d;
    const HairCardLodOptions l;
    auto integer = [](const char* name, const char* flag, double lo, double hi, Json fallback, const char* text) {
        return integer_parameter(name, flag, lo, hi, std::move(fallback), text);
    };
    auto number = [](const char* name, const char* flag, double lo, double hi, Json fallback, const char* text,
                     bool exclusive = false) {
        return number_parameter(name, flag, lo, hi, std::move(fallback), text, exclusive);
    };
    const std::vector<std::string> writes = {"hair", "writes_outputs", "read_only_sources", "native_worker_process"};
    const std::vector<Parameter> atlas_parameters = {
        integer("seed", "--seed", 0, 4294967295.0, a.seed, "Strand placement seed"),
        integer("width", "--width", 16, 8192, a.width, "Atlas width in pixels"),
        integer("height", "--height", 16, 8192, a.height, "Atlas height in pixels"),
        integer("slots", "--slots", 1, 256, a.slots, "Slot count"),
        integer("columns", "--columns", 0, 256, a.columns, "Slots per row; 0 puts every slot in one row"),
        integer("padding_px", "--padding", 0, 1024, a.padding_px, "Gap between slots and the border in pixels"),
        integer("strands_per_slot", "--strands-per-slot", 1, 10000, a.strands_per_slot, "Strands drawn per slot"),
        integer("points_per_strand", "--points-per-strand", 2, 1024, a.points_per_strand, "Polyline points per strand"),
        number("root_width_px", "--root-width", 0.0, 256.0, a.root_width_px, "Strand width at the root edge in pixels", true),
        number("tip_width_fraction", "--tip-width-fraction", 0.0, 1.0, a.tip_width_fraction, "Tip width over root width"),
        number("spread", "--spread", 0.0, 1.0, a.spread, "Root spread as a fraction of the slot width"),
        number("root_stagger", "--root-stagger", 0.0, 0.99, a.root_stagger, "Root start band, fraction of the slot length"),
        number("tip_stop", "--tip-stop", 0.0, 0.99, a.tip_stop, "Tip stop band, fraction of the slot length"),
        number("clump_narrowing", "--clump-narrowing", 0.0, 1.0, a.clump_narrowing, "Bundle narrowing toward the tip"),
        number("drift", "--drift", 0.0, 10.0, a.drift, "Sideways tip drift deviation, fraction of half the slot width"),
        number("wave", "--wave", 0.0, 1.0, a.wave, "Strand wave amplitude, fraction of the slot width"),
        number("root_fade", "--root-fade", 0.0, 1.0, a.root_fade, "Opacity fade-in band at the root edge"),
        number("tone_jitter", "--tone-jitter", 0.0, 0.99, a.tone_jitter, "Per-strand brightness jitter"),
        integer("dilation_px", "--dilation", 0, 1024, a.dilation_px, "BaseColor dilation into transparent texels")};
    std::vector<Parameter> atlas_png = atlas_parameters;
    atlas_png.push_back(integer("bit_depth", "--bit-depth", 8, 16, 16, "PNG bits per channel: 8 or 16"));
    std::vector<Parameter> cards_glb = atlas_parameters;
    for (Parameter q : {integer("card_seed", "--card-seed", 0, 4294967295.0, c.seed, "Seed of the per-strand width and slot draws"),
                        integer("segments", "--segments", 1, 256, c.segments, "Card segments per strand"),
                        number("width_jitter", "--width-jitter", 0.0, 0.99, c.width_jitter, "Card width drawn in [1 - jitter, 1]"),
                        number("root_tolerance_m", "--root-tolerance", 0.0, kUnbounded, d.root_tolerance_m,
                               "Roots farther than this from the body are detached (metres)"),
                        integer("root_segments_exempt", "--root-segments-exempt", 0, 256, d.root_segments_exempt,
                                "Card segments at the root not counted as crossings"),
                        number("alpha_cutoff", "--alpha-cutoff", 0.0, 0.999, HairCardGlbOptions{}.alpha_cutoff,
                               "MASK alpha cutoff of the card material", true)})
        cards_glb.push_back(std::move(q));
    const std::vector<Parameter> support_parameters = {
        integer("support_domain", "--support-domain", -1, 4294967295.0, -1,
                "Body material domain of the declared support surface (scalp, mane crest, tail dock); -1: the whole body"),
        number("coverage_radius_m", "--coverage-radius", 0.0, kUnbounded, d.coverage_radius_m,
               "A support triangle is covered when its centroid lies within this of a root (metres)", true),
        number("max_turn_deg", "--max-turn", 0.0, 180.0, d.max_turn_deg,
               "Largest turn between consecutive card segments (centre line or UV tangent), degrees")};
    cards_glb.insert(cards_glb.end(), support_parameters.begin(), support_parameters.end());
    std::vector<Parameter> cards_parameters = {
        integer("seed", "--seed", 0, 4294967295.0, c.seed, "Seed of the per-strand width and slot draws"),
        integer("segments", "--segments", 1, 256, c.segments, "Card segments per strand"),
        number("width_jitter", "--width-jitter", 0.0, 0.99, c.width_jitter, "Card width drawn in [1 - jitter, 1]"),
        number("root_tolerance_m", "--root-tolerance", 0.0, kUnbounded, d.root_tolerance_m,
               "Roots farther than this from the body are detached (metres)"),
        integer("root_segments_exempt", "--root-segments-exempt", 0, 256, d.root_segments_exempt,
                "Card segments at the root not counted as crossings")};
    cards_parameters.insert(cards_parameters.end(), support_parameters.begin(), support_parameters.end());
    const HairMotionOptions mo;
    std::vector<Parameter> cards_skinned = cards_glb;
    cards_skinned.push_back(number("stick_tolerance_m", "--stick-tolerance", 0.0, kUnbounded, mo.stick_tolerance_m,
                                   "A posed root may sit this much farther from its attachment point than at rest (metres)"));
    cards_skinned.push_back(boolean_parameter("z_up", "--z-up",
                                              "The skeleton is in Blender Z-up: convert body and strand positions from glTF Y-up as (x, -z, y)"));
    const std::vector<Parameter> motion_parameters = {
        integer("seed", "--seed", 0, 4294967295.0, c.seed, "Seed of the per-strand width and slot draws"),
        integer("segments", "--segments", 1, 256, c.segments, "Card segments per strand"),
        number("width_jitter", "--width-jitter", 0.0, 0.99, c.width_jitter, "Card width drawn in [1 - jitter, 1]"),
        integer("support_domain", "--support-domain", -1, 4294967295.0, -1,
                "Body material domain of the declared support surface (scalp, mane crest, tail dock); -1: the whole body"),
        number("root_tolerance_m", "--root-tolerance", 0.0, kUnbounded, mo.root_tolerance_m,
               "Roots farther than this from the (posed) support are detached (metres)"),
        number("stick_tolerance_m", "--stick-tolerance", 0.0, kUnbounded, mo.stick_tolerance_m,
               "A posed root may sit this much farther from its attachment point than at rest (metres)"),
        boolean_parameter("z_up", "--z-up",
                          "The skeleton is in Blender Z-up: convert body and strand positions from glTF Y-up as (x, -z, y)")};
    Family family;
    family.run = &run_hair;
    family.descriptors = {
        {"hair.contracts", 1, {}, {}, writes, true,
         "Hair delivery contracts: the formats the toolbox writes with their limits, and the declared, refused ones (groom)", {}},
        {"hair.atlas", 1, {}, atlas_png,
         writes, true,
         "Strand atlas for hair cards: BaseColor, Opacity, Depth, ID and RootTip PNG maps, slots.json and alpha diagnostics", {}},
        {"hair.cards", 1, {"curves", "body", "slots"}, cards_parameters,
         writes, true,
         "Hair curves (uzasset.hair_curves/1) to cards.glb on the hair atlas slots, with support-surface root distances, coverage, "
         "bounds, crossing, facing and tangent diagnostics and a measured rig-ready status",
         {"json", "glb", "json"}},
        {"hair.lod", 1, {"curves"},
         {number("card_ratio", "--card-ratio", 0.0, 1.0, l.card_ratio, "Kept cards per group over source cards", true),
          integer("source_segments", "--source-segments", 1, 256, l.source_segments, "Segments of the source cards"),
          number("segment_ratio", "--segment-ratio", 0.0, 1.0, l.segment_ratio, "LOD segments over source segments", true)},
         writes, true,
         "Hair card LOD: fewer, widened strands per group keeping the card area; writes curves_lod.json", {"json"}},
        {"hair.cards_glb", 1, {"curves", "body"}, cards_glb, writes, true,
         "Hair cards on a strand atlas delivered as hair_cards.glb: one double-sided MASK material with the straight RGBA "
         "atlas (colour, opacity in alpha) embedded, card normals and MikkTSpace tangents, verified by reimport",
         {"json", "glb"}},
        {"hair.cards_skinned_glb", 1, {"curves", "body", "skeleton", "weights", "poses"}, cards_skinned, writes, true,
         "Hair cards on a strand atlas skinned to the body's skeleton as SKM_Hair.glb: the cards_glb material plus a skin whose "
         "card weights follow each root's attachment on the body; verified by reimport and by roots that stay attached in every pose",
         {"json", "glb", "json", "json", "json"}},
        {"hair.motion", 1, {"curves", "body", "skeleton", "weights", "poses"}, motion_parameters, writes, true,
         "Hair cards posed with the body through every pose (linear blend skinning, no physics): roots attached to the "
         "posed support and not slipping, per pose; writes hair_motion.json and a measured rig-ready status",
         {"json", "glb", "json", "json", "json"}},
    };
    return family;
}

} // namespace uzasset::ops
