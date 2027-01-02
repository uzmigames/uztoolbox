// The picture of the player animations: a skinned body on a test ground, by day or on a dark stage. It shares the device of the studio and nothing else.
#pragma once
#include "blockout.hpp"
#include "figure.hpp"
#include "hues.hpp"
#include "motion.hpp"
#include "play.hpp"
#include "renderer.hpp"
#include "vfx.hpp"

#include <array>
#include <map>
#include <string>

namespace catalog {

class Arena {
public:
    explicit Arena(Renderer& renderer);
    void set_body(const Skeleton& skeleton, const BodyMesh& body, const std::map<std::string, Picture>& maps);
    void show_body(const std::vector<std::uint32_t>& indices);   // only these triangles of it: the rest is under armour
    void set_world(const Blockout& world);
    void set_figure(const std::string& name, const FigureMesh& mesh, std::size_t bones);   // throws what the card says
    void wear(const std::string& name, const std::map<std::string, std::string>& worn);   // "saddle" -> "Pack"; what the figure does not have stays with its own
    void paint(const std::string& name, const std::map<std::string, std::array<int, 3>>& coat, std::vector<Texture> maps);   // by material: which of `maps` are its colour, normal and orm, -1 as in the file; the maps before are let go
    void dye(const std::string& name, const std::vector<Dyeing>& parts);   // by part of the figure, empty: as painted; throws when a mask cannot be read
    const std::vector<FigureMesh::Part>* parts(const std::string& name) const { const auto at = figures_.find(name); return at == figures_.end() ? nullptr : &at->second.parts; }
    void take_figures(Arena& other) { figures_ = std::move(other.figures_); part_ = other.part_; for (auto& f : figures_) dress(f.second); }   // after set_body: a part without maps shows those of the body, and the old ones are gone
    struct Shown { std::string name; const std::vector<Matrix34>* bones = nullptr; bool held = false; };
    struct Shot { Eye eye; Vec3 focus; bool stage = false; bool body = true; std::vector<Shown> figures; std::vector<LiveEffect*> effects; };   // focus: where the body stands, for its shadows
    gpu::View* draw(const Shot& shot, const std::vector<Matrix34>& bones, int width, int height);
    gpu::Texture* drawn() const { return shown_.texture; }

private:
    struct Target { gpu::Ref<gpu::Texture> texture; gpu::Ref<gpu::View> rtv; gpu::Ref<gpu::View> srv; };
    Target target(int width, int height, gpu::Format format, int samples);
    void resize(int width, int height);
    Renderer* renderer_;
    gpu::Ref<gpu::Shader> vs_world_, vs_world_shadow_, vs_body_, vs_body_shadow_, vs_all_;
    gpu::Ref<gpu::Shader> ps_world_, ps_body_, ps_behind_, ps_near_, ps_show_;
    gpu::Ref<gpu::Shader> vs_figure_shadow_, ps_figure_shadow_, ps_figure_;
    struct OnCard {
        gpu::Ref<gpu::Buffer> vertices, indices, bones;
        gpu::Ref<gpu::View> bones_view;
        std::vector<Texture> maps;
        std::vector<FigureMesh::Part> parts;
        std::map<std::string, std::string> worn;
        std::map<std::string, std::array<int, 3>> coat;
        std::vector<Texture> coat_maps;
        struct Drawn { std::size_t part = 0; gpu::View* maps[3] = {}; gpu::View* glow = nullptr; };
        std::vector<Drawn> drawn;              // what is worn, with its maps
        std::vector<Dyed> dyed;                // by part, or empty
    };
    void dress(OnCard& card);
    std::map<std::string, OnCard> figures_;
    gpu::Ref<gpu::Buffer> part_;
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
