// What a renderer keeps for a model of very many triangles in a portrait (renderer_dots.cpp).
#pragma once
#include "coarse.hpp"
#include "gpu.hpp"

#include <thread>

namespace catalog {

struct Dots {
    // made beside the drawing, once for each mesh; until it is there the whole vertices do its work
    struct Level { Coarse mesh; gpu::Ref<gpu::Buffer> places, corners; };
    gpu::Ref<gpu::Buffer> places;   // of every vertex its place alone, a fifth of what the card has to read for a shadow
    Level levels[3];                // cells as large as a texel of a shadow map round the whole model, a half and a quarter of it
    std::atomic<int> ready{0};      // 1 the places, 2 to 4 the levels
    std::atomic<bool> done{false}, stop{false};
    std::thread work;

    gpu::Ref<gpu::Buffer> block;    // of dots.hlsl
    gpu::Ref<gpu::Texture> texture;
    gpu::Ref<gpu::View> rtv, srv;
    int width = 0, height = 0;

    ~Dots() {
        stop = true;
        if (work.joinable()) work.join();
    }
};

}  // namespace catalog
