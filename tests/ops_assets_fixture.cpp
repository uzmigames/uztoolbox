// Fixture writer for tests/ops_assets_tests.ps1: `ops_assets_fixture <dir>` writes box part GLBs and assembly
// documents (with their replay-verified state hashes), which a script cannot compute without the native canonical JSON.
//   set/body.glb, set/hand.glb, set/staff.glb   boxes in the Blender frame, with per-face UVs
//   outside.glb                                 a part outside the assembly folder (traversal target)
//   set/assembly.json             Body (centre), HandL (left, rotated 90 deg about X), Staff (right hand item, grip pivot)
//   set/assembly-wrong-side.json  the same plus a revision moving HandL to the right side
//   set/assembly-traversal.json   Body whose source_path is ../outside.glb
//   set/assembly-linked.json      Body whose source_path is linked/outside.glb (the test makes set/linked a junction)
//   set/robe.glb, set/body-cut.glb, set/body-cut-moved.glb   a covering Robe; the Body without its top face (a
//                                 deletion-only cut) and the same with one vertex moved (not a cut)
//   set/assembly-cut.json         assembly.json plus Robe and a recorded cut of Body covered by Robe
//   set/assembly-cut-tampered.json  the cut names body-cut-moved.glb with the hash of body-cut.glb
#include "uzasset/assembly.hpp"
#include "uzasset/gltf_write.hpp"

#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>

using namespace uzasset;
namespace fs = std::filesystem;
namespace as = uzasset::assembly;

namespace {

// Axis-aligned box with outward winding, 4 corners per face and per-face UVs; Blender frame.
IndexedMesh box(Vec3 lo, Vec3 hi) {
    IndexedMesh m;
    m.corner_uv.emplace();
    const double c[3] = {(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
    const double h[3] = {(hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2};
    for (int a = 0; a < 3; ++a) {
        for (int s : {1, -1}) {
            int u = (a + 1) % 3, v = (a + 2) % 3;
            if (s < 0) std::swap(u, v);  // keeps cross(u, v) along the outward normal
            const double signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
            const auto base = static_cast<std::uint32_t>(m.positions.size());
            for (const auto& sg : signs) {
                double p[3] = {c[0], c[1], c[2]};
                p[a] += s * h[a];
                p[u] += sg[0] * h[u];
                p[v] += sg[1] * h[v];
                m.positions.push_back({p[0], p[1], p[2]});
            }
            const Vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
            for (const auto& tri : {std::array<std::uint32_t, 3>{0, 1, 2}, std::array<std::uint32_t, 3>{0, 2, 3}}) {
                m.source_triangle.push_back(static_cast<std::uint32_t>(m.triangles.size()));
                m.triangles.push_back({base + tri[0], base + tri[1], base + tri[2]});
                m.material_domain.push_back(0);
                m.corner_uv->push_back({uv[tri[0]], uv[tri[1]], uv[tri[2]]});
            }
        }
    }
    return m;
}

void write_part(const fs::path& path, const IndexedMesh& mesh) {
    GlbWriteOptions o;
    o.basis = SourceBasis::blender_z_up;
    write_glb(mesh, path, o);
}

void save(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

as::RigidTransform at(Vec3 t, as::Quat q = {}) { return {t, q, 1.0}; }

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::invalid_argument("usage: ops_assets_fixture <new directory>");
        const fs::path dir(argv[1]);
        if (fs::exists(dir)) throw std::runtime_error("fixture directory already exists");
        fs::create_directories(dir / "set");
        write_part(dir / "set/body.glb", box({-0.2, -0.1, 0.0}, {0.2, 0.1, 1.0}));
        write_part(dir / "set/hand.glb", box({-0.05, -0.02, -0.1}, {0.05, 0.02, 0.1}));
        write_part(dir / "set/staff.glb", box({-0.02, -0.02, -0.3}, {0.02, 0.02, 0.9}));
        write_part(dir / "outside.glb", box({-0.1, -0.1, -0.1}, {0.1, 0.1, 0.1}));

        auto body = as::record_from_file("Body", dir / "set/body.glb", as::Side::center, as::Slot::anatomy, {});
        body.source_path = "body.glb";
        auto hand = as::record_from_file("HandL", dir / "set/hand.glb", as::Side::left, as::Slot::anatomy, {"hand_l", "Body", as::PivotRule::none});
        hand.source_path = "hand.glb";
        auto staff = as::record_from_file("Staff", dir / "set/staff.glb", as::Side::right, as::Slot::hand_item,
                                          {"hand_r", "Body", as::PivotRule::hand_item_grip},
                                          {{"grip_centre", {0, 0, 0}}, {"working_end", {0, 0, 0.5}}, {"front", {0, -0.02, 0}}});
        staff.source_path = "staff.glb";
        const as::Quat x90 = as::axis_angle({1, 0, 0}, std::numbers::pi / 2);

        as::AssemblyDocument good("fixture");
        good.apply(as::OpAddPart{body, at({0, 0, 0})});
        good.apply(as::OpAddPart{hand, at({0.3, 0, 0.8}, x90)});
        good.apply(as::OpAddPart{staff, at({-0.4, 0, 0.9})});
        save(dir / "set/assembly.json", good.to_json());

        good.apply(as::OpSetTransform{"HandL", at({-0.3, 0, 0.8}, x90)});
        save(dir / "set/assembly-wrong-side.json", good.to_json());

        auto outside = as::record_from_file("Body", dir / "outside.glb", as::Side::center, as::Slot::anatomy, {});
        outside.source_path = "../outside.glb";
        as::AssemblyDocument traversal("traversal");
        traversal.apply(as::OpAddPart{outside, at({0, 0, 0})});
        save(dir / "set/assembly-traversal.json", traversal.to_json());

        auto linked = as::record_from_file("Body", dir / "outside.glb", as::Side::center, as::Slot::anatomy, {});
        linked.source_path = "linked/outside.glb";
        as::AssemblyDocument through_link("linked");
        through_link.apply(as::OpAddPart{linked, at({0, 0, 0})});
        save(dir / "set/assembly-linked.json", through_link.to_json());

        // Covered-anatomy cut: the Body's top face (z = 1.0, triangles 8 and 9 of the box) lies inside the Robe.
        const IndexedMesh body_mesh = box({-0.2, -0.1, 0.0}, {0.2, 0.1, 1.0});
        IndexedMesh cut = body_mesh;
        cut.triangles.erase(cut.triangles.begin() + 8, cut.triangles.begin() + 10);
        cut.corner_uv->erase(cut.corner_uv->begin() + 8, cut.corner_uv->begin() + 10);
        cut.material_domain.resize(cut.triangles.size());
        cut.source_triangle.resize(cut.triangles.size());
        write_part(dir / "set/body-cut.glb", cut);
        IndexedMesh moved = cut;
        moved.positions[0].x -= 0.01;
        write_part(dir / "set/body-cut-moved.glb", moved);
        write_part(dir / "set/robe.glb", box({-0.22, -0.12, 0.3}, {0.22, 0.12, 1.05}));
        auto robe = as::record_from_file("Robe", dir / "set/robe.glb", as::Side::center, as::Slot::body_garment,
                                         {"spine_03", "Body", as::PivotRule::none});
        robe.source_path = "robe.glb";
        as::AssemblyDocument with_cut = as::AssemblyDocument::from_json(good.to_json());
        with_cut.checkout(3);
        with_cut.apply(as::OpAddPart{robe, at({0, 0, 0})});
        as::AssemblyDocument tampered = with_cut;
        with_cut.apply(as::OpRecordCut{"Body", as::CoveredCut{"body-cut.glb", as::sha256_file(dir / "set/body-cut.glb"),
                                                               "Body faces inside the Robe removed", {"Robe"}}});
        save(dir / "set/assembly-cut.json", with_cut.to_json());
        tampered.apply(as::OpRecordCut{"Body", as::CoveredCut{"body-cut-moved.glb",
                                                              as::sha256_file(dir / "set/body-cut.glb"),
                                                              "Body faces inside the Robe removed", {"Robe"}}});
        save(dir / "set/assembly-cut-tampered.json", tampered.to_json());
        std::cout << "fixture written\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "ops_assets_fixture: " << e.what() << '\n';
        return 1;
    }
}
