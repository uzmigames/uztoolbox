#include "carry.hpp"

#include <algorithm>
#include <cmath>

namespace catalog {
namespace {

constexpr float kMean = .5f;                 // s: what an arm does slower than this is how the clip carries it, not its swing
constexpr float kMost = .8f;                 // rad: an attack does not come through as a swing
constexpr float kPush = .05f, kPushed = .16f;   // rad for each m/s that the arms are behind the body; and the most of it
constexpr float kBreath = 4.2f, kRise = .016f;   // s; rad at the collar bone
constexpr float kAside = .5f, kQuick = .03f, kGives = .045f;   // rad, s: the turn that keeps a piece out of the legs and the ground, and its time for a leg, which comes on softly
constexpr float kOver = .05f, kThigh = .12f, kShin = .09f, kSoft = .05f, kLift = .25f;   // m

const char* const kArm[] = {"clavicle", "upperarm", "lowerarm"};
std::string ending(int side) { return side ? "_r" : "_l"; }
Vec3 limited(const Vec3& v, float most) { const float n = length(v); return n < 1e-6f ? v : v * (most * std::tanh(n / most) / n); }
float share_of(float dt, float halflife) { return 1 - std::exp(-dt * .69314718f / std::max(halflife, 1e-3f)); }

Quat borne(const Skeleton& s, const BodyPose& p, int bone) {   // its turn seen from the root
    Quat all{0, 0, 0, 1};
    for (int b = bone; b > 0; b = s.parent[b]) all = (s.moving_at[b] >= 0 ? p.turn[s.moving_at[b]] : s.turn[b]) * all;
    return all;
}

void follow(Vec3& x, Vec3& v, const Vec3& goal, float halflife, float dt) {
    catalog::follow(x.x, v.x, goal.x, halflife, dt);
    catalog::follow(x.y, v.y, goal.y, halflife, dt);
    catalog::follow(x.z, v.z, goal.z, halflife, dt);
}

// How far what both hands hold has to come back, so that each arm reaches its place on it.
Vec3 back_in_reach(const Skeleton& s, const Joints& places, std::array<Vec3, 2> wrist) {
    Vec3 all{};
    for (int round = 0; round < 6; ++round)
        for (int side = 0; side < 2; ++side) {
            const Vec3 shoulder = places[s.bone("upperarm" + ending(side))], arm = wrist[side] + all - shoulder;
            const float most = .985f * (length(s.place[s.bone("lowerarm" + ending(side))]) + length(s.place[s.bone("hand" + ending(side))])), far = length(arm);
            if (far > most) all = all - arm * ((far - most) / far);
        }
    return all;
}

int piece_of(const Held& held, int side) { return held.both() || side == (held.free_hand ? held.piece[0].side : 1) ? 0 : 1; }   // what this hand holds
const Share& share_for(const Held& held, int side) { return held.piece[piece_of(held, side)].share; }

}  // namespace

void Carry::step(const Skeleton& s, const BodyPose& clip, const Vec3& at, const Quat& look, const Held& held, float dt) {
    const Vec3 way = fresh_ || dt <= 0 ? Vec3{} : (at - last_) * (1 / dt);
    last_ = at;
    for (int side = 0; side < 2; ++side) {
        const float lag = share_for(held, side).lag;
        for (int i = 0; i < 3; ++i) {
            auto& limb = limbs_[side][i];
            const Quat& now = clip.turn[s.moving_at[s.bone(kArm[i] + ending(side))]];
            if (fresh_) limb = {now, {}, {}};
            limb.mean = mix(limb.mean, now, share_of(dt, kMean));
            follow(limb.swing, limb.speed, limited(as_vector(now * back(limb.mean)), kMost), lag, dt);
        }
        // What is held stays a little behind when the body turns, starts and stops.
        if (fresh_) late_look_[side] = look, late_way_[side] = way;
        const float much = share_of(dt, lag * 1.5f);
        late_look_[side] = mix(late_look_[side], look, much);
        late_way_[side] = late_way_[side] + (way - late_way_[side]) * much;
        const Vec3 behind = back(look) * (late_way_[side] - way);
        auto& push = push_[side];
        if (fresh_) push = {};
        follow(push.turn, push.speed, limited(as_vector(back(look) * late_look_[side]) + Vec3{-behind.z * kPush, 0, behind.x * kPush}, kPushed), lag, dt);
    }
    if (fresh_) late_hip_ = clip.hip.y;
    late_hip_ += (clip.hip.y - late_hip_) * share_of(dt, share_for(held, 1).lag);
    bob_ = std::clamp(late_hip_ - clip.hip.y, -.03f, .03f);
    breath_ = std::fmod(breath_ + dt / kBreath, 1.f);
    if (fresh_) breath_ = 0;
    fresh_ = false;
}

void Carry::move_arm(const Skeleton& s, int side, const Share& share, float much, BodyPose& pose) const {
    const int clavicle = s.bone("clavicle" + ending(side));
    for (int i = 0; i < 3; ++i) {
        auto& q = pose.turn[s.moving_at[s.bone(kArm[i] + ending(side))]];
        q = from_vector(limbs_[side][i].swing * (share.swing * much)) * q;
    }
    auto& collar = pose.turn[s.moving_at[clavicle]];
    const Quat chest = borne(s, pose, s.parent[clavicle]);
    collar = from_vector(back(chest) * Vec3{0, 0, (side ? -1.f : 1.f) * kRise * much * std::sin(6.2831853f * breath_)}) * collar;
    auto& upper = pose.turn[s.moving_at[s.bone("upperarm" + ending(side))]];
    upper = from_vector(back(chest * collar) * (push_[side].turn * much)) * upper;
}

void Carry::lay(const Skeleton& s, const Moves& moves, const Held& held, const Weight& weight, BodyPose& pose) const {
    lay_holds(s, moves, held, weight, pose);
    if (fresh_) return;
    const auto turn_of = [&](BodyPose& p, const std::string& bone) -> Quat& { return p.turn[s.moving_at[s.bone(bone)]]; };
    if (!held.both()) {
        for (int side = 0; side < 2; ++side) {
            const int k = piece_of(held, side);
            const float much = weight[k];
            if (much <= 0 || (k ? held.offhand_hold : held.hold).empty()) continue;
            const auto& share = share_for(held, side);
            const auto arm = [&] { return turn_of(pose, "clavicle" + ending(side)) * turn_of(pose, "upperarm" + ending(side)) * turn_of(pose, "lowerarm" + ending(side)); };
            const Quat was = arm();
            move_arm(s, side, share, much, pose);
            const Quat now = arm();
            auto& hand = turn_of(pose, "hand" + ending(side));
            hand = back(now) * mix(now * hand, was * hand, share.steady);   // the wrist takes back a part, so that the piece stays upright
        }
        return;
    }
    const float much = held.hold.empty() ? 0 : weight[0];
    if (much <= 0) return;
    // Both hands stay where they hold it: the piece goes where the two arms would go, as one, and the arms reach for it.
    const auto& share = share_for(held, 1);
    BodyPose swung = pose;
    for (int side = 0; side < 2; ++side) move_arm(s, side, share, much, swung);
    Joints places, at;
    Turned turns, as;
    stand_body(s, {}, {0, 0, 0, 1}, pose, places, turns);
    stand_body(s, {}, {0, 0, 0, 1}, swung, at, as);
    const int hand[] = {s.bone("hand_l"), s.bone("hand_r")};
    const Vec3 across = places[hand[0]] - places[hand[1]], middle = (places[hand[0]] + places[hand[1]]) * .5f;
    const Quat all = between(across, at[hand[0]] - at[hand[1]]);
    const Quat turn = mix({0, 0, 0, 1}, all, (1 - share.steady) * std::min(1.f, length(across) / .5f));
    Vec3 to = (at[hand[0]] + at[hand[1]]) * .5f + Vec3{0, bob_ * much, 0};
    to = to + back_in_reach(s, at, {to + turn * (places[hand[0]] - middle), to + turn * (places[hand[1]] - middle)});
    for (int side = 0; side < 2; ++side) {
        reach_arm(s, side, to + turn * (places[hand[side]] - middle), turn * turns[hand[side]], at, as);
        for (const char* name : {"upperarm", "lowerarm", "hand"}) {
            const int b = s.bone(name + ending(side));
            turn_of(pose, name + ending(side)) = back(as[s.parent[b]]) * as[b];
        }
        turn_of(pose, "clavicle" + ending(side)) = turn_of(swung, "clavicle" + ending(side));
    }
}

void Carry::clear(const Skeleton& s, const Held& held, const Weight& weight, const Feet::Look& ground, float root_height, float dt, Joints& places, Turned& turns) {
    const int hand[] = {s.bone("hand_l"), s.bone("hand_r")};
    for (int k = 0; k < 2; ++k) {
        const auto& piece = held.piece[k];
        auto& aside = aside_[k];
        const bool there = piece.high - piece.low > .2f && weight[k] > 0 && !(k && held.hands > 1);
        if (!there && length(aside.turn) < 1e-3f && std::abs(aside.lift) < 1e-3f) { aside = {}; continue; }
        const bool both = held.both(), tall = held.hands > 1;
        const int holds = hand[piece.side];
        const Vec3 about = both ? (places[hand[0]] + places[hand[1]]) * .5f : places[holds];
        const Quat as = turns[holds] * piece.at.q;
        const Vec3 grip = places[holds] + turns[holds] * piece.at.p;
        Quat turn{0, 0, 0, 1};
        float lift = 0;
        if (there && tall)   // a staff that stands upright comes out of the ground with the hands, not by leaning
            for (const float end : {piece.low, piece.high}) {
                const Vec3 at = grip + as * Vec3{0, end, 0};
                lift = std::max(lift, ground(at.x, at.z, root_height + .55f).height + kOver - at.y);
            }
        lift = std::min(lift, kLift) * weight[k];
        for (int round = 0; there && round < 4; ++round) {
            Vec3 most{}, from{};
            for (int i = 0; i <= 10; ++i) {
                const Vec3 arm = turn * (grip + as * Vec3{0, piece.low + (piece.high - piece.low) * i / 10.f, 0} - about), at = about + arm;
                if (length(arm) < .15f) continue;
                Vec3 out{0, tall ? 0 : std::max(0.f, ground(at.x, at.z, root_height + .55f).height + kOver - at.y), 0};
                for (const char* side : {"_l", "_r"}) {
                    const Vec3 joint[] = {places[s.bone(std::string("thigh") + side)], places[s.bone(std::string("calf") + side)], places[s.bone(std::string("foot") + side)]};
                    for (int l = 0; l < 2; ++l) {
                        const Vec3 bone = joint[l + 1] - joint[l];
                        const Vec3 off = at - joint[l] - bone * std::clamp(dot(at - joint[l], bone) / std::max(dot(bone, bone), 1e-6f), 0.f, 1.f);
                        const float near = (l ? kShin : kThigh) + kSoft - length(off), deep = near < 2 * kSoft ? near * std::max(near, 0.f) / (4 * kSoft) : near - kSoft;   // it sets in before the leg is there
                        if (deep > 0) out = out + unit(off + turns[0] * Vec3{piece.side ? -.01f : .01f, 0, .02f}) * deep;
                    }
                }
                if (length(out) > length(most)) most = out, from = arm;
            }
            if (length(most) < .002f) break;
            turn = from_vector(cross(from, most) * (1 / dot(from, from))) * turn;
        }
        const Vec3 want = limited(as_vector(turn), kAside) * weight[k];
        if (dt <= 0) aside = {want, {}, lift, 0};
        else follow(aside.turn, aside.speed, want, kGives, dt), catalog::follow(aside.lift, aside.rise, lift, kQuick, dt);
        if (length(aside.turn) < 1e-4f && aside.lift < 1e-4f) continue;
        const Quat go = from_vector(aside.turn);
        const Vec3 wrist[] = {places[hand[0]], places[hand[1]]};
        const Quat palm[] = {turns[hand[0]], turns[hand[1]]};
        Vec3 to = about + Vec3{0, aside.lift, 0};
        if (both) to = to + back_in_reach(s, places, {to + go * (wrist[0] - about), to + go * (wrist[1] - about)});
        for (int side = 0; side < 2; ++side)
            if (both || side == piece.side) reach_arm(s, side, to + go * (wrist[side] - about), go * palm[side], places, turns);
    }
}

}  // namespace catalog
