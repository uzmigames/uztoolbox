// The picture of the player animations: a skinned body on a test ground, by day or on a dark stage. It shares the device of the studio and nothing else.
#pragma once
#include "blockout.hpp"
#include "motion.hpp"
#include "play.hpp"
#include "renderer.hpp"

#include <map>
#include <string>

namespace catalog {

class Arena {
public:
    explicit Arena(Renderer& renderer);
    void set_body(const Skeleton& skeleton, const BodyMesh& body, const std::map<std::string, Picture>& maps);
    void set_world(const Blockout& world);
    struct Shot { Eye eye; Vec3 focus; bool stage = false; bool body = true; };   // focus: where the body stands, for its shadows
    gpu::View* draw(const Shot& shot, const std::vector<Matrix34>& bones, int width, int height);
    gpu::Texture* drawn() const { return shown_.texture; }

private:
    struct Target { gpu::Ref<gpu::Texture> texture; gpu::Ref<gpu::View> rtv; gpu::Ref<gpu::View> srv; };
    Target target(int width, int height, gpu::Format format, int samples);
    void resize(int width, int height);
    Renderer* renderer_;
    gpu::Ref<gpu::Shader> vs_world_, vs_world_shadow_, vs_body_, vs_body_shadow_, vs_all_;
    gpu::Ref<gpu::Shader> ps_world_, ps_body_, ps_behind_, ps_near_, ps_show_;
    gpu::Ref<gpu::Layout> world_layout_, body_layout_;
    gpu::Ref<gpu::Buffer> frame_, bones_, body_vertices_, body_indices_, world_vertices_, world_indices_;
    gpu::Ref<gpu::View> bones_view_, shadow_view_, depth_view_;
    gpu::Ref<gpu::Texture> shadow_, depth_;
    gpu::Ref<gpu::View> shadow_to_[2], depth_to_;
    Target light_, resolved_, near_, shown_;
    Texture colour_, normal_, orm_;
    unsigned body_count_ = 0, world_count_ = 0;
    int width_ = 0, height_ = 0;
    float edge_ = 60;
};

// Where a place is seen in the picture, in pixels; false: behind the eye.
bool seen_at(const Eye& eye, const Vec3& place, float width, float height, float& x, float& y);

}  // namespace catalog
