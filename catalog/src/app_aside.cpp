// The window steps aside while a high is generated: it draws nothing, gives its memory of the card back and says what is being made. Afterwards everything is as it was.
#include "app.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"
#include "vfx.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>

using ImGui::GetWindowDrawList;

namespace catalog {

namespace {

constexpr const char* kDot = "  \xc2\xb7  ";
constexpr ULONGLONG kHands = 10 * 60 * 1000;   // so long after the last touch the catalogue is still used
constexpr ULONGLONG kNext = 60 * 1000;         // so long it waits for the next high of a row before it takes the card again

bool is_high(const Job& job) { return job.step == "high" && !job.waiting && job.what.starts_with("the high is generated"); }

// The name that the generator gave with its turn on the card, for one that told no piece.
std::string name_of_turn(const std::filesystem::path& root) {
    std::ifstream in(root / "Pipeline/render/__pycache__/gpu-turn.lock", std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    if (const auto end = text.find('\0'); end != std::string::npos) text.resize(end);
    const auto all = nlohmann::json::parse(text, nullptr, false);
    auto name = all.is_object() && all.contains("name") && all["name"].is_string() ? all["name"].get<std::string>() : std::string();
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] -= 'a' - 'A';
    return name;
}

}  // namespace

void App::let_aside(bool on) {
    steps_aside_ = on;
    keep();
    tend_aside();
}

void App::use_now() {
    used_at_ = std::max<ULONGLONG>(GetTickCount64(), 1);
    aside_.back = aside_.on;
    wake();
}

// Once a second, with the jobs of this second.
void App::tend_aside() {
    const auto now = GetTickCount64();
    if (used_at_ && now - used_at_ > kHands) used_at_ = 0;
    const auto made = std::find_if(jobs_.begin(), jobs_.end(), is_high);
    if (made != jobs_.end()) {
        aside_.job = *made;
        aside_.seen = now;
        if (made->item.empty() && made->pieces.empty()) aside_.name = name_of_turn(root_);
        const bool may = steps_aside_ && ((window_ && !kept_.empty()) || may_step_aside_) && !film_ && !controlled() && !used_at_;
        if (may && !aside_.on) step_aside();
        else if (aside_.on && !steps_aside_) use_now(), used_at_ = 0;
    } else if (aside_.on) {
        const bool next = std::any_of(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.step == "high" && j.waiting; });
        if (!next || now - aside_.seen > kNext) aside_.back = true, wake();
    }
    if (aside_.on && moves_ && !loads_->busy()) moves_.reset();   // nothing that is being read for it is on its way any more
    tell_aside();
}

void App::step_aside() {
    fall::note("steps aside for a high");
    aside_.on = true;
    aside_.back = false;
    aside_.still = {};
    aside_.open = open_id();
    aside_.level = level_;
    aside_.set = opened_;
    aside_.lens = lens_;
    aside_.effect = effect_ ? effect_->time() : -1;
    aside_.eye = view_.camera;
    aside_.moves = moves_ ? std::optional(moves_->look()) : std::nullopt;
    auto* last = moves_on_ && in_moves() && moves_ ? moves_->drawn() : in_screenshots() && stage_ ? stage_->drawn() : drawn_ ? renderer_.drawn() : nullptr;
    try {
        if (last) aside_.still = renderer_.upload(renderer_.read_back(last), Texel::Color, false);
    } catch (const std::exception&) {}   // the card is full: then without its last picture
    ++load_, ++own_load_, ++level_load_;   // what is being read for the card is not wanted now
    opening_ = false;
    coming_.clear();
    own_.clear();
    if (stage_) leave_set();   // changes that were not kept wait for it
    if (moves_) {
        ride_ = moves_->ride();
        moves_->leave();
    }
    close_effect();
    drop_carried();
    sounds_.hush();
    drop_paint();
    renderer_.rest();
    drawn_ = nullptr;
    drawn_width_ = drawn_height_ = 0;
    model_changed_ = true;
    work_.way = 1;
    wake();
}

// At the start of a frame: nothing of the last one is held any more.
void App::come_back() {
    if (!aside_.on || !aside_.back) return;
    fall::note("takes the card again");
    auto was = std::exchange(aside_, {});
    if (was.open == open_id()) aside_.still = std::move(was.still);   // stays until the model is there
    if (was.open == open_id() && !opening_) {
        if (was.effect >= 0) view_.camera = was.eye;
        if (entry_id_ == kTryOn) dress(true);
        else if (const auto found = find(*library_, was.open); found.model) show(*found.entry, *found.model, true);
        else if (!shown_.glb.empty()) {   // a file that is not of the list
            Entry entry;
            entry.id = entry_id_;
            entry.name = shown_name_;
            entry.family = shown_family_;
            entry.models = {shown_};
            show(entry, entry.models.front(), true);
        }
        aside_.level = was.level;
        if (was.effect >= 0 && effect_) seek_effect(was.effect);
        if (!was.set.empty()) open_set(was.set, [lens = was.lens](const Set&) { return lens; });
    }
    if (was.moves && in_moves() && !moves_) moves().put_on(*was.moves);
    model_changed_ = true;
    tell_aside();
    wake();
}

// Before the interface: what was asked for once the model is there again, and whether somebody uses the window.
void App::after_aside() {
    if (aside_.on) return;
    if (aside_.level > 0 && !opening_ && renderer_.model()) show_level(std::exchange(aside_.level, 0));
    if (!used_at_) return;
    const auto& io = ImGui::GetIO();
    bool touched = io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || io.MouseWheel != 0 || ImGui::IsAnyMouseDown();
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END && !touched; ++key) touched = ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
    if (touched) used_at_ = GetTickCount64();
}

// For Pipeline/render/gpu_turn.py: a window that has stepped aside does not keep the next generation waiting.
void App::tell_aside() const {
    if (!window_ || kept_.empty()) return;
    write_aside();
}

void App::write_aside() const {
    std::error_code none;
    const auto file = cache_ / "aside.json", fresh = cache_ / "aside.json.new";
    {
        std::ofstream out(fresh, std::ios::binary);
        out << nlohmann::json{{"format", "uz.aside/1"}, {"pid", GetCurrentProcessId()}, {"time", std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count()}, {"aside", aside_.on}}.dump();
    }
    std::filesystem::rename(fresh, file, none);
}

// The last picture, as large as it goes into its place.
bool App::still_view(ImVec2 at, ImVec2 size) {
    const auto& still = aside_.still;
    if (!still.picture || !still.width || !still.height) return false;
    const float fit = std::min(size.x / still.width, size.y / still.height), w = still.width * fit, h = still.height * fit;
    const ImVec2 lo{std::floor(at.x + (size.x - w) / 2), std::floor(at.y + (size.y - h) / 2)};
    GetWindowDrawList()->AddImage(texture_of_frame(still.picture.get()), lo, {lo.x + w, lo.y + h});
    return true;
}

void App::aside_view(ImVec2 at, ImVec2 size) {
    auto* draw = GetWindowDrawList();
    if (still_view(at, size)) draw->AddRectFilled(at, {at.x + size.x, at.y + size.y}, IM_COL32(18, 19, 20, 165));
    const auto& job = aside_.job;
    const auto owner = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.id == job.item; });
    std::string what = pieces_of(job);
    if (!job.item.empty()) what += (what.empty() ? "" : kDot) + (owner != library_->entries.end() ? owner->name : job.item.substr(job.item.find_last_of('/') + 1));
    if (what.empty()) what = aside_.name;
    std::string time = elapsed(std::max(0., static_cast<double>(std::time(nullptr)) - job.since));
    if (job.about > 0) time += std::string(kDot) + "usually takes about " + std::to_string(std::max(1L, std::lround(job.about / 60))) + " min";
    const float line = ImGui::GetTextLineHeight(), gap = px(8), pad = px(22), button = ImGui::GetFrameHeight() + px(8);
    const float wide = std::min(px(420), size.x - px(16)), high = pad * 2 + line * 4 + gap * 3 + px(18) + button;
    const ImVec2 lo{std::round(at.x + (size.x - wide) / 2), std::round(at.y + (size.y - high) / 2)};
    draw->AddRectFilled(lo, {lo.x + wide, lo.y + high}, kPanel, px(8));
    draw->AddRect(lo, {lo.x + wide, lo.y + high}, kLine, px(8));
    float y = lo.y + pad;
    const auto say = [&](const std::string& words, ImU32 color) {
        const auto text = clipped(words, wide - px(24));
        draw->AddText({std::round(lo.x + (wide - ImGui::CalcTextSize(text.c_str()).x) / 2), y}, color, text.c_str());
        y += line + gap;
    };
    ImGui::PushFont(bold(), 0);
    say("A high is being made", kText);
    ImGui::PopFont();
    if (!what.empty()) say(what, kText);
    say(time, kDim);
    say("Nothing is drawn meanwhile: the card is all its own.", kFaint);
    const float asked = std::min(px(220), wide - px(24));
    ImGui::SetCursorScreenPos({std::round(lo.x + (wide - asked) / 2), lo.y + high - pad - button});
    if (ImGui::Button("Use the catalogue now", {asked, button})) use_now();
}

}  // namespace catalog
