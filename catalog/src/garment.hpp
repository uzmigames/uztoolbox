// A skirt as cloth: a net that is simulated, and what is seen of it bound to the net (Docs/analysis/cloth-garments/01-how-games-solve-it.md). Project/garment.py of the animations makes the data.
// It is held at the waist only. The pose of the clip says how far a point may go, and carries nothing. What is worn or ridden pushes it from inside.
#pragma once
#include "motion.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace catalog {

struct GarmentNet {
    struct Cone { std::string bone; Vec3 from, to; float radius = 0, radius_to = 0; };      // in the axes of the bone; it grows thinner along the limb
    struct Over { int point = 0, triangle = 0; float gap = 0; };                            // this point stays outside of a triangle of the layer under it
    std::vector<Vec3> points;                          // as it is bound
    std::vector<std::uint32_t> triangles;              // seen from outside
    std::vector<std::pair<int, int>> stretch, shear, bend;
    std::vector<int> hangs;                            // the sewn point above; -1 none
    std::vector<float> hangs_by;                       // the cloth between them
    std::vector<float> reach, margin;                  // how far from where the clip has it, 0: sewn on; how far it keeps off the body
    std::vector<Over> over;
    std::vector<Cone> cones;
    float stretch_share = .97f, shear_share = .35f, bend_share = .05f;   // of what is wrong, made good in a step of a 300th of a second
    float mass = .9f, air = 1.1f, friction = .2f, damping = 2;         // kilograms a square metre; drag of a plate; damping a second
    float along = .2f, turns_along = .5f;                                // share of the way and of the turn of the hips that the cloth goes along with
    float steps = 300;                                                   // a second
    void check() const;                                // throws std::runtime_error
};

class Garment {
public:
    struct Round { Vec3 from, to; float radius = 0, radius_to = 0; };
    struct Frame { Vec3 hip; Quat turn; std::vector<Vec3> pose; std::vector<Round> rounds; };   // of one picture: the hips, where the clip has each point, what stands in the way. Always the same number of rounds
    explicit Garment(std::shared_ptr<const GarmentNet> net);
    void fall(const Frame& now, float seconds, const Vec3& wind, float floor);
    void jump() { set_down_ = true; }                  // what stands in the way is another: it is there at once and does not fly in
    void reset() { fresh_ = true; }
    void matrices(Matrix34* to) const;                 // of each point, from the pose it is bound in
    Vec3 at(std::size_t i) const { return {x_[i].x, x_[i].y, x_[i].z}; }
    std::size_t count() const { return net_->points.size(); }
    float longest() const;                             // the longest link against its length, 1: as it is cut
    float friction = -1;                               // below 0: that of the net
    float leash = 1;                                   // share of the reach that is left to it; it gets there within half a second

private:
    struct alignas(16) Point { float x = 0, y = 0, z = 0, w = 0; };   // w: 1 free, 0 sewn on
    struct Four { float rest[4]; float give; std::uint32_t a[4], b[4]; };   // four links that share no point
    struct Touch { std::uint32_t point, round; };
    struct Limit { int a, b; float most; };
    void link(const std::vector<std::pair<int, int>>& pairs, float share);
    void step(const Frame& now, float from, float to, float h, float floor);
    float leashed_ = 1;
    void blow(const Vec3& wind, float h);
    void meet(const Frame& now);
    void turn();
    void tuck();
    std::shared_ptr<const GarmentNet> net_;
    std::vector<Point> x_, p_, v_;
    std::vector<Four> links_;
    std::vector<Limit> limits_;
    std::vector<std::array<int, 3>> beside_;           // of each triangle those across its edges
    std::vector<int> over_;                            // the triangle under each point now
    std::vector<int> toward_;                          // the neighbour that tells how a point is turned
    std::vector<Vec3> rest_n_, rest_t_, n_, t_, out_;   // out_: where the outside of each point is, as the hips stand
    std::vector<Touch> touch_, close_;
    struct Tuck { std::uint32_t point, triangle, beside[2]; };   // a point of the layer beneath and the triangle that covers it now; two points next to it, by their place in tucked_
    std::vector<Tuck> tucked_;
    std::vector<std::uint32_t> covers_;                // the triangles that lie over another layer
    std::vector<Vec3> middle_;                         // of each triangle
    std::vector<Vec3> drawn_;                          // how far beside its place each point is drawn
    Frame last_;
    bool fresh_ = true, set_down_ = false;
};

}  // namespace catalog
