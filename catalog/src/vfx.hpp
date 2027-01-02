// An effect of UzVFX that plays in our picture. UzVFX draws it, in a library of its own (uzvfx-live.dll) on a device of its own; we give it our picture and how far everything is, in textures that both devices see,
// and get the picture back with the effect in it. Why this way: Docs/analysis/uzvfx-catalog/01-live-effects.md of Assets3D. Nothing of it is loaded before the first effect is opened.
#pragma once
#include "gpu.hpp"

#include <DirectXMath.h>

#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

namespace catalog {

struct Camera;
struct Studio;

struct EffectView {   // what an effect has to know of a picture
    int width = 0, height = 0;
    DirectX::XMFLOAT3 eye{}, right{1, 0, 0}, up{0, 1, 0}, forward{0, 0, -1};
    float half_width = 1, half_height = 1;   // metres, without perspective
    float reach = 1;                         // metres that the depth goes from 0 to 1
    bool perspective = false;                // then the two halves are at a metre from the eye
    float floor = 0;                         // how high it lies
    float near_plane = 0, far_plane = 0;     // of a camera whose depth is not straight, metres; then `reach` says nothing
};

struct EffectLight {   // of a place without a studio: what an effect there is lit by
    DirectX::XMFLOAT3 key{}, to_key{0, 1, 0}, sky{}, ground{};
};

// What the library has read of a .uzvc. By any thread, and it may take a second: the first one also makes the device of the library. `card`: IRHIDevice::GetAdapterLuid().
// Throws when the library is not there or the effect cannot be read.
struct OpenedEffect;
std::shared_ptr<OpenedEffect> read_effect(const std::filesystem::path& root, const std::filesystem::path& file, std::uint64_t card);

class LiveEffect {   // by the drawing thread
public:
    LiveEffect(gpu::Device& device, std::shared_ptr<OpenedEffect> opened);
    ~LiveEffect();
    LiveEffect(const LiveEffect&) = delete;
    LiveEffect& operator=(const LiveEffect&) = delete;

    double seconds() const;          // of all of it
    double loop() const;             // 0: it has none
    double time() const;
    void seek(double to);
    void advance(double by);         // when it is playing
    DirectX::XMFLOAT3 low() const, high() const;   // the space it takes

    // The picture with the effect in it. `picture`: resolved, of the model that it plays on. `depth`: with 4 samples, readable.
    gpu::View* over(gpu::View* picture, gpu::View* depth, const EffectView& view);
    // The effect alone, on the stage of the window of UzVFX and drawn by it: the same picture. `half_width` and `half_height` of `view` are at a metre from the eye.
    gpu::View* alone(const EffectView& view);
    // In front of the film of a cinematic studio: the light of the picture, the effect and the glow together, seen once. Without a picture the effect stands alone in that studio. `studio` lights its smoke and its stones.
    gpu::View* filmed(gpu::View* picture, gpu::View* depth, const EffectView& view, const Studio& studio);
    // In the light of a place, before its film: the same light with the effect in it. No floor but what is in the depth.
    gpu::View* within(gpu::View* light, gpu::View* depth, const EffectView& view, const EffectLight& by);
    const gpu::Ref<gpu::Texture>& drawn() const;   // that picture, for who reads it back
    double card_ms() const;          // of UzVFX for one of the last pictures; 0 for the first few
    std::uint64_t pictures() const;  // drawn so far
    double wait_ms() const;          // that this thread stood still for it
    void count() { counted_.emplace_back(card_ms(), wait_ms()); }   // for a measure of many pictures
    std::pair<double, double> usual_ms() const;                     // of those that were counted: the middle one of the card, and of the wait
    void look_from(Camera& camera) const;                           // as the window of UzVFX shows it first

    bool playing = true, again = true;   // again: from the start when it has ended
    float speed = 1, glow = 1;
    DirectX::XMFLOAT3 at{0, 0, 0};       // where it stands
    float turn = 0;                      // about the upright, radians from +Z to +X: only `within` looks at it
    bool lamps = true;                   // its light falls on what is there

private:
    struct Inside;
    gpu::View* finish(bool done, double since);
    std::unique_ptr<Inside> in_;
    std::vector<std::pair<double, double>> counted_;
};

// The folder that has the library: beside the program (vfx/), or where UzVFX builds it. Empty: there is none.
std::filesystem::path effect_library(const std::filesystem::path& root);

}  // namespace catalog
