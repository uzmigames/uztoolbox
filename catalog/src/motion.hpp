// The animations of the players: skeleton and body, the clips and the frames for motion matching (Races/Animations/Pack), and what turns them into one pose after another.
#pragma once
#include "turns.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace catalog {

inline constexpr int kMoving = 25;       // bones with keys; the others hang on them
inline constexpr float kMotionRate = 60;  // frames a second of everything stored

struct Skeleton {
    struct Twist { int bone, limb, end; float share; Vec3 axis; bool far_end; };   // far_end: it follows the roll of the hand or the foot
    struct Finger { int bone, hand; Quat hangs, closed; };   // hand: 0 the left one
    std::vector<std::string> names;
    std::vector<int> parent;
    std::vector<Vec3> place, rest_place;     // from the parent; in the rest pose
    std::vector<Quat> turn, rest_turn;
    std::array<int, kMoving> moving{};
    std::vector<int> moving_at;              // of each bone; -1: it has no keys
    std::vector<Twist> twist;
    std::vector<Finger> fingers;
    std::vector<std::pair<int, int>> follow;
    float hip = 1;                           // the hips of the clips stand on legs of this length, against those of the man
    int bone(const std::string& name) const;   // throws when there is none
};

struct BodyMesh {
    struct Vertex { float place[3]; std::int16_t normal[4]; float uv[2]; std::uint16_t bones[4]; std::uint8_t weights[4]; };
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::map<std::string, std::string> maps;   // colour, normal, orm: files from the folder of the animations
};

struct Root { float x = 0, z = 0, look = 0; };
inline Root moved(const Root& r, const Root& step) {   // the step as it is seen from r
    const Vec3 to = looking(r.look) * Vec3{step.x, 0, step.z};
    return {r.x + to.x, r.z + to.z, r.look + step.look};
}
struct BodyPose { Vec3 hip; std::array<Quat, kMoving> turn; std::array<float, 2> curl{}; };   // hip: the pelvis seen from the root; curl: how far each hand is closed, 0 to 1

struct HandOver {   // a piece changes its place in a clip: Races/Animations/README.md, "arms"
    enum class To { Hand, Worn, Free };
    int piece = 0;                       // 0 the weapon, 1 the off hand
    To to = To::Hand;
    float at = 0;                        // the second of it
    float rail = 0, lead = .12f, reach = .2f;   // seconds: on the line of the sheath or on the track, from the place or into it; between there and the hand; of the empty hand to the grip or from it
    std::vector<std::pair<Vec3, Quat>> track;   // a frame each. Free: where it goes from then on, seen from the root, it stays at the last. Else the way from its place or to it, seen from there
    std::array<float, 4> home{}, leave{};   // how the other hand leans the sheath: with the piece home in it, with its end in the mouth. Degrees its mouth goes to the front, to the middle of the body, round its own length; metres it is brought forward
};
struct ClipInfo {
    std::string id, title, take, source;
    std::vector<std::string> path;       // category, subcategory
    bool loop = false;
    int first = 0, frames = 0;
    float speed = 0, way = 0, turn = 0, slip = 0;
    std::vector<std::pair<std::string, float>> marks;   // what happens in it and when, in seconds: "hit", "hands on the ledge"
    std::vector<HandOver> arms;          // in the order of time
    std::vector<std::string> weapons;    // what it is made for: ids of weapons, kinds of them, "none" for bare hands; empty: a movement, with anything
    std::string all;                     // everything its maker wrote about it, as JSON: a script reads it (anim.info)
    float seconds() const { return frames / kMotionRate; }
};
struct Span { std::string group, take; int first = 0, frames = 0; };

inline constexpr int kAhead[] = {20, 40, 60};   // frames after now at which the way is compared
enum class Trait { Way, Look, FootPlace, FootSpeed, HipSpeed };
inline constexpr int kTraits = 5;
inline constexpr int kFeatures = 28;     // way 3 x 2, look 3 x 2, feet 2 x 3, their speeds 2 x 3, the speed of the hips 3; one unused

struct Moves {
    std::vector<ClipInfo> clips;
    std::vector<Span> spans;
    std::map<std::string, std::string> credit;
    int frames = 0;                          // of all files together

    Root root(int frame) const { return {head_[frame].x, head_[frame].z, head_[frame].look}; }
    bool carries(int frame, int foot) const { return static_cast<int>(head_[frame].feet) >> foot & 1; }   // 0: the left one
    BodyPose pose(int frame) const;
    BodyPose pose(const ClipInfo& clip, float at) const;       // at: in frames, between two of them; a loop goes round
    Root way(const ClipInfo& clip, float at) const;        // from the start of the clip; of a loop over all its rounds
    const ClipInfo* clip(const std::string& id) const;

    struct Wanted {
        std::array<float, kFeatures> features{};
        std::array<float, kTraits> weight{1, 1, 1, 1, 1};
        std::map<std::string, float> group;                // what each group costs more than its likeness says; a group that is not named is left out
    };
    struct Found { int frame = -1, span = -1; float cost = 1e9f; };
    Found search(const Wanted& wanted, int current, float stay) const;   // current: the frame shown now; another one has to be better by `stay`
    void traits(int frame, std::array<float, kFeatures>& out) const;     // of a stored frame, as search() compares them
    void scale(std::array<float, kFeatures>& features) const;            // from metres to those units
    int span_of(int frame) const;

    struct Head { float x, z, look, hip[3], feet, curl[2]; };
    struct Turns { std::int16_t q[kMoving][4]; };
    std::vector<Head> head_;
    std::vector<Turns> turns_;
    void prepare(const Skeleton& skeleton);                // the features of every frame
private:
    std::vector<float> features_;
    std::array<float, kFeatures> middle_{}, spread_{};
};

struct Library3 { Skeleton skeleton; BodyMesh body; Moves moves; };
std::vector<std::filesystem::path> move_files(const std::filesystem::path& folder);   // Pack/moves.bin, then every other .bin in the folders beside it: a set of clips can have a file of its own
void read_moves(const std::filesystem::path& file, Moves& moves);   // one more file of clips, behind those that are there
Library3 load_moves(const std::filesystem::path& folder, const std::string& body = "body.bin");   // Races/Animations; the body: in Pack/

using Joints = std::vector<Vec3>;
using Turned = std::vector<Quat>;
void stand_body(const Skeleton& s, const Vec3& at, const Quat& look, const BodyPose& pose, Joints& places, Turned& turns);   // all bones in the world
void lay_over(const Skeleton& s, int from, const BodyPose& over, float weight, BodyPose& pose);   // the bone `from` and all below it as in `over`; a spine keeps its own bearing over hips that turn as far as a waist goes, and takes it over bone by bone
void dress(const Skeleton& s, Joints& places, Turned& turns);          // twist and IK bones after the limbs were changed
void bend_leg(const Skeleton& s, int side, const Vec3& ankle, const Quat& foot, Joints& places, Turned& turns);
struct Matrix34 { float m[3][4]; };
void reach_arm(const Skeleton& s, int side, const Vec3& wrist, const Quat& hand, Joints& places, Turned& turns);   // side: 0 the left one. The wrist to this place; what hangs on the arm goes along
void skin(const Skeleton& s, const Joints& places, const Turned& turns, std::vector<Matrix34>& out);

// What plays, and the way from one clip into the next: the new one starts at once, and the difference to what was shown fades (inertialization).
class Animator {
public:
    explicit Animator(const Moves& moves) : moves_(&moves) {}
    void play(int first, int frames, bool loop, float at, float blend);   // at: frames from `first`
    void turn_to(const Moves& moves) { moves_ = &moves; first_ = frames_ = 0; }   // other animations, with the old ones gone: what is shown stays until play() leads on from it
    Root step(float dt, float rate);           // the way of the root in this time, seen from the root before it
    const BodyPose& pose() const { return pose_; }
    int frame() const;                         // the stored frame that is nearest
    int span_first() const { return first_; }
    int span_frames() const { return frames_; }
    float at() const { return at_; }
    float speed() const { return speed_; }     // of its root over the ground in the last step, metres a second
    float blend() const { return blend_; }     // seconds until half of the old clip is gone
    float left() const { return loop_ ? 1e9f : (frames_ - 1 - at_) / kMotionRate; }   // seconds until the end
    bool playing() const { return frames_ > 0; }
    bool loops() const { return loop_; }
    bool passed(float place) const { return place >= from_ && place < to_ || (loop_ && to_ > frames_ && place < to_ - frames_); }   // frames from the start: gone over by the last step
    bool carries(int foot) const { return moves_->carries(frame(), foot); }
    Vec3 hip_speed() const { return hip_speed_; }

private:
    void sample(float at, BodyPose& pose, BodyPose& before) const;
    Root travelled(float from, float to) const;
public:
    void rebase(const Vec3& move, const Quat& turn);   // the same pose seen from another root; play() has to follow at once
private:
    void show();
    const Moves* moves_;
    int first_ = 0, frames_ = 0;
    bool loop_ = false;
    float at_ = 0, blend_ = .1f, speed_ = 0;
    Vec3 way_, off_way_;                       // of the root, a second: x, turn, z as it went, and what is left of the clip before. So a take is no push
    bool leads_on_ = false, moved_ = false;    // the next step sets off_way_; it stands somewhere else since the last
    float from_ = 0, to_ = 0;                  // the last step, in frames
    bool shown_ = false;                       // there is something to lead on from
    BodyPose pose_, source_, before_;              // shown; as stored now, and one frame earlier
    Vec3 hip_speed_;
    Vec3 off_hip_, off_hip_speed_;
    std::array<Quat, kMoving> off_;
    std::array<Vec3, kMoving> off_speed_{};
    std::array<float, 2> off_curl_{}, off_curl_speed_{};
};

// Feet that carry stay where they are, on whatever ground there is.
std::array<Vec3, 3> sole_of(const Skeleton& s, int side, const Joints& places, const Turned& turns);   // heel, under the ball, tip of the toes

// Names and numbers as the Feet solver of UzEngine has them (rig_player.cpp): max_up, tilt_limit, smooth, ahead, lock_height.
class Feet {
public:
    struct Ground { float height = 0; Vec3 normal{0, 1, 0}; };
    using Look = std::function<Ground(float x, float z, float from)>;
    bool lock = true;
    float radius = .22f, halflife = .09f;      // how far the body may leave a foot behind; how fast one comes loose
    static constexpr float kMaxUp = .3f, kTiltLimit = .611f, kSmooth = .06f, kAhead = .1f, kLockHeight = .12f;   // m, rad, s, s, m
    void forget() { feet_ = {}; drop_ = drop_speed_ = sink_ = sink_speed_ = 0; fresh_ = true; }
    // places and turns: the body standing on a flat floor at the height of the root; they are changed
    void set(const Skeleton& s, const Look& ground, float root_height, const bool carries[2], float dt, Joints& places, Turned& turns);
    bool holds(int foot) const { return feet_[foot].held; }
private:
    struct Foot { bool held = false, let_go = false; Vec3 point, off, off_speed, last; float height = 0; Vec3 normal{0, 1, 0}; };
    std::array<Foot, 2> feet_;
    float root_ = 0;                                    // the height of the root a tick ago
    float drop_ = 0, drop_speed_ = 0, sink_ = 0, sink_speed_ = 0;   // hips: down to the lower foot; down to a foot that is far
    bool fresh_ = true;
};

}  // namespace catalog
