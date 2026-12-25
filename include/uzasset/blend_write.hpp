#pragma once

#include "uzasset/fbx_scene.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace uzasset::blend {

struct Options {
    bool compress{true};  // gzip
    // The path of a picture of the document as the .blend shall name it: "//" and the way from the .blend, or absolute.
    std::function<std::string(const std::string&)> picture = [](const std::string& map) { return "//" + map; };
};

struct Written {
    std::string bytes;               // the .blend
    std::size_t plain_bytes{};       // before it was packed
    std::size_t images{}, keys{};
    std::vector<std::string> notes;  // what was rounded, named anew or cannot be said in a .blend
};

std::string rig_name(const fbx::Scene& scene);  // of the object that carries the skeleton

// The document as a .blend of the format of Blender 5: objects, meshes, layers, materials with their nodes, skeleton, weights
// and one action per clip. Throws std::invalid_argument for what Blender could not hold, such as a name that is too long.
Written write_blend(const fbx::Scene& scene, const Options& options = {});

} // namespace uzasset::blend
