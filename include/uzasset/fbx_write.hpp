#pragma once
// Binary FBX 7.4 writer, our own, without the Autodesk SDK: meshes, material slots with the names of their maps, a
// skeleton with weights and a bind pose, and clips with one key per frame. The same scene gives the same bytes.
// The file is Y-up with the front toward +Z, as game engines expect it. Points keep the Z-up numbers of the scene and
// the objects at the top carry a turn of -90 degrees about X.
#include "uzasset/fbx_scene.hpp"

#include <cstddef>
#include <string>

namespace uzasset::fbx {

struct WriteOptions {
    bool metres{};  // the numbers in metres (UnitScaleFactor 100); otherwise centimetres, the unit of Unreal
    bool levels{};  // the meshes are the levels of detail of one object, the first the finest: under a group with the name of the scene
};

// Every mesh of the scene; with weights also the skeleton, its bind pose and the clusters. No clips. A map with a folder
// is refused: see keep_for_fbx.
std::string write_mesh_file(const Scene& scene, const WriteOptions& options = {});

// The skeleton alone with one clip, a key on every frame for the place, turn and scale of every bone.
std::string write_clip_file(const Scene& scene, std::size_t clip, const WriteOptions& options = {});

// What an FBX takes of a scene: the bones that deform, hold a weight or carry such a bone, and the maps by their file name
// alone. Attributes, properties, markers, the ORM map and the lengths of the bones have no place in the file.
// `trim`: a worn piece, only the bones that hold a weight in one of its meshes and their parents, whatever deforms.
void keep_for_fbx(Scene& scene, bool trim = false);

// Turns the bone "root" (without a parent) at rest to the axes of the world. No bone or vertex moves, at rest or in a
// clip. Unreal expects a root like this. A scene without such a bone is left as it is.
void straighten_root(Scene& scene);

// MikkTSpace tangents for every mesh with a UV layer and normals, on the first UV layer. Only triangles and quads:
// throws std::invalid_argument on a larger polygon or a mesh without a UV layer or normals.
void add_tangents(Scene& scene);

} // namespace uzasset::fbx
