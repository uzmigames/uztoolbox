// A person of known height who stands beside the open model, so that its size can be read (owner, 2027-01-02). A picture of its own on clear ground that the window lays over that of the model:
// it is the same in every mode, and nothing of the model knows of it. The person always stands to the right of the model as it is seen now, as far away as its middle, and looks at the camera.
#pragma once
#include "renderer.hpp"

#include <filesystem>

namespace catalog {

class Person {
public:
    Person(Renderer& renderer, const std::filesystem::path& glb);   // throws what load_glb or the card says
    float height() const { return height_; }                        // metres
    DirectX::XMFLOAT3 beside(const Camera& camera, const Box& model) const;      // where the feet stand
    float room(const Camera& camera, const Box& model, float aspect) const;      // by how much the zoom has to be divided for all of the person to be seen; 1: it is
    gpu::View* draw(const Camera& camera, const Box& model, int width, int height);

private:
    Renderer* renderer_;
    gpu::Ref<gpu::Buffer> vertices_, indices_, block_;
    gpu::Ref<gpu::Layout> layout_;
    gpu::Ref<gpu::Shader> vs_, ps_;
    gpu::Ref<gpu::Texture> colour_, depth_, shown_;
    gpu::Ref<gpu::View> to_, deep_, seen_;
    unsigned count_ = 0;
    int width_ = 0, height_px_ = 0;
    float height_ = 1.8f, low_ = 0, half_ = .3f;   // half: how far it reaches to the side
    Camera drawn_camera_;
    Box drawn_box_;
};

}  // namespace catalog
