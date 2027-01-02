// The paint of the open model while it is being made: its newest maps on the model within a second or two of being written, what is new in them lit for a moment, and the versions before it on a bar.
#include "app.hpp"
#include "icons.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

using ImGui::GetWindowDrawList;

namespace catalog {

namespace {

constexpr ULONGLONG kLook = 400, kSeldom = 3000;   // milliseconds between two looks at the folders; while nobody is at it
constexpr double kAsleep = 7200;                   // seconds without a word: nobody is at it
constexpr ImU32 kFresh = IM_COL32(255, 150, 46, 255);

double today() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

double last_word(const PaintState& s) { return std::max(s.told, s.versions.empty() ? 0 : s.versions.back().time); }

int total_of(const PaintState& s) { return !s.versions.empty() && s.versions.back().total ? s.versions.back().total : static_cast<int>(s.materials.size()); }

}  // namespace

bool App::paint_seen() const {
    return !aside_.on && !paint_.folders.empty() && paint_.id == open_id() && renderer_.model() && !arriving() && !in_moves() && !in_scene() && !in_screenshots() && !in_effect() && !in_hologram() && (!in_process() || on_model());
}

ULONGLONG App::paint_due() const {
    if (!paint_seen()) return 0;
    ULONGLONG due = paint_.looking ? 0 : paint_.next;
    if (paint_.line.playing() && !paint_.loading) {
        const auto step = GetTickCount64() + static_cast<ULONGLONG>(std::max(0., paint_.line.wait()) * 1000) + 1;
        due = due ? std::min(due, step) : step;
    }
    return due;
}

void App::drop_paint() {   // what of it is on the card
    ++paint_.round;
    paint_.laid.clear();
    paint_.lit.clear();
    paint_.loading = paint_.on = false;
}

void App::tend_paint() {
    if (paint_.id != open_id() || paint_.folders != shown_.paints) {
        if (paint_.on && paint_.id == open_id()) renderer_.paint({}), model_changed_ = true;
        drop_paint();
        paint_ = LivePaint{.id = open_id(), .folders = shown_.paints, .round = paint_.round, .since = today()};
    }
    if (!paint_seen()) return void(paint_.ticked = 0);
    const auto now = GetTickCount64();
    if (!paint_.looking && now >= paint_.next) {
        paint_.looking = true;
        notes_->post([this, root = root_, folders = paint_.folders]() -> Worker::Apply {
            std::vector<PaintState> states;
            for (const auto& f : folders) states.push_back(read_paint(root / wide(f.folder), f.set));
            return [this, states, folders] {
                if (folders != paint_.folders) return;   // of another model
                paint_.looking = false;
                double word = 0;
                for (const auto& s : states) word = std::max(word, last_word(s));
                paint_.next = GetTickCount64() + (today() - word > kAsleep ? kSeldom : kLook);
                if (states == paint_.states) return;
                paint_.states = states;
                paint_.moments = paint_moments(paint_.states);
                paint_.line.grow(static_cast<int>(paint_.moments.size()));
                wake();
            };
        });
    }
    std::string doing;   // with its seconds, which go on in the panel
    for (const auto& s : paint_.states) doing += paint_doing(s, today());
    if (doing != paint_.doing) paint_.doing = doing, wake();
    const auto before = std::exchange(paint_.ticked, now);
    if (before && !paint_.loading && paint_.line.tick((now - before) / 1000.)) wake();
    lay_paint();
}

void App::lay_paint() {   // what the bar stands on, one set after the other
    if (paint_.loading || paint_.states.empty()) return;
    const auto sets = paint_.states.size();
    paint_.laid.resize(sets);
    const auto want = paint_at(paint_.moments, paint_.line.at(), sets);
    bool other = false;
    for (std::size_t s = 0; s < sets; ++s) {
        const auto& state = paint_.states[s];
        auto& laid = paint_.laid[s];
        const bool own = want[s] < 0 || (paint_.line.following() && paint_gives_way(state, shown_.time, renderer_.own_paint(), today()));
        if (laid.shown == own && laid.version.number) laid.shown = !own, other = true;
        if (own) continue;
        const auto& version = state.versions[want[s]];
        if (laid.version.number == version.number && laid.version.time == version.time) continue;
        if (laid.version.number == version.number && !laid.version.folder.empty() && version.folder.empty()) {   // its large maps were cleared away, and its small ones were written a moment later: what lies there is the same, and better
            laid.version = version;
            continue;
        }
        const bool forward = version.time > laid.version.time && (laid.version.number || version.time >= paint_.since);   // what was there when the model was opened is not new
        std::optional<PaintVersion> before;
        if (want[s] > 0) before = state.versions[want[s] - 1];
        for (int v = 0; forward && laid.version.number && v < want[s]; ++v) if (state.versions[v].number == laid.version.number) before = state.versions[v];   // more than one came at once
        paint_.loading = true;
        notes_->post([this, s, version, before, set = state.set, round = paint_.round, forward]() -> Worker::Apply {
            std::shared_ptr<PaintPictures> pictures;
            try { pictures = std::make_shared<PaintPictures>(load_paint(version, set, before ? &*before : nullptr)); } catch (const std::exception&) {}   // it was taken away meanwhile: the next look tells of another one
            return [=, this] {
                if (round != paint_.round) return;
                if (!pictures) return void(paint_.loading = false);
                loads_->post([=, this]() -> Worker::Apply {   // the one thread that brings things to the card beside the drawing
                    auto maps = std::make_shared<Renderer::PaintMaps>();
                    std::string wrong;
                    try { *maps = renderer_.bring_paint(set, *pictures); } catch (const std::exception& e) { wrong = e.what(); }
                    return [=, this, share = pictures->share] {
                        if (round != paint_.round) return;
                        if (!wrong.empty()) {   // the card is full: not again at once
                            paint_.loading = false;
                            return fall::note("a paint does not fit on the card: %s", wrong.c_str());
                        }
                        renderer_.finish_paint(*maps);
                        paint_.laid[s] = {version, *maps, true};
                        paint_.loading = false;
                        fall::note("paint %s %d on the card, %.2f s after it was written", set.c_str(), version.number, today() - version.time);
                        if (version.time >= paint_.since && paint_.line.following() && paint_.told.size() < 500) paint_.told.push_back({set, version.number, today() - version.time, forward && share > 0});
                        if (forward && share > 0) paint_.lit = set, paint_.lit_at = clock();
                        show_paint();
                        lay_paint();
                    };
                });
            };
        });
        break;
    }
    if (other) show_paint();
}

void App::show_paint() {   // on the model that is open, also when it has just come again
    if (paint_.id != open_id() || !renderer_.model()) return;
    std::vector<Renderer::PaintMaps> sets;
    for (const auto& laid : paint_.laid) if (laid.shown && laid.version.number) sets.push_back(laid.maps);
    if (sets.empty() && !paint_.on) return;
    renderer_.paint(sets);
    paint_.on = !sets.empty();
    paint_.bright = -1;
    model_changed_ = true;
    wake();
}

bool App::light_paint() {   // true: what is new stands out in this picture
    if (paint_.lit.empty()) return false;
    const auto now = clock();
    const float light = now < paint_.lit_at ? 0 : fresh_light((now - paint_.lit_at) / 1000.);
    if (light != paint_.bright) {
        renderer_.paint_light(paint_.lit, light);
        paint_.bright = light;
        model_changed_ = true;
    }
    if (light <= 0 && now != paint_.lit_at) paint_.lit.clear();
    wake();
    return true;
}

// The steps of what is being made, over the foot of the model; `at` is the middle of its lower edge. True: another step is asked for. The arrows, Home and End do the same.
bool App::timeline_bar(const char* id, Timeline& line, ImVec2 at, float wide, const std::string& text) {
    if (line.count() < 1) return false;
    const auto was = std::pair{line.at(), line.following()};
    ImGui::PushID(id);
    const auto& style = ImGui::GetStyle();
    const float high = ImGui::GetFrameHeight(), pad = px(8), live = ImGui::CalcTextSize("live").x + px(34), words = std::min(ImGui::CalcTextSize(text.c_str()).x, wide * .45f);
    const ImVec2 lo{at.x - wide / 2, at.y - high - pad * 2}, hi{at.x + wide / 2, at.y};
    auto* draw = GetWindowDrawList();
    draw->AddRectFilled(lo, hi, IM_COL32(18, 19, 20, 215), px(6));
    ImGui::SetCursorScreenPos({lo.x + pad, lo.y + pad});
    if (icon_button(line.playing() ? Choice{Icon::Pause, "Pause"} : Choice{Icon::Play, "Play", "how it came about, from here on"})) line.playing() ? line.pause() : line.play();
    ImGui::SameLine();
    int step = line.at() + 1;
    ImGui::SetNextItemWidth(std::max(px(60), hi.x - ImGui::GetCursorScreenPos().x - live - words - pad - style.ItemSpacing.x * 2));
    ImGui::BeginDisabled(line.count() < 2);
    if (ImGui::SliderInt("##step", &step, 1, std::max(2, line.count()), "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) line.go(step - 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(clipped(text, words + 1).c_str());
    const ImVec2 to{hi.x - live, lo.y + pad};
    ImGui::SetCursorScreenPos(to);
    if (ImGui::InvisibleButton("live", {live - pad, high})) line.live();
    const bool over = ImGui::IsItemHovered();
    if (over) ImGui::SetTooltip("Follow the newest");
    const ImU32 ink = line.following() ? kFresh : over ? kText : kDim;
    draw->AddCircleFilled({to.x + px(8), to.y + high / 2}, px(4), ink);
    draw->AddText({to.x + px(18), to.y + style.FramePadding.y}, line.following() ? kText : ink, "live");
    if (const auto& io = ImGui::GetIO(); !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt && !ImGui::IsAnyItemActive()) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) line.go(line.at() - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) line.at() + 1 >= line.count() - 1 ? line.live() : line.go(line.at() + 1);
        if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) line.go(0);
        if (ImGui::IsKeyPressed(ImGuiKey_End, false)) line.live();
    }
    ImGui::PopID();
    if (was == std::pair{line.at(), line.following()}) return false;
    wake();
    return true;
}

float App::paint_bar_top(ImVec2 size) const {   // over the foot of the view; 0: there is no bar
    if (!paint_seen() || paint_.moments.empty() || view_.mode == Mode::Uv || filming() || size.x - px(40) < px(260)) return 0;
    return px(14) + std::max(0.f, tiles_high_) + ImGui::GetFrameHeight() + px(16);
}

void App::paint_bar(ImVec2 at, ImVec2 size) {
    if (!paint_bar_top(size)) return;
    const float wide = std::min(px(560), size.x - px(40));
    const auto& seen = paint_.moments[std::max(0, paint_.line.at())];
    const auto& state = paint_.states[seen.set];
    const std::string text = state.set + ' ' + std::to_string(state.versions[seen.version].done.size()) + '/' + std::to_string(total_of(state)) + ", " + clock_of(seen.time);
    const float foot = at.y + size.y - px(14) - std::max(0.f, tiles_high_);
    if (timeline_bar("paint", paint_.line, {at.x + size.x / 2, foot}, wide, text)) lay_paint();
}

void App::paint_section() {
    if (!paint_seen() || paint_.states.empty() || !section("paint", "Paint")) return;
    if (!ImGui::BeginTable("paint", 2, ImGuiTableFlags_BordersInnerH)) return;
    const auto line = [](const char* name, const std::string& value, ImU32 ink = kText) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextUnformatted(name);
        ImGui::PopStyleColor();
        ImGui::TableNextColumn();
        ImGui::PushStyleColor(ImGuiCol_Text, ink);
        ImGui::TextWrapped("%s", value.c_str());
        ImGui::PopStyleColor();
    };
    bool busy = false;
    for (const auto& s : paint_.states) if (const auto doing = paint_doing(s, today()); !doing.empty()) busy = true, line("Now", s.set + ": " + doing, kFresh);
    if (!busy) line("Now", "nobody paints at the moment", kDim);
    for (const auto& s : paint_.states) {
        const int of = total_of(s), done = s.versions.empty() ? 0 : static_cast<int>(s.versions.back().done.size());
        line(s.set.c_str(), std::to_string(done) + " of " + std::to_string(of) + " materials");
        share_bar(GetWindowDrawList(), ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, px(3), of ? static_cast<float>(done) / of : 0);
        ImGui::Dummy({1, px(5)});
    }
    if (!paint_.moments.empty()) {
        const auto& seen = paint_.moments[std::max(0, paint_.line.at())];
        line("Seen", std::to_string(paint_.line.at() + 1) + " of " + std::to_string(paint_.moments.size()) + ", " + clock_of(seen.time));
    }
    ImGui::EndTable();
}

}  // namespace catalog
