// What lies in the hands of the players while they are animated: Races/Animations/Weapons/weapons.json ("uz.weapons/1") and the .glb files beside it, their origin at the grip.
#pragma once
#include "figure.hpp"
#include "motion.hpp"
#include "picture.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog {

struct Arm {
    struct At { Vec3 p; Quat q; };           // seen from the bone
    std::string id, name, file, pace;        // file: from the folder of the table; pace: light, medium or heavy
    std::string bone;                        // the hand that carries it
    bool offhand = false;
    int hands = 1;                           // two take the off hand away
    float length = 0, weight = 0;            // metres, kilograms
    std::string hold;                        // the clip of how it is held at rest
    std::vector<std::string> kinds;          // what clips call it besides its id: "one-handed", "two-handed", "off-hand" and what the table says
    bool is(const std::string& word) const;
    std::map<std::string, At> at;            // by body: Male, Female
    using Fingers = std::map<std::string, Quat>;   // by bone, each seen from its parent
    std::map<std::string, Fingers> fingers;        // by body, how the holding hand closes on it; the other hand stays the clip's
};
std::vector<Arm> read_arms(const std::filesystem::path& file);   // throws std::runtime_error
FigureMesh load_arm(const std::filesystem::path& glb);           // all of it on one bone; throws like load_glb
Picture arm_tile(const FigureMesh& mesh, int side);              // small, on nothing; without the card, for the thread of the files

struct Hands {   // what was chosen: the body and the ids
    std::string body = "Male", weapon, offhand, outfit;
    bool operator==(const Hands&) const = default;
};

bool fits(const std::vector<std::string>& made_for, const Hands& hands, const std::vector<Arm>& arms);    // a clip made for these goes with what lies in the hands
Hands hands_for(const std::vector<std::string>& made_for, Hands hands, const std::vector<Arm>& arms);     // what has to lie in them for it, changed as little as can be

struct Held {   // what lies in the hands while something else moves: the clips that say how
    std::string weapon, offhand, hold, offhand_hold;
    int hands = 1;
    std::vector<std::string> clips;          // made for this and played once: the attacks
    std::array<std::array<std::string, 2>, 2> over;   // of the weapon and of the off hand: the clip that brings it out, the one that puts it away; "": none
};
void lay_holds(const Skeleton& s, const Moves& moves, const Held& held, const std::array<float, 2>& weight, BodyPose& pose);   // the arms as they carry it, over a movement; with one hand it swings a little

void check_bones(const Skeleton& s, const std::vector<Arm>& arms);   // throws when one names a bone that is not there
void lay_fingers(const Skeleton& s, const std::map<std::string, Quat>& fingers, Joints& places, Turned& turns, float much = 1);   // over the pose; the wrist stays
Arm::At arm_at(const Skeleton& s, const Arm& arm, const std::string& body, const Joints& places, const Turned& turns);   // in the world

}  // namespace catalog
