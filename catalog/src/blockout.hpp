// A test ground of simple blocks: what is drawn, and where a body can stand and go.
#pragma once
#include "turns.hpp"

#include <cstdint>
#include <vector>

namespace catalog {

struct Block {   // its foot is at `at`; x and z are its middle
    enum class Kind { Box, Ramp, Post };   // Ramp: rises along its own +Z; Post: a round pillar
    Kind kind = Kind::Box;
    Vec3 at, size{1, 1, 1};
    float look = 0;
    Vec3 colour{.5f, .5f, .5f};
};

class Blockout {
public:
    struct Vertex { Vec3 place, normal, colour; };
    std::vector<Block> blocks;
    float edge = 60;                                       // the ground goes so far in every direction
    float ground(float x, float z, float from, Vec3* normal = nullptr) const;   // the highest place at or below `from`
    // A body as an upright post on its way: walks up what is not higher than `step`, slides along the rest.
    struct Moved { Vec3 at; bool blocked = false; };
    Moved move(Vec3 from, const Vec3& by, float radius, float height, float step) const;
    void mesh(std::vector<Vertex>& vertices, std::vector<std::uint32_t>& indices) const;   // of the blocks; the ground itself is not in it
};

}  // namespace catalog
