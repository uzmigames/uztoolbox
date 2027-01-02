// A preview GLB on the CPU: geometry, skeleton, clips and decoded maps, ready for one upload to the card.
#pragma once
#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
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

enum class Texel { Color, Data, Normal, Height };   // sRGB picture, raw channels, two-channel tangent normal, one channel of 16 bits (read_height)

struct MapImage {
    Texel texel = Texel::Data;
    Picture picture;
};

struct Tiling {   // extras.tiling of a material: stone that repeats, laid over the piece in the place where it stands (tiling.hlsli)
    int colour = -1, normal = -1, orm = -1;   // into Model::images
    float repeat = 0, fine = 1;               // metres; the fine relief repeats after this part of them. 0: none
    float normal_strength = 0, fine_strength = 0;
};

struct Photo {   // asset.extras.photo: a scene that is lit and seen like a photograph in the mode Render (photo.hlsl); every other model is drawn as ever. The numbers of the light are those of Cycles
    std::array<float, 6> from{0, 1, 0, 0, 5, 10};   // the point that is looked at, metres; the way the eye lies from it, degrees; how far
    float sun_height = 20, sun_turn = -110;         // of the weather "sun", degrees; the turn is counted as the eye's
    float sunlight = 2.3f, warm = 1.5f;             // how strong, 1: 6.5 watts a square metre; how red it gets as it sinks
    float fill = .4f, sky = .8f, shown = .5f;       // a wide white sheet behind the visitor; how strong the sky is; how much of that the lens takes, as through a graduated filter
    float clouds = .7f, drift = 3.1f;               // how much of the sky they take; how far the wind has carried them
    float air = .0008f, dust = .3f;                 // what a metre of the damp air throws another way; what hangs high up in it
    float exposure = 1, lens = .005f, corners = .42f;   // of the picture; half the width of the lens, metres: what the eye does not rest on is soft; how dark the corners are
    bool operator==(const Photo&) const = default;
};

struct Film {   // asset.extras.photo.film: what light becomes in the picture, a cube of colours (four numbers of 16 bits each, red first) over the logarithm of the light
    int side = 0;    // 0: there is none, and the curve of photo.hlsl is taken
    float low = -10, span = 16;   // stops
    std::vector<std::uint16_t> cells;
};

struct Seen {   // a row of asset.extras.photo.views: from where the scene was photographed, or is worth looking at
    std::string name, picture;   // its photograph, a file in Model::pictures; empty: there is none
    std::string weather = "sun"; // or evening, overcast
    Photo photo;                 // that of the scene, with the numbers of this row laid over it; the point that is looked at is in focus
    float mm = 32.1f, stop = 8;  // of a frame 36 mm wide
};

struct Material {
    std::string name;
    DirectX::XMFLOAT4 color{1, 1, 1, 1};
    DirectX::XMFLOAT3 emissive{0, 0, 0};
    float metallic = 1, roughness = 1, cutoff = 0;   // cutoff 0: opaque
    bool two_sided = false;
    bool blended = false;   // alphaMode BLEND: laid over what is opaque by the alpha of its colour, without a shadow; the studio alone knows it, everything else leaves it out
    bool skin = false;   // its extras say {"skin": 1}: there is bare skin on it, where its colour is that of skin (skin.hlsli)
    bool fabric = false;     // {"fabric": 1}: cloth beside bare skin; in the studio it gets a light from round about of its own, FABRIC_FLOOR and FABRIC_SKY of shaders.hlsl
    bool all_skin = false;   // {"skin": 2}: all of it is skin, of any colour
    struct { int normal = -1; float repeats = 0, strength = 0; int parts = -1; float cavity = 0; } fine;   // {"fine": {"normal": texture, "repeats": times over the sheet, "strength": 0 to 1}}: the finest relief of skin, added to its normal map; "parts", "cavity": skin_parts of shaders.hlsl
    struct { int height = -1; float depth = 0, fewest = 8, most = 32, shade = 1; int channel = 0; bool cut = false; } relief;   // {"relief": {"height": texture, "depth": centimetres, "channel", "minSteps", "maxSteps", "selfShadow", "cutAtUvBorder"}}, the names of a .uzmat of UzEngine: how deep the surface goes in where the picture is dark (relief.hlsli)
    bool strand = false; std::array<float, 4> hair_look{1, 1, 1, .22f};   // {"hair": 2, "hairLook": [four numbers]}: the green of its ORM picture is the way from root to tip, the blue the number of the hair (hair_lamp_strand)
    bool hair = false;   // {"hair": 1}: strands, whose tangents run from root to tip (hair.hlsli)
    float eye = 0;       // {"eye": metres}: an eye whose pictures are seen from the front and so wide (eye.hlsli); 0: none
    float leaf = 0;      // {"leaf": 0 to 1}: thin, so much of the light goes through (leaf.hlsli)
    float earth = -1;    // {"earth": metres}: ground whose stones stand so high; its height lies in the red of the ORM (photo.hlsl). below 0: none
    float through_by = 1;   // {"through": [texture, times]}: so many times the colour in Material::through
    int base = -1, normal = -1, orm = -1, ao = -1, glow = -1, through = -1;   // into Model::images; through: the colour of the light that has gone through a leaf (photo.hlsl)
    Tiling tiling;
    float middle = 0;   // the light in the middle of its paint, for a hue on all of it (hues.hpp); 0: an eye, or what is laid over the rest
};

struct Box { DirectX::XMFLOAT3 lo{0, 0, 0}, hi{0, 0, 0}; };

struct Draw {
    std::uint32_t first_index = 0, index_count = 0, base_vertex = 0;
    int material = 0, node = 0, skin = -1;   // skin -1: the node's own transform is its only bone
    std::uint32_t bone_base = 0;             // into the palette
    std::uint32_t instances = 1, first_place = 0;   // the same mesh in many places of its node: one bone each, from Mesh::places
    bool placed = false;                     // its places are in Mesh::places
    int object = 0;                          // into Mesh::objects
    int sheet = -1;                          // into Mesh::sheets: cloth that moves
};

struct Capsule { int joint = 0; DirectX::XMFLOAT3 from{0, 0, 0}, to{0, 0, 0}; float radius = 0; };   // joint: into the skin of the draw; from, to: at rest, where the points are

struct Sheet {   // extras.cloth of a material (Pipeline/cloth/FORMAT.md): a coarse sheet that is simulated (cloth.hpp) and carries what is drawn. Metres, Y up
    int draw = -1;                           // into Mesh::draws
    std::vector<DirectX::XMFLOAT3> points;   // at rest
    std::vector<std::uint32_t> triangles;
    std::vector<std::array<std::uint16_t, 4>> joints;   // the pose of the clip, which the limits are counted from
    std::vector<DirectX::XMFLOAT4> weights;
    std::vector<float> max_distance, backstop_distance, backstop_radius;
    std::vector<std::array<std::uint32_t, 3>> bind;     // of each vertex of the draw: the points that carry it
    std::vector<DirectX::XMFLOAT3> bind_weight, bind_off;
    std::vector<Capsule> capsules;
    float mass = .45f, stretch = 1, shear = .6f, bend = .08f, damping = .02f, friction = .4f, thickness = .006f;
    int rate = 60, substeps = 4, iterations = 4;
    float teleport = 1.5f, drag = .5f;
    DirectX::XMFLOAT3 gravity{0, -9.81f, 0}, wind{0, 0, 0};
};

struct Object {   // what is chosen in a scene: a node with a mesh, or the node above meshes that stand in many places (a room and its stones)
    std::string name;
    Box box;      // at rest
    std::size_t triangles = 0;
    std::string state, note, time;   // of a part of a live assembly: the extras of its node
    std::string choice, label, picture;   // extras too: of the objects with the same "choice" (a saddle) one is worn at a time; its short name, and its picture as seen from the project
    std::vector<std::string> locks;       // the choices that this one brings itself while it is worn (a full skin with its own saddle): nothing of them is worn then
    bool by_default = false;
    std::size_t points = 0;          // as Mesh::points(), only in a file with a choice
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
    std::vector<Sheet> sheets;
    std::vector<char> unworn;        // for each draw: of a choice, and not the one that is worn; empty without a choice
    std::uint32_t palette_size = 0;
    bool worn(std::size_t draw) const { return draw >= unworn.size() || !unworn[draw]; }
    bool worn(const Draw& draw) const { return worn(static_cast<std::size_t>(&draw - draws.data())); }
    std::size_t triangles() const;   // as drawn: a mesh in ten places counts ten times, what is not worn does not count
    std::size_t points() const;   // vertices as the artist counts them: the card needs more, split at seams and hard edges
};

struct Model : Mesh {
    std::vector<Material> materials;
    std::vector<MapImage> images;
    std::vector<Node> nodes;    // parents before children
    std::vector<Clip> clips;    // ordered by name
    std::vector<float> keys;
    Box box;                    // at rest
    std::vector<DirectX::XMFLOAT3> outline;   // at rest, of what is worn: the points that are farthest out, all round and at every height
    std::optional<float> ground;   // asset.extras.ground of a scene whose pieces are partly sunk into the earth: how high that lies
    float stands_on(const Box& what) const { return ground && *ground > what.lo.y && *ground < what.hi.y ? *ground : what.lo.y; }   // the ground under a thing of it
    bool meadow = false;           // asset.extras.meadow of a loose file: grass grows on the ground of the mode Render; a model of the list has it from its biome
    std::optional<Photo> photo;
    Film film;                     // of the photo
    std::vector<Seen> views;       // of the photo: at least one
    std::string pictures;          // the folder of its photographs, seen from the project
    float room = 40;               // metres from the middle of the scene to where a visitor may go
    int bones() const;          // joints of all skins, each once
    int start_clip() const;     // the first idle, else the first clip; -1 without clips
};

// Throws std::runtime_error with a plain message. stop() is polled between steps; a stopped load returns an empty model.
// pictures false: the maps are left out (a level of detail wears those of its model).
Model load_glb(const std::filesystem::path& file, const std::function<bool()>& stop = {}, bool pictures = true);
// The mesh of a level of detail bound to the bones and materials of its model, by their names. Throws when a bone is missing.
Mesh fit_level(Model&& level, const Model& model);
// A piece out of a file of its own is worn by the body from now on: bound by the names of the bones, with its own weights and bind pose, so it goes along in every clip. What has no weights hangs on the
// first bone above it. Throws when a bone is missing, and then the body is as it was. Its box and all that is measured are those of before until measure().
void put_on(Model& body, Model&& piece, const std::string& name);
void measure(Model& model);   // what is counted and measured of a whole model, as load_glb leaves it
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
// The object a ray meets first at rest, or -1. only >= 0: no other object counts. far: how often `direction` it is away.
int XM_CALLCONV hit(const Model& model, DirectX::FXMVECTOR from, DirectX::FXMVECTOR direction, int only = -1, float* far = nullptr);
// The rows of a list of views, a JSON text: what a row does not say is as in `scene`. Throws like load_glb.
std::vector<Seen> views_of(const std::string& list, const Photo& scene);
// What a visitor of the scene walks on: the triangles of its flat, wide objects, three corners each; and how high it lies at a place, if anything does there.
std::vector<DirectX::XMFLOAT3> walked_on(const Model& scene);
std::optional<float> height_at(const std::vector<DirectX::XMFLOAT3>& corners, float x, float z);

void pose_local(const Model& model, int clip, float time, std::vector<Pose>& local);   // each node as it lies in its parent
// World matrices of the nodes at a clip's time (clip -1: at rest), then the skinning palette as rows of 3x4 matrices.
void pose_nodes(const Model& model, int clip, float time, std::vector<DirectX::XMFLOAT4X4>& world);
void palette(const Model& model, const std::vector<DirectX::XMFLOAT4X4>& world, std::vector<DirectX::XMFLOAT3X4>& bones);
using Worn = std::map<std::string, std::string>;        // {"saddle": "War"}; "" is none of them. What the file does not have counts as not chosen: then it is the one the file marks
std::string worn_of(const Mesh& mesh, const std::string& choice, const Worn& worn);
bool locked(const Mesh& mesh, const std::string& choice, const Worn& worn);   // by the worn one of another choice
std::vector<char> unworn_of(const Mesh& mesh, const Worn& worn = {});
// The bounds of the skinned mesh in a pose (clip -1: at rest), along the axes of the turned model; without what is not worn.
Box XM_CALLCONV pose_box(const Model& model, int clip, float time, DirectX::FXMMATRIX turn = DirectX::XMMatrixIdentity(), int only = -1);   // only: of one object

}  // namespace catalog
