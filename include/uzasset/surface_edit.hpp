#pragma once
// Edits of a finished mesh: a region with a soft edge, and what is done inside it. Points, polygons, UV, weights and
// materials stay; a point outside the region keeps its place bit for bit. Points at one place move as one.
#include "uzasset/fbx_scene.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

// The document uzasset.region/1. A place gives every point a share from 0 to 1; the region is the greatest of its places,
// less those of `without`, times the side that the skin faces. The format is in docs/geometry.md.
struct RegionPlace {
    enum class Kind { whole, line, ellipsoid, box, attribute } kind{};
    std::vector<fbx::Double3> points;  // the line; ellipsoid: middle, radii; box: low, high
    std::vector<double> radii;         // one for each point of the line
    double soft{};                     // metres over which the share runs out inside the edge; ellipsoid: a part of the radius
    std::string attribute;
    std::vector<double> values;        // none: the attribute is the share itself
};
struct Region {
    std::string mesh;  // empty: every mesh
    std::vector<RegionPlace> places, without;
    struct Facing {
        fbx::Double3 direction{};
        double from{}, to{};     // cosines: 0 below `from`, 1 above `to`
        std::uint32_t rounds{};  // how often the normals are evened over the neighbours first
    };
    std::optional<Facing> facing;
};
Region parse_region(const nlohmann::json& document);  // throws std::invalid_argument with the place named

// The points of a mesh joined by place, and their neighbours along the edges of the polygons.
struct JoinedPlaces {
    std::vector<std::uint32_t> place;   // per vertex
    std::vector<std::uint32_t> vertex;  // per place, its first vertex
    std::vector<std::uint32_t> start, next;
    std::size_t size() const { return vertex.size(); }
};
JoinedPlaces join_places(const fbx::Mesh& mesh);

// Per vertex; vertices at one place get the least share of them, so that a border that must hold holds.
std::vector<double> region_shares(const fbx::Mesh& mesh, const JoinedPlaces& skin, const Region& region);

struct SmoothOptions {
    std::uint32_t rounds{40};
    double factor{0.5};  // of the way to the mean of the neighbours, in a round, where the share is 1
    double back{0};      // then this much of the way back, against shrinking (Taubin)
    bool plate{};        // instead: the region laid new as the sheet of least bending that runs on from the skin round it
    bool along_normal{}; // a point moves only along its normal
    double limit{0};     // no point goes farther, metres; 0: no limit
    double length{0};        // more than 0: instead, waves shorter than this go, metres (bending.hpp)
    double keep_angle{60};   // with length: an edge whose polygons turn by more, in degrees, stays; 180: none
    bool free_seams{};       // with length: the seams of UV and material move with the skin
};
struct LengthReport {
    std::size_t rim_edges{}, sharp_edges{}, seam_edges{}, branching_edges{};  // whose points are held; branching: three and more polygons
    std::size_t small_pieces{};    // no longer than the length, whole: a buckle, a rivet; held, they would melt
    std::size_t held{}, solved{};  // places that all these hold; places that were free to go
    std::size_t needles{};         // places at triangles so thin that their bending counts less, or not at all
    std::size_t factor_bytes{};    // the memory of the solver
    double error{};                // metres, in the mean at most, by what the solver left of the equations
    std::size_t thin_places{};     // round which the surface closes within 1.7 lengths, with the skin round them: they would melt and are held
    struct Thin {
        fbx::Double3 at;
        double girth;  // the least of it, metres
        std::size_t places;
    };
    std::vector<Thin> thin;        // the stretches of them, the largest first
};
struct EditReport {
    std::size_t in_region{}, moved{};
    std::vector<double> way;  // metres, of the vertices in the region
    std::size_t turned_faces{};  // whose normal turned over by more than a right angle
    double volume_before{}, volume_after{};  // of the mesh, signed; means something for a closed one
    LengthReport length;  // of the way by length
};
// Normals and tangents of the document, where it has them, turn as the smooth normal of their place turns.
EditReport smooth_region(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<double>& shares, const SmoothOptions& options);

double signed_volume(const fbx::Mesh& mesh);
std::size_t count_turned_faces(const fbx::Mesh& before, const fbx::Mesh& after);
std::vector<fbx::Double3> smooth_normals(const fbx::Mesh& mesh, const JoinedPlaces& skin);  // per place, by the angle at the point

// Normals and tangents of the document, where it has them, turn as the smooth normal of their place turns.
// `old_normals`: smooth_normals of the mesh before its points moved.
void turn_normals(fbx::Mesh& mesh, const JoinedPlaces& skin, const std::vector<fbx::Double3>& old_normals);

} // namespace uzasset
