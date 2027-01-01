// Cloth that moves with the clips (owner 2026-12-24: "vc pode implementar no catalogo tambem pra gente ter preview disso nas animacoes" - you may put it into the catalogue too, so that we have a
// preview of it in the animations). Position based (XPBD), on the processor, in steps of one length; what it is made of stands in the file (Sheet, Pipeline/cloth/FORMAT.md). Metres, seconds, Y up.
#pragma once
#include "model.hpp"

#include <vector>

namespace catalog {

struct alignas(16) Mass { float x = 0, y = 0, z = 0, w = 0; };   // a point, and one through its mass: 0 is held by the clip

class Cloth {   // one sheet
public:
    struct Pose {   // what the clip asks for at one moment
        std::vector<Mass> at, normal;
        std::vector<DirectX::XMFLOAT3> from, to;   // of the capsules
    };
    explicit Cloth(const Sheet& sheet);
    void pose(const Sheet& sheet, const Model& model, const std::vector<DirectX::XMFLOAT4X4>& world, Pose& out) const;   // the clip's, on the bones
    void posed(Pose& pose) const;                       // points and capsules are set: the normals, and what the solver needs behind the last point

    void reset(const Pose& pose);                       // on the pose, without speed
    void XM_CALLCONV carry(DirectX::FXMMATRIX by, Pose& pose);   // with the whole body to another place, as the start of a loop follows its end
    void step(const Pose& from, const Pose& to, DirectX::XMFLOAT3 wind, float gusts, float clock, float calm);   // 1 / rate seconds. gusts: share of the wind that comes and goes; calm: how much of the speed is taken away, 0 to 1
    std::vector<Mass>& along() { return along_by_; }    // how far something takes each point along in the next step, metres: spread over its parts, as its place and what it lies on go. It gives no speed
    float speed() const { return speed_; }              // of the fastest point in the last step, metres a second

    // Where the sheet is between the last two steps, seen from the pose shown now, and what is drawn of it: vertices of the draw, in the world.
    void shown(const Pose& now, float between, std::vector<Mass>& points) const;
    void dress(const std::vector<Mass>& points, const Vertex* rest, Vertex* out) const;
    // The same in two parts, for several threads: how each point of the sheet is turned, then the vertices from one to another.
    struct Turned { Mass at, x, y, z; };                // where the point is, and where the three axes of the rest form go
    void turn(const std::vector<Mass>& points, std::vector<Turned>& out) const;
    void dress(const std::vector<Turned>& turned, const Vertex* rest, Vertex* out, std::size_t from, std::size_t to) const;

    std::vector<Mass>& points() { return at_; }
    std::size_t count() const { return count_; }
    float floor = -1e9f;                                // nothing goes below it, whatever the clip asks for, but what is sewn on
    float friction;                                     // on what it lies on
    // What a painted map asks of each point (cloth_motion.hpp), set while it moves. reach: how far from its place, metres. inward: how far to the side of the body, negative: any way,
    // against a ball of this radius behind the sheet; outward: 1 or -1, the side of the normal on which the world is. drive: the share by which a point is pulled back to its place
    // in 1/60 s. damping: how fast its speed dies, per second, negative: as the sheet says. An empty list leaves what is there.
    void motion(const std::vector<float>& reach, const std::vector<float>& inward, float ball, float outward, const std::vector<float>& drive, const std::vector<float>& damping);
    bool backstop = true, driven = true;                // off: what holds it back and pulls it back rests, as on an animal, where the cloth lies elsewhere than the clip has it

private:
    struct alignas(16) Links { float rest[4], give[4]; std::uint32_t a[4], b[4]; };   // four that share no point: solved at once
    void solve(float h);
    void collide(const Pose& from, const Pose& to, float before, float now);
    void limit(const Pose& from, const Pose& to, float now);
    void blow(DirectX::XMFLOAT3 wind, float gusts, float clock, float h);

    std::size_t count_ = 0;                             // of the points; the arrays go on to a multiple of four, then come eight that only fill a row
    int substeps_, iterations_;
    float step_, damping_, thickness_, resist_;
    DirectX::XMFLOAT3 gravity_;
    std::vector<Mass> at_, before_, speeds_, off_, off_before_, along_by_;
    std::vector<Links> links_;
    std::vector<Mass> pull_;                            // what each link has pulled in this part of a step
    std::vector<std::uint32_t> triangles_;
    std::vector<float> share_;                          // of each triangle in each of its points, for the air
    std::vector<float> reach_, stop_middle_, stop_;     // of each point: its limits
    std::vector<float> drive_, keep_;                   // of each point, in one part of a step: the share it is pulled back by, and what is left of its speed; empty: none, and the sheet's
    std::vector<std::uint32_t> held_by_;                // the nearest point that is sewn on, and how far the cloth lets one go from it
    std::vector<float> leash_;
    std::vector<float> radius_;
    std::vector<std::vector<std::uint32_t>> near_;      // of each capsule: the points that may touch it in this step
    float speed_ = 0;

    struct Turn { DirectX::XMFLOAT3 tangent, normal, across; };   // of each point at rest
    struct Along { float a, b; };                       // the tangent of a point, by the edges of one of its triangles
    struct Held { std::uint32_t point[3]; float weight[3]; DirectX::XMFLOAT3 off; };
    std::vector<Turn> rest_;
    std::vector<Along> along_;
    std::vector<Held> bind_;
};

inline constexpr DirectX::XMFLOAT3 kWind{.507f, 0, -.862f};   // where the wind of the slider blows to

class Wardrobe {   // every sheet of the model on the card, and the moment of the clip they are at
public:
    explicit Wardrobe(const Model& model);
    // Goes on to this moment. seconds: since the last picture; rate: how fast the clip plays, 0 when it stands. Another clip, or a jump in it, sets the cloth back to the pose. True: it is still moving.
    bool follow(int clip, float time, float seconds, float rate, float wind);
    void begin(int clip, float time, float wind);       // the state it has at that time when the clip was played from its start, a loop once round before; always the same
    bool at(int clip, float time) const { return clip == clip_ && time == time_; }
    unsigned state() const { return state_; }           // another number: it looks another way
    void dress(Vertex* out);                            // the vertices of all sheets, one after the other as in Mesh::sheets
    std::size_t first(int sheet) const { return first_[sheet]; }
    std::size_t vertices() const { return first_.back(); }
    std::size_t points() const;
    double step_ms() const { return steps_ ? spent_ / steps_ : 0; }   // of one step of all sheets with its pose, on average
    double dress_ms() const { return dressed_ ? dress_spent_ / dressed_ : 0; }
    std::uint64_t steps() const { return steps_; }
    Cloth& cloth(int sheet) { return cloths_[sheet]; }

private:
    void pose(int clip, float time, std::vector<Cloth::Pose>& out);
    void reset(int clip, float time);
    void step(float time);                              // one step to this moment of the clip
    void advance(bool stands, float calm);              // the cloths by one step: to next_, or on pose_
    void settle(int steps, float calm);
    DirectX::XMMATRIX home(int clip);                   // from where the body ends in the clip to where it starts
    float apart(const std::vector<Cloth::Pose>& a, const std::vector<Cloth::Pose>& b, bool middle) const;   // how far a point goes from one to the other: the farthest, or on average
    float around(float time) const;                     // of a moment past the end

    const Model& model_;
    std::vector<Cloth> cloths_;
    std::vector<std::size_t> first_;
    std::vector<Cloth::Pose> pose_, next_, shown_;      // of the last step; being made; of the picture
    std::vector<DirectX::XMFLOAT4X4> world_;
    DirectX::XMFLOAT4X4 home_{};                        // of the clip
    bool loops_ = false;                                // its end goes over into its start
    struct Block { std::size_t sheet, from, to; };      // vertices of one sheet: what one thread dresses at a time
    std::vector<Block> blocks_;
    std::vector<std::vector<Mass>> points_;             // of each sheet, in the picture
    std::vector<std::vector<Cloth::Turned>> turned_;
    int root_ = 0, clip_ = -2;
    float time_ = 0, made_ = 0, wind_ = 0, step_ = 1 / 60.f, teleport_ = 1000;   // the moment of the picture, and of the last step
    float lead_ = 0;                                    // seconds the last step is ahead of the picture
    std::uint64_t clock_ = 0;                           // steps since the last reset: the wind counts them
    int still_ = 0, slow_ = 0;                          // steps in which the pose stood, and in which the cloth hardly moved
    bool rests_ = false;
    unsigned state_ = 0;
    std::uint64_t steps_ = 0, dressed_ = 0;
    double spent_ = 0, dress_spent_ = 0;
};

}  // namespace catalog
