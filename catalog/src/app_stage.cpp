// The tab of the screenshots: the set of a photograph with the model on it, seen through a camera that can be moved. A click on a
// photograph flies the camera to where it was taken; a photograph can be taken from anywhere.
#include "app.hpp"
#include "fall.hpp"

#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <future>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr ImU32 kLine = IM_COL32(0x43, 0x44, 0x48, 255), kAccent = IM_COL32(0xd6, 0xc9, 0xa6, 255), kDim = IM_COL32(0x99, 0x9a, 0x9d, 255),
                kText = IM_COL32(0xe5, 0xe4, 0xe0, 255), kRaised = IM_COL32(0x36, 0x37, 0x3a, 255);
Lens lens_of(const std::array<float, 10>& v) { return {{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, v[6], v[7], v[8], v[9]}; }
std::array<float, 10> numbers(const Lens& l) { return {l.at.x, l.at.y, l.at.z, l.target.x, l.target.y, l.target.z, l.mm, l.stop, l.focus, l.light}; }

}  // namespace

int App::find_photograph(const std::string& name) const {
    for (std::size_t i = 0; i < shown_.photographs.size(); ++i)
        if (const auto& s = shown_.photographs[i]; s.name == name || wide(s.path).stem().string() == name) return static_cast<int>(i);
    return -1;
}

void App::fly(const Lens& to) {
    from_ = lens_;
    to_ = to;
    flying_ = 0;
    wake();
}

void App::leave_set() {
    fall::note("leaves the set");
    ++set_load_;
    end_scene();
    opened_.clear();
    chosen_ = -1;
    set_picture_ = nullptr;
    set_file_.clear();
    shot_ = -1;
    stage_.reset();
    renderer_.context()->ClearState();
    renderer_.context()->Flush();
}

void App::renew_set() {   // the open set was laid out again by somebody else: the new one comes, seen from where the camera is
    std::error_code none;
    if (opened_.empty() || set_file_ != opened_ || !composing_.empty() || !stage_ || !stage_->is_open()) return;
    const auto time = std::filesystem::last_write_time(root_ / wide(opened_), none);
    if (!none && time != opened_time_) open_set(opened_, [this](const Set&) { return lens_; });
}

void App::go_to(int photograph) {
    if (photograph < 0 || photograph >= static_cast<int>(shown_.photographs.size())) return;
    shot_ = photograph;
    wake();
    const auto shot = shown_.photographs[photograph];
    if (shot.set.empty()) return;
    const auto aim = [shot](const Set& set) {
        Lens to = shot.framed ? lens_of(shot.lens) : set.lens;
        to.room = set.lens.room;
        return to;
    };
    if (set_file_ == shot.set && opened_ == shot.set) return fly(aim(stage_->set()));
    open_set(shot.set, aim);
}

void App::open_set(const std::string& set_file, std::function<Lens(const Set&)> aim) {
    fall::note("set %s", set_file.c_str());
    set_file_ = set_file;
    if (!stage_) stage_ = std::make_unique<Stage>(renderer_);
    const int request = ++set_load_;
    loads_->post([this, request, aim, set_file, file = root_ / wide(set_file), glb = root_ / wide(shown_.glb), have = stage_->loaded(), root = root_]() -> Worker::Apply {
        if (set_load_ != request) return {};
        try {
            std::error_code none;
            const auto time = std::filesystem::last_write_time(file, none);
            auto set = std::make_shared<Set>(read_set(file, root, glb));
            auto pictures = std::make_shared<std::map<std::string, Picture>>();
            std::vector<std::pair<std::string, std::future<Picture>>> reading;
            for (const auto& t : set->textures)
                if (!have.contains(t.file) && std::none_of(reading.begin(), reading.end(), [&](const auto& r) { return r.first == t.file; }))
                    reading.emplace_back(t.file, std::async(std::launch::async, [from = root / wide(t.file)] { return read_picture(from); }));
            for (auto& [name, picture] : reading) (*pictures)[name] = picture.get();
            return [this, request, aim, set_file, set, pictures, time] {
                if (set_load_ != request || !stage_) return;
                const bool first = !stage_->is_open();
                const Lens to = aim(*set);
                end_scene();
                stage_->open(std::move(*set), std::move(*pictures));
                opened_ = set_file;
                opened_time_ = time;
                begin_scene();
                set_changed_ = true;
                if (first) { lens_ = to_ = to; flying_ = 1; wake(); }
                else fly(to);
            };
        } catch (const std::exception& e) {
            return [this, request, why = std::string(e.what())] {
                if (set_load_ != request) return;
                set_file_.clear();
                status_ = "The set could not be opened. " + why;
            };
        }
    });
}

void App::light_set() {
    if (!stage_ || !stage_->refining()) return;
    stage_->refine(Stage::kRounds);
    set_changed_ = true;
}

void App::take_photograph() {
    if (!in_set()) return;
    if (stage_->live() && composing_.empty()) keep_scene();   // the final picture is made from the file
    light_set();
    const auto folder = root_ / wide(entry_id_) / "Screenshots";
    const auto listing = folder / "views.json";
    const auto now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "view-%Y%m%d-%H%M%S", &local);
    try {
        nlohmann::ordered_json all{{"format", "uz.views/1"}, {"views", nlohmann::ordered_json::array()}};
        if (std::ifstream in(listing); in) all = nlohmann::ordered_json::parse(in);
        Photograph p;
        p.name = "My view " + std::to_string(all["views"].size() + 1);
        p.path = entry_id_ + "/Screenshots/" + stamp + ".png";
        p.width = 1920;
        p.height = 1080;
        p.set = set_file_;
        p.own = p.framed = true;
        p.lens = numbers(lens_);
        p.state = "waiting";
        stage_->draw(lens_, p.width, p.height);   // what is seen now, until the path tracer is done with it
        write_png(folder / (std::string(stamp) + ".png"), renderer_.read_back(stage_->drawn()));
        set_changed_ = true;
        const auto metres = [](const DirectX::XMFLOAT3& v) { return nlohmann::ordered_json{v.x, v.y, v.z}; };
        const float far_ = std::max(lens_.distance(), 1e-3f), k = lens_.focus / far_;
        const DirectX::XMFLOAT3 sharp{lens_.at.x + (lens_.target.x - lens_.at.x) * k, lens_.at.y + (lens_.target.y - lens_.at.y) * k, lens_.at.z + (lens_.target.z - lens_.at.z) * k};
        all["views"].push_back({{"name", stamp}, {"title", p.name}, {"set", stage_->set().name}, {"state", "waiting"}, {"lens", p.lens}, {"light", lens_.light},
                                {"camera", {{"at", metres(lens_.at)}, {"target", metres(lens_.target)}, {"lens", lens_.mm}, {"stop", lens_.stop}, {"focus", metres(sharp)}}}});
        std::ofstream(listing) << all.dump(1) << '\n';
        shot_ = static_cast<int>(shown_.photographs.size());
        shown_.photographs.push_back(p);
        if (helpers_) refresh_at_ = 1;
        status_.clear();
    } catch (const std::exception& e) {
        status_ = std::string("The picture could not be kept. ") + e.what();
    }
    wake();
}

void App::lens_bar() {
    const auto slider = [&](const char* id, float* value, float lo, float hi, const char* format, float width, bool even, const char* tip) {
        ImGui::AlignTextToFramePadding();
        const float from = ImGui::GetCursorPosX();
        ImGui::TextColored(ImColor(kDim), format, *value);
        ImGui::SameLine(from + px(width));
        ImGui::SetNextItemWidth(px(84));
        const bool moved = ImGui::SliderFloat(id, value, lo, hi, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput | (even ? 0 : ImGuiSliderFlags_Logarithmic));
        ImGui::SetItemTooltip("%s", tip);
        if (moved) flying_ = 1;
        ImGui::SameLine(0, px(14));
    };
    if (!in_set()) {
        ImGui::AlignTextToFramePadding();
        const auto count = shown_.photographs.size();
        ImGui::TextDisabled("%s", !set_file_.empty() ? "the set is being opened\xe2\x80\xa6" : count ? "a click opens a picture at full size" : "none yet");
        return;
    }
    slider("##mm", &lens_.mm, 14, 200, "lens %.0f mm", 88, false, "Short: more of the set. Long: nearer, and flatter.");
    slider("##stop", &lens_.stop, 1.4f, 22, "aperture f/%.1f", 100, false, "A small number blurs what is out of focus. A double click in the picture sets the focus.");
    slider("##light", &lens_.light, -2.5f, 2.5f, "light %+.1f", 66, true, "In stops: +1 is twice the light.");
    if (ImGui::Button("back to the picture") && shot_ >= 0) go_to(shot_);
    ImGui::SameLine(0, px(8));
    if (stage_->live()) {
        if (ImGui::Button(editing_ ? "done" : "change the scene")) edit_scene(!editing_);
        ImGui::SetItemTooltip("Move, turn, add and take away pieces; the creature, its clip and its place; every lamp.");
        ImGui::SameLine(0, px(8));
    }
    ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0x26, 0x24, 0x1e, 255));
    if (ImGui::Button("take a picture")) take_photograph();
    ImGui::PopStyleColor(2);
    ImGui::SetItemTooltip("Kept at once as it is seen here; the final one in 4K is made in the background and takes its place.");
}

void App::screenshots_view(ImVec2 at, ImVec2 size) {
    auto* draw = GetWindowDrawList();
    const auto middle_text = [&](const std::string& text) {
        const auto t = ImGui::CalcTextSize(text.c_str());
        draw->AddText({at.x + (size.x - t.x) / 2, at.y + (size.y - t.y) / 2}, kDim, text.c_str());
    };
    const auto first = std::find_if(shown_.photographs.begin(), shown_.photographs.end(), [](const Photograph& p) { return !p.set.empty(); });
    if (first == shown_.photographs.end()) {   // the sets are not on this machine: the pictures alone
        if (shown_.photographs.empty()) return middle_text("This model has not been photographed yet.");
        return gallery(at, size, {shown_.photographs.begin(), shown_.photographs.end()});
    }
    if (set_file_.empty() && status_.empty()) go_to(static_cast<int>(first - shown_.photographs.begin()));
    if (!in_set()) return middle_text(status_.empty() ? "The set is being opened\xe2\x80\xa6" : status_);

    // the frame of the photograph, whole: what is seen here is what is taken
    const float line = ImGui::GetTextLineHeight(), edge = px(10), foot = line + px(10);
    const ImVec2 room{std::max(32.f, size.x - edge * 2), std::max(32.f, size.y - edge - foot)};
    const float k = std::min(room.x / 16, room.y / 9);
    const int w = std::max(32, static_cast<int>(k * 16)), h = std::max(18, static_cast<int>(k * 9));
    const ImVec2 lo{std::floor(at.x + (size.x - w) / 2), std::floor(at.y + edge + (room.y - h) / 2)};
    ImGui::SetCursorScreenPos(lo);
    ImGui::InvisibleButton("set", {static_cast<float>(w), static_cast<float>(h)}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto& io = ImGui::GetIO();
    const bool held = edit_mouse(lo, w, h);
    const bool dragged = !held && ImGui::IsItemActive() && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0), wheel = !held && ImGui::IsItemHovered() && io.MouseWheel != 0;
    if (dragged || wheel) flying_ = 1;
    if (dragged && ImGui::IsMouseDown(0)) lens_.turn(-io.MouseDelta.x * 1.4f * DirectX::XM_PI / h, io.MouseDelta.y * 1.4f * DirectX::XM_PI / h);
    else if (dragged) lens_.move(-io.MouseDelta.x / h, io.MouseDelta.y / h);
    if (wheel) lens_.closer(std::pow(.9f, io.MouseWheel));
    if (!held && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
        if (const auto far_ = stage_->distance_at((io.MousePos.x - lo.x) / w, (io.MousePos.y - lo.y) / h)) lens_.focus = *far_;
    if (flying_ < 1) {
        flying_ = std::min(1.f, flying_ + std::min(io.DeltaTime, .05f) / kFlight);
        lens_ = between(from_, to_, flying_);
        wake();
    }
    if (stage_->refining()) {   // its light gets finer from picture to picture, until it is done
        stage_->refine(1);
        set_changed_ = true;
        wake();
    }
    if (set_changed_ || !set_picture_ || w != set_width_ || h != set_height_ || !(lens_ == drawn_lens_)) {
        set_picture_ = stage_->draw(lens_, w, h, editing_ && chosen_ != -1);
        drawn_lens_ = lens_;
        set_width_ = w;
        set_height_ = h;
        set_changed_ = false;
    }
    draw->AddImage(reinterpret_cast<ImTextureID>(set_picture_), lo, {lo.x + w, lo.y + h});
    const char* const help = "drag: turn   \xc2\xb7   right button: move   \xc2\xb7   wheel: nearer, farther   \xc2\xb7   double click: focus";
    const char* const change = "click: choose   \xc2\xb7   drag what is chosen: move   \xc2\xb7   shift and wheel: turn it   \xc2\xb7   delete: take away   \xc2\xb7   drag anything else: the camera";
    const std::string note = !status_.empty() ? status_ : stage_->set().name != wide(set_file_).stem().string() ? "the next set is being opened\xe2\x80\xa6" : editing_ && stage_->live() ? change : help;
    draw->AddText({at.x + (size.x - ImGui::CalcTextSize(note.c_str()).x) / 2, at.y + size.y - foot + px(2)}, kDim, note.c_str());
}

void App::screenshots_column() {
    if (editing_ && in_set() && stage_->live()) return edit_column();
    const auto title = [](const char* text) {
        const auto& fonts = ImGui::GetIO().Fonts->Fonts;
        ImGui::Dummy({1, ImGui::GetStyle().FramePadding.y});
        ImGui::PushFont(fonts.Size > 1 ? fonts[1] : nullptr, 0);
        ImGui::TextColored(ImColor(kAccent), "%s", text);
        ImGui::PopFont();
    };
    title("Screenshots");
    auto [wanted, open] = strip({shown_.photographs.begin(), shown_.photographs.end()}, shot_);
    if (wanted >= 0 && shown_.photographs[wanted].set.empty()) open = std::exchange(wanted, -1);
    if (wanted >= 0) go_to(wanted);
    if (shot_ >= 0 && shot_ < static_cast<int>(shown_.photographs.size())) {
        const auto& s = shown_.photographs[shot_];
        title(s.name.c_str());
        ImGui::TextDisabled("%d \xc3\x97 %d", s.width, s.height);
        if (s.own && s.state != "done") {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s", s.state == "failed" ? "The 4K picture could not be made (Pipeline/panel/cache/photograph.log)." : photographing_ == s.path ? "The 4K picture is being made: about eight minutes." : "The 4K picture waits for its turn.");
            ImGui::PopTextWrapPos();
        }
        if (ImGui::Button("open the picture")) open = shot_;
    }
    if (open >= 0) open_shot(shown_.photographs[open]);
    ImGui::Dummy({1, px(8)});
}

App::Picked App::strip(const std::vector<Shot>& shots, int chosen) {
    auto* draw = GetWindowDrawList();
    const float gap = px(8), wide_ = std::floor((ImGui::GetContentRegionAvail().x - gap) / 2), tall = std::floor(wide_ * 9 / 16), line = ImGui::GetTextLineHeight();
    const auto start = ImGui::GetCursorPos();
    Picked out;
    for (std::size_t i = 0; i < shots.size(); ++i) {
        const auto& s = shots[i];
        ImGui::SetCursorPos({start.x + (i % 2) * (wide_ + gap), start.y + static_cast<float>(i / 2) * (tall + line + px(12))});
        const auto lo = ImGui::GetCursorScreenPos();
        const ImVec2 hi{lo.x + wide_, lo.y + tall};
        ImGui::PushID(s.path.c_str());
        if (ImGui::InvisibleButton("photograph", {wide_, tall + line + px(4)})) out.wanted = static_cast<int>(i);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) out.open = static_cast<int>(i);
        ImGui::PopID();
        const auto* t = thumbnail(s, 512);
        if (t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
        else draw->AddRectFilled(lo, hi, kRaised);
        const bool on = static_cast<int>(i) == chosen;
        draw->AddRect({lo.x - 1, lo.y - 1}, {hi.x + 1, hi.y + 1}, on || ImGui::IsItemHovered() ? kAccent : kLine, 0, on ? px(2) : 1.f);
        std::string name = s.name;
        while (name.size() > 1 && ImGui::CalcTextSize(name.c_str()).x > wide_) name.pop_back();
        draw->AddText({lo.x, hi.y + px(2)}, on ? kText : kDim, name.c_str());
    }
    const auto rows = static_cast<float>((shots.size() + 1) / 2);
    ImGui::SetCursorPos({start.x, start.y + rows * (tall + line + px(12))});
    return out;
}

}  // namespace catalog
