#pragma once
// A scene as the FBX writer takes it and the FBX reader gives it back: meshes with their polygons, corner data,
// material slots and weights, one skeleton at rest, and clips.
// Metres, right-handed, +Z up, the front toward -Y (the frame of the rig kernel). Matrices are row-major and act on
// column vectors, p' = M * [p, 1], as in rig.hpp. UVs have V from the bottom.
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::fbx {

using Mat4 = std::array<double, 16>;
using Double2 = std::array<double, 2>;
using Double3 = std::array<double, 3>;
using Double4 = std::array<double, 4>;

struct Material {
    std::string name;
    Double3 base_color{0.8, 0.8, 0.8};  // written as the diffuse colour, unchanged
    Double3 emissive_color{1, 1, 1};
    double emissive_factor{0};
    double roughness{0.5};
    double metallic{0};
    // The pictures, relative to the folder of the document, with "/"; empty: none. ORM: occlusion, roughness, metallic.
    std::string base_color_map, emissive_map, normal_map, orm_map;
    std::optional<double> alpha_cutoff;  // the alpha of the base colour cuts below this; none: opaque
    bool two_sided{};
};

struct UvLayer {
    std::string name;
    std::vector<Double2> values;  // per corner
};

struct ColorLayer {
    std::string name;
    std::vector<Double4> values;  // per corner, RGBA, written unchanged
};

struct SkinWeight {
    std::uint32_t bone{};
    double weight{};
};

struct Skin {
    std::vector<std::uint32_t> offsets;  // per vertex, one more at the end
    std::vector<SkinWeight> weights;
};

// One number for each vertex or polygon: which material, which part, stiff or not.
struct Attribute {
    enum class Domain { vertex, face };
    enum class Kind { whole, flag, real };  // stored as i32, u8 (0 or 1), f64
    std::string name;
    Domain domain{Domain::face};
    Kind kind{Kind::whole};
    std::vector<double> values;
};

// Another shape of the same mesh: how far each vertex goes.
struct Morph {
    std::string name;
    std::vector<Double3> offsets;
};

struct Mesh {
    std::string name;  // the mesh data
    std::string node;  // the object that carries it
    std::vector<Double3> positions;
    std::vector<std::uint32_t> face_offsets;  // per polygon its first corner, one more at the end
    std::vector<std::uint32_t> corners;       // the vertex of each corner
    // Normals: per corner, or per vertex, or none.
    std::vector<Double3> corner_normals, vertex_normals;
    std::vector<Double4> corner_tangents;  // per corner, w = the side of the bitangent; empty: none
    std::vector<UvLayer> uv_layers;
    std::vector<ColorLayer> color_layers;
    std::vector<std::uint32_t> materials;       // slots, indices into Scene::materials
    std::vector<std::uint32_t> face_materials;  // the slot of each polygon; empty: the first
    std::vector<std::uint8_t> face_smooth;      // empty: the file says nothing about smoothing
    std::optional<Skin> skin;
    std::vector<Attribute> attributes;
    std::map<std::string, std::string> properties;  // texts by name, such as the names of the parts
    std::vector<Morph> morphs;

    std::size_t face_count() const { return face_offsets.empty() ? 0 : face_offsets.size() - 1; }
};

struct Bone {
    std::string name;
    int parent{-1};  // an earlier bone, -1 for a root
    Mat4 rest{};     // bone to world at rest, rotation and translation only
    bool deform{true};  // false: a root, a socket or a helper; an FBX leaves it out unless a deforming bone hangs from it
    double length{};    // metres, along its Y axis; 0: not said
};

struct Marker {
    std::string name;
    std::uint32_t frame{};
};

// One value per key and bone: key * bones + bone. A key lies on every frame, 0 to frames.
struct Clip {
    std::string name;
    double fps{30};
    std::uint32_t frames{};
    std::vector<Double3> translation;  // relative to the parent bone, metres
    std::vector<Double4> rotation;     // relative to the parent bone, quaternion x, y, z, w
    std::vector<Double3> scale;        // empty: 1
    std::vector<Marker> markers;       // steps, hits
};

struct Scene {
    std::string name;
    std::vector<Material> materials;
    std::vector<Mesh> meshes;
    std::vector<Bone> bones;
    std::vector<Clip> clips;
};

// The document uzasset.source/2 (3 when a mesh has morphs) in one file (.uzsource): the 8 bytes "UZSOURCE", the length of the JSON as a little-endian
// 64-bit number, the JSON (UTF-8), then one block of arrays. In the JSON an array is
// {"type": "f32" | "f64" | "i32" | "u32" | "u8", "offset": bytes into the block, "count": numbers}.
// Keys: schema, units "metres", frame "z_up", name, materials, bones [{name, parent}], rest (array, 16 per bone),
// meshes, clips; see docs/source-document.md. Version 1 is read too; written is always version 2.
// Throws std::invalid_argument on an unknown key, a missing or misshapen array, an index out of range, a value that is
// not finite or a bone before its parent; std::runtime_error when the file cannot be read.
// A rest matrix that is a rotation only up to the rounding of 32-bit numbers is made one.
Scene load_scene(const std::filesystem::path& path);
Scene parse_scene(std::string_view bytes);
std::string serialize_scene(const Scene& scene);  // f64 arrays; parse_scene gives the same scene back

// Everything the loader refuses, for a scene made in memory.
void validate_scene(const Scene& scene);

Mat4 multiply(const Mat4& a, const Mat4& b);
Mat4 inverse_rigid(const Mat4& m);  // rotation and translation only
Mat4 nearest_rotation(Mat4 m);      // for a matrix that is a rotation up to rounding; the translation stays
Mat4 compose(const Double3& translation, const Double4& rotation, const Double3& scale);

} // namespace uzasset::fbx
