// A preview GLB on the CPU: geometry, skeleton, clips and decoded maps, ready for one upload to the card.
#pragma once
#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "picture.hpp"

namespace catalog {

struct Vertex {
    DirectX::XMFLOAT3 position, normal;
    DirectX::XMFLOAT4 tangent;
    DirectX::XMFLOAT2 uv;
    std::array<std::uint16_t, 4> joints;   // into the draw's bone palette
    std::array<std::uint16_t, 4> weights;  // UNORM16
};

enum class Texel { Color, Data, Normal };   // sRGB picture, raw channels, two-channel tangent normal

struct MapImage {
    Texel texel = Texel::Data;
    Picture picture;
};

struct Tiling {   // extras.tiling of a material: stone that repeats, laid over the piece in the place where it stands (tiling.hlsli)
    int colour = -1, normal = -1, orm = -1;   // into Model::images
    float repeat = 0, fine = 1;               // metres; the fine relief repeats after this part of them. 0: none
    float normal_strength = 0, fine_strength = 0;
};

struct Photo {   // asset.extras.photo: a scene that is lit and seen like a photograph in the mode Render (air.hlsli); every other model is drawn as ever
    std::array<float, 6> from{0, 1, 0, 0, 5, 10};   // the point that is looked at, metres; the way the eye lies from it, degrees; how far
    float sun_height = 20, sun_turn = -110;         // of the weather "sun", degrees; the turn is counted as the eye's
    float haze = 2.5f, cover = .4f, exposure = 1;   // dust and damp high up in the air; clouds; of the picture
    float mist = .005f, mist_height = 4;            // what a metre of the air at the ground takes of the light; metres to where a third of it is left
    float lens = .02f, corners = .35f;              // half the width of the lens, metres: what the eye does not rest on is soft; how dark the corners are
};

struct Material {
    std::string name;
    DirectX::XMFLOAT4 color{1, 1, 1, 1};
    DirectX::XMFLOAT3 emissive{0, 0, 0};
    float metallic = 1, roughness = 1, cutoff = 0;   // cutoff 0: opaque
    bool two_sided = false;
    bool skin = false;   // its extras say {"skin": 1}: there is bare skin on it, where its colour is that of skin (skin.hlsli)
    bool hair = false;   // {"hair": 1}: strands, whose tangents run from root to tip (hair.hlsli)
    float eye = 0;       // {"eye": metres}: an eye whose pictures are seen from the front and so wide (eye.hlsli); 0: none
    float leaf = 0;      // {"leaf": 0 to 1}: thin, so much of the light goes through (leaf.hlsli)
    int base = -1, normal = -1, orm = -1, ao = -1, glow = -1;   // into Model::images
    Tiling tiling;
};

struct Box { DirectX::XMFLOAT3 lo{0, 0, 0}, hi{0, 0, 0}; };

struct Draw {
    std::uint32_t first_index = 0, index_count = 0, base_vertex = 0;
    int material = 0, node = 0, skin = -1;   // skin -1: the node's own transform is its only bone
    std::uint32_t bone_base = 0;             // into the palette
    std::uint32_t instances = 1, first_place = 0;   // the same mesh in many places of its node: one bone each, from Mesh::places
    bool placed = false;                     // its places are in Mesh::places
    int object = 0;                          // into Mesh::objects
};

struct Object {   // what is chosen in a scene: a node with a mesh, or the node above meshes that stand in many places (a room and its stones)
    std::string name;
    Box box;      // at rest
    std::size_t triangles = 0;
};

struct Pose { DirectX::XMFLOAT3 t{0, 0, 0}; DirectX::XMFLOAT4 r{0, 0, 0, 1}; DirectX::XMFLOAT3 s{1, 1, 1}; };
struct Node { std::string name; int parent = -1; Pose rest; };
struct Skin { std::vector<int> joints; std::vector<DirectX::XMFLOAT4X4> inverse_bind; };

enum class Path : std::uint8_t { Translation, Rotation, Scale };
enum class Blend : std::uint8_t { Linear, Step, Cubic };
struct Channel {
    int node = 0;
    Path path{};
    Blend blend{};
    std::uint32_t times = 0, values = 0, count = 0;   // into Model::keys; times may be shared between channels
};
struct Clip { std::string name; float duration = 0; std::vector<Channel> channels; };

struct Mesh {   // what differs between the levels of detail of one model
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Draw> draws;
    std::vector<Skin> skins;
    std::vector<Object> objects;
    std::vector<DirectX::XMFLOAT4X4> places;
    std::uint32_t palette_size = 0;
    std::size_t triangles() const;   // as drawn: a mesh in ten places counts ten times
    std::size_t points() const;   // vertices as the artist counts them: the card needs more, split at seams and hard edges
};

struct Model : Mesh {
    std::vector<Material> materials;
    std::vector<MapImage> images;
    std::vector<Node> nodes;    // parents before children
    std::vector<Clip> clips;    // ordered by name
    std::vector<float> keys;
    Box box;                    // at rest
    std::optional<float> ground;   // asset.extras.ground of a scene whose pieces are partly sunk into the earth: how high that lies
    float stands_on(const Box& what) const { return ground && *ground > what.lo.y && *ground < what.hi.y ? *ground : what.lo.y; }   // the ground under a thing of it
    bool meadow = false;           // asset.extras.meadow of a loose file: grass grows on the ground of the mode Render; a model of the list has it from its biome
    std::optional<Photo> photo;
    int bones() const;          // joints of every skin
    int start_clip() const;     // the first idle, else the first clip; -1 without clips
};

// Throws std::runtime_error with a plain message. stop() is polled between steps; a stopped load returns an empty model.
// pictures false: the maps are left out (a level of detail wears those of its model).
Model load_glb(const std::filesystem::path& file, const std::function<bool()>& stop = {}, bool pictures = true);
// The mesh of a level of detail bound to the bones and materials of its model, by their names. Throws when a bone is missing.
Mesh fit_level(Model&& level, const Model& model);
// Where the objects of a scene stand: kept while one of them is shown from a file of its own.
struct Stands {
    std::vector<Object> objects;
    std::vector<DirectX::XMFLOAT4X4> at;   // the node of each
    Box box;                               // of the whole scene
    std::optional<float> ground;
};
Stands stands_of(const Model& scene);
// The model of one object put where the scene has it, under the same number, beside the names and boxes of all others.
void stand_in(Model& model, const Stands& scene, int object);
// The object a ray meets first at rest, or -1. only >= 0: no other object counts.
int XM_CALLCONV hit(const Model& model, DirectX::FXMVECTOR from, DirectX::FXMVECTOR direction, int only = -1);

// World matrices of the nodes at a clip's time (clip -1: at rest), then the skinning palette as rows of 3x4 matrices.
void pose_nodes(const Model& model, int clip, float time, std::vector<DirectX::XMFLOAT4X4>& world);
void palette(const Model& model, const std::vector<DirectX::XMFLOAT4X4>& world, std::vector<DirectX::XMFLOAT3X4>& bones);
// The bounds of the skinned mesh in a pose (clip -1: at rest), along the axes of the turned model.
Box XM_CALLCONV pose_box(const Model& model, int clip, float time, DirectX::FXMMATRIX turn = DirectX::XMMatrixIdentity(), int only = -1);   // only: of one object

}  // namespace catalog
