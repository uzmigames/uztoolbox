// The tab Render: a scene that is lit like a photograph (asset.extras.photo), drawn live in the mode Render over the whole middle of the window. One walks through it, a click on a photograph
// flies the camera to where it was taken, and what is seen can be kept as a picture in 4K.
#include "app.hpp"
#include "ui_parts.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr float kDegrees = DirectX::XM_PI / 180, kWalk = 2.2f, kRun = 5;   // metres a second; so many times faster with shift
const char* const kWeathers[] = {"sun", "evening", "overcast"};            // as Weather, and as a view of a file says it

Lens lens_at(const std::array<float, 6>& from, float mm, float stop) {   // the model has its height in the middle number, the lens in the last
    const float yaw = from[3] * kDegrees, pitch = from[4] * kDegrees, away = from[5];
    Lens l;
    l.target = {from[0], -from[2], from[1]};
    l.at = {l.target.x + away * std::sin(yaw) * std::cos(pitch), l.target.y - away * std::cos(yaw) * std::cos(pitch), l.target.z + away * std::sin(pitch)};
    l.mm = mm;
    l.stop = stop;
    l.focus = away;
    return l;
}

std::array<float, 6> place_of(const Lens& l) {   // the other way: the point in focus, and from where it is seen
    const float reach = std::max(l.distance(), 1e-3f), k = l.focus / reach, x = l.at.x - l.target.x, y = l.at.y - l.target.y, z = l.at.z - l.target.z;
    return {l.at.x - x * k, l.at.z - z * k, -(l.at.y - y * k), std::atan2(x, -y) / kDegrees, std::asin(std::clamp(z / reach, -1.f, 1.f)) / kDegrees, l.focus};
}

Camera camera_of(const Lens& l, float aspect) {
    const auto p = place_of(l);
    Camera c;
    c.target = {p[0], p[1], p[2]};
    c.yaw = p[3] * kDegrees;
    c.pitch = p[4] * kDegrees;
    c.perspective = true;
    c.field = 18 / l.mm / std::min(aspect, 16 / 9.f);   // all of the photograph, 16 to 9, is always in the picture
    c.half_width = 1e-3f;
    c.half_height = c.field * p[5] / 1.2f;              // Camera::away() of it is the distance of the focus
    return c;
}

int weather_of(const std::string& name) {
    const auto at = std::find(std::begin(kWeathers), std::end(kWeathers), name);
    return at == std::end(kWeathers) ? 0 : static_cast<int>(at - std::begin(kWeathers));
}

}  // namespace

int App::find_view(const std::string& name) const {
    for (std::size_t i = 0; i < views_.size(); ++i) if (views_[i].name == name) return static_cast<int>(i);
    return -1;
}

std::filesystem::path App::pictures_folder() const {
    const auto* m = renderer_.model();
    return m && !m->pictures.empty() ? root_ / wide(m->pictures) : root_ / wide(entry_id_) / "Screenshots";
}

// The scene has just been put on the card. `keep`: a newer version of the one that is looked at.
void App::begin_photo(bool keep) {
    const auto& m = *renderer_.model();
    const bool stays = keep && !views_.empty() && walked_away_;
    const int before = keep ? seen_ : 0;
    views_.clear();
    ground_.clear();
    if (!m.photo || !in_scene()) {
        seen_ = -1;
        scene_tab_ = Tab::Render;
        if (tab_ == Tab::Render) tab_ = usual_tab(shown_);
        return;
    }
    views_ = m.views;
    ground_ = walked_on(m);
    if (std::ifstream in(pictures_folder() / "views.json"); in)
        try {   // those that were kept here
            const auto all = nlohmann::json::parse(in);
            for (const auto& row : all.at("views")) {
                if (row.value("scene", "") != piece_) continue;
                const int like = find_view(row.value("after", ""));
                const auto one = views_of(nlohmann::json::array({row}).dump(), like >= 0 ? views_[like].photo : *m.photo);
                views_.insert(views_.end(), one.begin(), one.end());
            }
        } catch (const std::exception&) { status_ = "The list of the pictures that were kept cannot be read (views.json)."; }
    pictures_due_ = true;
    if (!keep) tab_ = scene_tab_;
    if (stays) { hold_lens(); return; }
    look_from(std::clamp(before, 0, static_cast<int>(views_.size()) - 1));
    arrive();
    walked_away_ = false;
}

void App::look_from(int view) {
    if (view < 0 || view >= static_cast<int>(views_.size())) return;
    const auto& s = views_[view];
    fall::note("photograph %s", s.name.c_str());
    seen_ = view;
    Lens to = lens_at(s.photo.from, s.mm, s.stop);
    to.room = renderer_.model() ? renderer_.model()->room : to.room;
    to.low = lens_.low;
    light_from_ = light_;
    light_to_ = s.photo;
    weather_ = static_cast<Weather>(weather_of(s.weather));
    focus_mark_ = {-1, -1};
    walked_away_ = false;
    fly(to);
}

void App::stand_at(const std::array<float, 6>& from) {
    arrive();
    Lens to = lens_at(from, lens_.mm, lens_.stop);
    to.room = lens_.room;
    to.low = lens_.low;
    lens_ = to_ = to;
    walked_away_ = true;
    wake();
}

void App::hold_lens() {   // never under the ground, which is not flat
    if (const auto high = height_at(ground_, lens_.at.x, -lens_.at.y)) lens_.low = *high + .12f;
    lens_.hold();
}

// What is in the middle of the click is sharp now, and it is what a drag turns round.
void App::focus_on(float x, float y) {
    const auto far_ = renderer_.distance_at(x, y);
    if (!far_) return;
    Lens to = lens_;
    const float k = *far_ / std::max(to.distance(), 1e-3f);
    to.target = {to.at.x + (to.target.x - to.at.x) * k, to.at.y + (to.target.y - to.at.y) * k, to.at.z + (to.target.z - to.at.z) * k};
    to.focus = *far_;
    light_from_ = light_to_ = light_;
    fly(to);
    focus_mark_ = {x, y};
    walked_away_ = true;
}

View App::scene_view(float aspect) const {
    View v;
    v.mode = Mode::Render;
    v.camera = camera_of(lens_, aspect);
    v.weather = weather_;
    v.photo = light_;
    v.photo->lens = lens_.mm / lens_.stop / 2000;
    v.photo->exposure *= std::exp2(lens_.light);
    v.sun = std::remainder(light_.sun_turn, 360.f);
    return v;
}

void App::keep_picture() {
    if (!in_render() || renderer_.away()) return;
    arrive();
    const auto folder = pictures_folder(), listing = folder / "views.json";
    const auto now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "view-%Y%m%d-%H%M%S", &local);
    try {
        const View v = scene_view(16 / 9.f);
        do renderer_.draw(v, 3840, 2160); while (renderer_.unfinished());
        auto taken = std::make_shared<Picture>(renderer_.read_back(renderer_.drawn()));
        nlohmann::ordered_json all{{"format", "uz.views/1"}, {"views", nlohmann::ordered_json::array()}};
        if (std::ifstream in(listing); in) all = nlohmann::ordered_json::parse(in);
        std::filesystem::create_directories(folder);
        const auto own = std::count_if(all["views"].begin(), all["views"].end(), [&](const auto& r) { return r.value("scene", "") == piece_; });
        Seen s;
        s.name = "My view " + std::to_string(own + 1);
        s.picture = std::string(stamp) + ".png";
        s.weather = kWeathers[static_cast<int>(weather_)];
        s.photo = light_;
        s.photo.from = place_of(lens_);
        s.photo.exposure = v.photo->exposure;
        s.mm = lens_.mm;
        s.stop = lens_.stop;
        all["views"].push_back({{"name", s.name}, {"scene", piece_}, {"after", seen_ >= 0 ? views_[seen_].name : ""}, {"picture", s.picture}, {"state", "done"}, {"from", s.photo.from}, {"mm", s.mm}, {"stop", s.stop},
                                {"sun", {light_.sun_height, light_.sun_turn}}, {"weather", s.weather}, {"exposure", s.photo.exposure}});
        std::ofstream(listing) << all.dump(1) << '\n';
        pictures_->post([this, taken, file = folder / (std::string(stamp) + ".png")]() -> Worker::Apply {
            try { write_png(file, *taken); } catch (const std::exception& e) { return [this, why = std::string(e.what())] { status_ = "The picture could not be kept. " + why; }; }
            return [this, key = file.string()] { shots_.erase(key); };
        });
        views_.push_back(s);
        seen_ = static_cast<int>(views_.size()) - 1;
        light_to_ = s.photo;
        light_ = s.photo;
        lens_.light = 0;
        to_ = lens_;
        walked_away_ = false;
        status_.clear();
    } catch (const std::exception& e) {
        renderer_.leave_day();   // a picture of this size needs much more of the card
        status_ = std::string("The picture could not be kept. ") + e.what();
    }
    model_changed_ = true;
    wake();
}

// ---- the whole screen: the window without its frame, over all of the monitor it is on. poll() does it, never a picture that is being drawn.
void App::full_screen(bool on) { full_ = on; wake(); }

void App::fit_screen() {
    if (!window_ || full_ == covers_) return;
    covers_ = full_;
    const auto style = GetWindowLongPtrW(window_, GWL_STYLE);
    if (full_) {
        framed_ = {sizeof framed_};
        MONITORINFO monitor{sizeof monitor};
        GetWindowPlacement(window_, &framed_);
        GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto& r = monitor.rcMonitor;
        SetWindowLongPtrW(window_, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
        SetWindowPos(window_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(window_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(window_, &framed_);
        SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
}

// ---- drawing

void App::render_keys() {
    const auto& io = ImGui::GetIO();
    if (io.WantTextInput || window_open_ || io.KeyCtrl || io.KeyAlt) return;
    if (ImGui::IsKeyPressed(ImGuiKey_H, false)) show_sides(list_, !panel_);
    if (ImGui::IsKeyPressed(ImGuiKey_F, false) || ImGui::IsKeyPressed(ImGuiKey_F11, false)) full_screen(!full_);
    if (full_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) full_screen(false);
    const auto held = [](ImGuiKey key) { return ImGui::IsKeyDown(key) ? 1.f : 0.f; };
    const float ahead = held(ImGuiKey_W) - held(ImGuiKey_S), side = held(ImGuiKey_D) - held(ImGuiKey_A), up = held(ImGuiKey_E) - held(ImGuiKey_Q);
    if (ahead == 0 && side == 0 && up == 0) return;
    const float step = kWalk * (io.KeyShift ? kRun : 1) * std::min(io.DeltaTime, .05f);
    const auto high = [&] { return height_at(ground_, lens_.at.x, -lens_.at.y); };
    const auto before = high();
    lens_.walk(ahead * step, side * step, up * step);
    if (const auto after = high(); before && after) {   // up and down with the ground
        lens_.at.z += *after - *before;
        lens_.target.z += *after - *before;
    }
    in_hand();
    wake();
}

void App::render_view(ImVec2 at, ImVec2 size) {
    ImGui::SetCursorScreenPos(at);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("render", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto& io = ImGui::GetIO();
    const bool active = ImGui::IsItemActive(), over = ImGui::IsItemHovered();
    const bool still = io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold, clicked = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(0) && still;
    const float x = io.MouseDelta.x / size.y, y = io.MouseDelta.y / size.y;
    if (active && (x != 0 || y != 0) && !(ImGui::IsMouseDown(0) && still)) {
        if (ImGui::IsMouseDown(0)) lens_.turn(-x * 1.4f * DirectX::XM_PI, y * 1.4f * DirectX::XM_PI);
        else if (ImGui::IsMouseDown(1)) lens_.look(-x * DirectX::XM_PI / 2, -y * DirectX::XM_PI / 2);
        else lens_.move(-x, y);
        in_hand();
    }
    if (over && io.MouseWheel != 0) {
        lens_.closer(std::pow(.9f, io.MouseWheel));
        in_hand();
    }
    render_keys();
    if (flying_ < 1) {
        flying_ = std::min(1.f, flying_ + std::min(io.DeltaTime, .05f) / kFlight);
        lens_ = between(from_, to_, flying_);
        const float t = flying_ * flying_ * (3 - 2 * flying_);
        light_ = light_to_;
        light_.sun_height = light_from_.sun_height + (light_to_.sun_height - light_from_.sun_height) * t;
        light_.sun_turn = light_from_.sun_turn + std::remainder(light_to_.sun_turn - light_from_.sun_turn, 360.f) * t;
        light_.exposure = light_from_.exposure + (light_to_.exposure - light_from_.exposure) * t;
        wake();
    }
    hold_lens();
    draw_model(scene_view(size.x / size.y), at, size, active || (!ImGui::IsWindowHovered() && ImGui::IsMouseDown(0)))   /* or a hand on a slider */;
    if (clicked) focus_on((io.MousePos.x - at.x) / size.x, (io.MousePos.y - at.y) / size.y);
    auto* draw = GetWindowDrawList();
    if (compared_.picture) {   // the photograph in the place of the picture
        const float wide_ = std::min(size.x, size.y * 16 / 9), high = wide_ * 9 / 16;
        const ImVec2 lo{at.x + (size.x - wide_) / 2, at.y + (size.y - high) / 2};
        if (comparing_) picture(draw, compared_, lo, {lo.x + wide_, lo.y + high}, {0, 0}, {1, 1}, {1, 1, 1, 1});
    }
    if (flying_ < 1 && focus_mark_.x >= 0) {
        const ImVec2 p{at.x + focus_mark_.x * size.x, at.y + focus_mark_.y * size.y};
        const float r = px(16) + px(10) * (1 - flying_);
        draw->AddRect({p.x - r, p.y - r}, {p.x + r, p.y + r}, (kAccent & ~IM_COL32_A_MASK) | static_cast<ImU32>(255 * (1 - flying_)) << IM_COL32_A_SHIFT, px(2), px(1.5f));
    }
}

void App::render_bar() {
    const float names = ImGui::CalcTextSize("back to the viewshow the controlsfull screenkeep a picture in 4K").x + 8 * ImGui::GetStyle().FramePadding.x + px(24);
    const bool room = ImGui::GetContentRegionAvail().x >= names;   // a narrow window gets the short names, so that the last button stays whole
    if (ImGui::Button(room ? "back to the view###back" : "back###back") && seen_ >= 0) look_from(seen_);
    ImGui::SameLine(0, px(8));
    if (ImGui::Button(!room ? "controls###panel" : panel_ ? "hide the controls###panel" : "show the controls###panel")) show_sides(list_, !panel_);
    ImGui::SetItemTooltip("The key H, or F3 as in every tab.");
    ImGui::SameLine(0, px(8));
    if (ImGui::Button("full screen")) full_screen(true);
    ImGui::SetItemTooltip("The key F; escape leads back.");
    ImGui::SameLine(0, px(8));
    ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0x26, 0x24, 0x1e, 255));
    if (ImGui::Button(room ? "keep a picture in 4K###keep" : "keep in 4K###keep")) keeping_ = 3;
    ImGui::PopStyleColor(2);
    ImGui::SetItemTooltip("3840 \xc3\x97 2160, as it is seen here: %s", shown_path(pictures_folder()).c_str());
}

std::string App::shown_path(const std::filesystem::path& file) const {
    const auto text = file.lexically_relative(root_).generic_u8string();
    return {text.begin(), text.end()};
}

Shot App::shot_of(int view) const {   // its photograph, or the small picture this program draws of it out of sight
    const auto& s = views_[view];
    auto own = open_id() + "-" + std::to_string(view) + ".png";
    std::replace(own.begin(), own.end(), '/', '-');
    const auto file = s.picture.empty() ? cache_ / "views" / wide(own) : pictures_folder() / wide(s.picture);
    return {s.name, shown_path(file), s.picture.empty() ? 0 : 3840, s.picture.empty() ? 0 : 2160};
}

void App::render_column() {
    const auto title = [](const char* text) {
        ImGui::Dummy({1, ImGui::GetStyle().FramePadding.y});
        ImGui::PushFont(bold(), 0);
        ImGui::TextColored(ImColor(kAccent), "%s", text);
        ImGui::PopFont();
    };
    const auto slider = [&](const char* name, float* value, float lo, float hi, const char* format, const char* tip, bool even = true) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImColor(kDim), "%s", name);
        ImGui::SameLine(px(104));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - px(62));
        ImGui::PushID(name);
        const bool moved = ImGui::SliderFloat("##value", value, lo, hi, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput | (even ? 0 : ImGuiSliderFlags_Logarithmic));
        ImGui::PopID();
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine(0, px(10));
        ImGui::Text(format, *value);   // beside the bar: on it the handle would cover it
        if (moved) in_hand();
    };
    title("Photographs");
    std::vector<Shot> shots;
    for (int i = 0; i < static_cast<int>(views_.size()); ++i) shots.push_back(shot_of(i));
    const auto picked = strip(shots, seen_);
    if (picked.wanted >= 0) look_from(picked.wanted);
    if (seen_ >= 0 && !views_[seen_].picture.empty()) {
        const auto shot = shot_of(seen_);
        if (ImGui::Button("open the photograph") || picked.open == seen_) open_shot(shot);
        ImGui::SameLine(0, px(8));
        ImGui::Button("compare");
        ImGui::SetItemTooltip("While it is held down the photograph lies over the picture.");
        const bool held = ImGui::IsItemActive();
        if (held != comparing_) wake();
        comparing_ = held;
        if (held) compare_with(shot);
    } else comparing_ = false;
    title("Light");
    if (const int w = segments("weather", kWeathers, 3, static_cast<int>(weather_)); w >= 0) { weather_ = static_cast<Weather>(w); walked_away_ = true; }
    ImGui::BeginDisabled(weather_ != Weather::Sun);
    slider("sun, height", &light_.sun_height, 3, 80, "%.0f\xc2\xb0", "Low: long shadows and a warm light.");
    ImGui::EndDisabled();
    ImGui::BeginDisabled(weather_ == Weather::Overcast);
    float turn = std::remainder(light_.sun_turn, 360.f);
    slider("sun, turn", &turn, -180, 180, "%.0f\xc2\xb0", "Where it stands round the scene.");
    if (turn != std::remainder(light_.sun_turn, 360.f)) light_.sun_turn = turn;
    ImGui::EndDisabled();
    slider("exposure", &lens_.light, -2.5f, 2.5f, "%+.1f", "In stops: +1 is twice the light.");
    title("Camera");
    slider("lens", &lens_.mm, 14, 200, "%.0f mm", "Short: more of the scene. Long: nearer, and flatter.", false);
    slider("aperture", &lens_.stop, 1.4f, 22, "f/%.1f", "A small number blurs what is out of focus. A click in the picture sets the focus.", false);
    char far_[32];
    std::snprintf(far_, sizeof far_, "%.1f m", lens_.focus);
    ImGui::TextColored(ImColor(kDim), "focus");
    ImGui::SameLine(px(104));
    ImGui::TextUnformatted(far_);
    ImGui::Dummy({1, px(6)});
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", "click: focus there\ndrag: turn round it\nright button: look round\nmiddle button: move\nwheel: nearer, farther\nW A S D, Q E: walk, down and up; shift: faster\nH: this column away   \xc2\xb7   F: full screen");
    ImGui::PopTextWrapPos();
}

void App::compare_with(const Shot& shot) {
    if (compared_file_ == shot.path) return;
    compared_file_ = shot.path;
    compared_ = {};
    loads_->post([this, name = shot.path, file = root_ / wide(shot.path)]() -> Worker::Apply {
        std::shared_ptr<Picture> read;
        try { read = std::make_shared<Picture>(read_picture(file, 2560, Cut::Whole)); } catch (const std::exception&) {}
        return [this, name, read] { if (read && compared_file_ == name) compared_ = renderer_.upload(*read, Texel::Data, true); };
    });
}

}  // namespace catalog
