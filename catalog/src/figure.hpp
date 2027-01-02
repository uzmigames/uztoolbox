// A second figure in the game of the animations: a horse with its tack, with bones and clips of its own (Races/Animations/Play/<name>.glb and .json, written by Project/play/horse_pack.py).
#pragma once
#include "model.hpp"
#include "motion.hpp"

#include <map>
#include <memory>

namespace catalog {

struct ReinModel;   // rein.hpp
struct HangModel;   // hang.hpp
struct FigureModel {   // what moves; shared by the game and whoever shows it
    struct Note {      // of a clip, from the .json
        bool loop = false;
        float seconds = 0, speed = 0, turn_rate = 0;   // metres and radians a second
        std::vector<float> travel;                     // metres since the start, 30 a second
        std::map<std::string, float> marks;            // seconds
        std::string all;                               // everything, as JSON
    };
    struct Bone { int node = 0; DirectX::XMFLOAT4X4 inverse_bind; };
    std::string name;
    Model model;                       // nodes, clips and keys; its mesh and its pictures are in FigureMesh
    std::vector<Note> notes;           // of each clip
    std::vector<Bone> bones;           // the vertices count from here
    std::shared_ptr<const ReinModel> rein;   // nullptr: it has none
    std::shared_ptr<const HangModel> hang;   // the same
    int clip(const std::string& name) const;   // -1: there is none
    int node(const std::string& name) const;
};
struct FigureMesh {   // what goes to the card
    struct Part { unsigned first = 0, count = 0; int colour = -1, normal = -1, orm = -1, glow = -1; float tint[4] = {1, 1, 1, 1}, emissive[3] = {0, 0, 0}; float cutoff = 0, strands = 0, metal = 1, rough = 1; bool two_sided = false;
        std::string material, choice, label; bool by_default = true; float middle = 0; };   // of several saddles one is worn, the first or the one that the file names
    std::vector<BodyMesh::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Part> parts;
    std::vector<MapImage> images;
};
struct FigureFile { std::shared_ptr<FigureModel> model; FigureMesh mesh; };
FigureMesh::Part part_of(const Material& look);   // how it is shown; not yet which triangles
FigureMesh mesh_of(const Model& m, std::vector<FigureModel::Bone>& bones, const std::string& name);   // without its pictures; the bones of all its skins in one row
FigureFile load_figure(const std::filesystem::path& glb);   // throws std::runtime_error

// What it plays, and where it stands. From one clip into the next like Animator: the difference to what was shown fades.
class Figure {
public:
    explicit Figure(std::shared_ptr<const FigureModel> model) { turn_to(std::move(model)); }
    void turn_to(std::shared_ptr<const FigureModel> model);   // a new version of it, while it plays
    const FigureModel& model() const { return *model_; }
    void play(int clip, float at, float blend);               // seconds
    void mix(int clip, float weight);                         // laid over what plays, at the same part of its round: only gaits with the same footfalls
    struct Step { float way = 0, turn = 0; };                 // forwards, and to the left
    Step step(float dt, float rate);
    void place(const Vec3& at, const Quat& look);
    bool placed() const { return placed_; }
    void leave() { placed_ = false; }          // it stands nowhere, as at first
    const Vec3& at() const { return at_; }
    const Quat& look() const { return look_; }
    int clip() const { return clip_; }
    float time() const { return time_; }
    float seconds() const { return model_->notes[clip_].seconds; }
    bool passed(const std::string& mark) const;               // by the last step
    void bone(int node, Vec3& place, Quat& turn);             // in the world, as it is shown
    void again() { stale_ = true; }                           // as the clip has it, without what was laid
    void lay(int node, const Vec3& place, const Quat& turn);  // this bone stands there, in the world, until the next step; its children are not moved
    void bone_of(int clip, float at, int node, Vec3& place, Quat& turn) const;   // from its root, as that clip has it
    const std::vector<Matrix34>& matrices() { compose(); return matrices_; }
    std::map<std::string, std::string> worn;                  // what is on it now, by the name of the choice ("saddle"); told by who dresses it
private:
    void sample(float at, std::vector<Pose>& out) const;
    void read();                                              // the clip as it is now, and a sixtieth of a second earlier
    template <class Change> void lead_on(Change&& change);
    void compose();
    void pose_skin(std::size_t bone);
    std::shared_ptr<const FigureModel> model_;
    int clip_ = 0, mixed_ = -1;
    float weight_ = 0, time_ = 0, from_ = 0, to_ = 0, blend_ = .1f;
    bool shown_ = false, placed_ = false, stale_ = true;
    Vec3 at_;
    Quat look_;
    struct Off { Vec3 place, place_speed; Quat turn; Vec3 turn_speed; };
    std::vector<Pose> source_, before_;
    std::vector<Off> off_;
    std::vector<DirectX::XMFLOAT4X4> world_;
    std::vector<Quat> turns_;
    std::vector<Matrix34> matrices_;
};

}  // namespace catalog
