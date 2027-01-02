// The arms that carry something while the body walks. How it is held is a layer over the movement, and the swing of the clip's arms comes back on top of it as an additive
// one: the share, the delay and how upright the piece stays are in the table of the weapons ("carry"). A free arm keeps the whole swing of its clip.
#pragma once
#include "arms.hpp"
#include "motion.hpp"

#include <array>

namespace catalog {

class Carry {
public:
    using Weight = std::array<float, 2>;     // of what the weapon hand holds and of what the off hand holds
    void forget() { fresh_ = true; }
    // one tick. clip: the movement alone, before anything lies over it; at, look: the root in the world
    void step(const Skeleton& s, const BodyPose& clip, const Vec3& at, const Quat& look, const Held& held, float dt);
    void lay(const Skeleton& s, const Moves& moves, const Held& held, const Weight& weight, BodyPose& pose) const;   // the holds and the swing over a pose
    // The piece out of the ground and out of the legs, by a turn about the hands that hold it. places, turns: the body as it stands in the end; they are changed
    void clear(const Skeleton& s, const Held& held, const Weight& weight, const Feet::Look& ground, float root_height, float dt, Joints& places, Turned& turns);
private:
    struct Limb { Quat mean; Vec3 swing, speed; };
    struct Push { Vec3 turn, speed; float lift = 0, rise = 0; };
    void move_arm(const Skeleton& s, int side, const Share& share, float much, BodyPose& pose) const;
    std::array<std::array<Limb, 3>, 2> limbs_;   // the left arm and the right one: clavicle, upper arm, forearm
    std::array<Push, 2> aside_;                  // of each piece
    std::array<Push, 2> push_;                   // what a start, a stop and a turn do to each arm, seen from the root
    Quat late_look_[2];
    Vec3 last_, late_way_[2];
    float late_hip_ = 0, bob_ = 0, breath_ = 0;
    bool fresh_ = true;
};

}  // namespace catalog
