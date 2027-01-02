// An effect of the tab VFX, played: alone, on the stage of UzVFX, seen from anywhere. A loop goes on without an end; what happens once comes again after a pause. Its pictures stay in the tab "process".
// And the effect that belongs to a model (Docs/vfx.json of its folder), played on it.
#include "app.hpp"
#include "icons.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"
#include "vfx.hpp"

#include <algorithm>
#include <cmath>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {
constexpr float kPause = .8f;   // seconds between two times of what happens once
}

bool App::in_effect() const { return effect_ && tab_ == Tab::Model && in_area() && !in_moves(); }

void App::open_effect(const std::string& file, bool keep) {
    const double at = keep && effect_ ? effect_->time() : 0;
    const Camera seen = view_.camera;
    close_effect();
    if (file.empty()) return;
    opening_ = true;
    status_ = "loading...";
    loads_->post([this, request = load_.load(), keep, at, seen, from = root_ / wide(file), card = renderer_.device()->rhi().GetAdapterLuid()]() -> Worker::Apply {   // its pictures are shown until it is there
        if (load_ != request) return {};
        try {
            auto opened = read_effect(root_, from, card);
            if (load_ != request) return {};   // another one was asked for
            return [this, request, keep, at, seen, opened] {
                if (load_ != request) return;
                opening_ = false;
                status_.clear();
                effect_ = std::make_unique<LiveEffect>(*renderer_.device(), opened);
                effect_->again = false;   // the pause is ours
                fall::note("an effect of %.2f seconds", effect_->seconds());
                if (keep) {
                    effect_->seek(std::min(at, effect_->seconds()));
                    view_.camera = seen;
                }
                else {
                    effect_->look_from(view_.camera);
                    playing = window_ != nullptr;
                }
                rest_ = 0;
                view_.mode = Mode::Textured;   // until the light of the effects is passed (vfx-light-2): Mode::Cinematic
                view_.only = -1;
                model_changed_ = true;
                wake();
            };
        } catch (const std::exception& e) {
            return [this, request, why = std::string(e.what())] {
                if (load_ == request) no_effect(why);
            };
        }
    });
}

void App::no_effect(const std::string& why) {   // its pictures are shown, and why it does not move
    fall::note("%s", why.c_str());
    close_effect();
    opening_ = false;
    tab_ = Tab::Process;
    status_ = "This effect does not play yet: " + why;
    wake();
}

void App::close_effect() {
    if (!effect_) return;   // the picture of the last model stays until the next one is there
    renderer_.effect = nullptr;
    effect_.reset();
    view_.camera = {};   // a model is not seen through the lens of the stage
    drawn_ = nullptr;
    model_changed_ = true;
}

// ---- on the open model

bool App::can_carry() const {
    return !shown_.effects.empty() && renderer_.model() && tab_ == Tab::Model && in_area() && !in_moves() && !in_hologram() && !aside_.on && !in_scene() && view_.only < 0
        && (mode() == Mode::Textured || mode() == Mode::Cinematic);
}

void App::drop_carried() {
    ++carried_load_;
    carried_.live.reset();
    carried_.of = {};
}

void App::carry() {
    if (shown_.effects.empty() || !carried_.on || !renderer_.model()) return drop_carried();
    const auto& wanted = shown_.effects.front();
    if (carried_.of == wanted) return;   // it plays, or is being read, or cannot be read
    drop_carried();
    carried_.of = wanted;
    loads_->post([this, request = carried_load_.load(), wanted, card = renderer_.device()->rhi().GetAdapterLuid()]() -> Worker::Apply {
        if (carried_load_ != request) return {};
        try {
            auto opened = read_effect(root_, root_ / wide(wanted.file), card);
            if (carried_load_ != request) return {};
            return [this, request, wanted, opened] {
                if (carried_load_ != request) return;
                carried_.live = std::make_unique<LiveEffect>(*renderer_.device(), opened);
                carried_.live->at = {wanted.at[0], wanted.at[1], wanted.at[2]};
                carried_.live->seek(std::clamp(carried_.start, 0., carried_.live->seconds()));
                fall::note("plays on the model: %s", wanted.file.c_str());
                wake();
            };
        } catch (const std::exception& e) {
            return [this, request, why = std::string(e.what())] {
                if (carried_load_ != request) return;
                fall::note("%s", why.c_str());
                status_ = "The effect of this model does not play: " + why;
                wake();
            };
        }
    });
}

void App::show_effects(bool on) {
    if (on == carried_.on) return;
    carried_.on = on;
    carry();
    keep();
    wake();
}

// ---- by itself

void App::seek_effect(double to) {
    if (!effect_) {
        carried_.start = to;
        if (carried_.live) carried_.live->seek(std::clamp(to, 0., carried_.live->seconds()));
        wake();
        return;
    }
    effect_->seek(std::clamp(to, 0., effect_->seconds()));
    rest_ = 0;
    model_changed_ = true;
    wake();
}

void App::move_effect(float seconds) {
    if (effect_->loop() <= 0 && effect_->time() >= effect_->seconds() - 1e-3) {
        if ((rest_ += seconds) >= kPause) seek_effect(0);
        return;
    }
    effect_->playing = true;
    effect_->speed = speed;
    effect_->advance(seconds);
    model_changed_ = true;
}

void App::effect_view(ImVec2 at, ImVec2 size) {
    ImGui::InvisibleButton("effect", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    hold_camera(size);
    const int w = static_cast<int>(size.x), h = static_cast<int>(size.y);
    if (model_changed_ || !(view_ == drawn_view_) || w != drawn_width_ || h != drawn_height_ || !drawn_) {
        const Tempo::In part(tempo_, Tempo::Model);
        renderer_.effect = effect_.get();
        try {
            drawn_ = renderer_.draw(view_, w, h, 1);
        } catch (const std::runtime_error& e) {
            no_effect(std::string(e.what()));
            return;
        }
        renderer_.effect = nullptr;
        drawn_view_ = view_;
        drawn_width_ = w;
        drawn_height_ = h;
        drawn_scale_ = 1;
        model_changed_ = false;
    }
    GetWindowDrawList()->AddImage(texture_of_frame(drawn_), at, {at.x + w, at.y + h});
    char text[64];
    if (!animating() || pace_ <= 0 || effect_->card_ms() <= 0) return;   // a number that is not known is not shown
    std::snprintf(text, sizeof text, "%ld fps \xc2\xb7 %.2f ms", std::lround(pace_), effect_->card_ms());
    counted_ = {text};   // written at the foot of the window
}

void App::effect_bar(ImVec2 at, float width, float height) {
    const BarStyle style;
    column("effect time", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY(std::ceil((height - ImGui::GetFrameHeight()) / 2));
    if (icon_button(playing ? Choice{Icon::Pause, "pause"} : Choice{Icon::Play, "play"})) playing = !playing;
    ImGui::SameLine(0, px(12));
    icon_mark({Icon::Speed, "speed of the effect"});
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(84));
    ImGui::SliderFloat("##speed", &speed, .05f, 2, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    ImGui::SameLine();
    const float after = ImGui::GetCursorPosX() + ImGui::CalcTextSize("0.00x").x + px(12);
    ImGui::Text("%.2fx", speed);
    ImGui::SameLine(after);
    const float length = static_cast<float>(effect_->loop() > 0 ? effect_->loop() : effect_->seconds());
    float time = std::min(static_cast<float>(effect_->time()), length);
    char clock[48];
    std::snprintf(clock, sizeof clock, "%.2f / %.2f s", time, length);
    ImGui::SetNextItemWidth(std::max(px(60), ImGui::GetContentRegionAvail().x - px(108)));
    if (ImGui::SliderFloat("##time", &time, 0, length, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
        playing = false;
        seek_effect(time);
    }
    ImGui::SameLine();
    ImGui::SetCursorPosX(width - px(8) - ImGui::CalcTextSize(clock).x);
    ImGui::TextDisabled("%s", clock);
    GetWindowDrawList()->AddLine(at, {at.x + width, at.y}, kLine);
    ImGui::End();
}

}  // namespace catalog
