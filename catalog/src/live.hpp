// A set that is put together here and not in Blender: the pieces where Screenshots/scene.json has them, the model in any frame of its
// clips, the lamps. Laid out by Pipeline/screenshots/compose.py; lit by Stage. Metres and degrees, Z up, as in that file.
#pragma once
#include "model.hpp"

#include <map>
#include <memory>
#include <nlohmann/json.hpp>

namespace catalog {

struct SetVertex { float at[3]; std::int16_t normal[4]; std::uint16_t uv[2]; std::uint16_t light[4]; std::uint8_t a[4], b[4]; };   // as realtime.py writes it
static_assert(sizeof(SetVertex) == 40);
struct SetPart { float rows[12]; float tone = 1, glow = 1, shift = 0, heat = 0; };   // object to world; heat: how bright a prop glows, or flesh is
struct SetPoint { float at[3]; std::uint32_t normal; };       // 10 bits an axis; the highest bit: flesh, light goes a little round it

struct Lamp {
    std::string name, kind;     // lamps, lights, footlights, fires, candles
    int piece = -1;             // goes along with it
    DirectX::XMFLOAT3 at{}, to{}, colour{1, 1, 1};
    float size = 1, power = 0, spread = 180, haze = 0;   // metres across, watts, degrees; spread 0: to all sides
    bool round() const { return spread <= 0; }
};

struct Rig {   // a lamp by where it stands round the model, counted from the camera of the picture
    std::string name;
    float turn = 0, up = 0, far_ = 5, size = 1, power = 0;
    DirectX::XMFLOAT3 colour{1, 1, 1};
    float spread = 70;
};

struct Footlight {   // low on the ground before the model, counted like the rig
    float turn = -34, far_ = 3.4f, size = .45f, power = 15;
    DirectX::XMFLOAT3 colour{1, .6f, .3f};
    int from = -1;                                               // which one of the file it was
};

struct SetPiece {
    std::string name, group, what;
    bool own = false;                                            // of this picture alone
    float x = 0, y = 0, turn = 0, scale = 1, up = 0;             // up: over where it stood
    float candles = 0;                                           // watts of each of its lights
    bool gone = false;
    float x0 = 0, y0 = 0, turn0 = 0, scale0 = 1, candles0 = 0;   // as it was laid out
    float base = 0;                                              // the height it grows from
    bool free = false;                                           // on a chain or at a height of its own: the ground does not carry it
    bool changed() const { return gone || up != 0 || x != x0 || y != y0 || turn != turn0 || scale != scale0 || candles != candles0; }
};

struct Actor { std::string clip; float frame = 0, x = 0, y = 0, turn = 0, scale = 1, glow = 1; int model = 0; };   // model: which one of the set

class Live {
public:
    struct Range { std::uint32_t first = 0, count = 0, base = 0, points = 0; };          // triangles and corners of a mesh at one level
    struct Batch { unsigned kind = 0; int maps[4] = {-1, -1, -1, -1}; Range range; std::uint32_t first = 0, count = 0; bool shell = false; };   // the same mesh many times; shell: of a house, which the lamps of the rig pass
    struct Placed { std::uint32_t part = 0, light = 0; };                                // light: its first point

    static std::shared_ptr<Live> read(const nlohmann::json& header, const std::vector<std::uint8_t>& blocks, const std::filesystem::path& root, const std::filesystem::path& glb);

    // what is in it; after a change of these call the function below it, which tells what has to go to the card again
    std::vector<SetPiece> pieces;
    void place_piece(int piece);
    std::vector<SetPiece> left_out;          // of the set, but not in this picture
    std::vector<Actor> actors;
    void place_actor(int actor);          // also when its clip or frame changed
    std::vector<Rig> rig;
    std::vector<Footlight> footlights;
    std::vector<Lamp> fixed;              // of the set: lamps, fires, candles
    std::vector<Lamp> lamps() const;      // all of them, where they stand now
    DirectX::XMFLOAT3 camera{}, target{}; // of the picture: the rig is counted from it

    std::vector<SetVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<SetPart> parts;
    std::vector<int> of_piece;            // of every part; -1: of the room, -2 and less: an actor
    std::vector<Batch> batches;
    std::vector<Placed> placed;
    std::vector<SetPoint> points;
    struct Span { std::uint32_t first = 0, count = 0; };
    std::vector<Span> new_vertices, new_points;   // since the last call of clean()
    void clean() { new_vertices.clear(); new_points.clear(); }
    std::vector<DirectX::XMFLOAT4> balls() const;   // round every placed: where, how large

    const Model& model(int which = 0) const { return bodies_[which].model; }
    float ground_at(float x, float y) const;
    std::vector<std::string> props;       // of the biome, to add
    std::map<std::string, float> mood;
    float reach = 1.7f, haze = 1, lift = 0, pitch = 0;
    DirectX::XMFLOAT3 sky{};
    std::string plan;                     // the file it comes from

private:
    float height_of(const SetPiece& piece) const;   // of its base, now
    void put_points(std::uint32_t placed);
    struct Skinned { int draw = 0; std::uint32_t corners = 0, first_index = 0; };
    struct Body { Model model; std::vector<Skinned> skinned; std::uint32_t corners = 0; };
    std::vector<Body> bodies_;
    std::vector<SetPart> laid_;           // as they were laid out
    std::vector<std::uint32_t> body_;     // the first vertex of every actor
    std::vector<std::uint32_t> body_part_;
    std::vector<std::vector<std::uint32_t>> placed_of_;   // of every part, into placed
    std::vector<std::uint32_t> batch_of_; // of every placed
    std::vector<float> height_, line_;
    bool floor_ = false;
};

}  // namespace catalog
