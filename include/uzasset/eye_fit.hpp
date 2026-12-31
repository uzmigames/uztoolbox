#pragma once
// A good eye put into a head that exists: the old ball out; a ball with a cornea, the shade that the lids throw on it, a wet edge between lid
// and ball and a knob of flesh at the inner corner in, for every level of detail. Where the lids lie is found with rays from the middle of
// the ball. The picture on the ball is the one that `UzPainter.exe eye` paints: pupil in the middle, the far white drawn together.
// Metres, the frame of fbx_scene.hpp (+Z up, the front toward -Y).
#include "uzasset/fbx_scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace uzasset::eye {

inline constexpr const char* kShadeLayer = "EyeShade";  // the colour layer that is added when the mesh has none; the shade is its red

// `share`, `iris` and `reach` of the settings uz/eye/1.
struct Picture {
    double share{0.66};  // part of the picture's width that the iris takes
    double iris{0.5};    // half width of the iris, in radii of the ball
    double reach{95};    // degrees from the middle to the edge of the picture
};

struct Ball {
    std::string id;
    fbx::Double3 middle{};
    double radius{};
    fbx::Double3 look{0, -1, 0};
    bool half_turn{};  // this eye takes the picture turned by half a turn
};

// How the old ball is told from the head.
struct Find {
    enum class By { place, slot, part };
    By by{By::place};
    std::string name;  // of the material slot, or of the mesh object
};

struct Options {
    std::string ball_material, edge_material, knob_material;
    fbx::Double3 edge_color{0.62, 0.24, 0.2}, knob_color{0.75, 0.35, 0.31};
    Picture picture;
    Find find;
    bool fit_to_old_ball{};           // middle and radius from the old ball of the finest level; the ones given only find it
    double bulge{0.17};               // how far the cornea stands out, in half widths of the iris
    double edge_degrees{2.8};         // width of the wet edge on the ball
    double lash{0.6};                 // how dark it is right under the lid
    bool knob{};
    fbx::Double3 knob_size{0.13, 0.12, 0.07};  // half length, half height, how far it stands out, in radii of the ball
};

struct Range {
    std::size_t mesh{}, first{}, count{};  // faces of the new mesh
    std::string eye, what, material;       // what: ball, edge, knob
};

struct EyeFacts {
    std::string eye;
    std::size_t old_triangles{};
    fbx::Double3 old_middle{};  // of the sphere laid through the points of the old ball
    double old_radius{}, old_worst{};
    std::map<std::string, double> bones;  // what the old ball followed, and the new one follows
    bool old_rigid{true};                 // all points of the old ball had the same weights
    std::map<std::string, double> edge_bones;  // the largest weight of each bone on the edge and the knob
    std::array<double, 4> opening_deg{};  // from the look to the lid: to the side, up, to the other side, down
    double lid_gap_least{}, lid_gap_most{};  // between ball and lid, metres; not more than 0.07 of the radius
    std::size_t pokes{}, probes{};           // places of the ball beside the opening that no lid covers, of so many looked at
    double poke_deepest{};
};

struct Level {
    fbx::Scene scene;
    std::vector<std::vector<bool>> removed;  // per mesh and face of the source
    std::vector<Range> ranges;
    std::vector<EyeFacts> eyes;
};

struct Fitted {
    std::vector<Ball> balls;  // as they were used
    std::vector<Level> levels;
    std::vector<std::string> warnings;
};

// The finest level first. Throws std::invalid_argument when no old ball is found, when the lids do not close round it, on blend shapes and
// on numbers that make no eye.
Fitted fit(const std::vector<fbx::Scene>& levels, const std::vector<Ball>& balls, const Options& options);

// What is wrong with a written file, laid beside its source: every face that was not taken out is there, in the same order, with its points,
// normals, UVs, colours, material and weights by the name of the bone; what was taken out lay at a ball; the new faces are the ranges.
std::vector<std::string> compare(const fbx::Scene& source, const Fitted& fitted, std::size_t level, const fbx::Scene& written);

} // namespace uzasset::eye
