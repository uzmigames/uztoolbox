// Someone who opens everything and has no patience: for the falls that need one thing right after another, or while another is still being read.
#include "app.hpp"
#include "fall.hpp"

#include <algorithm>
#include <random>
#include <stdexcept>

namespace catalog {

Restless be_restless(App& app, int steps, unsigned seed, const std::function<void(int)>& before) {
    std::mt19937 chance(seed);
    const auto of = [&](std::size_t count) { return static_cast<int>(chance() % std::max<std::size_t>(count, 1)); };
    Restless out;
    auto& r = app.renderer();
    constexpr int width = 960, height = 600;
    const CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1, D3D11_BIND_RENDER_TARGET);
    Com<ID3D11Texture2D> screen;
    Com<ID3D11RenderTargetView> target;
    if (FAILED(r.device()->CreateTexture2D(&d, nullptr, &screen)) || FAILED(r.device()->CreateRenderTargetView(screen.Get(), nullptr, &target))) throw std::runtime_error("no memory for the picture");
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i, ++out.pictures) {
            app.poll();
            app.draw_frame(target.Get(), width, height, .05f);
        }
        out.most = std::max(out.most, r.video_memory());
    };
    for (int step = 0; step < steps; ++step) {
        if (before) before(step);
        const auto entries = arrange(app.library(), app.filter(), Order::Name);
        const auto* m = r.model();
        switch (of(20)) {
        case 0: case 1: case 2: case 3: case 4: case 5:
            if (!entries.empty()) {
                const auto& e = *entries[of(entries.size())];
                const auto& piece = e.models[of(e.models.size())].piece;
                const auto id = piece.empty() ? e.id : e.id + '/' + piece;   // the list may be another one after it
                app.show_area(e.area);
                app.open(id);
                ++out.opened;
            }
            break;
        case 6: app.show_tab(static_cast<Tab>(of(4))); break;
        case 7: app.show_tab(Tab::Render); if (app.photographed()) app.look_from(of(app.views().size())); break;
        case 8: app.show_tab(Tab::Screenshots); if (!app.shown().photographs.empty()) app.go_to(of(app.shown().photographs.size())); break;
        case 9: if (!app.shown().steps.empty()) { app.show_tab(Tab::Process); app.show_step(of(app.shown().steps.size())); } break;
        case 10: app.show_level(of(app.shown().lods.size() + 1)); break;
        case 11: case 12: if (app.in_scene()) app.show_object(of(m->objects.size() + 1) - 1); break;
        case 13: { constexpr const char* looks[] = {"High", "Low", "Painted", "Render"}; app.show_look(looks[of(4)]); break; }
        case 14: case 15: app.show_mode(static_cast<Mode>(of(5))); break;
        case 16: if (m && !m->clips.empty()) { app.view().clip = of(m->clips.size() + 1) - 1; app.view().time = 0; app.playing = of(2) != 0; } break;
        case 17: app.read_index(true); ++out.lists; break;
        case 18: app.show_area(kAreas[of(std::size(kAreas))]); break;
        default: if (app.area() == kAreas[1]) app.show_moves(of(2) != 0); else app.weather() = static_cast<Weather>(of(3)); break;
        }
        frames(of(4));
        if (of(3) == 0) {
            settle(app);
            if (!app.status().empty()) ++out.refused;
            frames(2);
        }
    }
    settle(app);
    frames(2);
    return out;
}

}  // namespace catalog
