// What lies in the hands comes out of its place on the body and goes back into it, or is let go. A clip says of which piece, when and where to (motion.hpp: HandOver); where the piece is worn
// says the set that he wears (wardrobe.hpp: ArmourSet::Arm). Between the two the piece is led, and the hand with it: whatever hips and trunk do under the clip, neither of them jumps.
#pragma once
#include "motion.hpp"
#include "wardrobe.hpp"

#include <array>

namespace catalog {

struct Held;
class Carry;

struct Carried {   // one piece, now
    HandOver::To place = HandOver::To::Hand;
    const HandOver* over = nullptr;          // what a clip that plays does with it
    float seconds = 0, weight = 1;           // since over->at, less than 0 before it; how much of that clip is shown
};
// clip: null or one that says nothing of this piece: it stays where it was. Before its first hand-over it is where that one takes it from.
Carried carried(const ClipInfo* clip, int piece, float seconds, HandOver::To was);

struct Led {
    Rigid at;                                // of the piece, its origin at the grip and its working end along +Y
    bool shown = true, worn = false;         // worn: the set shows it, in its own place
    float hand = 0, closed = 1;              // how far the hand goes along with the piece; and how far its fingers close on it
};
// hand: where it lies in the hand as the body stands now. place: where it is worn, null: nowhere. root: what the track of a piece that is let go is seen from.
Led lead(const Carried& now, const Rigid& hand, const Rigid* place, const Rigid& root);

// How the sheath leans now (HandOver::home, leave): it does so when the piece begins to come out or to go in, and hangs again after it.
std::array<float, 4> leaning(const Carried& now);

// Over a clip that hands over one piece, the other arm goes on carrying what it has.
void lay_other(const Skeleton& s, const Moves& moves, const Held& held, const ClipInfo& clip, const std::array<HandOver::To, 2>& places, float weight, const Carry& carry, BodyPose& pose);

}  // namespace catalog
