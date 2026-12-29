// The hologram in the middle of the window, where a creature has no model yet.
#include "app.hpp"
#include "hologram.hpp"
#include "recorder.hpp"
#include "ui_draw.hpp"

#include <chrono>
#include <stdexcept>
#include <thread>

namespace catalog {

void App::show_hologram(const std::filesystem::path& file) { hologram_ = std::make_unique<Hologram>(*renderer_.device(), read_hologram(file)); }
void App::seek_hologram(double to) { if (hologram_) hologram_->seek(to); }

void App::hologram_view(ImVec2 at, ImVec2 size) {
    ImGui::InvisibleButton("hologram", size, ImGuiButtonFlags_MouseButtonLeft);
    const auto& io = ImGui::GetIO();
    if (ImGui::IsItemActive()) hologram_->turn(io.MouseDelta.x * .008f, io.MouseDelta.y * .005f);
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) hologram_->nearer(io.MouseWheel > 0 ? 1.12f : 1 / 1.12f);
    hologram_->advance(std::min(passed_, .1f));   // what took long to come does not jump
    const Tempo::In part(tempo_, Tempo::Model);
    auto* seen = hologram_->draw(static_cast<int>(size.x), static_cast<int>(size.y));
    ImGui::GetWindowDrawList()->AddImage(texture_of_frame(seen), at, {at.x + size.x, at.y + size.y});
}

void film_of_hologram(App& app, const std::filesystem::path& file, int width, int height, double seconds) {
    auto& device = *app.renderer().device();
    const auto screen = device.texture({.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .usage = gpu::Usage::RenderTarget | gpu::Usage::ShaderResource});
    const auto target = device.view(screen.get(), gpu::Usage::RenderTarget);
    picture_of(app, width, height);   // everything of the interface is there
    app.seek_hologram(0);
    Recorder film(device, file, width, height);
    const auto waits = [&](auto done) {
        const auto from = std::chrono::steady_clock::now();
        while (!done()) {
            if (!film.error().empty() || std::chrono::steady_clock::now() - from > std::chrono::seconds(30)) throw std::runtime_error("the film: " + (film.error().empty() ? "it does not go on" : film.error()));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    const int all = static_cast<int>(seconds * Recorder::kRate);
    for (int i = 0; i < all; ++i) {
        app.draw_frame(target.get(), width, height, i ? 1.f / Recorder::kRate : 0.f);
        do {
            waits([&] { return film.room(); });
            film.picture(screen.get(), i / static_cast<double>(Recorder::kRate));
            device.context().flush();   // no window is shown here that would send the copy to the card
            if (!film.begun()) std::this_thread::sleep_for(std::chrono::milliseconds(5));   // the encoder still starts
        } while (!film.begun() && film.error().empty());
    }
    film.stop(seconds);
    waits([&] { film.poll(); return film.ended(); });
    if (!film.error().empty()) throw std::runtime_error("the film: " + film.error());
}

}
