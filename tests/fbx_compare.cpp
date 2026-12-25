// Lays two FBX side by side, read by ufbx: what is unequal and the largest distance of every kind.
//   fbx_compare A.fbx B.fbx                             meshes, skeleton, weights
//   fbx_compare --clips DIR_A BODY_A.fbx DIR_B BODY_B.fbx   every clip that both folders or either one has
//   fbx_compare --facts A.fbx                            what the file says of itself
// Measures only: prints JSON and judges nothing. Not part of the test run.
#include "uzasset/fbx_read.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <thread>

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace uzasset::fbx;

namespace {

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open " + path.string());
    return {std::istreambuf_iterator<char>(in), {}};
}

Json facts(const File& f) {
    Json meshes = Json::array();
    for (const Mesh& m : f.scene.meshes)
        meshes.push_back({{"object", m.node}, {"mesh", m.name}, {"vertices", m.positions.size()}, {"polygons", m.face_count()}, {"edges", f.facts.edges.at(m.node)}, {"slots", m.materials.size()},
                          {"uv_layers", m.uv_layers.size()}, {"color_layers", m.color_layers.size()}, {"tangents", !m.corner_tangents.empty()}, {"weights", m.skin ? m.skin->weights.size() : 0}});
    Json clips = Json::array();
    for (const Clip& c : f.scene.clips) clips.push_back({{"name", c.name}, {"fps", c.fps}, {"frames", c.frames}});
    return {{"creator", f.facts.creator}, {"version", f.facts.version}, {"unit_metres", f.facts.unit_metres}, {"fps", f.facts.fps}, {"top_nodes", f.facts.top_nodes}, {"meshes", meshes},
            {"bones", f.scene.bones.size()}, {"clips", clips}, {"animated_nodes", f.facts.animated_nodes}, {"curves", f.facts.curves}, {"keys", f.facts.key_times.size()},
            {"keys_differ", f.facts.keys_differ}, {"bind_place_mm", f.facts.bind_place_mm}, {"bind_turn_deg", f.facts.bind_turn_deg}, {"rest_scale", f.facts.rest_scale}, {"warnings", f.facts.warnings}};
}

Json difference(const Difference& d) { return {{"unequal", d.unequal}, {"bones_at_another_place_in_the_list", d.bones_moved}, {"largest", d.largest}}; }

Json compare_clip(const fs::path& a, const Scene& body_a, const fs::path& b, const Scene& body_b) {
    const std::string x = bytes_of(a), y = bytes_of(b);
    // Two samples per frame: the odd ones lie halfway between the keys.
    const File p = read_fbx(x), q = read_fbx(y), half_p = read_fbx(x, 2), half_q = read_fbx(y, 2);
    Json out = difference(compare_scenes(p.scene, q.scene, true));
    const Difference between = compare_scenes(half_p.scene, half_q.scene, true);
    out["between_keys"] = between.largest;
    for (const auto* f : {&p.facts, &q.facts})
        if (f->keys_differ) out["unequal"].push_back("curves with different keys in one file");
    double time = 0;
    if (p.facts.key_times.size() != q.facts.key_times.size()) out["unequal"].push_back("the number of keys");
    else
        for (std::size_t i = 0; i < p.facts.key_times.size(); ++i) time = std::max(time, std::abs(p.facts.key_times[i] - q.facts.key_times[i]));
    out["key_time_s"] = time;
    if (p.facts.curves != q.facts.curves || p.facts.animated_nodes != q.facts.animated_nodes) out["unequal"].push_back("the number of curves or of moved nodes");
    out["keys"] = p.facts.key_times.size();
    out["curves"] = p.facts.curves;
    out["fps"] = {p.facts.fps, q.facts.fps};
    out["warnings"] = {p.facts.warnings, q.facts.warnings};
    // Where the nodes stand without the clip: a file holds one such pose besides its keys, and no reader of a clip needs it.
    Scene still_a, still_b;
    still_a.bones = p.scene.bones;
    still_b.bones = q.scene.bones;
    out["still_pose"] = compare_scenes(still_a, still_b).largest;
    out["skinned_mm"] = compare_motion(body_a, p.scene, body_b, q.scene, 0);
    return out;
}

std::set<std::string> clips_in(const fs::path& dir) {
    std::set<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (e.path().extension() == ".fbx" && name.rfind("A_", 0) == 0) out.insert(name);
    }
    return out;
}

Json compare_clips(const fs::path& dir_a, const fs::path& body_a, const fs::path& dir_b, const fs::path& body_b) {
    const Scene a = read_fbx(bytes_of(body_a)).scene, b = read_fbx(bytes_of(body_b)).scene;
    const auto in_a = clips_in(dir_a), in_b = clips_in(dir_b);
    Json out = {{"only_in_first", Json::array()}, {"only_in_second", Json::array()}, {"clips", Json::object()}, {"largest", Json::object()}};
    std::vector<std::string> both;
    for (const auto& n : in_a) in_b.count(n) ? both.push_back(n) : out["only_in_first"].push_back(n);
    for (const auto& n : in_b)
        if (!in_a.count(n)) out["only_in_second"].push_back(n);
    std::vector<Json> results(both.size());
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;
    for (int w = 0; w < 4; ++w)
        workers.emplace_back([&] {
            for (std::size_t i; (i = next++) < both.size();) {
                try {
                    results[i] = compare_clip(dir_a / both[i], a, dir_b / both[i], b);
                } catch (const std::exception& e) {
                    results[i] = {{"error", e.what()}};
                }
            }
        });
    for (auto& w : workers) w.join();
    std::map<std::string, std::pair<double, std::string>> largest;
    std::size_t unequal = 0;
    for (std::size_t i = 0; i < both.size(); ++i) {
        const Json& r = results[i];
        out["clips"][both[i]] = r;
        if (r.contains("error") || !r.at("unequal").empty()) {
            ++unequal;
            continue;
        }
        const auto take = [&](const std::string& kind, double v) {
            auto& l = largest[kind];
            if (l.second.empty() || v > l.first) l = {v, both[i]};
        };
        for (const auto& [k, v] : r.at("largest").items()) take(k, v.get<double>());
        for (const auto& [k, v] : r.at("between_keys").items()) take("between_keys_" + k, v.get<double>());
        take("key_time_s", r.at("key_time_s").get<double>());
        take("skinned_mm", r.at("skinned_mm").get<double>());
    }
    out["compared"] = both.size();
    out["unequal_or_failed"] = unequal;
    for (const auto& [k, v] : largest) out["largest"][k] = {v.first, v.second};
    return out;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string> a(argv + 1, argv + argc);
        Json out;
        if (a.size() == 2 && a[0] == "--facts") {
            out = facts(read_fbx(bytes_of(a[1])));
        } else if (a.size() == 5 && a[0] == "--clips") {
            out = compare_clips(a[1], a[2], a[3], a[4]);
        } else if (a.size() == 2) {
            const File p = read_fbx(bytes_of(a[0])), q = read_fbx(bytes_of(a[1]));
            out = difference(compare_scenes(p.scene, q.scene));
            out["first"] = facts(p);
            out["second"] = facts(q);
        } else {
            std::cerr << "fbx_compare A.fbx B.fbx | --clips DIR_A BODY_A.fbx DIR_B BODY_B.fbx | --facts A.fbx\n";
            return 1;
        }
        std::cout << out.dump(1) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
