#pragma once
// Reads an FBX back into the scene of fbx_scene.hpp through the pinned ufbx, a reader that shares no code with our
// writer, and compares two scenes. The writer's operation publishes a file only after this check.
#include "uzasset/fbx_scene.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::fbx {

// What the scene does not hold.
struct FileFacts {
    std::string creator;
    std::uint32_t version{};
    double unit_metres{};
    double fps{};
    std::vector<std::string> top_nodes;       // objects at the top, "name (kind)"
    std::map<std::string, std::size_t> edges;  // per object
    std::size_t animated_nodes{}, curves{};
    std::vector<double> key_times;             // seconds, when every curve has the same keys; otherwise empty
    bool keys_differ{};
    std::size_t keys_off_frames{};             // keys that lie between two frames: a clip sampled on its frames misses them
    std::vector<double> clip_starts;           // seconds, of each clip
    double bind_place_mm{}, bind_turn_deg{};   // the bind matrices against the rest pose of the same file
    double rest_scale{};                       // the largest distance of a bone's scale at rest from 1
    std::vector<std::string> warnings;
    std::vector<std::string> not_read;          // what the file has and the scene cannot hold, in words
};

struct File {
    // Named after its first mesh object; without a mesh the name is empty. Meshes stand in the world, their objects have no
    // place of their own. Normals always per corner; bones parents first, each branch to its end. The rest pose is where
    // the nodes stand without a clip: facts.bind_* says how far the weights were bound from there. A clip starts at 0.
    Scene scene;
    FileFacts facts;
};

// samples_per_frame > 1 reads the clip between its keys too: the clip then has that many times the frame rate.
// Any right-handed axes and unit. Throws std::invalid_argument for a file that ufbx refuses, for left-handed axes and for a
// mirrored object, whose polygons would turn inside out.
File read_fbx(std::string_view bytes, int samples_per_frame = 1);

struct Difference {
    std::vector<std::string> unequal;      // counts, names, order, connections
    std::map<std::string, double> largest;  // the largest distance of each kind, with its unit in the name
    std::size_t bones_moved{};              // bones that stand at another place in the list; their parents may be the same
    void at_least(const char* kind, double value);
};

// Meshes by the name of their object, bones by name, clips by their place in the list. With `clips_only` the meshes
// and the rest pose are left out.
Difference compare_scenes(const Scene& a, const Scene& b, bool clips_only = false);

// The largest distance in millimetres between the vertices of the skinned meshes of `body_a` moved by the clip of
// `a`, and those of `body_b` moved by the clip of `b`, over all their keys (linear blend). Vertex by vertex.
double compare_motion(const Scene& body_a, const Scene& a, const Scene& body_b, const Scene& b, std::size_t clip);

} // namespace uzasset::fbx
