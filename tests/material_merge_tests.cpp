// Pieces with several materials as one: the ranges, the layout of all levels, the skeleton, what is left out and what is
// refused. `material_merge_tests --fixture DIR` writes the small files that tests/ops_material_tests.ps1 runs through the program.
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"
#include "uzasset/material_merge.hpp"

#include <spng.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

using namespace uzasset;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

template <class Error = std::invalid_argument>
void refused(const std::function<void()>& act, const std::string& word, const std::string& what) {
    try {
        act();
    } catch (const Error& e) {
        check(std::string(e.what()).find(word) != std::string::npos, what + ", but the message is: " + e.what());
        return;
    }
    check(false, what + " is not refused");
}

// Flat squares of `side` metres beside each other, one for each slot, each on its own place of the UV.
struct Square {
    std::string slot;
    double u{}, v{}, size{};  // in the UV
    bool mirrored{};
};

fbx::Scene plate(const std::string& name, const std::vector<Square>& squares, double z, int cuts, const std::vector<std::string>& bones) {
    fbx::Scene s;
    s.name = name;
    fbx::Mesh m;
    m.name = m.node = name;
    m.uv_layers.push_back({"UVMap", {}});
    m.face_offsets.push_back(0);
    m.skin = fbx::Skin{{0}, {}};
    for (std::size_t b = 0; b < bones.size(); ++b)
        s.bones.push_back({bones[b], int(b) - 1, fbx::compose({0, 0, 0.25 * double(b)}, {0, 0, 0, 1}, {1, 1, 1})});
    for (std::size_t q = 0; q < squares.size(); ++q) {
        const Square& square = squares[q];
        std::size_t slot = 0;
        while (slot < s.materials.size() && s.materials[slot].name != square.slot) ++slot;
        if (slot == s.materials.size()) {
            fbx::Material material;
            material.name = square.slot;
            material.base_color_map = "T_" + square.slot + ".png";
            s.materials.push_back(material);
            m.materials.push_back(static_cast<std::uint32_t>(slot));
        }
        const auto base = static_cast<std::uint32_t>(m.positions.size()), row = static_cast<std::uint32_t>(cuts + 1);
        for (int y = 0; y <= cuts; ++y)
            for (int x = 0; x <= cuts; ++x) {
                const double share = double(x) / cuts;
                m.positions.push_back({double(q) * 1.5 + share, double(y) / cuts, z});
                m.skin->weights.push_back({0, 1 - share * 0.5});
                if (share > 0) m.skin->weights.push_back({static_cast<std::uint32_t>(bones.size() - 1), share * 0.5});
                m.skin->offsets.push_back(static_cast<std::uint32_t>(m.skin->weights.size()));
            }
        for (std::uint32_t y = 0; y < std::uint32_t(cuts); ++y)
            for (std::uint32_t x = 0; x < std::uint32_t(cuts); ++x) {
                const std::uint32_t a = base + y * row + x;
                for (const std::uint32_t v : {a, a + 1, a + row + 1, a, a + row + 1, a + row}) {
                    const double s0 = double((v - base) % row) / cuts, t0 = double((v - base) / row) / cuts;
                    m.corners.push_back(v);
                    m.corner_normals.push_back({0, 0, 1});
                    m.uv_layers[0].values.push_back({square.u + square.size * (square.mirrored ? 1 - s0 : s0), square.v + square.size * t0});
                }
                for (int t = 0; t < 2; ++t) {
                    m.face_offsets.push_back(m.face_offsets.back() + 3);
                    m.face_materials.push_back(static_cast<std::uint32_t>(slot));
                }
            }
    }
    s.meshes.push_back(std::move(m));
    return s;
}

// Skin with two squares, one mirrored on the same texels as the other; gear with leather and a fringe.
const std::vector<Square> kBody{{"Skin", 0.05, 0.05, 0.6, false}, {"Skin", 0.05, 0.05, 0.6, true}};
const std::vector<Square> kGear{{"Leather", 0.1, 0.1, 0.4, false}, {"Fringe", 0, 0, 2.5, false}, {"Leather", 0.55, 0.1, 0.4, false}};
const std::vector<std::string> kBones{"root", "spine", "head"}, kGearBones{"root", "spine"};

std::vector<material::Piece> outfit() {
    material::Piece body{"Body", 1, {}, {}}, gear{"Gear", 1, {{"Leather", {"Leather", "Straps"}}}, {}};
    for (const int cuts : {4, 2, 1}) body.levels.push_back(plate("Body", kBody, 0, cuts, kBones));
    for (const int cuts : {3, 1}) gear.levels.push_back(plate("Gear", kGear, 0.1, cuts, kGearBones));
    return {body, gear};
}

std::map<std::string, material::Material> materials() {
    return {{"Skin", {512, 512}}, {"Leather", {256, 128}}, {"Fringe", {256, 256}}};
}

const material::Options kOptions{"Outfit", 512, 16, 1};

// One quarter of the sheet for each source: enough to try the merge without the packer.
uv::PackResult shelves(std::span<const uv::PackTriangle> triangles, std::span<const uv::PackSource> sources, const uv::PackOptions& options) {
    uv::PackResult out;
    out.source_scale.assign(sources.size(), 0.25);
    for (const auto& t : triangles) out.cluster_of_triangle.push_back(t.source);
    for (std::size_t s = 0; s < sources.size(); ++s) out.placement.push_back({0.25, 1, double(s + 1) * options.sheet / 4 + 100, 20});
    return out;
}

std::vector<std::string> round_trip(const std::vector<material::Piece>& pieces, const material::Merged& merged, std::size_t level, bool plan) {
    const fbx::Scene& scene = plan ? merged.levels[level].plan : merged.levels[level].delivery;
    return material::compare(pieces, materials(), merged, kOptions, level, fbx::read_fbx(fbx::write_mesh_file(scene)).scene, plan);
}

void merges(const material::Packer& packer, const std::string& with) {
    const auto pieces = outfit();
    const material::Merged merged = material::merge(pieces, materials(), kOptions, packer);
    check(merged.levels.size() == 3, with + "as many levels as the piece with the most");
    check(merged.warnings.size() == 1 && merged.warnings[0].find("'Gear' has 2 of 3 levels") != std::string::npos, with + "a piece with fewer levels is told");
    check(merged.left_out.size() == 1 && merged.left_out[0].material == "Fringe" && merged.left_out[0].reason.find("2.5") != std::string::npos, with + "a UV beyond the sheet is left out with the reason");
    const material::Level& near = merged.levels[0];
    check(near.ranges.size() == 2 && near.ranges[0].count == 64 && near.ranges[1].first == 64 && near.ranges[1].count == 36 && near.ranges[1].region == "Straps", with + "one range for each piece and region, one after the other");
    check(near.left_out.size() == 1 && near.left_out[0].first == 100 && near.left_out[0].count == 18, with + "the part that is left out comes after them");
    check(near.plan.materials.size() == 1 && near.plan.meshes[0].face_count() == 100, with + "the plan holds what is merged");
    check(near.delivery.materials.size() == 2 && near.delivery.materials[1].name == "Fringe" && near.delivery.meshes[0].face_count() == 118, with + "the delivery is complete");
    for (std::size_t l = 0; l < 3; ++l) {
        check(merged.levels[l].plan.bones.size() == 3, with + "every level has the bones of all");
        for (const bool plan : {true, false})
            for (const std::string& w : round_trip(pieces, merged, l, plan)) check(false, with + "level " + std::to_string(l) + ": " + w);
    }
    // The corner (0, 0) of the first square has one place in the new UV on every level.
    const auto at = [&](std::size_t l) { return merged.levels[l].plan.meshes[0].uv_layers[0].values[0]; };
    check(std::hypot(at(0)[0] - at(2)[0], at(0)[1] - at(2)[1]) < 1e-9, with + "all levels share one layout");
    check(merged.parts.size() == 2 && std::abs(merged.parts[0].texels_per_cm - 0.6 * 512 / 100) < 1e-9 && merged.parts[0].texels_per_cm_after <= merged.parts[0].texels_per_cm, with + "texels per cm before and after");

    material::Merged broken = merged;
    broken.levels[0].plan.meshes[0].positions[3][1] += 0.001;
    broken.levels[0].plan.meshes[0].skin->weights[1].weight += 0.01;
    broken.levels[0].plan.meshes[0].uv_layers[1].values[7][0] += 0.001;
    std::swap(broken.levels[0].plan.meshes[0].uv_layers[0].values[0], broken.levels[0].plan.meshes[0].uv_layers[0].values[2]);
    std::string said;
    for (const std::string& w : round_trip(pieces, broken, 0, true)) said += w + "\n";
    for (const char* word : {"point that moved", "weight that changed", "old UV that changed", "mirrored"}) check(said.find(word) != std::string::npos, with + "the comparison sees: " + word + ", and says " + said);
}

void refuses() {
    const auto run = [](const std::vector<material::Piece>& pieces, const std::map<std::string, material::Material>& with) { return material::merge(pieces, with, kOptions, shelves); };
    auto pieces = outfit();
    pieces[1].levels[0].bones[1].rest[11] += 0.001;
    refused([&] { run(pieces, materials()); }, "Bone 'spine' of 'Body' and 'Gear' stands at two places", "a bone with two places");
    pieces = outfit();
    pieces[1].levels[0].bones[1].parent = -1;
    refused([&] { run(pieces, materials()); }, "hangs on 'root' and on ''", "a bone with two parents");
    pieces = outfit();
    pieces[1].levels[0].meshes[0].skin.reset();
    refused([&] { run(pieces, materials()); }, "some have none", "a stiff piece beside skinned ones");
    pieces = outfit();
    pieces[0].levels[1].meshes[0].morphs.push_back({"smile", {}});
    refused([&] { run(pieces, materials()); }, "blend shapes", "a morph");
    pieces = outfit();
    pieces[0].slots["Skinn"] = {"Skin", "Coat"};
    refused([&] { run(pieces, materials()); }, "no slot 'Skinn'", "a slot that is not there");
    auto fewer = materials();
    fewer.erase("Leather");
    refused([&] { run(outfit(), fewer); }, "'Leather'", "a slot without a material");
    refused<std::runtime_error>([&] {
        material::merge(outfit(), materials(), kOptions, [](auto t, auto s, const auto& o) {
            uv::PackResult r = shelves(t, s, o);
            r.placement[1] = r.placement[0];
            return r;
        });
    }, "two islands on texel", "a layout with two islands on one texel");

    pieces = outfit();
    pieces[0].levels[2].materials[0].alpha_cutoff = 0.5;
    const material::Merged masked = run(pieces, materials());
    check(masked.parts.size() == 1 && masked.left_out.size() == 2 && masked.left_out[0].reason == "alpha mask in the file", "an alpha mask of any level leaves the material out");
    auto dropped = materials();
    dropped["Fringe"].drop = true;
    const material::Merged without = run(outfit(), dropped);
    check(without.levels[0].left_out.empty() && without.levels[0].delivery.materials.size() == 1 && without.left_out[0].dropped, "a dropped material is in no file");
    auto repeats = materials();
    repeats["Fringe"].bake_repeat = true;
    check(material::merge(outfit(), repeats, kOptions, uv::pack_clusters).left_out.empty(), "repeats that are baked out are merged");
}

void write(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("Cannot write " + path.string());
}

void picture(const fs::path& path, std::uint32_t side, bool alpha) {
    const std::size_t channels = alpha ? 4 : 3;
    std::vector<std::uint8_t> pixels(std::size_t(side) * side * channels, 255);
    for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<std::uint8_t>(i % channels == 3 ? (i / 4 % 2 ? 255 : 0) : i / channels % 251);
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_ihdr ihdr{side, side, 8, static_cast<std::uint8_t>(alpha ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA : SPNG_COLOR_TYPE_TRUECOLOR), 0, 0, 0};
    spng_set_ihdr(ctx, &ihdr);
    int error = spng_encode_image(ctx, pixels.data(), pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    std::size_t size = 0;
    void* bytes = spng_get_png_buffer(ctx, &size, &error);
    if (!bytes) throw std::runtime_error("Cannot encode a PNG");
    write(path, std::string(static_cast<const char*>(bytes), size));
    std::free(bytes);
    spng_ctx_free(ctx);
}

void fixture(const fs::path& dir) {
    fs::create_directories(dir);
    const auto pieces = outfit();
    for (std::size_t l = 0; l < 3; ++l) write(dir / ("body" + std::to_string(l) + ".fbx"), fbx::write_mesh_file(pieces[0].levels[l]));
    write(dir / "gear0.fbx", fbx::write_mesh_file(pieces[1].levels[0]));
    write(dir / "gear1.uzsource", fbx::serialize_scene(pieces[1].levels[1]));
    write(dir / "model.glb", std::string("glTF\2\0\0\0\14\0\0\0", 12));
    picture(dir / "skin.png", 512, false);
    picture(dir / "raven.png", 512, false);
    picture(dir / "leather.png", 256, false);
    picture(dir / "holes.png", 256, true);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--fixture") {
            fixture(argv[2]);
            return 0;
        }
        merges(shelves, "shelves: ");
        merges(uv::pack_clusters, "packed: ");
        refuses();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    if (failures == 0) std::cout << "material_merge_tests passed\n";
    return failures == 0 ? 0 : 1;
}
