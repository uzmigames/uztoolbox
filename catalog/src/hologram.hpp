// A creature that is still being made, shown as light over a projector: hologram.hlsl draws it. What it is and why: Docs/analysis/atelier/ of Assets3D.
#pragma once
#include "gpu.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace catalog {

// What a GLB holds for it: metres, the feet at 0, Y up, looking to +Z. COLOR_0 (as in a picture, sRGB) gives it its colours. A mesh with the extra "strand": n is wool or hair: points,
// n after each other from root to tip.
struct HoloShape {
    struct Vertex { float at[3]; std::uint32_t colour; float normal[3]; float unused; };
    std::vector<Vertex> body, strands, points;   // strands: five to each; points: spread over all of it
    std::vector<std::uint32_t> indices;
    float high = 1;
    std::vector<std::array<float, 4>> feet;          // where it stands on the disc: x, z, how wide, how far over it
    static constexpr int kPerStrand = 5;
    static std::shared_ptr<const HoloShape> loose();   // no shape is known yet: sparks over the disc
};
std::shared_ptr<const HoloShape> read_hologram(const std::filesystem::path& file);   // by any thread; throws when it cannot be read

class Hologram {   // by the drawing thread
public:
    Hologram(gpu::Device& device, std::shared_ptr<const HoloShape> shape);
    ~Hologram();
    Hologram(const Hologram&) = delete;
    Hologram& operator=(const Hologram&) = delete;

    void change(std::shared_ptr<const HoloShape> shape);   // out of loose sparks it arrives; one form becomes the next under a plane of light that goes up
    void advance(float seconds);
    void seek(double to) { time_ = age_ = to; }
    double time() const { return time_; }
    void turn(float yaw, float pitch);   // by hand, radians
    void nearer(float by);               // 1: as it is
    gpu::View* draw(int width, int height);

    static constexpr double kArrival = 9;   // seconds until all of it is there

private:
    struct Inside;
    std::unique_ptr<Inside> in_;
    void begin();
    double time_ = 0, age_ = 0;   // how long it turns; how far it has arrived
    float yaw_ = 0, pitch_ = 0, zoom_ = 1;
};

}
