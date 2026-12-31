// An eye put into a head that is made here: two old balls, each in a shell of lids, and the rest of a head behind them.
// `eye_fit_tests --fixture DIR` writes the small files that tests/ops_eye_tests.ps1 runs through the program.
#include "uzasset/eye_fit.hpp"
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <numbers>
#include <set>
#include <stdexcept>

using namespace uzasset;
using fbx::Double3;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

void refused(const std::function<void()>& act, const std::string& word, const std::string& what) {
    try {
        act();
    } catch (const std::invalid_argument& e) {
        check(std::string(e.what()).find(word) != std::string::npos, what + ", but the message is: " + e.what());
        return;
    }
    check(false, what + " is not refused");
}

constexpr double kPi = std::numbers::pi, kDegree = kPi / 180;
constexpr double R = 0.012;  // of both eyes
const Double3 kMiddles[2]{{0.035, -0.08, 0.02}, {-0.035, -0.08, 0.02}};
enum Bone : std::uint32_t { kRoot, kHead, kEyeL, kEyeR, kUpL, kLowL, kUpR, kLowR };

Double3 minus(const Double3& a, const Double3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double length(const Double3& a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

using Weights = std::vector<fbx::SkinWeight>;

// A surface of `columns` by `rows` quads as triangles, its normals away from `middle`.
void surface(fbx::Mesh& m, std::uint32_t slot, const Double3& middle, std::size_t columns, std::size_t rows, const std::function<Double3(double, double)>& at,
             const std::function<Weights(const Double3&)>& weights) {
    const auto base = static_cast<std::uint32_t>(m.positions.size()), row = static_cast<std::uint32_t>(columns + 1);
    for (std::size_t y = 0; y <= rows; ++y)
        for (std::size_t x = 0; x <= columns; ++x) {
            const Double3 p = at(double(x) / double(columns), double(y) / double(rows));
            m.positions.push_back(p);
            for (const auto& w : weights(p)) m.skin->weights.push_back(w);
            m.skin->offsets.push_back(static_cast<std::uint32_t>(m.skin->weights.size()));
        }
    for (std::uint32_t y = 0; y < rows; ++y)
        for (std::uint32_t x = 0; x < columns; ++x) {
            const std::uint32_t a = base + y * row + x;
            for (const auto& triangle : {std::array<std::uint32_t, 3>{a, a + 1, a + row + 1}, {a, a + row + 1, a + row}}) {
                for (const std::uint32_t v : triangle) {
                    m.corners.push_back(v);
                    const Double3 d = minus(m.positions[v], middle);
                    const double l = length(d);
                    m.corner_normals.push_back({d[0] / l, d[1] / l, d[2] / l});
                    m.uv_layers[0].values.push_back({double((v - base) % row) / double(columns), double((v - base) / row) / double(rows)});
                }
                m.face_offsets.push_back(static_cast<std::uint32_t>(m.corners.size()));
                m.face_materials.push_back(slot);
            }
        }
}

// Degrees from the look (-Y) at which the lid begins: the opening is wider than high.
double lid_angle(double around) { return 1 / std::hypot(std::cos(around) / 50, std::sin(around) / 32); }

Double3 polar(const Double3& middle, double radius, double around, double angle) {
    return {middle[0] + radius * std::sin(angle) * std::cos(around), middle[1] - radius * std::cos(angle), middle[2] + radius * std::sin(angle) * std::sin(around)};
}

// `gap`: degrees of the way round the left eye that have no lid.
fbx::Scene head(double gap = 0) {
    fbx::Scene s;
    s.name = "Head";
    const char* names[]{"root", "head", "eye_l", "eye_r", "lid_up_l", "lid_low_l", "lid_up_r", "lid_low_r"};
    for (std::size_t b = 0; b < 8; ++b)
        s.bones.push_back({names[b], b == 0 ? -1 : b == 1 ? 0 : 1, fbx::compose({0, 0, 0.01 * double(b)}, {0, 0, 0, 1}, {1, 1, 1})});
    fbx::Material skin, old;
    skin.name = "Skin", old.name = "OldEye";
    s.materials = {skin, old};
    fbx::Mesh m;
    m.name = m.node = "Head";
    m.uv_layers.push_back({"UVMap", {}});
    m.face_offsets.push_back(0);
    m.materials = {0, 1};
    m.skin = fbx::Skin{{0}, {}};
    for (std::size_t e = 0; e < 2; ++e) {
        const Double3 mid = kMiddles[e];
        const double missing = e == 0 ? gap * kDegree : 0;
        surface(m, 0, mid, 120, 24,  // the lids, ending at 108 degrees so that they do not pass for a ball
                [&](double u, double v) {
                    const double around = u * (2 * kPi - missing), from = lid_angle(around) * kDegree;
                    return polar(mid, R * 1.04, around, from + (108 * kDegree - from) * v);
                },
                [&](const Double3& p) {
                    const bool up = p[2] >= mid[2];
                    const std::uint32_t lid = e == 0 ? (up ? kUpL : kLowL) : (up ? kUpR : kLowR);
                    return Weights{{kHead, up ? 0.2 : 0.4}, {lid, up ? 0.8 : 0.6}};
                });
        surface(m, 1, mid, 24, 12, [&](double u, double v) { return polar(mid, R, u * 2 * kPi, v * kPi); },
                [&](const Double3&) { return Weights{{kHead, 0.25}, {e == 0 ? std::uint32_t(kEyeL) : std::uint32_t(kEyeR), 0.75}}; });
    }
    const Double3 centre{0, 0, 0.02};
    surface(m, 0, centre, 32, 16, [&](double u, double v) { return polar(centre, 0.055, u * 2 * kPi, v * kPi); }, [](const Double3&) { return Weights{{kHead, 1}}; });
    s.meshes.push_back(std::move(m));
    return s;
}

std::vector<eye::Ball> balls() { return {{"left", kMiddles[0], R, {0, -1, 0}, false}, {"right", kMiddles[1], R, {0, -1, 0}, true}}; }

eye::Options options() {
    eye::Options o;
    o.ball_material = "EyeBall", o.edge_material = "EyeEdge", o.knob_material = "EyeKnob";
    o.knob = true;
    return o;
}

std::map<std::string, double> weights_of(const fbx::Scene& s, const fbx::Mesh& m, std::uint32_t v) {
    std::map<std::string, double> out;
    for (std::uint32_t i = m.skin->offsets[v]; i < m.skin->offsets[v + 1]; ++i) out[s.bones[m.skin->weights[i].bone].name] += m.skin->weights[i].weight;
    return out;
}

bool near(std::map<std::string, double> a, const std::map<std::string, double>& b) {
    for (const auto& [bone, w] : b) a[bone] -= w;
    return std::all_of(a.begin(), a.end(), [](const auto& x) { return std::abs(x.second) < 1e-6; });
}

// The corners of one piece of one eye.
std::vector<std::size_t> corners_of(const eye::Level& level, const std::string& id, const std::string& what) {
    std::vector<std::size_t> out;
    for (const eye::Range& r : level.ranges)
        if (r.eye == id && r.what == what) {
            const fbx::Mesh& m = level.scene.meshes[r.mesh];
            for (std::size_t c = m.face_offsets[r.first]; c < m.face_offsets[r.first + r.count]; ++c) out.push_back(c);
        }
    return out;
}

// UzPainter's Warp::ToPicture (src/eyes/shape.cpp), for the settings of `Picture`.
double to_picture(const eye::Picture& p, double along) {
    constexpr double limit = 1.12, tight = 1.3, rim = 0.985;
    if (along <= limit) return along;
    const double sine = std::min(limit * p.iris, 0.98), room = rim / p.share - limit;
    const double span = (p.reach * kDegree - std::atan2(sine, std::sqrt(1 - sine * sine))) / p.iris;
    return limit + room * (1 - std::exp(-tight * std::clamp((along - limit) / span, 0.0, 1.0))) / (1 - std::exp(-tight));
}

void test_levels(const fbx::Scene& source, const eye::Fitted& fitted) {
    const fbx::Mesh& was = source.meshes[0];
    const std::size_t old_faces = 2 * 24 * 12 * 2;
    const std::size_t least[4]{500, 220, 80, 40}, most[4]{900, 450, 200, 100};
    check(fitted.levels.size() == 4, "four levels come back");
    for (std::size_t l = 0; l < fitted.levels.size(); ++l) {
        const eye::Level& level = fitted.levels[l];
        const fbx::Mesh& m = level.scene.meshes.at(0);
        const std::string at = "level " + std::to_string(l) + ": ";

        std::size_t gone = 0, wrong = 0;
        for (std::size_t f = 0; f < was.face_count(); ++f) {
            gone += level.removed[0][f];
            wrong += level.removed[0][f] != (was.face_materials[f] == 1);
        }
        check(gone == old_faces && wrong == 0, at + "exactly the old balls are taken out, not " + std::to_string(gone) + " faces");
        check(level.eyes.size() == 2 && level.eyes[0].old_triangles == old_faces / 2, at + "the facts count the old ball");
        for (const auto& problem : eye::compare(source, fitted, l, level.scene)) check(false, at + "compare says: " + problem);

        std::vector<std::string> slots;
        for (const auto slot : m.materials) slots.push_back(level.scene.materials[slot].name);
        const std::vector<std::string> expected = l < 2 ? std::vector<std::string>{"Skin", "EyeBall", "EyeEdge", "EyeKnob"} : std::vector<std::string>{"Skin", "EyeBall"};
        check(slots == expected, at + "the slots are the skin and those of the new pieces");

        std::size_t added = 0;
        for (const char* id : {"left", "right"}) {
            const std::size_t ball = corners_of(level, id, "ball").size() / 3, edge = corners_of(level, id, "edge").size() / 3, knob = corners_of(level, id, "knob").size() / 3;
            check(ball >= least[l] && ball <= most[l], at + "the ball has " + std::to_string(ball) + " triangles");
            check(l == 0 ? edge >= 250 && edge <= 500 : l == 1 ? edge >= 90 && edge <= 220 : edge == 0, at + "the edge has " + std::to_string(edge) + " triangles");
            check(l == 0 ? knob >= 90 && knob <= 200 : l == 1 ? knob >= 18 && knob <= 60 : knob == 0, at + "the knob has " + std::to_string(knob) + " triangles");
            added += ball + edge + knob;
        }
        check(m.face_count() == was.face_count() - old_faces + added, at + "no other faces are there");

        // Where the pieces lie, and whom they follow.
        for (std::size_t e = 0; e < 2; ++e) {
            const std::string id = e == 0 ? "left" : "right", side = e == 0 ? "_l" : "_r";
            const std::map<std::string, double> follows{{"head", 0.25}, {"eye" + side, 0.75}};
            std::size_t far = 0, bad = 0, up = 0, down = 0;
            const auto distance = [&](std::size_t c) { return length(minus(m.positions[m.corners[c]], kMiddles[e])) / R; };
            for (const std::size_t c : corners_of(level, id, "ball")) {
                far += !(distance(c) > 0.99 && distance(c) < 1.15);
                bad += !near(weights_of(level.scene, m, m.corners[c]), follows);
            }
            check(far == 0, at + "the " + id + " ball lies round its middle");
            check(bad == 0, at + "the " + id + " ball follows what the old ball followed");
            far = bad = 0;
            for (const std::size_t c : corners_of(level, id, "edge")) {
                const double z = (m.positions[m.corners[c]][2] - kMiddles[e][2]) / R;
                const auto w = weights_of(level.scene, m, m.corners[c]);
                far += !(distance(c) > 0.98 && distance(c) < 1.2);
                if (z > 0.3) ++up, bad += !near(w, {{"head", 0.2}, {"lid_up" + side, 0.8}});
                if (z < -0.3) ++down, bad += !near(w, {{"head", 0.4}, {"lid_low" + side, 0.6}});
            }
            check(far == 0, at + "the " + id + " edge lies at the ball");
            check(bad == 0 && (l > 1 || (up > 0 && down > 0)), at + "the " + id + " edge follows the skin beside it");
            const auto knob = corners_of(level, id, "knob");
            far = bad = 0;
            for (const std::size_t c : knob) {
                const auto w = weights_of(level.scene, m, m.corners[c]);
                far += !(distance(c) > 0.8 && distance(c) < 1.4);
                bad += w.count("eye" + side) != 0 || !near(w, weights_of(level.scene, m, m.corners[knob.front()]));
            }
            check(far == 0 && bad == 0, at + "the " + id + " knob lies at the ball and has one set of skin weights");
        }
        std::size_t sums = 0;
        for (std::uint32_t v = 0; v < m.positions.size(); ++v) {
            double sum = 0;
            for (const auto& [bone, w] : weights_of(level.scene, m, v)) sum += w;
            sums += std::abs(sum - 1) > 1e-9;
        }
        check(sums == 0, at + std::to_string(sums) + " points have weights that do not sum to 1");
    }
}

void test_picture_and_shade(const eye::Fitted& fitted) {
    const eye::Level& level = fitted.levels.at(0);
    const fbx::Mesh& m = level.scene.meshes[0];
    const eye::Picture picture = options().picture;
    check(m.color_layers.size() == 1 && m.color_layers[0].name == eye::kShadeLayer, "a shade layer is added");
    const auto& shade = m.color_layers.at(0).values;
    for (std::size_t e = 0; e < 2; ++e) {
        const std::string id = e == 0 ? "left" : "right";
        const double turn = e == 0 ? 1 : -1;
        std::size_t wrong = 0, inside = 0, outside = 0;
        double middle = -1, upper = -1, lower = -1, upper_off = 1e9, lower_off = 1e9;
        for (const std::size_t c : corners_of(level, id, "ball")) {
            const Double3 d = minus(m.positions[m.corners[c]], kMiddles[e]);
            const double x = d[0], z = d[2], ahead = -d[1], radial = std::hypot(x, z);
            // The cornea lifts a point along the look only, so its distance from the axis still tells the angle.
            const bool cap = ahead > 0 && radial / R < 0.57;
            const double angle = cap ? std::asin(radial / R) : std::atan2(radial, ahead);
            const double seam = std::asin(1.12 * picture.iris);
            const double along = angle <= seam ? std::sin(angle) / picture.iris : 1.12 + (angle - seam) / picture.iris;
            const double s = to_picture(picture, along) * picture.share / 2, k = radial > 1e-9 ? s * turn / radial : 0;
            wrong += std::hypot(m.uv_layers[0].values[c][0] - (0.5 + k * x), m.uv_layers[0].values[c][1] - (0.5 + k * z)) > 1e-6;
            (angle <= seam ? inside : outside) += 1;
            if (radial < 1e-9 && ahead > 0) middle = shade[c][0];
            if (std::abs(x) < R * 0.02 && ahead > 0) {
                const double off = std::abs(angle - 32 * kDegree);
                if (z > 0 && off < upper_off) upper_off = off, upper = shade[c][0];
                if (z < 0 && off < lower_off) lower_off = off, lower = shade[c][0];
            }
        }
        check(wrong == 0 && inside > 0 && outside > 0, id + ": " + std::to_string(wrong) + " corners of the ball have another UV than Warp gives");
        check(upper_off < 4 * kDegree && upper >= 0 && middle >= 0 && upper < middle - 0.2,
              id + ": the shade right under the upper lid (" + std::to_string(upper) + ") is darker than in the middle (" + std::to_string(middle) + ")");
        check(upper < lower, id + ": the upper lid throws more shade than the lower one");
    }
    std::size_t tinted = 0, fresh = level.ranges.empty() ? 0 : level.ranges.front().first;
    for (std::size_t c = 0; c < m.face_offsets[fresh]; ++c) tinted += shade[c] != fbx::Double4{1, 1, 1, 1};
    check(fresh > 0 && tinted == 0, "the rest of the head is white in the shade layer");
}

void test_compare(const fbx::Scene& source, const eye::Fitted& fitted) {
    const fbx::Scene& good = fitted.levels.at(0).scene;
    const auto changed = [&](const std::function<void(fbx::Scene&)>& change, const std::string& word) {
        fbx::Scene s = good;
        change(s);
        const auto wrong = eye::compare(source, fitted, 0, s);
        check(std::any_of(wrong.begin(), wrong.end(), [&](const std::string& w) { return w.find(word) != std::string::npos; }), "compare does not find: " + word);
    };
    changed([](fbx::Scene& s) { s.meshes[0].positions[s.meshes[0].corners[0]][0] += 0.001; }, "moved");
    changed([](fbx::Scene& s) { s.meshes[0].corner_normals[0] = {0, 0, 1}; }, "normals turned");
    changed([](fbx::Scene& s) { s.meshes[0].uv_layers[0].values[0][0] += 0.01; }, "UVs changed");
    changed([](fbx::Scene& s) { s.meshes[0].skin->weights[0].weight += 0.1; }, "weights changed");
    changed([](fbx::Scene& s) { s.meshes[0].face_materials[0] = 1; }, "changed their material");
    changed([](fbx::Scene& s) { s.meshes[0].color_layers[0].values[0] = {0.5, 0.5, 0.5, 1}; }, "colours changed");

    const fbx::Scene read = fbx::read_fbx(fbx::write_mesh_file(good)).scene;
    for (const auto& problem : eye::compare(source, fitted, 0, read)) check(false, "after writing the FBX, compare says: " + problem);
}

void test_fit_and_refusals(const fbx::Scene& source) {
    auto given = balls();
    for (auto& b : given) b.middle[0] += R * 0.06, b.middle[2] -= R * 0.05, b.radius *= 1.1;
    eye::Options o = options();
    o.fit_to_old_ball = true;
    const eye::Fitted fitted = eye::fit({source}, given, o);
    for (std::size_t e = 0; e < 2; ++e)
        check(length(minus(fitted.balls.at(e).middle, kMiddles[e])) < 1e-7 && std::abs(fitted.balls[e].radius - R) < 1e-7, "middle and radius of the old ball are found");

    auto away = balls();
    away[0].middle[2] += R * 0.8;
    refused([&] { eye::fit({source}, away, options()); }, "no old ball found", "a ball where there is none");
    refused([] { eye::fit({head(60)}, balls(), options()); }, "lids do not close", "lids that do not close");
    fbx::Scene shaped = source;
    shaped.meshes[0].morphs.push_back({"smile", std::vector<Double3>(shaped.meshes[0].positions.size(), {0, 0, 0})});
    refused([&] { eye::fit({shaped}, balls(), options()); }, "blend shapes", "a head with blend shapes");
}

// Four levels with the same head, and a file that is no FBX.
void fixture(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    const auto write = [&](const std::string& name, const std::string& bytes) {
        std::ofstream out(dir / name, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) throw std::runtime_error("Cannot write " + name);
    };
    const std::string level = fbx::write_mesh_file(head());
    for (std::size_t l = 0; l < 4; ++l) write("head" + std::to_string(l) + ".fbx", level);
    write("model.glb", std::string("glTF\2\0\0\0\14\0\0\0", 12));
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--fixture") {
            fixture(argv[2]);
            return 0;
        }
        const fbx::Scene source = head();
        fbx::validate_scene(source);
        const std::vector<fbx::Scene> levels(4, source);
        const eye::Fitted fitted = eye::fit(levels, balls(), options());
        test_levels(source, fitted);
        test_picture_and_shade(fitted);
        test_compare(source, fitted);
        test_fit_and_refusals(source);

        const eye::Fitted again = eye::fit(levels, balls(), options());
        for (std::size_t l = 0; l < 4; ++l) check(fbx::serialize_scene(again.levels[l].scene) == fbx::serialize_scene(fitted.levels[l].scene), "the same input gives another result");
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    if (failures) return 1;
    std::cout << "eye_fit_tests: passed\n";
    return 0;
}
