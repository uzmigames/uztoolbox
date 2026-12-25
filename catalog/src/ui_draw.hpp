// Draws the interface (Dear ImGui) on the card, over the same seam as everything else. What it does is what the backends of Dear ImGui do (third_party/imgui, MIT License).
#pragma once
#include "gpu.hpp"

struct ImDrawData;
struct ImTextureData;

namespace catalog {

class UiDraw {   // of the ImGui context that is current when it is made
public:
    explicit UiDraw(gpu::Device& device);
    ~UiDraw();
    void draw(ImDrawData* data);   // into the target that is bound

private:
    void ready(const ImDrawData& data);
    void bring(ImTextureData& texture);
    void drop(ImTextureData& texture);
    gpu::Device& device_;
    gpu::Context& context_;
    gpu::Ref<gpu::Shader> corner_, colour_;
    gpu::Ref<gpu::Layout> layout_;
    gpu::Ref<gpu::Buffer> seen_, vertices_, indices_;
};

}  // namespace catalog
