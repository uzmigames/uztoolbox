// What lies in the hands of the players while they are animated: Races/Animations/Weapons/weapons.json ("uz.weapons/1") and the .glb files beside it, their origin at the grip.
#pragma once
#include "figure.hpp"
#include "library.hpp"
#include "motion.hpp"
#include "picture.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog {

struct Share {   // how the arms that carry it go along with the body under them
    float swing = .5f;                       // of the swing of the clip's arms
    float lag = .05f;                        // s: half-life with which they follow; longer when it is heavy
    float steady = .5f;                      // of its tilt, what the wrist takes back
};

struct Arm {
    struct At { Vec3 p; Quat q; };           // seen from the bone
    std::string id, name, file, pace;        // file: from the folder of the table; pace: light, medium or heavy
    std::string bone;                        // the hand that carries it
    bool offhand = false;
    int hands = 1;                           // two take the off hand away
    bool free_hand = false;                  // of two hands only the one that carries it is on it while the body walks: a staff, a bow
    float length = 0, weight = 0;            // metres, kilograms
    float low = 0, high = 0;                 // metres along it, from the grip to its ends: from its mesh
    Share share;
    std::string hold;                        // the clip of how it is held at rest
    std::vector<std::string> kinds;          // what clips call it besides its id: "one-handed", "two-handed", "off-hand" and what the table says
    bool is(const std::string& word) const;
    std::map<std::string, At> at;            // by body: Male, Female
    using Fingers = std::map<std::string, Quat>;   // by bone, each seen from its parent
    std::map<std::string, Fingers> fingers;        // by body, how the holding hand closes on it; the other hand stays the clip's
    std::vector<Playing> effects;                  // that play on it, seen from its origin; the room plays the first, as the tab Items does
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
    bool free_hand = false;                  // the other hand is not on it
    bool both() const { return hands > 1 && !free_hand; }
    std::vector<std::string> clips;          // made for this and played once: the attacks
    std::array<std::array<std::string, 2>, 2> over;   // of the weapon and of the off hand: the clip that brings it out, the one that puts it away; "": none
    struct Piece { Share share; Arm::At at{{}, {0, 0, 0, 1}}; float low = 0, high = 0; int side = 1; };   // side: the hand, 0 the left one
    std::array<Piece, 2> piece;
};
void lay_holds(const Skeleton& s, const Moves& moves, const Held& held, const std::array<float, 2>& weight, BodyPose& pose);   // the arms as they carry it, over a movement, and nothing of its swing: that is Carry (carry.hpp)

void check_bones(const Skeleton& s, const std::vector<Arm>& arms);   // throws when one names a bone that is not there
void lay_fingers(const Skeleton& s, const std::map<std::string, Quat>& fingers, Joints& places, Turned& turns, float much = 1);   // over the pose; the wrist stays
Arm::At arm_at(const Skeleton& s, const Arm& arm, const std::string& body, const Joints& places, const Turned& turns);   // in the world

}  // namespace catalog
