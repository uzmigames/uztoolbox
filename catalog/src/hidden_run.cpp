#include "hidden_run.hpp"
#include "cloth.hpp"
#include "vfx.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <stdexcept>

namespace catalog {

HiddenRun::HiddenRun(App& app, double seconds, bool tour, std::string clip, std::vector<float> eye, Filming film)
    : app_(app), seconds_(seconds), tour_(tour), clip_(std::move(clip)), eye_(std::move(eye)), film_(std::move(film)), films_(!film_.file.empty()) {
    if (tour_) names_.insert(names_.end(), {"sign", "list", "models", "steps"});   // and with a sign that turns; then also the list read again, another model, the pictures of another step, every two seconds
    if (aside) {
        names_ = {"playing", "aside", "back"};
        app_.allow_aside(true);
    }
    if (films_) {
        names_ = {"playing", "filming"};
        seconds_ = std::max(seconds_, (film_.seconds + 1) * 2);
        if (film_.upscale >= 0) app_.set_upscale(film_.upscale);
    }
}

void HiddenRun::begin_phase(const std::string& kind) {
    app_.playing = kind != "idle" && kind != "sign" && kind != "list";
    unseen_ = kind == "minimised";
    if ((tour_ || aside) && phase_ < 3) app_.pretend({});
    if (kind == "aside") app_.pretend({{"", "high", "the high is generated from its picture", {"Shoulder-Plate"}, 850, static_cast<double>(std::time(nullptr)) - 100, false, {}}});
    if (films_ && kind == "playing") yaw_ = app_.view().camera.yaw;
    if (kind == "filming") {
        app_.start_film(film_.file, film_.seconds);
        if (!app_.film_busy()) throw std::runtime_error("only a model in the cinematic light is filmed (--mode cinematic): " + app_.open_id() + " is in " + kModes[static_cast<int>(app_.view().mode)] + (app_.renderer().model() ? "" : ", without a model") + (app_.in_process() ? ", its steps are shown" : "") + (app_.in_area() ? "" : ", in another area"));
    }
    if (kind == "sign") app_.pretend({{app_.open_id(), "", "a sign that is measured", {}, 0, static_cast<double>(std::time(nullptr)), false, {}}});
    stops_.clear();
    stop_ = 0;
    stop_at_ = 0;
    for (const auto& e : app_.library().entries)
        for (const auto& m : e.models) {
            const auto id = m.piece.empty() ? e.id : e.id + '/' + m.piece;
            if (kind == "models" && !m.glb.empty() && m.variant.empty()) stops_.emplace_back(id, -1);
            if (kind != "steps" || !m.variant.empty() || e.scenery) continue;
            for (std::size_t i = 0; i < m.steps.size(); ++i) if (m.steps[i].pictures.size() > 1) stops_.emplace_back(id, static_cast<int>(i));
        }
    app_.tempo().begin();
}

void HiddenRun::go_on(double now) {   // what a phase does every two seconds
    const std::string kind = names_[phase_];
    if (now < stop_at_ || (kind != "list" && stops_.empty())) return;
    stop_at_ = now + 2;
    if (kind == "list") return app_.read_index(true);
    const auto& [id, step] = stops_[stop_++ * 7 % stops_.size()];   // not all of one creature
    if (app_.open_id() != id) app_.open(id);
    app_.show_tab(step < 0 ? Tab::Model : Tab::Process);
    if (step >= 0) app_.show_step(step);
}

bool HiddenRun::turn(std::uint64_t pictures) {
    if (!born_) {
        if (!model_ready && app_.settled() && (!app_.wants_frame() || app_.animating())) model_ready = process_age();
        if (!model_ready || !app_.settled() || app_.helping()) return true;
        born_ = std::chrono::steady_clock::now();
        measured_from = process_age();
        cpu_ = process_seconds();
        phase_pictures_ = pictures;
        if (!clip_.empty()) {
            const auto* m = app_.renderer().model();
            const int count = m ? static_cast<int>(m->clips.size()) : 0;
            int clip = 0;
            while (clip < count && m->clips[clip].name != clip_) ++clip;
            if (clip == count) throw std::runtime_error("no clip called " + clip_);
            app_.view().clip = clip;
            app_.view().time = 0;
        }
        if (!eye_.empty()) stand_at(app_.view().camera, eye_);
        begin_phase(names_[0]);
    } else {
        const double now = since_born();
        if (now >= seconds_ / names_.size() * (phase_ + 1)) {
            const auto* cloth = app_.renderer().cloth();
            phases.push_back({{"phase", names_[phase_]}, {"seconds", now - phase_start_}, {"frames", pictures - phase_pictures_},
                              {"cpu_percent_of_one_core", (process_seconds() - cpu_) / (now - phase_start_) * 100}, {"video_memory_bytes", app_.renderer().video_memory()}, {"card_ms_per_picture", app_.renderer().frame_ms()},
                              {"cloth_step_ms", cloth ? cloth->step_ms() : 0}, {"cloth_dress_ms", cloth ? cloth->dress_ms() : 0}, {"thread", app_.tempo().report()}});
            if (const auto* e = app_.effect() ? app_.effect() : app_.carried()) phases.back()["effect"] = {{"pictures", e->pictures()}, {"time", e->time()}, {"card_ms", e->card_ms()}};
            for (const auto& p : app_.paints_told()) phases.back()["paints"].push_back({{"set", p.set}, {"version", p.version}, {"seconds_after", p.after}, {"lit", p.lit}});   // all since the model is open
            if (++phase_ == static_cast<int>(names_.size())) return false;
            begin_phase(names_[phase_]);
            cpu_ = process_seconds();
            phase_start_ = now;
            phase_pictures_ = pictures;
        }
        if (phase_ > 3) go_on(now);
    }
    if (!phase_ && app_.in_render()) { app_.lens().turn(.01f, 0); app_.wake(); }   // what moves there is the camera
    if (films_) { app_.view().camera.yaw = std::remainder(yaw_ + static_cast<float>(since_born()) * .5f, 6.2831853f); app_.wake(); }   // half a turn in six seconds
    return true;
}

void HiddenRun::end_film(const std::function<void()>& frame) {
    if (!films_) return;
    app_.end_film();
    for (int i = 0; i < 1000 && app_.film_busy(); ++i) { Sleep(5); app_.poll(); frame(); }
    const auto& f = app_.film_told();
    if (f.file.empty() || !f.error.empty()) throw std::runtime_error("no film: " + (app_.film_busy() ? "it does not come to its end" : f.error));
    phases.push_back({{"phase", "film"}, {"seconds", f.seconds}, {"pictures", f.pictures}, {"repeated", f.repeated}, {"encoded_by_card", f.by_card}, {"bytes", std::filesystem::file_size(f.file)}});
}

}  // namespace catalog
