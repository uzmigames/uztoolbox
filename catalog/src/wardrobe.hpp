// A finished set of armour on the body of the room of the animations: Outfits/outfits.json lists them, Project/outfit.py of the animations makes each out of the folder of a set.
// Every slot brings only the bones that move it, and they are looked up by name. What no clip knows is worked out here: plates that follow a joint by a share, a cape that is cloth, a chain that hangs.
#pragma once
#include "cloth.hpp"
#include "figure.hpp"
#include "garment.hpp"
#include "motion.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace catalog {

struct OutfitRow { std::string id, name, body, file, picture; };
std::vector<OutfitRow> read_outfits(const std::filesystem::path& table);   // none: empty; throws std::runtime_error

struct Rigid {   // where something is taken: turned, then moved
    Quat turn{0, 0, 0, 1};
    Vec3 at;
    Vec3 operator*(const Vec3& p) const { return turn * p + at; }
    Rigid operator*(const Rigid& first) const { return {turn * first.turn, turn * first.at + at}; }
    Rigid back() const { const Quat q = turns::back(turn); return {q, q * at * -1.f}; }
};

struct ArmourSet {
    struct Bone { std::string name; Rigid from_rest; };        // from the pose it is bound in into its own axes
    struct Helper { int bone = 0, parent = 0, of = 0; Vec3 at, along; bool roll = true; float share[3]{}, least[3]{}, most[3]{}; };   // a share of the turn of `of` against `parent`; without roll only its swing
    struct Hang { int bone = 0, parent = 0; Vec3 at; float share = 1, most = 1; };                                                  // goes back to upright by a share
    struct Column { std::vector<int> bones; std::vector<Vec3> points; std::vector<float> free, leans; };   // one point more than bones: the hem. free: how far each point may go from its place on the parent, metres; empty: any way. leans: share by which its place goes along with the bone `with` of the sheet
    struct Flap { int parent = 0; std::vector<Column> columns; std::vector<std::string> lies_on; float drive = 0, damping = -1; int with = -1; };   // a sheet of cloth between chains that hang side by side. lies_on: bones of the only rounds it meets (a collar over the shoulders): its limits are its own, no painted map is asked; empty: all. drive: share of the way back to its place in a 60th of a second; damping per second
    struct Round { std::string bone; Vec3 from, to; float radius = 0; bool named_only = false; };   // in the axes of the bone. named_only: met only by a sheet that names it in lies_on; the others hang as if it were not there
    struct Arm { std::string arm; int bone = 0; Rigid at; std::size_t first = 0, count = 0, round = 0, rounds = 0; };   // what the hands can take: the weapon; where it is worn, as the set is bound; its part of `drawn` and of `rounds`
    std::vector<Bone> bones;
    std::vector<Arm> arms;
    std::vector<Helper> helpers;
    std::vector<Hang> hangs;
    std::vector<Flap> flaps;
    std::vector<Round> rounds, mount_rounds;                   // what the cloth lies on: the body, and the animal under it
    float mass = .45f, friction = .4f, thickness = .006f, damping = .02f, along = 0;   // along: share of the body's own way that the cloth is simply taken with
    bool carries = false;   // something is worn over the cloth
    int substeps = 4;
    float laid = 80, overlap = .02f;                           // laid: how far behind the back the cloth is laid out when he sits down on an animal, degrees from hanging, 0: not at all. overlap: how far two halves side by side may lie over each other, metres, below 0: nothing keeps them apart
    std::vector<std::pair<unsigned, unsigned>> skin;           // triangles of the body that are still seen: first, count
    unsigned skin_of = 0;                                      // of so many
    FigureMesh mesh;                                           // until it is on the card
    struct Motion { std::string material; std::filesystem::path map; std::vector<Vec3> at; std::vector<float> uv; std::vector<std::uint32_t> triangles; };   // a piece of cloth whose movement is painted (cloth_motion.hpp): its map, and its mesh in the pose it is bound in
    std::vector<Motion> motion;
    struct Net { std::shared_ptr<const GarmentNet> cloth; int parent = 0; std::vector<std::array<int, 4>> bones; std::vector<std::array<float, 4>> shares; std::size_t first = 0; };   // a skirt that is simulated as a sheet (garment.hpp): what carries the place the clip has for each point; its points in `drawn` from `first` on
    Net net;
    std::vector<int> drawn;                                    // the bones as its vertices count them, into `bones`
};
std::shared_ptr<ArmourSet> load_armour_set(const std::filesystem::path& glb);   // with the .json beside it; throws std::runtime_error
Matrix34 rows(const Rigid& r);
std::vector<std::uint32_t> skin_left(const ArmourSet& outfit, const std::vector<std::uint32_t>& body);   // indices; throws when it was made for another body

class Dressed {   // one that wears it
public:
    Dressed(std::shared_ptr<const ArmourSet> outfit, const Skeleton& skeleton);   // throws when a bone is neither the skeleton's nor worked out here
    struct Place { Vec3 at; Quat turn; };
    // The body stands so now, `seconds` after the last time. mount: where the bones of mount_rounds are, empty: none. wind: metres a second.
    void pose(const Joints& places, const Turned& turns, const std::vector<Place>& mount, float seconds, const Vec3& wind, float floor);
    // A piece that the hands can take: where it is worn while the body stands so; null: this set has no place for it. What is taken is not shown there, and the cloth does not feel it.
    const Rigid* place(const std::string& arm, const Joints& places, const Turned& turns);
    void take(const std::vector<std::string>& arms);
    void lean(const std::string& arm, const std::array<float, 4>& by);   // a hand leans what the piece lies in: HandOver::home
    void start_again() { fresh_ = true, seated_ = false; if (garment_) garment_->reset(); }
    // On an animal: the cloth is laid out behind him once, as one does who sits down on it, and stays there. behind: to the tail of the animal; his own back still shows to the side when he comes down on the saddle.
    void seat(bool on, const Vec3& behind = {}) { if (on && !seated_) thrown_ = 1, speed_ = 0, rides_ = false, lay_ = true; seated_ = on, behind_ = behind; }
    const std::vector<Matrix34>& matrices() const { return matrices_; }
    const Garment* garment() const { return garment_.get(); }                        // null: it wears none
    const Rigid& worn(int bone) const { return worn_[bone]; }
    const ArmourSet& outfit() const { return *outfit_; }
    const std::vector<Vec3>& rest(std::size_t flap) const { return rest_[flap]; }   // the points of a cloth in the pose the set is bound in, row after row from where it is held
    std::size_t wide(std::size_t flap) const;                                       // points in a row
    // What a painted map asks of each point of a cloth (Cloth::motion): the set's own limit stays the widest, and what is sewn on stays sewn on.
    void motion(std::size_t flap, std::vector<float> reach, const std::vector<float>& inward, float ball, const std::vector<float>& drive, const std::vector<float>& damping);
    std::vector<Vec3> cloth(std::size_t flap) { std::vector<Vec3> out; for (std::size_t i = 0; i < cloths_[flap].count(); ++i) out.push_back({cloths_[flap].points()[i].x, cloths_[flap].points()[i].y, cloths_[flap].points()[i].z}); return out; }   // its points as they lie now, a row after the other from the top

private:
    struct State { std::vector<Rigid> parents, with; std::vector<std::pair<Vec3, Vec3>> rounds; };
    void aim(const State& state, std::size_t flap, Cloth::Pose& pose) const;
    void step(const State& to, const Vec3& wind);
    void carry(const State& to);                               // the cloth goes along as it is
    void fall(const State& now, float seconds, const Vec3& wind);
    void lay(std::size_t flap, const Cloth::Pose& pose, const Rigid& parent);   // out behind him, from where it is held
    void sway(const Joints& places, const Turned& turns, const std::vector<Place>& mount, float seconds, const Vec3& wind, float floor);   // the net
    std::shared_ptr<Garment> garment_;
    Garment::Frame hung_;
    std::vector<int> cone_of_;                                 // into the skeleton
    bool over_mount_ = false;
    void keep_sides();                                         // two halves side by side do not change places
    std::shared_ptr<const ArmourSet> outfit_;
    std::vector<int> of_body_, round_of_, round_own_;          // into the skeleton, -1: worked out here; then into the bones of the set
    struct Slit { std::size_t a = 0, b = 0; bool a_last = false, b_last = false; Vec3 across; };   // two cloths that hang side by side: which edge of each faces the other, and the way from b to a
    std::vector<Slit> slits_;
    std::vector<std::vector<float>> reach_, free_;             // how far each point of a cloth may go from its place; and as the set itself says
    std::vector<float> outward_;                               // of each cloth: 1 or -1, the side of its normal that looks away from the body
    void bodily(const Joints& places, const Turned& turns);    // what follows the body alone: its own bones and the helpers
    std::vector<Rigid> worn_;
    std::vector<std::array<float, 4>> lean_;                   // of each of its arms
    std::vector<char> taken_;                                  // of each of its arms
    bool changed_ = false;                                     // one was taken or came back since the cloth moved last
    Rigid place_;
    std::vector<Matrix34> matrices_;
    std::vector<std::vector<float>> leans_;                    // of the points of each cloth; empty: they stay with the parent
    std::vector<std::vector<Vec3>> rest_;                      // the points of each cloth, a fine net between those of the chains
    std::vector<Cloth> cloths_;
    std::vector<Cloth::Pose> aimed_;
    State last_, held_;                                        // as shown last, and at the last step of the cloth
    bool fresh_ = true, mounted_ = false, seated_ = false, rides_ = false, lay_ = false;
    Vec3 behind_{};                            // of the animal under him; nothing: his own
    Vec3 behind(const Rigid& parent) const { return length(behind_) > 0 ? behind_ : parent.turn * Vec3{0, 0, -1}; }
    float left_ = 0, clock_ = 0, speed_ = 0, thrown_ = 0;                  // thrown_: 1 .. 0 while it is thrown back
};

}  // namespace catalog
