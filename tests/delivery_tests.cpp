// phase26 1.1, 1.2 and 1.5: consolidation with lineage and invalidation, delivery textures, sockets, collision boxes,
// skinned LODs, equipment pivots, shader sections, the transparent hair section and skinning/axis round trips.
#include "uzasset/assembly.hpp"
#include "uzasset/delivery.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/gltf_skin_import.hpp"

#include <cgltf.h>
#include <spng.h>

#include <random>
#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace uzasset;
using namespace uzasset::delivery;

namespace {

int failures = 0;
std::filesystem::path g_dir;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

template <class Exception, class F>
void expect_throw(F&& f, const std::string& what) {
    try {
        f();
        check(false, what + " (no exception)");
    } catch (const Exception&) {
    } catch (const std::exception& e) {
        check(false, what + " (wrong exception: " + e.what() + ")");
    }
}

// ---- Fixture PNGs (written by the pinned spng, as the textures the authoring stages deliver) ----

std::string png(std::uint32_t w, std::uint32_t h, int channels, int depth, const std::vector<std::uint16_t>& samples) {
    std::vector<unsigned char> buffer(samples.size() * static_cast<std::size_t>(depth / 8));
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (depth == 8) buffer[i] = static_cast<unsigned char>(samples[i]);
        else std::memcpy(buffer.data() + i * 2, &samples[i], 2);
    }
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    spng_ihdr ihdr{};
    ihdr.width = w;
    ihdr.height = h;
    ihdr.bit_depth = static_cast<std::uint8_t>(depth);
    ihdr.color_type = static_cast<std::uint8_t>(channels == 4 ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA : SPNG_COLOR_TYPE_TRUECOLOR);
    spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    spng_set_ihdr(ctx.get(), &ihdr);
    if (spng_encode_image(ctx.get(), buffer.data(), buffer.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE))
        throw std::runtime_error("fixture PNG encode failed");
    std::size_t size = 0;
    int err = 0;
    std::unique_ptr<void, decltype(&std::free)> out(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    return {static_cast<const char*>(out.get()), size};
}

std::string solid(std::uint32_t side, std::vector<std::uint16_t> pixel, int depth = 8) {
    std::vector<std::uint16_t> s;
    for (std::uint32_t i = 0; i < side * side; ++i) s.insert(s.end(), pixel.begin(), pixel.end());
    return png(side, side, static_cast<int>(pixel.size()), depth, s);
}

std::vector<std::uint16_t> decode(const std::string& bytes, int depth) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    spng_set_png_buffer(ctx.get(), bytes.data(), bytes.size());
    std::size_t size = 0;
    spng_decoded_image_size(ctx.get(), SPNG_FMT_PNG, &size);
    std::vector<unsigned char> buffer(size);
    spng_decode_image(ctx.get(), buffer.data(), size, SPNG_FMT_PNG, 0);
    std::vector<std::uint16_t> out;
    if (depth == 8) {
        for (auto b : buffer) out.push_back(b);
    } else {
        for (std::size_t i = 0; i + 1 < buffer.size(); i += 2) {
            std::uint16_t v;
            std::memcpy(&v, buffer.data() + i, 2);
            out.push_back(v);
        }
    }
    return out;
}

// ---- Fixture creature: a two-bone skeleton, a body sheet, a hair card and a staff in its grip frame ----

const std::string kHash0(64, 'a'), kHash1(64, 'b'), kHash2(64, 'c');

rig::Mat4 translate_rotate_z90(Vec3 t) {  // R = 90 degrees about +Z, then translation t
    return {0, -1, 0, t.x, 1, 0, 0, t.y, 0, 0, 1, t.z, 0, 0, 0, 1};
}

rig::Skeleton skeleton() {
    rig::Skeleton s;
    rig::Bone root;
    root.name = "root";
    root.head = {0, 0, 0};
    root.tail = {0, 0, 0.5};
    s.bones.push_back(root);
    rig::Bone hand;
    hand.name = "hand_r";
    hand.parent = 0;
    hand.head = {-0.4, 0, 1.0};
    hand.tail = {-0.4, 0.1, 1.0};
    hand.bind = translate_rotate_z90(hand.head);
    s.bones.push_back(hand);
    return s;
}

GlbMaterial skin_material() {
    GlbMaterial m;
    m.name = "skin";
    m.base_color_png = solid(8, {200, 150, 120});
    m.normal_png = solid(8, {32768, 32768, 65535}, 16);
    m.orm_png = solid(8, {255, 180, 0});
    m.metallic_factor = 0.0;
    return m;
}

GlbMaterial hair_material() {
    GlbMaterial m;
    m.name = "hair";
    m.base_color_png = solid(8, {40, 30, 20, 128});
    m.alpha_mode = AlphaMode::mask;
    m.alpha_cutoff = 0.33;
    m.double_sided = true;
    m.metallic_factor = 0.0;
    return m;
}

GlbMaterial wood_material() {
    GlbMaterial m;
    m.name = "wood";
    m.base_color_png = solid(8, {90, 60, 30});
    m.orm_png = solid(8, {255, 200, 0});
    return m;
}

constexpr int kGrid = 10;
std::uint32_t grid_index(int i, int j) { return static_cast<std::uint32_t>(j * (kGrid + 1) + i); }

// Body: a 10 x 10 sheet in the XZ plane (y = 0), x in [-0.2, 0.2], z in [0, 1.2]; root below z = 0.6, blended above.
Piece body_piece() {
    Piece p;
    p.name = "body";
    p.source_sha256 = kHash0;
    for (int j = 0; j <= kGrid; ++j)
        for (int i = 0; i <= kGrid; ++i) p.mesh.positions.push_back({-0.2 + 0.04 * i, 0.0, 0.12 * j});
    p.mesh.corner_uv.emplace();
    p.corner_normals.emplace();
    auto uv = [](int i, int j) { return Vec2{i / 10.0, j / 10.0}; };
    for (int j = 0; j < kGrid; ++j)
        for (int i = 0; i < kGrid; ++i) {
            const auto a = grid_index(i, j), b = grid_index(i + 1, j), c = grid_index(i + 1, j + 1), d = grid_index(i, j + 1);
            p.mesh.triangles.push_back({a, b, c});
            p.mesh.corner_uv->push_back({uv(i, j), uv(i + 1, j), uv(i + 1, j + 1)});
            p.mesh.triangles.push_back({a, c, d});
            p.mesh.corner_uv->push_back({uv(i, j), uv(i + 1, j + 1), uv(i, j + 1)});
        }
    for (std::size_t t = 0; t < p.mesh.triangles.size(); ++t) {
        p.mesh.material_domain.push_back(0);
        p.mesh.source_triangle.push_back(static_cast<std::uint32_t>(t));
        p.corner_normals->push_back({Vec3{0, -1, 0}, Vec3{0, -1, 0}, Vec3{0, -1, 0}});
    }
    p.skeleton = skeleton();
    for (const auto& v : p.mesh.positions) {
        if (v.z <= 0.6 + 1e-9) p.weights.push_back({{0, 1.0}});
        else p.weights.push_back({{1, 0.75}, {0, 0.25}});
    }
    p.materials = {skin_material()};
    return p;
}

// Hair card sharing two exact positions with the body (same weights), its own MASK double-sided material.
Piece hair_piece(const Piece& body) {
    Piece p;
    p.name = "hair";
    p.source_sha256 = kHash1;
    const Vec3 a = body.mesh.positions[grid_index(5, 5)], b = body.mesh.positions[grid_index(8, 5)];
    p.mesh.positions = {a, b, {b.x, -0.02, b.z - 0.2}, {a.x, -0.02, a.z - 0.2}};
    p.mesh.triangles = {{0, 3, 2}, {0, 2, 1}};
    p.mesh.material_domain = {0, 0};
    p.mesh.source_triangle = {0, 1};
    p.mesh.corner_uv = std::vector<std::array<Vec2, 3>>{{Vec2{0, 1}, Vec2{0, 0}, Vec2{1, 0}},
                                                        {Vec2{0, 1}, Vec2{1, 0}, Vec2{1, 1}}};
    p.corner_normals = std::vector<std::array<Vec3, 3>>(2, {Vec3{0, -1, 0}, Vec3{0, -1, 0}, Vec3{0, -1, 0}});
    // Only the bone it uses, listed alone: weights remap by name.
    p.skeleton.bones.push_back(skeleton().bones[0]);
    p.weights.assign(4, {{0, 1.0}});
    p.materials = {hair_material()};
    return p;
}

Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 v) {
    const double l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return {v.x / l, v.y / l, v.z / l};
}

// Staff in its own grip frame (Equipment pivot rule): grip centre at the origin, shaft along +Z to the working end at
// z = 0.9, front toward -Y. Domain 0 is the skin descriptor (merges), domain 1 the wood (its own section).
Piece staff_piece() {
    Piece p;
    p.name = "staff";
    p.source_sha256 = kHash2;
    const double r = 0.01, lo = -0.3, hi = 0.9;
    for (int k = 0; k < 8; ++k) p.mesh.positions.push_back({(k & 1) ? r : -r, (k & 2) ? r : -r, (k & 4) ? hi : lo});
    p.mesh.triangles = {{0, 4, 6}, {0, 6, 2}, {1, 3, 7}, {1, 7, 5}, {0, 1, 5}, {0, 5, 4},
                        {2, 6, 7}, {2, 7, 3}, {0, 2, 3}, {0, 3, 1}, {4, 5, 7}, {4, 7, 6}};
    p.mesh.corner_uv.emplace();
    p.corner_normals.emplace();
    for (std::size_t t = 0; t < 12; ++t) {
        const double u = 0.05 * static_cast<double>(t);
        if (t % 2 == 0) p.mesh.corner_uv->push_back({Vec2{u, 0}, Vec2{u + 0.05, 0}, Vec2{u + 0.05, 0.05}});
        else p.mesh.corner_uv->push_back({Vec2{u, 0}, Vec2{u + 0.05, 0.05}, Vec2{u, 0.05}});
        const auto& tri = p.mesh.triangles[t];
        const auto n = unit(cross(sub(p.mesh.positions[tri[1]], p.mesh.positions[tri[0]]),
                                  sub(p.mesh.positions[tri[2]], p.mesh.positions[tri[0]])));
        p.corner_normals->push_back({n, n, n});
        p.mesh.material_domain.push_back(t < 2 ? 0u : 1u);
        p.mesh.source_triangle.push_back(static_cast<std::uint32_t>(t));
    }
    p.skeleton.bones.push_back(skeleton().bones[1]);
    p.skeleton.bones[0].parent = -1;  // listed without its ancestor
    p.weights.assign(8, {{0, 1.0}});
    p.materials = {skin_material(), wood_material()};
    return p;
}

// The hand socket: the grip frame placed 5 cm along the hand bone's local +X, rotated with the bone.
rig::Mat4 grip_socket() {
    const auto bind = skeleton().bones[1].bind;
    const rig::Mat4 offset{1, 0, 0, 0.05, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    rig::Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                r[static_cast<std::size_t>(i * 4 + j)] += bind[static_cast<std::size_t>(i * 4 + k)] * offset[static_cast<std::size_t>(k * 4 + j)];
    return r;
}

std::vector<Piece> pieces() {
    auto body = body_piece();
    auto hair = hair_piece(body);
    auto staff = staff_piece();
    staff.placement = grip_socket();
    return {body, hair, staff};
}

Vec3 apply(const rig::Mat4& m, Vec3 p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

DeliveryWriteOptions write_options(SourceBasis basis) {
    DeliveryWriteOptions o;
    o.basis = basis;
    o.mesh_name = "SKM_Fixture";
    o.sockets = {{"hand_r_grip", "hand_r", grip_socket()}};
    o.reload_skinned = [](const std::filesystem::path& p) { return load_skinned_glb(p); };
    o.verify_materials = [](const std::filesystem::path& p, const std::vector<GlbMaterial>& m) {
        return verify_textured_glb(p, m);
    };
    return o;
}

cgltf_data* parse_valid(const std::filesystem::path& p) {
    cgltf_options options{};
    cgltf_data* data = nullptr;
    const auto path = p.string();
    if (cgltf_parse_file(&options, path.c_str(), &data) != cgltf_result_success) return nullptr;
    if (cgltf_load_buffers(&options, data, path.c_str()) != cgltf_result_success ||
        cgltf_validate(data) != cgltf_result_success) {
        cgltf_free(data);
        return nullptr;
    }
    return data;
}

// ---- 1.1 ----

void test_consolidation_appends_without_welding() {
    const auto in = pieces();
    const auto before = in;
    const auto c = consolidate(in, skeleton());
    const std::size_t positions = in[0].mesh.positions.size() + 4 + 8;
    const std::size_t triangles = in[0].mesh.triangles.size() + 2 + 12;
    check(c.mesh.positions.size() == positions, "every piece position kept (no weld across pieces)");
    check(c.mesh.triangles.size() == triangles && c.triangle_piece.size() == triangles, "every triangle appended");
    // The hair shares two exact coordinates with the body; both stay distinct vertices.
    const auto hair_first = c.pieces[1].first_position;
    check(c.pieces[1].first_position == in[0].mesh.positions.size(), "hair positions follow the body");
    check(c.mesh.positions[hair_first].x == c.mesh.positions[grid_index(5, 5)].x &&
              c.mesh.positions[hair_first].z == c.mesh.positions[grid_index(5, 5)].z && hair_first != grid_index(5, 5),
          "coincident hair and body vertices stay separate indices");
    // Lineage per triangle.
    bool lineage_ok = true;
    for (std::size_t pi = 0; pi < c.pieces.size(); ++pi) {
        const auto& l = c.pieces[pi];
        for (std::uint32_t t = 0; t < l.triangles; ++t) {
            const auto g = l.first_triangle + t;
            lineage_ok = lineage_ok && c.triangle_piece[g] == pi && c.mesh.source_triangle[g] == t &&
                         c.mesh.material_domain[g] == l.material_map[in[pi].mesh.material_domain[t]];
            for (int k = 0; k < 3; ++k)
                lineage_ok = lineage_ok && c.mesh.triangles[g][static_cast<std::size_t>(k)] ==
                                               in[pi].mesh.triangles[t][static_cast<std::size_t>(k)] + l.first_position;
        }
    }
    check(lineage_ok, "per-triangle lineage: piece, source triangle, mapped domain and offset indices");
    check(c.pieces[0].content_sha256 == piece_content_sha256(in[0]) && c.pieces[2].source_sha256 == kHash2,
          "piece content and source hashes recorded");
    // Weights remapped by bone name: the staff lists hand_r at index 0, the delivery has it at 1.
    check(c.weights[c.pieces[2].first_position].size() == 1 && c.weights[c.pieces[2].first_position][0].bone == 1,
          "staff weights remap hand_r 0 -> 1 by name");
    check(c.weights[hair_first][0].bone == 0, "hair weights remap root by name");
    check(c.weights[grid_index(0, 10)].size() == 2 && c.weights[grid_index(0, 10)][0].bone == 1 &&
              c.weights[grid_index(0, 10)][0].weight == 0.75,
          "body weights kept exactly");
    // Sources unchanged (pieces stay separate sources).
    bool unchanged = true;
    for (std::size_t i = 0; i < in.size(); ++i)
        unchanged = unchanged && piece_content_sha256(in[i]) == piece_content_sha256(before[i]);
    check(unchanged, "pieces are not modified by consolidation");
    // Lineage document round trip.
    const auto doc = nlohmann::json::parse(lineage_json(c).dump());
    check(doc["schema"] == "uzasset.delivery-lineage/1" && doc["pieces"].size() == 3 &&
              doc["lineage_sha256"] == c.lineage_sha256,
          "lineage document");
    check(consolidate(in, skeleton()).lineage_sha256 == c.lineage_sha256, "consolidation is deterministic");
}

void test_material_sections() {
    const auto c = consolidate(pieces(), skeleton());
    check(c.materials.size() == 3, "skin merged across body and staff; hair and wood separate (3 sections)");
    check(c.materials[0].name == "skin" && c.materials[1].name == "hair" && c.materials[2].name == "wood",
          "first-appearance material order");
    check(c.material_lineage[0].sources == std::vector<std::string>{"body/0", "staff/0"}, "skin section lineage");
    check(c.pieces[2].material_map == std::vector<std::uint32_t>{0, 2}, "staff domains map to skin and wood");
    check(c.materials[1].alpha_mode == AlphaMode::mask && c.materials[1].double_sided &&
              c.materials[1].alpha_cutoff == 0.33,
          "hair stays its own MASK double-sided material");
    // A hair material equal to the skin except its alpha mode never merges.
    auto in = pieces();
    in[1].materials[0] = skin_material();
    in[1].materials[0].name = "hair";
    in[1].materials[0].alpha_mode = AlphaMode::mask;
    in[1].materials[0].base_color_png = solid(8, {200, 150, 120, 255});
    check(consolidate(in, skeleton()).materials.size() == 3, "alpha mode separates sections");
    // Same descriptor with another name merges (one image, one section) and records both sources.
    in = pieces();
    in[2].materials[0].name = "skin_staff";
    const auto merged = consolidate(in, skeleton());
    check(merged.materials.size() == 3 && merged.material_lineage[0].sources.size() == 2,
          "identical descriptors merge regardless of name");
    // One changed image byte (different hash) keeps a separate section.
    in = pieces();
    in[2].materials[0].name = "skin_staff";
    in[2].materials[0].base_color_png = solid(8, {200, 150, 121});
    check(consolidate(in, skeleton()).materials.size() == 4, "a different image hash keeps its own section");
}

void test_invalidation() {
    const auto in = pieces();
    const auto c = consolidate(in, skeleton());
    const auto doc = lineage_json(c);
    check(check_lineage(doc, in, skeleton()).current, "fresh lineage is current");
    auto moved = in;
    moved[0].mesh.positions[3].x = std::nextafter(moved[0].mesh.positions[3].x, 1.0);  // one ulp
    auto r = check_lineage(doc, moved, skeleton());
    check(!r.current && r.changed == std::vector<std::string>{"body"}, "a one-ulp source change invalidates");
    auto reweighted = in;
    reweighted[2].weights[0] = {{0, 1.0}};
    reweighted[2].source_sha256 = std::string(64, 'd');
    r = check_lineage(doc, reweighted, skeleton());
    check(!r.current && r.changed == std::vector<std::string>{"staff"}, "a new source file hash invalidates");
    auto image = in;
    image[1].materials[0].base_color_png = solid(8, {41, 30, 20, 128});
    check(check_lineage(doc, image, skeleton()).changed == std::vector<std::string>{"hair"}, "an image change invalidates");
    auto dropped = in;
    dropped.pop_back();
    r = check_lineage(doc, dropped, skeleton());
    check(!r.current && r.missing == std::vector<std::string>{"staff"}, "a dropped piece invalidates");
    auto reordered = std::vector<Piece>{in[1], in[0], in[2]};
    r = check_lineage(doc, reordered, skeleton());
    check(!r.current && r.order_changed, "a reorder invalidates");
    auto bones = skeleton();
    bones.bones[1].tail.y = 0.2;
    r = check_lineage(doc, in, bones);
    check(!r.current && r.skeleton_changed, "a skeleton change invalidates");
    expect_throw<std::invalid_argument>([&] { check_lineage(nlohmann::json{{"schema", "x"}}, in, skeleton()); },
                                        "malformed lineage refused");
}

void test_consolidation_rejections() {
    auto in = pieces();
    in[2].skeleton.bones[0].bind[3] += 1e-3;
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "bind mismatch refused (frame)");
    in = pieces();
    in[2].skeleton.bones[0].name = "hand_l";
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "bone missing from delivery skeleton");
    in = pieces();
    in[2].materials[1].name = "skin";
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "one name, two descriptors refused");
    in = pieces();
    in[1].mesh.corner_uv.reset();
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "mixed UV presence refused");
    in = pieces();
    in[2].placement[0] = 1.01;
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "scaled placement refused");
    in = pieces();
    in[2].placement = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "mirrored placement refused");
    in = pieces();
    in[0].weights[0] = {{0, 0.5}};
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "unnormalised weights refused");
    in = pieces();
    in[1].name = "body";
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "duplicate piece name refused");
    in = pieces();
    in[0].source_sha256 = "abc";
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "malformed source hash refused");
    in = pieces();
    in[2].materials.pop_back();
    expect_throw<std::invalid_argument>([&] { consolidate(in, skeleton()); }, "material count mismatch refused");
    auto nondeform = skeleton();
    nondeform.bones[1].deform = false;
    expect_throw<std::invalid_argument>([&] { consolidate(pieces(), nondeform); }, "weight on a non-deform bone refused");
}

// ---- 1.5 Equipment pivots ----

void test_equipment_pivot_invariants() {
    const auto staff = staff_piece();
    assembly::PartRecord record;
    record.id = "staff";
    record.source_path = "Equipment/staff.glb";
    record.source_sha256 = kHash2;
    record.slot = assembly::Slot::hand_item;
    record.attachment.socket = "hand_r_grip";
    record.attachment.pivot = assembly::PivotRule::hand_item_grip;
    record.landmarks = {{"grip_centre", {0, 0, 0}}, {"working_end", {0, 0, 0.9}}, {"front", {0, -0.05, 0}}};
    check(assembly::validate_pivot(record, staff.mesh).passed, "staff source passes the grip pivot rule");

    const auto in = pieces();
    const auto c = consolidate(in, skeleton());
    check(assembly::validate_pivot(record, in[2].mesh).passed, "staff source still in its grip frame after consolidation");
    // The creature copy is the socket transform applied to the source: the item re-attaches at the socket.
    double error = 0.0;
    const auto socket = grip_socket();
    for (std::uint32_t v = 0; v < 8; ++v) {
        const auto want = apply(socket, staff.mesh.positions[v]);
        const auto got = c.mesh.positions[c.pieces[2].first_position + v];
        error = std::max({error, std::abs(want.x - got.x), std::abs(want.y - got.y), std::abs(want.z - got.z)});
    }
    check(error <= 1e-12, "combined staff = hand socket x grip-frame source");

    // The reusable item exports alone in glTF axes: grip at the origin, working end +Y, front +Z, identity node.
    GlbWriteOptions o;
    o.basis = SourceBasis::blender_z_up;
    o.mesh_name = "SM_Staff";
    o.reload = [](const std::filesystem::path& p) { return load_gltf(p).mesh; };
    const auto r = write_glb(staff.mesh, g_dir / "SM_Staff.glb", o);
    double max_y = -1e9, min_y = 1e9, max_z = -1e9;
    for (const auto& t : load_gltf(r.output).mesh.triangles)
        for (const auto& p : t.positions) {
            max_y = std::max(max_y, p.y);
            min_y = std::min(min_y, p.y);
            max_z = std::max(max_z, p.z);
        }
    check(std::abs(max_y - 0.9) < 1e-6 && std::abs(min_y + 0.3) < 1e-6, "item axis +Z Blender -> +Y glTF, grip at 0");
    check(std::abs(max_z - 0.01) < 1e-6, "front -Y Blender -> +Z glTF");
    if (auto* data = parse_valid(r.output)) {
        const auto& node = data->nodes[0];
        check(!node.has_matrix && !node.has_translation && !node.has_rotation && !node.has_scale,
              "item node carries an identity transform");
        cgltf_free(data);
    } else {
        check(false, "item GLB passes cgltf_validate");
    }
}

// ---- 1.2 + 1.5: delivery file with sockets, sections, hair, skinning and axes ----

void test_skinned_delivery(SourceBasis basis) {
    const std::string tag = basis == SourceBasis::blender_z_up ? "z-up" : "y-up";
    const auto c = consolidate(pieces(), skeleton());
    std::vector<GlbMaterial> materials;
    TextureDelivery td;
    td.max_side = 4;
    td.normal_bit_depth = 8;
    for (const auto& m : c.materials) materials.push_back(deliver_material(m, td));
    const auto path = g_dir / ("SKM_Fixture_" + tag + ".glb");
    const auto r = write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, materials, path,
                                          write_options(basis));
    check(r.skin.ok && r.materials.ok, tag + ": skin and material verification ok");
    check(r.skin.max_rest_skin_error_m <= 1e-5, tag + ": rest-pose skinning reproduces positions");
    check(r.layout.primitive_domains == std::vector<std::uint32_t>{0, 1, 2}, tag + ": one primitive per section");
    check(r.sockets.size() == 1 && r.sockets[0].max_world_error <= 1e-5, tag + ": socket verified");

    // Independent read with cgltf: sections, hair alpha, socket world matrix in the file basis.
    if (auto* data = parse_valid(r.output)) {
        check(data->meshes_count == 1 && data->meshes[0].primitives_count == 3, tag + ": combined mesh, 3 sections");
        check(data->materials_count == 3 && data->materials[1].alpha_mode == cgltf_alpha_mode_mask &&
                  data->materials[1].double_sided && std::abs(data->materials[1].alpha_cutoff - 0.33f) < 1e-6f,
              tag + ": hair section MASK double-sided with its cutoff");
        check(data->materials[0].alpha_mode == cgltf_alpha_mode_opaque, tag + ": skin section opaque");
        const cgltf_node* socket = nullptr;
        for (cgltf_size i = 0; i < data->nodes_count; ++i)
            if (data->nodes[i].name && std::string(data->nodes[i].name) == "hand_r_grip") socket = &data->nodes[i];
        check(socket && socket->parent && socket->parent->name && std::string(socket->parent->name) == "hand_r",
              tag + ": socket node is a child of the hand_r joint");
        if (socket) {
            float world[16];
            cgltf_node_transform_world(socket, world);
            const auto s = grip_socket();
            // Expected = C S C^T, C = identity (Y-up) or (x, y, z) -> (x, z, -y).
            auto conv = [&](Vec3 v) { return basis == SourceBasis::blender_z_up ? Vec3{v.x, v.z, -v.y} : v; };
            const Vec3 t = conv({s[3], s[7], s[11]});
            const Vec3 axes[3] = {conv({s[0], s[4], s[8]}), conv({s[1], s[5], s[9]}), conv({s[2], s[6], s[10]})};
            // Columns of C R C^T are C applied to R's columns, permuted by C^T: source axis e_k maps to file axis.
            const Vec3 file_x = axes[0];
            const Vec3 file_y = basis == SourceBasis::blender_z_up ? axes[2] : axes[1];
            const Vec3 file_z = basis == SourceBasis::blender_z_up ? Vec3{-axes[1].x, -axes[1].y, -axes[1].z} : axes[2];
            double e = 0.0;
            const Vec3 cols[4] = {file_x, file_y, file_z, t};
            for (int col = 0; col < 4; ++col) {
                e = std::max(e, std::abs(world[col * 4 + 0] - cols[col].x));
                e = std::max(e, std::abs(world[col * 4 + 1] - cols[col].y));
                e = std::max(e, std::abs(world[col * 4 + 2] - cols[col].z));
            }
            check(e < 1e-5, tag + ": socket world matrix equals the converted socket (cgltf)");
        }
        cgltf_free(data);
    } else {
        check(false, tag + ": delivery passes cgltf_validate");
    }
    const auto file = load_skinned_glb(r.output);
    check(file.joints.size() == 2 && file.joints[1].name == "hand_r" && file.joints[1].parent == 0,
          tag + ": joints and hierarchy");
    expect_throw<std::runtime_error>([&] {
        write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, materials, path, write_options(basis));
    }, tag + ": existing delivery never overwritten");
}

void test_delivery_rejections() {
    const auto c = consolidate(pieces(), skeleton());
    auto o = write_options(SourceBasis::blender_z_up);
    o.sockets = {{"hand_r", "hand_r", grip_socket()}};
    expect_throw<std::invalid_argument>([&] {
        write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, c.materials, g_dir / "x1.glb", o);
    }, "socket named like a bone refused");
    o.sockets = {{"grip", "hand_l", grip_socket()}};
    expect_throw<std::invalid_argument>([&] {
        write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, c.materials, g_dir / "x2.glb", o);
    }, "socket on an unknown bone refused");
    o.sockets.clear();
    o.reload_skinned = nullptr;
    expect_throw<std::invalid_argument>([&] {
        write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, c.materials, g_dir / "x3.glb", o);
    }, "delivery without its verifier refused");
    // A verifier that reports a mismatch blocks publication and leaves nothing behind.
    o = write_options(SourceBasis::blender_z_up);
    o.verify_materials = [](const std::filesystem::path&, const std::vector<GlbMaterial>&) {
        MaterialVerificationReport report;
        report.mismatches = {"tampered"};
        return report;
    };
    expect_throw<std::runtime_error>([&] {
        write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, c.materials, g_dir / "x4.glb", o);
    }, "material mismatch blocks publication");
    check(!std::filesystem::exists(g_dir / "x4.glb"), "nothing published after a mismatch");
    bool staging_left = false;
    for (const auto& e : std::filesystem::directory_iterator(g_dir))
        staging_left = staging_left || e.path().extension() == ".tmp";
    check(!staging_left, "no staging file left");
}

// ---- 1.2 Textures ----

void test_texture_downsample() {
    // 2x2 -> 1x1: sRGB colour averages in linear light, linear data as stored, normals renormalised.
    const auto colour = png(2, 2, 3, 8, {0, 0, 0, 255, 255, 255, 0, 0, 0, 255, 255, 255});
    const auto c = downsample_png(colour, 1, 1, TextureEncoding::srgb_color, 8);
    const auto cv = decode(c.png, 8);
    check(cv.size() == 3 && cv[0] == 188 && cv[1] == 188, "sRGB average of black and white is 188 (linear 0.5)");
    const auto l = downsample_png(colour, 1, 1, TextureEncoding::linear, 8);
    check(decode(l.png, 8)[0] == 128, "linear average 127.5 rounds half up to 128");
    const auto l16 = downsample_png(colour, 1, 1, TextureEncoding::linear, 16);
    check(l16.info.bit_depth == 16 && decode(l16.png, 16)[0] == 32768, "16-bit output");
    // Normals (1,0,0) and (0,0,1) twice: mean (0.5, 0, 0.5) renormalised to (0.7071, 0, 0.7071).
    const auto normal = png(2, 1, 3, 16, {65535, 32768, 32768, 32768, 32768, 65535});
    const auto n = downsample_png(normal, 1, 1, TextureEncoding::normal, 16);
    const auto nv = decode(n.png, 16);
    const double nx = nv[0] / 65535.0 * 2 - 1, nz = nv[2] / 65535.0 * 2 - 1;
    check(std::abs(nx - std::sqrt(0.5)) < 1e-3 && std::abs(nz - std::sqrt(0.5)) < 1e-3, "normals renormalised");
    // RGBA keeps alpha as stored.
    const auto rgba = png(2, 1, 4, 8, {10, 10, 10, 0, 10, 10, 10, 255});
    const auto a = downsample_png(rgba, 1, 1, TextureEncoding::srgb_color, 8);
    check(a.info.color_type == 6 && decode(a.png, 8)[3] == 128, "alpha averaged as stored, RGBA kept");
    check(downsample_png(colour, 1, 1, TextureEncoding::srgb_color, 8).png == c.png, "deterministic bytes");
    check(c.sha256 == assembly::sha256_hex(c.png) && c.factor_x == 2 && c.factor_y == 2, "hash and factors reported");
    expect_throw<std::invalid_argument>([&] { downsample_png(colour, 3, 1, TextureEncoding::linear, 8); },
                                        "non-dividing size refused");
    expect_throw<std::invalid_argument>([&] { downsample_png(rgba, 1, 1, TextureEncoding::normal, 8); },
                                        "RGBA normal refused");
    expect_throw<std::invalid_argument>([&] { downsample_png(colour, 1, 1, TextureEncoding::linear, 12); },
                                        "bit depth 12 refused");
    expect_throw<std::invalid_argument>([&] { downsample_png("not a png", 1, 1, TextureEncoding::linear, 8); },
                                        "bad PNG refused");

    const auto skin = skin_material();
    TextureDelivery td;
    td.max_side = 2;
    td.normal_bit_depth = 8;
    const auto d = deliver_material(skin, td);
    const auto bi = inspect_png(d.base_color_png), ni = inspect_png(d.normal_png), oi = inspect_png(d.orm_png);
    check(bi.width == 2 && ni.width == 2 && oi.width == 2 && ni.bit_depth == 8 && bi.bit_depth == 8,
          "material delivered at 2x2, normal converted to 8-bit");
    check(skin.base_color_png == skin_material().base_color_png && inspect_png(skin.normal_png).bit_depth == 16,
          "authoring material not modified");
    td.max_side = 8;
    td.normal_bit_depth = 16;
    check(deliver_material(skin, td).base_color_png == skin.base_color_png, "texture within size kept byte-exact");
}

// ---- 1.2 Atlas ----

// Nearest texel of an RGB(A) 8-bit image at a bottom-left UV.
std::vector<std::uint16_t> texel(const std::string& png_bytes, Vec2 uv) {
    const auto info = inspect_png(png_bytes);
    const auto pixels = decode(png_bytes, 8);
    const int ch = info.color_type == 6 ? 4 : 3;
    const auto x = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::floor(uv.x * info.width)), info.width - 1);
    const auto y = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::floor((1.0 - uv.y) * info.height)), info.height - 1);
    const auto at = (static_cast<std::size_t>(y) * info.width + x) * static_cast<std::size_t>(ch);
    return {pixels.begin() + static_cast<std::ptrdiff_t>(at), pixels.begin() + static_cast<std::ptrdiff_t>(at + ch)};
}

std::string gradient(std::uint32_t side, int seed) {
    std::vector<std::uint16_t> s;
    for (std::uint32_t y = 0; y < side; ++y)
        for (std::uint32_t x = 0; x < side; ++x)
            for (int c = 0; c < 3; ++c) s.push_back(static_cast<std::uint16_t>((seed + 31 * x + 17 * y + 7 * c) % 256));
    return png(side, side, 3, 8, s);
}

void test_atlas_exact() {
    // Three quads, three opaque materials with equal factors and roles, different 8x8 images.
    IndexedMesh m;
    m.corner_uv.emplace();
    std::vector<GlbMaterial> materials;
    for (std::uint32_t q = 0; q < 3; ++q) {
        const auto base = static_cast<std::uint32_t>(m.positions.size());
        const double x = q;
        m.positions.insert(m.positions.end(), {{x, 0, 0}, {x + 1, 0, 0}, {x + 1, 0, 1}, {x, 0, 1}});
        m.triangles.push_back({base, base + 1, base + 2});
        m.triangles.push_back({base, base + 2, base + 3});
        // Texel centres 3.5 texels from the edges of an 8-texel tile.
        const Vec2 a{3.5 / 8, 3.5 / 8}, b{4.5 / 8, 3.5 / 8}, c{4.5 / 8, 4.5 / 8}, d{3.5 / 8, 4.5 / 8};
        m.corner_uv->push_back({a, b, c});
        m.corner_uv->push_back({a, c, d});
        m.material_domain.insert(m.material_domain.end(), {q, q});
        m.source_triangle.insert(m.source_triangle.end(), {2 * q, 2 * q + 1});
        GlbMaterial mat;
        mat.name = "M" + std::to_string(q);
        mat.base_color_png = gradient(8, 40 * static_cast<int>(q));
        mat.orm_png = gradient(8, 90 + static_cast<int>(q));
        materials.push_back(mat);
    }
    AtlasOptions border3;
    border3.min_border_texels = 3.0;
    const auto r = atlas_sections(m, std::nullopt, materials, {{"MI_Atlas", {0, 2}}}, border3);
    check(r.materials.size() == 2 && r.materials[0].name == "MI_Atlas" && r.materials[1].name == "M1",
          "atlas at the first member's position, M1 kept");
    check(r.material_map == std::vector<std::uint32_t>{0, 1, 0}, "domains renumbered");
    const auto info = inspect_png(r.materials[0].base_color_png);
    check(info.width == 16 && info.height == 8 && r.placements[1].tile_x == 1 && r.placements[0].columns == 2 &&
              r.placements[0].rows == 1,
          "two members in a 2 x 1 grid of 8 px tiles");
    check(r.placements[0].min_border_texels == 3.5, "border measured in texels");
    bool exact = true;
    for (std::size_t t = 0; t < m.triangles.size(); ++t) {
        const auto& src = materials[m.material_domain[t]];
        const auto& dst = r.materials[r.mesh.material_domain[t]];
        for (int k = 0; k < 3; ++k) {
            const auto uv = (*m.corner_uv)[t][static_cast<std::size_t>(k)];
            const auto uv2 = (*r.mesh.corner_uv)[t][static_cast<std::size_t>(k)];
            exact = exact && texel(src.base_color_png, uv) == texel(dst.base_color_png, uv2) &&
                    texel(src.orm_png, uv) == texel(dst.orm_png, uv2);
        }
    }
    check(exact, "every corner samples the same texel before and after the atlas (base colour and ORM)");
    check(materials[0].base_color_png == gradient(8, 0) && (*m.corner_uv)[0][0].x == 3.5 / 8, "inputs unchanged");
    auto mask = materials;
    mask[2].alpha_mode = AlphaMode::mask;
    expect_throw<std::invalid_argument>([&] { atlas_sections(m, std::nullopt, mask, {{"MI_Atlas", {0, 2}}}, border3); },
                                        "MASK and OPAQUE never share an atlas");
    auto sized = materials;
    sized[2].orm_png = gradient(4, 1);
    expect_throw<std::invalid_argument>([&] { atlas_sections(m, std::nullopt, sized, {{"MI_Atlas", {0, 2}}}, border3); },
                                        "different texture sizes refused");
    expect_throw<std::invalid_argument>([&] { atlas_sections(m, std::nullopt, materials, {{"MI_Atlas", {0, 2}}}); },
                                        "UVs closer than the default 4-texel border refused");
    auto outside = m;
    (*outside.corner_uv)[0][0].x = 1.25;
    expect_throw<std::invalid_argument>([&] { atlas_sections(outside, std::nullopt, materials, {{"MI_Atlas", {0, 2}}}, border3); },
                                        "UV outside [0, 1] refused");
    expect_throw<std::invalid_argument>([&] { atlas_sections(m, std::nullopt, materials, {{"M1", {0, 2}}}, border3); },
                                        "atlas name colliding with a kept material refused");
    expect_throw<std::invalid_argument>([&] {
        atlas_sections(m, std::nullopt, materials, {{"A", {0, 1}}, {"B", {1, 2}}}, border3);
    }, "a material in two groups refused");
}

void test_atlas_delivery() {
    auto in = pieces();
    in[2].materials[1] = skin_material();
    in[2].materials[1].name = "wood";
    in[2].materials[1].base_color_png = solid(8, {90, 60, 30});
    const auto c = consolidate(in, skeleton());
    check(c.materials.size() == 3 && c.materials[2].name == "wood", "skin-compatible wood section");
    // The body sheet's UVs reach the tile edge: refused at the default 4-texel border.
    expect_throw<std::invalid_argument>([&] { atlas_sections(c.mesh, c.corner_normals, c.materials, {{"MI_Creature", {0, 2}}}); },
                                        "edge-touching UVs refused by the default border");
    AtlasOptions loose;
    loose.min_border_texels = 0.0;
    const auto a = atlas_sections(c.mesh, c.corner_normals, c.materials, {{"MI_Creature", {0, 2}}}, loose);
    check(a.materials.size() == 2 && a.materials[1].alpha_mode == AlphaMode::mask, "one opaque atlas plus the MASK hair");
    const auto r = write_skinned_delivery(a.mesh, skeleton(), c.weights, a.corner_normals, a.materials,
                                          g_dir / "SKM_Fixture_Atlas.glb", write_options(SourceBasis::blender_z_up));
    check(r.skin.ok && r.materials.ok && r.layout.primitive_domains.size() == 2, "atlas delivery verified, two sections");
}

// ---- 1.2 Collision ----

void test_collision_boxes() {
    const auto c = consolidate(pieces(), skeleton());
    const auto shapes = collision_boxes(c, skeleton(), {{"torso", {"body", "hair"}, "root"}, {"staff", {"staff"}, "hand_r"}},
                                        "SKM_Fixture");
    check(shapes.size() == 2 && shapes[0].mesh_name == "UCX_SKM_Fixture_00" && shapes[1].mesh_name == "UCX_SKM_Fixture_01",
          "UCX_ names in declaration order");
    check(std::abs(shapes[0].box.min.x + 0.2) < 1e-12 && std::abs(shapes[0].box.max.z - 1.2) < 1e-12 &&
              std::abs(shapes[0].box.min.y + 0.02) < 1e-12,
          "torso box spans body and hair");
    const auto v = validate(shapes[0].mesh);
    check(v.triangles == 12 && v.boundary_edges == 0 && v.inconsistent_winding_edges == 0 && v.non_manifold_edges == 0,
          "closed consistently wound box");
    double volume = 0.0;
    for (const auto& t : shapes[1].mesh.triangles) {
        const auto& a = shapes[1].mesh.positions[t[0]];
        const auto& b = shapes[1].mesh.positions[t[1]];
        const auto& d = shapes[1].mesh.positions[t[2]];
        const auto x = cross(b, d);
        volume += (a.x * x.x + a.y * x.y + a.z * x.z) / 6.0;
    }
    const auto& box = shapes[1].box;
    check(std::abs(volume - (box.max.x - box.min.x) * (box.max.y - box.min.y) * (box.max.z - box.min.z)) < 1e-12,
          "outward winding: signed volume equals the box volume");
    const auto r = write_collision(shapes[0], g_dir / "UCX_SKM_Fixture_00.glb", SourceBasis::blender_z_up,
                                   [](const std::filesystem::path& p) { return load_gltf(p).mesh; });
    check(r.round_trip && r.round_trip->ok, "collision GLB reload-verified");
    if (auto* data = parse_valid(r.output)) {
        check(data->meshes_count == 1 && std::string(data->meshes[0].name) == "UCX_SKM_Fixture_00", "UCX mesh name in file");
        cgltf_free(data);
    } else {
        check(false, "collision passes cgltf_validate");
    }
    expect_throw<std::invalid_argument>([&] { collision_boxes(c, skeleton(), {{"x", {"cape"}, "root"}}, "SKM"); },
                                        "unknown piece refused");
    expect_throw<std::invalid_argument>([&] { collision_boxes(c, skeleton(), {{"x", {"body"}, "tail"}}, "SKM"); },
                                        "unknown bone refused");
    expect_throw<std::invalid_argument>([&] { collision_boxes(c, skeleton(), {{"x", {"body"}, "root"}}, "SKM"); },
                                        "zero-extent box (the flat body sheet) refused");
}

// ---- 1.2 LODs ----

void test_skinned_lods() {
    const auto c = consolidate(pieces(), skeleton());
    LodOptions lo;
    lo.ratios = {1.0, 0.5};
    lo.samples_per_side = 2000;
    const auto lods = skinned_lods(c, lo);
    check(lods.size() == 2 && lods[0].mesh.triangles.size() == c.mesh.triangles.size(), "LOD0 is the combined mesh");
    check(lods[1].mesh.triangles.size() < c.mesh.triangles.size(), "LOD1 simplified");
    bool weights_ok = lods[1].weights.size() == lods[1].mesh.positions.size();
    for (std::size_t v = 0; weights_ok && v < lods[1].mesh.positions.size(); ++v) {
        const auto& p = lods[1].mesh.positions[v];
        bool found = false;
        for (std::size_t s = 0; s < c.mesh.positions.size() && !found; ++s) {
            const auto& q = c.mesh.positions[s];
            if (p.x == q.x && p.y == q.y && p.z == q.z) {
                found = true;
                weights_ok = c.weights[s].size() == lods[1].weights[v].size() &&
                             c.weights[s][0].bone == lods[1].weights[v][0].bone &&
                             c.weights[s][0].weight == lods[1].weights[v][0].weight;
            }
        }
        weights_ok = weights_ok && found;
    }
    check(weights_ok, "LOD weights are the combined weights of the same positions");
    // LOD1 is written as its own verified skinned file (per-file LOD chain).
    auto o = write_options(SourceBasis::blender_z_up);
    o.preserve_normals = false;
    const auto r = write_skinned_delivery(lods[1].mesh, skeleton(), lods[1].weights, std::nullopt, c.materials,
                                          g_dir / "SKM_Fixture_LOD1.glb", o);
    check(r.skin.ok && r.materials.ok && r.sockets.size() == 1, "LOD1 delivery verified with its socket");

    // Coincident vertices of different pieces with different weights cannot be told apart: refused.
    auto in = pieces();
    in[1].weights[0] = {{0, 0.5}, {1, 0.5}};
    in[1].skeleton = skeleton();
    const auto ambiguous = consolidate(in, skeleton());
    expect_throw<std::invalid_argument>([&] { skinned_lods(ambiguous, lo); }, "ambiguous coincident weights refused");
}

// ---- 1.3 UzEngine cook: formats, conversion, handshake ----

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string uztexture_bytes(std::uint32_t w, std::uint32_t h, std::uint32_t mips, std::uint32_t format, std::uint32_t flags,
                            bool tight = true, std::uint32_t reserved_word = 0) {
    std::string out;
    auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff)); };
    auto u64 = [&](std::uint64_t v) { for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff)); };
    u32(kUzTextureMagic); u32(kUzTextureVersion); u32(w); u32(h); u32(mips); u32(format); u32(flags);
    for (int i = 0; i < 9; ++i) u32(i == 0 ? reserved_word : 0u);
    std::uint64_t offset = 64 + static_cast<std::uint64_t>(mips) * 24;
    std::vector<std::uint64_t> sizes;
    for (std::uint32_t m = 0; m < mips; ++m) {
        const std::uint32_t mw = std::max(1u, w >> m), mh = std::max(1u, h >> m);
        const std::uint64_t size = format == 0 ? static_cast<std::uint64_t>(mw) * mh * 4
                                              : static_cast<std::uint64_t>((mw + 3) / 4) * ((mh + 3) / 4) * ((format == 1 || format == 5) ? 8 : 16);
        u64(offset); u64(size); u32(mw); u32(mh);
        sizes.push_back(size);
        offset += size + (tight ? 0 : 1);
    }
    for (std::uint64_t s : sizes) out.append(static_cast<std::size_t>(s), '\x5a');
    return out;
}

void test_uzengine_formats() {
    // The pins name the four engine headers this writer follows.
    const auto& pins = uzengine_header_pins();
    check(pins.size() == 4 && std::string(pins[0].relative_path) == "engine/asset/formats/uzmesh_format.h" && std::string(pins[0].sha256).size() == 64,
          "four pinned engine headers");
    {
        const auto tree = g_dir / "engine";
        std::filesystem::create_directories(tree / "engine/asset/formats");
        std::filesystem::create_directories(tree / "engine/animation");
        std::filesystem::create_directories(tree / "engine/renderer/mesh");
        const auto missing = check_engine_headers(tree);
        check(missing.checked && missing.drift && missing.headers.size() == 4 && !missing.headers[0].present, "an engine tree without the headers is drift");
        std::ofstream(tree / "engine/asset/formats/uzmesh_format.h", std::ios::binary) << "// not the pinned text";
        const auto altered = check_engine_headers(tree);
        check(altered.drift && altered.headers[0].present && !altered.headers[0].matches && altered.headers[0].actual_sha256.size() == 64,
              "a header with other bytes is drift with its hash reported");
        // The refusal reads in one line: both commits and both hashes, whatever way git keeps the commit.
        const std::string loose(40, 'a'), packed(40, 'b');
        std::filesystem::create_directories(tree / ".git/refs/heads");
        std::ofstream(tree / ".git/HEAD", std::ios::binary) << "ref: refs/heads/main\n";
        std::ofstream(tree / ".git/packed-refs", std::ios::binary) << "# pack-refs with: peeled\n" << packed << " refs/heads/main\n";
        check(check_engine_headers(tree / "engine").engine_commit == packed, "the engine commit from the packed refs, found from a folder below");
        std::ofstream(tree / ".git/refs/heads/main", std::ios::binary) << loose << "\n";
        auto drifted = check_engine_headers(tree);
        const std::string line = describe_engine_drift(drifted);
        check(drifted.engine_commit == loose && line.find(loose) != std::string::npos && line.find(kUzEngineContractCommit) != std::string::npos &&
                  line.find(pins[0].sha256) != std::string::npos && line.find(altered.headers[0].actual_sha256) != std::string::npos &&
                  line.find("no file") != std::string::npos && line.find('\n') == std::string::npos,
              "the refusal names both commits and both hashes in one line");
        drifted.drift = false;
        check(describe_engine_drift(drifted).empty(), "no refusal without drift");
    }

    // UZMS static document round trip and the rules on its bytes.
    UzMeshDocument doc;
    for (int i = 0; i < 4; ++i) {
        UzVertex v;
        v.position = {static_cast<float>(i), 0.0f, 1.0f};
        v.normal = {0, 0, 1};
        v.uv = {static_cast<float>(i) / 3.0f, 0.5f};
        v.tangent = {1, 0, 0, 1};
        doc.vertices.push_back(v);
    }
    doc.indices = {0, 1, 2, 0, 2, 3};
    doc.submeshes = {{0, 0, 3, 0}, {0, 3, 3, 1}};
    doc.lods = {{0, 0, 2, 0.0f}};
    const std::string bytes = encode_uzmesh(doc);
    // 64 header + 16 LOD + 32 submeshes = 112 -> vertices at 128 (4 x 48 = 192) -> indices at 320 (6 x uint16 = 12) = 332 bytes.
    check(bytes.size() == 332, "encoded size with 64-byte aligned regions (" + std::to_string(bytes.size()) + ")");
    check(bytes.size() >= 64 && static_cast<unsigned char>(bytes[0]) == 'U' && bytes[1] == 'Z' && bytes[2] == 'M' && bytes[3] == 'S' && bytes[4] == 2 && bytes[8] == 0,
          "UZMS magic, version 2, static flags");
    const UzMeshDocument back = decode_uzmesh(bytes);
    check(back.vertices.size() == 4 && back.indices == doc.indices && back.submeshes.size() == 2 && back.submeshes[1].material_index == 1 && !back.skinned,
          "static document reads back");
    check(std::memcmp(&back.vertices[3], &doc.vertices[3], sizeof(UzVertex)) == 0, "vertex bytes exact");
    {
        auto u32_at = [&](std::string s, std::size_t at, std::uint32_t v) { for (int i = 0; i < 4; ++i) s[at + i] = static_cast<char>((v >> (8 * i)) & 0xff); return s; };
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 0, 0x12345678)); }, "bad magic refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 4, 3)); }, "version 3 refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 8, 2)); }, "unknown flag refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 28, 32)); }, "32-byte stride (the docs' VertexPosNormUV) refused as not the runtime layout");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 36, 68)); }, "unaligned vertex offset refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 16, 1)); }, "submesh sum differing from the LOD counts refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(bytes.substr(0, bytes.size() - 2)); }, "truncated index data refused");
        expect_throw<std::invalid_argument>([&] { decode_uzmesh(u32_at(bytes, 44, 7)); }, "a static mesh with a skeleton path length refused");
    }
    UzMeshDocument bad = doc;
    bad.indices[0] = 9;
    expect_throw<std::invalid_argument>([&] { encode_uzmesh(bad); }, "index out of range refused by the writer");
    bad = doc;
    bad.lods = {{0, 0, 1, 0.0f}};
    expect_throw<std::invalid_argument>([&] { encode_uzmesh(bad); }, "a submesh in no LOD refused");
    bad = doc;
    bad.skinned = true;
    expect_throw<std::invalid_argument>([&] { encode_uzmesh(bad); }, "skinned without a skeleton path refused");
    bad.skeleton_path = "SK_x.uzskel";
    expect_throw<std::invalid_argument>([&] { encode_uzmesh(bad); }, "skinned weights not summing to 255 refused");

    // UZSK round trip and rules.
    std::vector<UzSkelBone> bones(2);
    bones[0].name = "root";
    bones[1].name = "hand_r";
    bones[1].parent = 0;
    bones[1].translation = {100.0f, -40.0f, 0.0f};
    bones[1].rotation = {0.0f, 0.0f, 0.70710677f, 0.70710677f};
    const std::string skel = encode_uzskel(bones);
    check(skel.size() == 16 + (44 + 4) + (44 + 6) && skel[0] == 'U' && skel[1] == 'Z' && skel[2] == 'S' && skel[3] == 'K', "UZSK header and per-bone size");
    const auto back_bones = decode_uzskel(skel);
    check(back_bones.size() == 2 && back_bones[1].name == "hand_r" && back_bones[1].parent == 0 && back_bones[1].translation == bones[1].translation &&
              back_bones[1].rotation == bones[1].rotation && back_bones[1].scale == std::array<float, 3>{1, 1, 1},
          "skeleton reads back");
    expect_throw<std::invalid_argument>([&] { decode_uzskel(skel.substr(0, skel.size() - 1)); }, "truncated skeleton refused");
    expect_throw<std::invalid_argument>([&] { decode_uzskel(skel + "x"); }, "trailing skeleton bytes refused");
    std::vector<UzSkelBone> reversed = bones;
    reversed[0].parent = 1;
    reversed[1].parent = -1;
    expect_throw<std::invalid_argument>([&] { encode_uzskel(reversed); }, "a parent after its child refused");
    expect_throw<std::invalid_argument>([&] { encode_uzskel({}); }, "no bones refused");
    expect_throw<std::invalid_argument>([&] { encode_uzskel(std::vector<UzSkelBone>(257, bones[0])); }, "257 bones refused");

    // UZTX header rules.
    const auto rgba = inspect_uztexture(uztexture_bytes(8, 4, 4, 0, 1));
    check(rgba.width == 8 && rgba.mip_count == 4 && rgba.srgb && rgba.mips[3].width == 1 && rgba.mips[3].height == 1 && rgba.mips[0].size == 128,
          "RGBA8 sRGB chain inspected");
    const auto bc7 = inspect_uztexture(uztexture_bytes(16, 16, 5, 4, 1));
    check(bc7.format == 4 && std::string(uztexture_format_name(bc7.format)) == "BC7" && bc7.mips[0].size == 256 && bc7.mips[4].size == 16, "BC7 block sizes");
    const auto bc4 = inspect_uztexture(uztexture_bytes(16, 16, 1, 5, 0));
    check(bc4.mips[0].size == 128 && std::string(uztexture_format_name(5)) == "BC4", "BC4 half-size blocks");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 1, 3, 1)); }, "sRGB on BC5 refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 6, 4, 0)); }, "too many mips refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 2, 4, 0, false)); }, "mips not tightly packed refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 1, 6, 0)); }, "format 6 refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 1, 4, 4)); }, "unknown flag refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 1, 4, 0, true, 1)); }, "reserved word refused");
    expect_throw<std::invalid_argument>([&] { inspect_uztexture(uztexture_bytes(16, 16, 1, 4, 0) + "x"); }, "trailing texture bytes refused");

    // The delivery fixture through the conversion: the written SKM reloaded, converted, encoded and read back.
    const auto c = consolidate(pieces(), skeleton());
    auto o = write_options(SourceBasis::blender_z_up);
    const auto written = write_skinned_delivery(c.mesh, skeleton(), c.weights, c.corner_normals, c.materials, g_dir / "SKM_Engine.glb", o);
    const SkinnedGlbFile file = load_skinned_glb(written.output);
    check(file.joints.size() == 2 && file.joints[1].parent == 0, "fixture skin reloaded");
    const auto engine_bones = uzskel_from_joints(file.joints);
    check(engine_bones.size() == 2 && engine_bones[0].parent == -1 && engine_bones[1].parent == 0, "two engine bones in joint order");
    // hand_r head (-0.4, 0, 1.0) in Blender Z-up is (-0.4, 1.0, 0) in glTF Y-up; engine (z, -x, y) x 100 = (0, 40, 100) cm.
    check(std::abs(engine_bones[1].translation[0] - 0.0f) < 1e-3f && std::abs(engine_bones[1].translation[1] - 40.0f) < 1e-3f &&
              std::abs(engine_bones[1].translation[2] - 100.0f) < 1e-3f,
          "hand_r bind translation converted to the engine frame in centimetres (" + std::to_string(engine_bones[1].translation[0]) + ", " +
              std::to_string(engine_bones[1].translation[1]) + ", " + std::to_string(engine_bones[1].translation[2]) + ")");
    const double qn = std::sqrt(static_cast<double>(engine_bones[1].rotation[0]) * engine_bones[1].rotation[0] + static_cast<double>(engine_bones[1].rotation[1]) * engine_bones[1].rotation[1] +
                                static_cast<double>(engine_bones[1].rotation[2]) * engine_bones[1].rotation[2] + static_cast<double>(engine_bones[1].rotation[3]) * engine_bones[1].rotation[3]);
    check(std::abs(qn - 1.0) < 1e-5, "unit quaternion");
    // The bind comes from the inverse bind matrices, not the node pose: posed joint nodes (the IBM kept) give the same
    // engine skeleton, and the written TRS chain reproduces the bind (root review P1, 2026-11-02).
    UzSkelConversion rest_stats;
    const auto rest_bones = uzskel_from_joints(file.joints, &rest_stats);
    check(rest_stats.posed_joints == 0 && rest_stats.max_pose_vs_bind < 1e-5 && rest_stats.max_recomposition_translation_error_cm <= 1e-3,
          "a file at its bind pose: no posed joint, bind recomposed");
    auto posed_joints = file.joints;
    {  // rotate hand_r's node 30 degrees about its own X axis (column-major world), IBM unchanged
        const double cos30 = std::cos(0.5235987755982988), sin30 = std::sin(0.5235987755982988);
        auto& w = posed_joints[1].world;
        const std::array<double, 16> m = w;
        // world' = world x Rx (column-major): columns 1 and 2 mix.
        for (int row = 0; row < 3; ++row) {
            const double c1 = m[static_cast<std::size_t>(1 * 4 + row)], c2 = m[static_cast<std::size_t>(2 * 4 + row)];
            w[static_cast<std::size_t>(1 * 4 + row)] = cos30 * c1 + sin30 * c2;
            w[static_cast<std::size_t>(2 * 4 + row)] = -sin30 * c1 + cos30 * c2;
        }
    }
    UzSkelConversion posed_stats;
    const auto posed_bones = uzskel_from_joints(posed_joints, &posed_stats);
    bool same_bind = posed_bones.size() == rest_bones.size();
    for (std::size_t b = 0; same_bind && b < rest_bones.size(); ++b)
        same_bind = posed_bones[b].translation == rest_bones[b].translation && posed_bones[b].rotation == rest_bones[b].rotation;
    check(posed_stats.posed_joints == 1 && posed_stats.max_pose_vs_bind > 0.1 && same_bind,
          "posed joint nodes with the original IBM keep the original bind (posed " + std::to_string(posed_stats.posed_joints) + ")");
    auto scaled = file.joints;
    for (int k = 0; k < 3; ++k) scaled[1].inverse_bind[static_cast<std::size_t>(k)] *= 2.0;  // a scaled inverse bind
    expect_throw<std::invalid_argument>([&] { uzskel_from_joints(scaled); }, "a non-rigid inverse bind refused");
    auto armature_parent = file.joints;
    armature_parent[0].parent_outside_skin = true;  // e.g. an Armature node above the root joint: part of the bind
    UzSkelConversion parent_stats;
    check(uzskel_from_joints(armature_parent, &parent_stats).size() == 2 && parent_stats.joints_under_non_joint_parent == 1,
          "a root joint under a non-joint node is counted, its transform being part of the IBM bind");
    UzMeshConversion stats;
    const UzMeshDocument skinned = uzmesh_from_skinned_glb(file, "SK_Engine.uzskel", &stats);
    check(skinned.skinned && skinned.skeleton_path == "SK_Engine.uzskel" && skinned.submeshes.size() == c.materials.size() &&
              stats.triangles == c.mesh.triangles.size() && stats.corners == 3 * c.mesh.triangles.size() && stats.vertices <= stats.corners,
          "skinned document: one submesh per section, indexed vertices");
    check(stats.max_influences_seen == 2 && stats.corners_pruned == 0 && stats.max_dropped_weight == 0.0 && stats.max_quantisation_error <= 0.5 / 255.0,
          "two influences at most, none pruned, quantisation within half a step");
    bool sums = true, order_kept = true;
    for (const auto& v : skinned.vertices) sums = sums && (v.bone_weights[0] + v.bone_weights[1] + v.bone_weights[2] + v.bone_weights[3]) == 255;
    check(sums, "every skinned vertex sums to 255");
    // Engine space: the first body corner (-0.2, 0, 0) Blender -> glTF (-0.2, 0, 0) -> engine (0, 20, 0) cm; the body sheet normal (0, -1, 0)
    // Blender -> glTF (0, 0, 1) -> engine (1, 0, 0).
    const auto& tri0 = file.soup.triangles[0];
    const UzVertex& first = skinned.vertices[skinned.indices[0]];
    const std::array<float, 3> expected_p{static_cast<float>(tri0.positions[0].z * 100.0), static_cast<float>(-tri0.positions[0].x * 100.0), static_cast<float>(tri0.positions[0].y * 100.0)};
    check(first.position == expected_p, "first corner mapped X = z, Y = -x, Z = y in centimetres");
    check(std::abs(first.normal[0] - 1.0f) < 1e-5f && std::abs(first.normal[1]) < 1e-5f && std::abs(first.normal[2]) < 1e-5f, "body normal mapped to +X");
    check(first.uv[0] == static_cast<float>((*tri0.uv)[0].x) && first.uv[1] == static_cast<float>((*tri0.uv)[0].y), "UV kept as stored");
    const float tl = std::sqrt(first.tangent[0] * first.tangent[0] + first.tangent[1] * first.tangent[1] + first.tangent[2] * first.tangent[2]);
    check(std::abs(tl - 1.0f) < 1e-4f && (first.tangent[3] == 1.0f || first.tangent[3] == -1.0f), "MikkTSpace tangent unit with handedness");
    // The engine's bitangent, cross(N, T) * w, runs along +v (down the picture) on every triangle.
    std::size_t against = 0;
    for (std::size_t i = 0; i < skinned.indices.size(); i += 3) {
        const UzVertex* q[3]{&skinned.vertices[skinned.indices[i]], &skinned.vertices[skinned.indices[i + 1]], &skinned.vertices[skinned.indices[i + 2]]};
        const double du1 = double(q[1]->uv[0]) - q[0]->uv[0], du2 = double(q[2]->uv[0]) - q[0]->uv[0];
        const double det = du1 * (double(q[2]->uv[1]) - q[0]->uv[1]) - du2 * (double(q[1]->uv[1]) - q[0]->uv[1]);
        for (const UzVertex* corner : q) {
            const auto& n = corner->normal;
            const auto& t = corner->tangent;
            double along = 0.0;
            for (std::size_t a = 0; a < 3; ++a) {
                const std::size_t b = (a + 1) % 3, d = (a + 2) % 3;
                const double bitangent = (double(n[b]) * t[d] - double(n[d]) * t[b]) * t[3];
                along += bitangent * ((double(q[2]->position[a]) - q[0]->position[a]) * du1 - (double(q[1]->position[a]) - q[0]->position[a]) * du2);
            }
            if (det != 0.0 && along * det <= 0.0) ++against;
        }
    }
    check(against == 0, "the bitangent of the engine runs down the picture (" + std::to_string(against) + " corners against)");
    for (std::size_t t = 0; t < 3 && order_kept; ++t) order_kept = skinned.indices[t] < skinned.vertices.size();
    check(order_kept, "indices in range");
    const std::string skinned_bytes = encode_uzmesh(skinned);
    const UzMeshDocument skinned_back = decode_uzmesh(skinned_bytes);
    check(skinned_back.skinned && skinned_back.skeleton_path == "SK_Engine.uzskel" && skinned_back.vertices.size() == skinned.vertices.size() &&
              skinned_back.indices == skinned.indices && static_cast<unsigned char>(skinned_bytes[8]) == 1 && static_cast<unsigned char>(skinned_bytes[28]) == 56,
          "skinned bytes read back: flag 0x1, stride 56, skeleton path");
    check(std::memcmp(skinned_back.vertices.data(), skinned.vertices.data(), skinned.vertices.size() * sizeof(UzVertex)) == 0, "skinned vertices exact");

    // Pruning: a corner with five influences keeps the four largest and reports the dropped weight.
    SkinnedGlbFile five = file;
    five.influences[0][0] = {{0, 0.4f}, {1, 0.3f}, {0, 0.15f}, {1, 0.1f}, {0, 0.05f}};
    UzMeshConversion pruned_stats;
    const UzMeshDocument pruned = uzmesh_from_skinned_glb(five, "SK_Engine.uzskel", &pruned_stats);
    check(pruned_stats.corners_pruned == 1 && std::abs(pruned_stats.max_dropped_weight - 0.05) < 1e-6 && pruned_stats.max_influences_seen == 5, "five influences pruned to four, 0.05 dropped");
    const UzVertex& pv = pruned.vertices[pruned.indices[0]];
    check(pv.bone_weights[0] + pv.bone_weights[1] + pv.bone_weights[2] + pv.bone_weights[3] == 255 && pv.bone_weights[0] == 107,
          "pruned weights renormalised to 255 with the largest adjusted (" + std::to_string(pv.bone_weights[0]) + ")");

    // A static delivery through the static path: the same combined mesh written as a static textured GLB (the static
    // reader refuses skins by design).
    GlbWriteOptions static_options;
    static_options.basis = SourceBasis::blender_z_up;
    static_options.normals = NormalMode::provided;
    static_options.corner_normals = c.corner_normals;
    static_options.tangents = true;
    static_options.mesh_name = "SM_Engine";
    static_options.materials = c.materials;
    const auto static_written = write_glb(c.mesh, g_dir / "SM_Engine.glb", static_options);
    const RichStaticMesh rich = load_gltf_with_normals(static_written.output);
    check(rich.corner_normals.size() == file.soup.triangles.size(), "static reader sees the same triangles");
    UzMeshConversion static_stats;
    const UzMeshDocument static_doc = uzmesh_from_static_glb(rich.loaded.mesh, rich.corner_normals, &static_stats);
    check(!static_doc.skinned && static_doc.vertices.size() <= skinned.vertices.size() && static_stats.triangles == stats.triangles, "static document from the same file");
    const UzMeshDocument static_back = decode_uzmesh(encode_uzmesh(static_doc));
    check(static_back.vertices.size() == static_doc.vertices.size() && static_back.indices == static_doc.indices && !static_back.skinned, "static bytes read back");
}

// The cook child against a stand-in cooker that is not UzPainter: its output must be refused, never passed.
void test_cook_refusals() {
    const auto dir = g_dir / "cook";
    std::filesystem::create_directories(dir);
    const std::string albedo = solid(8, {200, 150, 120}), normal = solid(8, {128, 128, 255}), orm = solid(8, {255, 180, 0});
    std::ofstream(dir / "a.png", std::ios::binary) << albedo;
    std::ofstream(dir / "n.png", std::ios::binary) << normal;
    std::ofstream(dir / "o.png", std::ios::binary) << orm;
    CookTextures textures{dir / "a.png", dir / "n.png", dir / "o.png"};
    expect_throw<std::invalid_argument>([&] { cook_uzengine_textures(dir / "missing.exe", "MI_X", dir / "out", textures, std::chrono::seconds(5)); },
                                        "missing cooker refused before any spawn");
    expect_throw<std::invalid_argument>([&] { cook_uzengine_textures(g_dir / "SKM_Engine.glb", "MI/X", dir / "out", textures, std::chrono::seconds(5)); },
                                        "a set name with a separator refused");
    CookTextures raised = textures;
    raised.height = dir / "a.png";
    expect_throw<std::invalid_argument>([&] { cook_uzengine_textures(g_dir / "SKM_Engine.glb", "MI_X", dir / "out", raised, std::chrono::seconds(5)); },
                                        "a height without its depth refused");
    // cmd.exe (true elsewhere) as the cooker: it exits 0 and prints no receipt, so nothing is verified.
#ifdef _WIN32
    wchar_t system_dir[MAX_PATH]{};
    GetSystemDirectoryW(system_dir, MAX_PATH);
    const std::filesystem::path cmd = std::filesystem::path(system_dir) / L"cmd.exe";
#else
    const std::filesystem::path cmd = "/bin/true";
#endif
    const CookResult fake = cook_uzengine_textures(cmd, "MI_X", dir / "out", textures, std::chrono::seconds(20));
    check(!fake.verified && !fake.timed_out && fake.receipt.is_null() && !fake.mismatches.empty(), "a cooker without a receipt is not verified");
}

// The delivery material's semantics on UzPainter's .uzmat (panel 2026-11-02 option B): only twoSided and the MASK
// PBROutput alphaClipThreshold may change; everything else must agree and is kept.
void test_uzmat_derivation() {
    using nlohmann::json;
    // UzPainter's graph as cook-uzengine writes it (compact, sorted keys; PBROutput first, no floatParams).
    const auto graph = [](const std::string& name, const std::string& blend) {
        return json{{"blendMode", blend}, {"domain", "Surface"},
                    {"expressions", json::array({json{{"id", 1}, {"type", "PBROutput"},
                                                      {"inputs", json::array({json{{"pin", 0}, {"srcExpr", 2}, {"srcPin", 0}}})}},
                                                 json{{"id", 2}, {"name", "Albedo"}, {"type", "TextureSample"},
                                                      {"stringParams", {{"texturePath", name + "_albedo.uztexture"}}}}})},
                    {"name", name}, {"params", {{"aoMultiplier", 1}, {"normalStrength", 1}}}, {"shadingModel", "DefaultLit"},
                    {"twoSided", false}, {"version", 1}};
    };
    const std::string body = graph("Body", "Opaque").dump();
    const UzmatDerivation same = derive_uzmat(body, "OPAQUE", false, 0.5);
    check(same.mismatches.empty() && same.changed.empty() && same.bytes == body, "an opaque one-sided material keeps UzPainter's bytes");
    check(same.uzpainter.at("twoSided") == false && same.uzpainter.at("blendMode") == "Opaque" && same.uzpainter.at("alphaClipThreshold").is_null(),
          "UzPainter's own values are reported");

    const json hair = graph("Hair", "Masked");
    const UzmatDerivation card = derive_uzmat(hair.dump(), "MASK", true, 0.333);
    const std::set<std::string> card_changed(card.changed.begin(), card.changed.end());
    check(card.mismatches.empty() && card_changed == std::set<std::string>{"/twoSided", "/expressions/0/floatParams"},
          "a double-sided MASK card changes twoSided and adds the PBROutput floatParams");
    const json derived = json::parse(card.bytes);
    check(derived.at("twoSided") == true && derived.at("expressions")[0].at("floatParams").at("alphaClipThreshold") == 0.333,
          "the derived graph carries the delivery's two-sidedness and cutoff");
    json reverted = derived;
    reverted["twoSided"] = false;
    reverted["expressions"][0].erase("floatParams");
    check(reverted == hair && card.bytes == derived.dump(), "nothing else in the graph changes; compact serialisation like UzPainter's");

    json tuned = hair;
    tuned["expressions"][0]["floatParams"] = {{"alphaClipThreshold", 0.5}, {"other", 2}};
    const UzmatDerivation retuned = derive_uzmat(tuned.dump() + "\n", "MASK", false, 0.4);
    check(retuned.mismatches.empty() && retuned.changed == std::vector<std::string>{"/expressions/0/floatParams/alphaClipThreshold"} &&
              json::parse(retuned.bytes).at("expressions")[0].at("floatParams").at("other") == 2 && retuned.bytes.back() == '\n',
          "an existing cutoff is replaced, its siblings and the trailing newline kept");
    check(derive_uzmat(hair.dump(), "MASK", false, 0.3333).changed == std::vector<std::string>{"/expressions/0/floatParams"},
          "a one-sided card still records its cutoff");

    const UzmatDerivation wrong_blend = derive_uzmat(body, "MASK", true, 0.333);
    check(!wrong_blend.mismatches.empty() && wrong_blend.bytes.empty() && wrong_blend.changed.empty(), "a blend that disagrees with the delivery is refused");
    check(!derive_uzmat(hair.dump(), "BLEND", true, 0.5).mismatches.empty(), "BLEND has no derivation and is refused");
    check(!derive_uzmat("not json", "OPAQUE", false, 0.5).mismatches.empty(), "a graph that is not JSON is refused");
    json two_outputs = hair;
    two_outputs["expressions"].push_back(json{{"id", 9}, {"type", "PBROutput"}});
    check(!derive_uzmat(two_outputs.dump(), "MASK", true, 0.333).mismatches.empty(), "a MASK graph with two PBROutputs is refused");
    json no_flag = hair;
    no_flag.erase("twoSided");
    check(!derive_uzmat(no_flag.dump(), "MASK", true, 0.333).mismatches.empty(), "a graph without a boolean twoSided is refused");
    check(!derive_uzmat(hair.dump(), "MASK", true, 1.5).mismatches.empty(), "a cutoff outside [0, 1] is refused");
}

} // namespace

int main() {
    g_dir = std::filesystem::temp_directory_path() /
            ("uzasset-delivery-" + std::to_string(std::random_device{}()) + "-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(g_dir);
    try {
        test_consolidation_appends_without_welding();
        test_material_sections();
        test_invalidation();
        test_consolidation_rejections();
        test_equipment_pivot_invariants();
        test_skinned_delivery(SourceBasis::gltf_y_up);
        test_skinned_delivery(SourceBasis::blender_z_up);
        test_delivery_rejections();
        test_texture_downsample();
        test_atlas_exact();
        test_atlas_delivery();
        test_collision_boxes();
        test_skinned_lods();
        test_uzengine_formats();
        test_cook_refusals();
        test_uzmat_derivation();
    } catch (const std::exception& e) {
        ++failures;
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
    }
    std::error_code ignored;
    std::filesystem::remove_all(g_dir, ignored);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "delivery_tests: all passed\n";
    return 0;
}
