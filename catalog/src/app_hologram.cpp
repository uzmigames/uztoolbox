// What a creature that is being made shows of itself: its hologram in the middle of the window, its newest pictures at the lower right, and what is done to it now.
#include "app.hpp"
#include "fall.hpp"
#include "hologram.hpp"
#include "recorder.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <set>
#include <stdexcept>
#include <thread>

namespace catalog {
namespace {

constexpr int kReel = 12;                         // pictures that go by
constexpr ULONGLONG kStays = 5000, kNewStays = 9000;   // milliseconds until the next one comes
constexpr double kFresh = 1800;                   // seconds: beside a model that can be seen already, only what is as new as this

ImU32 with(ImU32 colour, float alpha) {
    const auto a = static_cast<float>(colour >> IM_COL32_A_SHIFT & 0xff) * std::clamp(alpha, 0.f, 1.f);
    return (colour & ~IM_COL32_A_MASK) | static_cast<ImU32>(a) << IM_COL32_A_SHIFT;
}

double clock_now() { return static_cast<double>(std::time(nullptr)); }

std::string since(double time) {
    const auto text = ago(time, clock_now());
    return text == "now" ? "just now" : text + " ago";
}

}  // namespace

// ---- the hologram

void App::show_hologram(const std::filesystem::path& file) {
    hologram_ = std::make_unique<Hologram>(*renderer_.device(), read_hologram(file));
    atelier_.trial = true;
}
void App::seek_hologram(double to) { if (hologram_) hologram_->seek(to); }
void App::change_hologram(const std::filesystem::path& file) { if (hologram_) hologram_->change(read_hologram(file)); }
void App::keep_film_time() {
    film_clock_ = 1000;
    atelier_.next = 1800;
}

bool App::without_model() const { return !effect_ && shown_.effect.empty() && !entry_id_.empty() && !ready_ && (shown_.glb.empty() || shown_.sketch); }

bool App::in_hologram() const {
    if (!hologram_) return false;
    if (atelier_.trial) return tab_ == Tab::Model || (in_process() && !on_model());
    return !ready_ && atelier_.on && atelier_.of == entry_id_;
}

bool App::has_hologram() const { return holograms && !atelier_.trial && !ready_ && atelier_.now && atelier_.id == entry_id_ && (without_model() || !atelier_.now->holo.empty()); }

void App::call_hologram(bool on) {
    atelier_.asked = true;   // from here on it is the person who says
    atelier_.on = on && !ready_;
    wake();
}

void App::take_making(const std::string& id, std::filesystem::file_time_type time, std::optional<Making> found) {
    if (id != entry_id_) return;
    auto& a = atelier_;
    const auto before = a.now && !a.now->pictures.empty() ? a.now->pictures.front().path + std::to_string(a.now->pictures.front().time) : "";
    const bool first = a.id != id;
    a.id = id;
    a.time = time;
    if (!found) return;   // it is written this moment, or there is none
    a.now = std::move(found);
    if (!a.asked) a.on = holograms && without_model() && shown_.scene.empty();
    const auto& pictures = a.now->pictures;
    if (!first && !pictures.empty() && pictures.front().path + std::to_string(pictures.front().time) != before) {   // what is new comes in from the right
        int fresh = 0;
        while (fresh < static_cast<int>(pictures.size()) && fresh < kReel - 1 && pictures[fresh].path + std::to_string(pictures[fresh].time) != before) ++fresh;
        a.at = window_ ? static_cast<float>(std::min(fresh, 3)) : 0;
        a.to = 0;
        a.fresh = clock() + kNewStays;
        a.next = a.fresh;
    }
    wake();
}

// Between two frames: what a frame has drawn with is let go of here alone.
void App::tend_making() {
    auto& a = atelier_;
    if (a.trial) return;
    if (hologram_ && (a.of != entry_id_ || ready_)) hologram_.reset(), a.key.clear(), a.loading.clear();
    if (ready_) {
        if (a.on && !shown_.glb.empty()) show_tab(Tab::Model);   // it became ready while the hologram was open
        if (a.on) wake();
        a.on = a.asked = false;
    } else if (!a.asked) {   // on and off ask the same question: with two of them it changed at every frame
        const bool lacks = without_model();
        if (a.on && !lacks) a.on = false, wake();   // it has a model now
        else if (!a.on && lacks && shown_.loading && a.now && a.id == entry_id_) a.on = true, wake();   // a piece that is only ordered
    }
    if (!a.now || a.id != entry_id_) return;
    std::set<std::string> held;
    for (int i = 0; i < std::min(kReel, static_cast<int>(a.now->pictures.size())); ++i) held.insert(reel_key(a.now->pictures[i]));
    std::erase_if(reel_, [&](const auto& t) { return !held.contains(t.first) && !t.second.loading; });
    if (!a.on) return;
    if (!hologram_) {
        hologram_ = std::make_unique<Hologram>(*renderer_.device(), HoloShape::loose());
        a.of = entry_id_;
        if (!window_) hologram_->seek(Hologram::kArrival);   // a picture has no time to wait
        wake();
    }
    if (a.now->holo_key.empty() || a.now->holo_key == a.key || a.now->holo_key == a.loading) return;
    a.loading = a.now->holo_key;
    loads_->post([this, id = entry_id_, key = a.loading, file = root_ / wide(a.now->holo)]() -> Worker::Apply {
        std::shared_ptr<const HoloShape> read;
        try { read = read_hologram(file); } catch (const std::exception& e) { fall::note("hologram %s", e.what()); }
        return [this, id, key, read] {
            if (!read || !hologram_ || atelier_.of != id || atelier_.loading != key) return;   // unread: the next key is another try
            atelier_.key = key;
            hologram_->change(read);
            if (!window_) hologram_->seek(Hologram::kArrival);
            wake();
        };
    });
}

void App::hologram_view(ImVec2 at, ImVec2 size) {
    ImGui::SetNextItemAllowOverlap();   // the pictures lie on it
    ImGui::InvisibleButton("hologram", size, ImGuiButtonFlags_MouseButtonLeft);
    const auto& io = ImGui::GetIO();
    if (ImGui::IsItemActive()) hologram_->turn(io.MouseDelta.x * .008f, io.MouseDelta.y * .005f);
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) hologram_->nearer(io.MouseWheel > 0 ? 1.12f : 1 / 1.12f);
    hologram_->advance(std::min(passed_, .1f));   // what took long to come does not jump
    auto* draw = ImGui::GetWindowDrawList();
    {
        const Tempo::In part(tempo_, Tempo::Model);
        const int w = static_cast<int>(size.x), h = static_cast<int>(size.y);
        if (reel_shown()) {
            auto outline = hologram_->outline(w, h);
            if (const auto flat = flat_form(size); flat.x > 0) outline.push_back({flat.x / 2, size.y * .47f - flat.y / 2}), outline.push_back({flat.x / 2, size.y * .47f + flat.y / 2});
            const float scale = beside_reel(size, outline, hologram_->foot(w, h), hologram_->disc(w, h));
            hologram_->stand(atelier_.beside.shift, scale);
        } else {
            hologram_->stand(0, 1);
            atelier_.placed = false;
        }
        auto* seen = hologram_->draw(w, h);
        draw->AddImage(texture_of_frame(seen), at, {at.x + size.x, at.y + size.y});
    }
    if (atelier_.trial || !atelier_.now) return;
    const auto& now = *atelier_.now;
    if (now.holo.empty() && !now.pictures.empty()) {   // no shape yet: its newest picture stands in the light
        if (const auto* t = reel_tile(now.pictures.front()); t && t->texture.picture) {
            const auto flat = flat_form(size);
            const float scale = atelier_.beside.scale, across = flat.x * scale, high = flat.y * scale, foot = static_cast<float>(hologram_->foot(static_cast<int>(size.x), static_cast<int>(size.y)));
            const ImVec2 lo{at.x + (size.x - across) / 2 - atelier_.beside.shift, at.y + foot + (size.y * .47f - foot) * scale - high / 2};
            draw->AddImageRounded(texture_of_frame(t->texture.picture.get()), lo, {lo.x + across, lo.y + high}, {0, 0}, {1, 1}, IM_COL32(255, 214, 168, 190), px(6));
        }
    }
    making_line(at, size);
}

// What is made now. Only what is known to run has the sign that moves.
void App::making_line(ImVec2 at, ImVec2 size) {
    const auto& now = *atelier_.now;
    if (now.line.empty()) return;
    auto* draw = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const auto step = step_title(now.step), when = now.sure ? since(now.line_at) : "last " + since(now.line_at);
    const auto what = clipped(now.line, size.x * .6f);
    ImGui::PushFont(bold(), 0);
    const float head = ImGui::CalcTextSize(step.c_str()).x;
    ImGui::PopFont();
    const float gap = px(12), sign = now.sure ? px(22) : 0, said = ImGui::CalcTextSize(what.c_str()).x, tail = ImGui::CalcTextSize(when.c_str()).x;
    const float all = sign + head + gap + said + gap + tail, y = at.y + size.y - px(40);
    float x = std::floor(at.x + (size.x - all) / 2);
    draw->AddRectFilled({x - px(16), y - px(9)}, {x + all + px(16), y + line + px(9)}, IM_COL32(14, 12, 11, 205), px(17));
    draw->AddRect({x - px(16), y - px(9)}, {x + all + px(16), y + line + px(9)}, with(kAccent, now.sure ? .45f : .15f), px(17));
    if (now.sure) work_sign(draw, {x + px(6), y + line / 2}, px(6), false);
    x += sign;
    ImGui::PushFont(bold(), 0);
    draw->AddText({x, y}, now.sure ? kAccent : kDim, step.c_str());
    ImGui::PopFont();
    draw->AddText({x + head + gap, y}, now.sure ? kText : kDim, what.c_str());
    draw->AddText({x + head + gap + said + gap, y}, kDim, when.c_str());
}

// ---- the newest pictures

std::string App::reel_key(const Making::Pic& p) { return p.path + "|" + std::to_string(p.time); }

const App::Tile* App::reel_tile(const Making::Pic& p) {
    auto [at, fresh] = reel_.try_emplace(reel_key(p));
    if (fresh) {
        at->second.loading = true;
        pictures_->post([this, key = at->first, file = root_ / wide(p.path)]() -> Worker::Apply {
            std::shared_ptr<Picture> read;
            try { read = std::make_shared<Picture>(read_picture(file, 768, Cut::Whole)); } catch (const std::exception&) {}
            return [this, key, read] {
                const auto t = reel_.find(key);
                if (t == reel_.end()) return;
                t->second.loading = false;
                if (read) t->second.texture = renderer_.upload(*read, Texel::Data, true);
                wake();
            };
        });
    }
    return &at->second;
}

bool App::reel_shown() const {
    if (atelier_.trial || !atelier_.now || atelier_.id != entry_id_ || atelier_.now->pictures.empty()) return false;
    if (in_hologram()) return true;
    if (finished_ || in_render() || in_screenshots() || in_effect() || (in_process() && !on_model())) return false;   // the pictures of a step fill the window by themselves
    return clock_now() - atelier_.now->pictures.front().time < kFresh;
}

ULONGLONG App::reel_due() const { return reel_shown() && atelier_.now->pictures.size() > 1 && atelier_.at == atelier_.to ? atelier_.next : 0; }

// The newest stands large at the right, those before it small beside it. They go round: the large one leaves to the right, the next one grows into its place. Under the pointer they stand still.
// The newest picture as it stands in the light while there is no shape yet.
ImVec2 App::flat_form(ImVec2 size) const {
    if (!atelier_.now || !atelier_.now->holo.empty() || atelier_.now->pictures.empty()) return {};
    const auto& p = atelier_.now->pictures.front();
    const float high = std::min(size.y * .44f, size.x * .5f * p.height / p.width);
    return {high * p.width / p.height, high};
}

Corner App::corner(ImVec2 size) const {   // pixels of the view, not of the window; its top is counted from the foot of the view, where the pictures stand: the buttons lie above
    const float right = size.x - px(18), large = std::min(px(380), size.x * .34f);
    const float bar = paint_bar_top(size), foot = in_hologram() ? px(62) : bar > 0 ? bar + px(10) : tiles_high_ > 0 && tiles_wide_ + px(14) > right - large ? tiles_high_ + px(8) : px(16);   // over the line of what is made, over the tiles that reach so far, over the bar of a running paint
    return {.width = size.x, .right = right, .top = foot, .left = std::max(right - std::clamp(size.x * .62f, px(300), px(980)), !in_hologram() && tiles_high_ > foot ? tiles_wide_ + px(14) : 0.f),
            .large_x = large, .large_y = std::min(px(214), size.y * .28f), .small_x = px(150), .small_y = px(84), .gap = px(10),
            .told_x = px(230), .told_y = px(10) + ImGui::GetTextLineHeight() * 2, .margin = px(14)};
}

float App::beside_reel(ImVec2 size, const std::vector<Seen2>& seen, float foot, float disc) {
    auto& a = atelier_;
    auto turned = seen;
    if (disc > 0) turned.push_back({disc, foot});   // what it stands on is as low as the pictures
    for (auto& p : turned) p.y = size.y - p.y;
    auto to = clear_of(turned, size.y - foot, disc, corner(size));
    if (a.placed && (window_ || film_clock_)) {   // another form, a hand or another size of the window: it goes there and does not jump
        const float way = 1 - std::exp(-std::min(passed_, .1f) * 3.2f);
        const auto was = a.beside;
        bool goes = false;
        const auto on = [&](float from, float& there, float near_by) {
            if (std::abs(there - from) < near_by) return;
            there = from + (there - from) * way;
            goes = true;
        };
        on(was.shift, to.shift, .5f);
        on(was.scale, to.scale, .0008f);
        on(was.picture, to.picture, .002f);
        for (int i = 0; i < Clear::kSteps; ++i) on(was.left[i], to.left[i], .5f);
        if (goes) wake();
    }
    a.placed = true;
    a.beside = to;
    return to.scale;
}

// The model is turned about the target of its camera: the outline of that whole turn, and the camera that leaves room for the row.
void App::stand_beside(View& now, ImVec2 size) {
    auto& c = now.camera;
    const float metre = size.y / 2 / c.extent(size.x / size.y), sp = std::sin(c.pitch), cp = std::cos(c.pitch);
    std::vector<Seen2> seen;
    for (const auto& p : renderer_.model()->outline) {
        const float far_out = std::hypot(p.x - c.target.x, p.z - c.target.z), y = p.y - c.target.y;
        for (const float angle : {-1.4f, -.7f, 0.f, .7f, 1.4f}) seen.push_back({far_out * std::cos(angle) * metre, size.y / 2 - (y * cp + far_out * std::sin(angle) * sp) * metre});
    }
    const float scale = beside_reel(size, seen, size.y / 2, 0), by = atelier_.beside.shift / (metre * scale);
    c.zoom *= scale;
    c.target.x += by * std::cos(c.yaw), c.target.z -= by * std::sin(c.yaw);   // to its right, so that the model goes to the left
}

void App::reel(ImVec2 at, ImVec2 size) {
    auto& a = atelier_;
    const auto& pictures = a.now->pictures;
    const int n = std::min(kReel, static_cast<int>(pictures.size()));
    const auto now = clock();
    if (!window_ && !film_clock_) a.at = a.to = 0;
    if (!a.next) a.next = now + kStays;
    if (a.over) a.next = std::max(a.next, now + 1500);
    else if (n > 1 && a.at == a.to && now >= a.next) a.to = std::floor(a.at + .5f) + 1;
    if (a.at != a.to) {
        a.at += (a.to - a.at) * (1 - std::exp(-std::min(passed_, .1f) * 4.2f));
        if (std::abs(a.to - a.at) < .003f) {
            a.at = a.to = n > 1 ? std::fmod(a.to, static_cast<float>(n)) : 0.f;
            a.next = std::max(a.fresh, now + kStays);
        }
        wake();
    }
    struct Place { int picture; float slot; };
    std::vector<Place> places;
    for (int i = 0; i < n; ++i) places.push_back({i, n == 1 ? 0.f : std::fmod(i - a.at + 2.f * n + 1.f, static_cast<float>(n)) - 1.f});
    std::sort(places.begin(), places.end(), [](const Place& l, const Place& r) { return l.slot < r.slot; });

    auto* draw = ImGui::GetWindowDrawList();
    const auto c = corner(size);
    const float line = ImGui::GetTextLineHeight(), gap = c.gap, right = at.x + c.right, low = at.y + size.y - c.top;
    const ImVec2 large{c.large_x * a.beside.picture, c.large_y * a.beside.picture}, small_{std::min(c.small_x, large.x * .8f), std::min(c.small_y, large.y * .8f)};   // the large one is always the larger one
    float x = right;
    a.over = false;
    draw->PushClipRect(at, {at.x + size.x, at.y + size.y}, true);
    for (const auto& [i, slot] : places) {
        const auto& p = pictures[i];
        const float grown = 1 - std::clamp(slot, 0.f, 1.f), leaves = std::clamp(-slot, 0.f, 1.f), aspect = static_cast<float>(p.width) / p.height;
        const auto fitted = [&](ImVec2 box) { const float w = std::min(box.x, box.y * aspect); return ImVec2{w, w / aspect}; };
        const auto big = fitted(large), little = fitted(small_);
        const ImVec2 s{little.x + (big.x - little.x) * grown, little.y + (big.y - little.y) * grown};
        const float from = x - s.x + leaves * (s.x + px(18));
        x -= (s.x + gap) * (1 - leaves);
        const float left = at.x + a.beside.limit(grown), there = std::clamp((from - left) / px(60), 0.f, 1.f);
        const float alpha = (1 - leaves) * (there + (1 - there) * grown * grown * grown);   // the large one is always seen
        if (alpha <= .01f) continue;
        const ImVec2 lo{std::floor(from), std::floor(low - s.y)}, hi{std::floor(from + s.x), low};
        const auto* t = reel_tile(p);
        if (alpha > .5f) {
            ImGui::SetCursorScreenPos(lo);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("reel", {hi.x - lo.x, hi.y - lo.y})) open_shot(p);
            ImGui::PopID();
            a.over |= ImGui::IsItemHovered();
        }
        const bool pointed = alpha > .5f && ImGui::IsItemHovered(), fresh = i == 0 && now < a.fresh;
        draw->AddRectFilled({lo.x - px(3), lo.y - px(3)}, {hi.x + px(3), hi.y + px(3)}, with(IM_COL32(12, 11, 11, 235), alpha), px(5));
        if (t && t->texture.picture) draw->AddImageRounded(texture_of_frame(t->texture.picture.get()), lo, hi, {0, 0}, {1, 1}, with(IM_COL32_WHITE, alpha * (pointed ? 1.f : .78f + .22f * grown)), px(3));
        draw->AddRect({lo.x - px(3), lo.y - px(3)}, {hi.x + px(3), hi.y + px(3)}, with(pointed || fresh ? kAccent : IM_COL32(150, 98, 52, 110), alpha), px(5), fresh ? px(1.6f) : 1.f);
        if (pointed) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const float said = grown * grown * alpha;
        if (said > .02f) {   // whose it is, and from when
            const auto when = clock_of(p.time) + ", " + since(p.time);
            const float room = std::max(hi.x - lo.x, c.told_x);
            float widest = 0;
            for (const auto& text : {p.name, step_title(p.step) + "  \xc2\xb7  " + when}) widest = std::max(widest, ImGui::CalcTextSize(text.c_str()).x);
            const float over = (widest > hi.x - lo.x ? std::min(lo.y, low - small_.y) : lo.y) - px(8) - line * 2 - px(2);   // it reaches over the next one, which can be the higher one
            const auto put = [&](float y, const std::string& text, ImU32 colour) {
                const auto cut = clipped(text, room);
                draw->AddText({hi.x - ImGui::CalcTextSize(cut.c_str()).x, y}, with(colour, said), cut.c_str());
            };
            put(over, p.name, kText);
            put(over + line + px(2), step_title(p.step) + "  \xc2\xb7  " + when, fresh ? kAccent : kDim);
        }
    }
    draw->PopClipRect();
    if (a.over) a.next = std::max(a.next, now + 1500);
}

// ---- the film of a trial

void film_of_hologram(App& app, const std::filesystem::path& file, int width, int height, double seconds, const std::filesystem::path& next, const std::filesystem::path& first) {
    auto& device = *app.renderer().device();
    const auto screen = device.texture({.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .usage = gpu::Usage::RenderTarget | gpu::Usage::ShaderResource});
    const auto target = device.view(screen.get(), gpu::Usage::RenderTarget);
    if (!next.empty()) app.call_hologram(true);
    picture_of(app, width, height);   // everything of the interface is there
    if (!first.empty()) app.change_hologram(first);
    app.seek_hologram(next.empty() ? 0 : Hologram::kArrival);
    app.keep_film_time();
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
        if (!next.empty() && i == Recorder::kRate * 3) app.change_hologram(next);
        app.poll();   // the pictures that come into the row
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
