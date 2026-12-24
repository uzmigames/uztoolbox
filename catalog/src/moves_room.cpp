#include "moves_room.hpp"
#include "ui_parts.hpp"

#include <imgui_internal.h>
#include <shellapi.h>
#include <xinput.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr float kRound = 6.2831853f;
constexpr ImU32 kLeft = IM_COL32(0x6f, 0xb4, 0xe8, 255), kRight = IM_COL32(0xe8, 0x9a, 0x6f, 255);

std::string text_of(const char* format, double value) {
    char s[48];
    std::snprintf(s, sizeof s, format, value);
    return s;
}

const std::pair<const char*, int> kKeys[] = {{"shift", VK_SHIFT}, {"ctrl", VK_CONTROL}, {"alt", VK_MENU}, {"space", VK_SPACE}, {"tab", VK_TAB}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT},
                                             {"right", VK_RIGHT}, {"mouse left", VK_LBUTTON}, {"mouse right", VK_RBUTTON}, {"mouse middle", VK_MBUTTON}};
const std::pair<const char*, WORD> kPad[] = {{"pad a", XINPUT_GAMEPAD_A}, {"pad b", XINPUT_GAMEPAD_B}, {"pad x", XINPUT_GAMEPAD_X}, {"pad y", XINPUT_GAMEPAD_Y}, {"pad lb", XINPUT_GAMEPAD_LEFT_SHOULDER},
                                             {"pad rb", XINPUT_GAMEPAD_RIGHT_SHOULDER}, {"pad ls", XINPUT_GAMEPAD_LEFT_THUMB}, {"pad rs", XINPUT_GAMEPAD_RIGHT_THUMB}, {"pad start", XINPUT_GAMEPAD_START},
                                             {"pad back", XINPUT_GAMEPAD_BACK}, {"pad up", XINPUT_GAMEPAD_DPAD_UP}, {"pad down", XINPUT_GAMEPAD_DPAD_DOWN}, {"pad left", XINPUT_GAMEPAD_DPAD_LEFT}, {"pad right", XINPUT_GAMEPAD_DPAD_RIGHT}};

bool toggle(const char* name, bool on) {   // true: pressed
    ImGui::PushStyleColor(ImGuiCol_Button, on ? kSelected : kRaised);
    ImGui::PushStyleColor(ImGuiCol_Text, on ? kAccent : kDim);
    const bool pressed = ImGui::Button(name);
    ImGui::PopStyleColor(2);
    return pressed;
}

}  // namespace

struct MovesRoom::Loaded { Library3 library; std::map<std::string, Picture> maps; };

MovesRoom::MovesRoom(Renderer& renderer, std::filesystem::path folder, HWND window) : renderer_(&renderer), folder_(std::move(folder)), window_(window) {
    for (int i = -2; i <= 2; ++i) {   // a wall behind the stage, in five pieces: something to see the height against
        const float a = i * .42f + 3.1415927f;
        stage_.blocks.push_back({Block::Kind::Box, {std::sin(a) * 6.6f, 0, std::cos(a) * 6.6f}, {2.5f, 2.6f + (i % 2 ? -.6f : 0), .25f}, a, {.21f, .205f, .20f}});
    }
    stage_.edge = 200;
}

MovesRoom::~MovesRoom() { hold_mouse(false); }

void MovesRoom::load(Worker& worker) {
    if (asked_) return;
    asked_ = true;
    status_ = "The animations are being read.";
    worker.post([this, folder = folder_]() -> Worker::Apply {
        auto got = std::make_shared<Loaded>();
        std::string failed;
        try {
            got->library = load_moves(folder);
            for (const auto& [kind, file] : got->library.body.maps) got->maps[kind] = read_picture(folder / file);
        } catch (const std::exception& e) { failed = e.what(); }
        return [this, got, failed] {
            status_ = failed;
            if (!failed.empty()) return;
            try {
                library_ = std::make_unique<Library3>(std::move(got->library));
                arena_ = std::make_unique<Arena>(*renderer_);
                arena_->set_body(library_->skeleton, library_->body, got->maps);
                library_->body = {};   // it is on the card now
                game_ = std::make_unique<Game>(library_->skeleton, library_->moves, folder_ / "Play", folder_ / "Play/tuning.json");
            } catch (const std::exception& e) { library_.reset(); status_ = e.what(); return; }
            if (const auto* clip = library_->moves.clip(wanted_)) choose(*clip);
        };
    });
}

// ---- time

void MovesRoom::choose(const ClipInfo& clip) {
    clip_ = static_cast<int>(&clip - library_->moves.clips.data());
    at_ = rest_ = 0;
    playing_ = true;
    mode_ = Mode::Clip;
    hold_mouse(false);
}

void MovesRoom::show_clip(const std::string& id, float seconds, bool on_its_way) {
    if (!ready()) throw std::runtime_error(status_);
    const auto* clip = library_->moves.clip(id);
    if (!clip) throw std::runtime_error("no animation called " + id);
    choose(*clip);
    on_its_way_ = on_its_way;
    at_ = seconds * kMotionRate;
    playing_ = false;
}

void MovesRoom::show_game() { mode_ = Mode::Game; }

void MovesRoom::start_with(const std::string& id) {
    if (id == "game") show_game();
    else if (!ready()) wanted_ = id;
    else if (const auto* clip = library_->moves.clip(id)) choose(*clip);
}

void MovesRoom::set_value(const std::string& name, double value) {
    if (!ready()) throw std::runtime_error(status_);
    for (auto& t : game_->tunables()) if (t.name == name) { t.value = value; return; }
    throw std::runtime_error("the script has no value called " + name);
}

bool MovesRoom::running() const { return ready() && (mode_ == Mode::Game || playing_); }

void MovesRoom::leave() { hold_mouse(false); }

void MovesRoom::advance(float seconds) {
    if (!ready()) return;
    if (mode_ == Mode::Game) {
        if (const auto now = GetTickCount64(); now - looked_ > 300) { looked_ = now; game_->refresh(); }
        game_->tick(keys_now(), seconds);
        return;
    }
    const auto& clip = library_->moves.clips[clip_];
    if (!playing_) return;
    at_ += seconds * speed_ * kMotionRate;
    if (clip.loop) {
        const float rounds = on_its_way_ && clip.way > .1f ? std::ceil(12 / clip.way) : 1;   // on its way it goes a dozen metres, then from the start again
        if (at_ >= rounds * clip.frames) at_ = std::fmod(at_, rounds * clip.frames);
    } else if (at_ > clip.frames - 1) {
        at_ = clip.frames - 1.f;
        rest_ += seconds;
        if (rest_ > .7f) at_ = rest_ = 0;
    }
}

Input MovesRoom::keys_now() {
    Input in;
    if (!window_ || GetForegroundWindow() != window_) { hold_mouse(false); return in; }
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) hold_mouse(false);
    if (held_) {
        const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        for (char c = 'A'; c <= 'Z'; ++c) if (down(c)) in.down.insert(std::string(1, static_cast<char>(c - 'A' + 'a')));
        for (char c = '0'; c <= '9'; ++c) if (down(c)) in.down.insert(std::string(1, c));
        for (const auto& [name, key] : kKeys) if (down(key)) in.down.insert(name);
        POINT at;
        RECT inside;
        GetClientRect(window_, &inside);
        POINT middle{(inside.right - inside.left) / 2, (inside.bottom - inside.top) / 2};
        ClientToScreen(window_, &middle);
        if (GetCursorPos(&at)) { in.turn_x = static_cast<float>(at.x - middle.x); in.turn_y = static_cast<float>(at.y - middle.y); SetCursorPos(middle.x, middle.y); }
        in.wheel = wheel_;
    }
    wheel_ = 0;
    if (const auto now = GetTickCount64(); now >= pad_asked_) {
        XINPUT_STATE pad{};
        if (XInputGetState(0, &pad) != ERROR_SUCCESS) pad_asked_ = now + 2000;   // asking for one that is not there takes time
        else {
            const auto axis = [](SHORT v) { const float x = std::clamp(v / 32767.f, -1.f, 1.f), a = std::abs(x); return a < .2f ? 0.f : std::copysign((a - .2f) / .8f, x); };
            in.stick[0] = axis(pad.Gamepad.sThumbLX); in.stick[1] = axis(pad.Gamepad.sThumbLY);
            in.stick[2] = axis(pad.Gamepad.sThumbRX); in.stick[3] = axis(pad.Gamepad.sThumbRY);
            in.triggers[0] = pad.Gamepad.bLeftTrigger / 255.f; in.triggers[1] = pad.Gamepad.bRightTrigger / 255.f;
            for (const auto& [name, bit] : kPad) if (pad.Gamepad.wButtons & bit) in.down.insert(name);
        }
    }
    return in;
}

void MovesRoom::hold_mouse(bool on) {
    if (on == held_ || !window_) return;
    held_ = on;
    if (on) {
        GetCursorPos(&back_to_);
        RECT inside;
        GetClientRect(window_, &inside);
        POINT middle{(inside.right - inside.left) / 2, (inside.bottom - inside.top) / 2};
        ClientToScreen(window_, &middle);
        SetCursorPos(middle.x, middle.y);
    } else SetCursorPos(back_to_.x, back_to_.y);
}

// ---- the list

void MovesRoom::list(float width) {
    if (!ready()) { ImGui::TextWrapped("%s", status_.c_str()); return; }
    const auto& clips = library_->moves.clips;
    const float little = ImGui::GetStyle().FontSizeBase * .82f;
    ImGui::BeginChild("clips");
    auto* draw = GetWindowDrawList();   // of the list itself: cut off at its edges
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(1)});
    const auto title = [&](const std::string& key, const std::string& name, int count, float indent, bool strong) {   // false: closed
        const auto at = ImGui::GetCursorScreenPos();
        const float high = ImGui::GetTextLineHeight() + px(strong ? 12.f : 8.f), wide = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(key.c_str());
        if (ImGui::InvisibleButton("title", {wide, high}) && !closed_.erase(key)) closed_.insert(key);
        const bool over = ImGui::IsItemHovered(), open = !closed_.contains(key);
        ImGui::PopID();
        const float y = at.y + (high - ImGui::GetTextLineHeight()) / 2, x = at.x + indent;
        ImGui::RenderArrow(draw, {x, y + px(2)}, kDim, open ? ImGuiDir_Down : ImGuiDir_Right, .7f);
        ImGui::PushFont(strong ? bold() : nullptr, 0);
        draw->AddText({x + px(18), y}, strong ? kAccent : over ? kText : kDim, name.c_str());
        ImGui::PopFont();
        ImGui::PushFont(nullptr, little);
        const auto number = std::to_string(count);
        draw->AddText({at.x + wide - ImGui::CalcTextSize(number.c_str()).x - px(8), y + px(2)}, kDim, number.c_str());
        ImGui::PopFont();
        return open;
    };
    std::vector<std::string> tops;
    for (const auto& c : clips) if (std::find(tops.begin(), tops.end(), c.path[0]) == tops.end()) tops.push_back(c.path[0]);
    for (const auto& top : tops) {
        const auto within = [&](const ClipInfo& c, const std::string& sub) { return c.path[0] == top && (sub.empty() || (c.path.size() > 1 && c.path[1] == sub)); };
        if (!title(top, top, static_cast<int>(std::count_if(clips.begin(), clips.end(), [&](const ClipInfo& c) { return within(c, ""); })), 0, true)) continue;
        std::vector<std::string> subs;
        for (const auto& c : clips) if (within(c, "") && c.path.size() > 1 && std::find(subs.begin(), subs.end(), c.path[1]) == subs.end()) subs.push_back(c.path[1]);
        for (const auto& sub : subs) {
            if (!title(top + '/' + sub, sub, static_cast<int>(std::count_if(clips.begin(), clips.end(), [&](const ClipInfo& c) { return within(c, sub); })), px(12), false)) continue;
            for (const auto& c : clips) {
                if (!within(c, sub)) continue;
                const auto at = ImGui::GetCursorScreenPos();
                const float high = ImGui::GetTextLineHeight() + px(7), wide = ImGui::GetContentRegionAvail().x;
                ImGui::PushID(c.id.c_str());
                const bool on = mode_ == Mode::Clip && &c == &clips[clip_];
                if (ImGui::InvisibleButton("clip", {wide, high})) choose(c);
                const bool over = ImGui::IsItemHovered();
                if (on && reveal_) { ImGui::SetScrollHereY(); reveal_ = false; }
                ImGui::PopID();
                if (on || over) draw->AddRectFilled(at, {at.x + wide, at.y + high}, on ? kSelected : kRaised, px(4));
                const float y = at.y + (high - ImGui::GetTextLineHeight()) / 2;
                const auto tail = c.speed > .1f ? text_of("%.1f m/s", c.speed) : text_of("%.1f s", c.seconds());
                ImGui::PushFont(nullptr, little);
                const float tail_wide = ImGui::CalcTextSize(tail.c_str()).x;
                draw->AddText({at.x + wide - tail_wide - px(8), y + px(2)}, kDim, tail.c_str());
                ImGui::PopFont();
                draw->AddText({at.x + px(30), y}, on ? kAccent : kText, clipped(c.title, wide - px(46) - tail_wide).c_str());
            }
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    (void)width;
}

// ---- the picture

void MovesRoom::clip_scene(int width, int height) {
    if (world_shown_ != 0) { arena_->set_world(stage_); world_shown_ = 0; }
    const auto& m = library_->moves;
    const auto& clip = m.clips[clip_];
    const Root way = on_its_way_ ? m.way(clip, at_) : Root{};
    root_ = {way.x, 0, way.z};
    stand_body(library_->skeleton, root_, looking(way.look), m.pose(clip, at_), places_, turns_);
    const Vec3 to = (on_its_way_ && follow_ ? root_ : Vec3{}) + Vec3{0, .92f, 0};
    eye_ = {to + Vec3{std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), std::cos(yaw_) * std::cos(pitch_)} * away_, to, 32};
    eye_.at.y = std::max(eye_.at.y, .06f);
    skin(library_->skeleton, places_, turns_, skin_);
    picture_ = arena_->draw({eye_, root_, true}, skin_, width, height);
}

void MovesRoom::game_scene(int width, int height) {
    if (world_shown_ != game_->world_version()) { arena_->set_world(game_->world()); world_shown_ = game_->world_version(); }
    eye_ = game_->eye();
    places_ = game_->places();
    root_ = game_->at();
    skin(library_->skeleton, places_, game_->turns(), skin_);
    picture_ = arena_->draw({eye_, root_, false}, skin_, width, height);
}

void MovesRoom::overlay(const Eye& eye, ImVec2 lo, ImVec2 hi) {
    auto* draw = GetWindowDrawList();
    const float w = hi.x - lo.x, h = hi.y - lo.y;
    const auto line_to = [&](const Vec3& a, const Vec3& b, ImU32 colour, float thick) {
        float ax, ay, bx, by;
        if (seen_at(eye, a, w, h, ax, ay) && seen_at(eye, b, w, h, bx, by)) draw->AddLine({lo.x + ax, lo.y + ay}, {lo.x + bx, lo.y + by}, colour, thick);
    };
    const auto dot_at = [&](const Vec3& a, ImU32 colour, float size) { float x, y; if (seen_at(eye, a, w, h, x, y)) draw->AddCircleFilled({lo.x + x, lo.y + y}, size, colour); };
    const auto& s = library_->skeleton;
    if (bones_) {
        for (const int i : s.moving) {
            const int p = s.parent[i];
            if (p > 0) line_to(places_[p], places_[i], IM_COL32(255, 225, 150, 230), px(1.6f));
            dot_at(places_[i], IM_COL32(255, 240, 200, 255), px(2.4f));
        }
    }
    if (mode_ == Mode::Clip) {
        const auto& m = library_->moves;
        const auto& clip = m.clips[clip_];
        if (way_ && on_its_way_) {
            const float end = clip.loop ? std::ceil(12 / std::max(clip.way, .1f)) * clip.frames : clip.frames - 1.f;
            Root before = m.way(clip, 0);
            for (float f = 4; f <= std::min(end, 1500.f); f += 4) {
                const Root r = m.way(clip, f);
                line_to({before.x, .01f, before.z}, {r.x, .01f, r.z}, f <= at_ ? kAccent : IM_COL32(0xd6, 0xc9, 0xa6, 110), px(2));
                before = r;
            }
            const Root r = m.way(clip, at_);
            line_to({r.x, .01f, r.z}, Vec3{r.x, .01f, r.z} + ahead(r.look) * .5f, kAccent, px(3));
        }
        if (feet_) {
            const int frame = clip.first + (clip.loop ? static_cast<int>(at_) % clip.frames : std::min(static_cast<int>(at_), clip.frames - 1));
            for (int k = 0; k < 2; ++k) if (m.carries(frame, k)) dot_at({places_[s.bone(k ? "ball_r" : "ball_l")].x, .01f, places_[s.bone(k ? "ball_r" : "ball_l")].z}, k ? kRight : kLeft, px(5));
        }
        return;
    }
    for (const auto& d : game_->drawn()) {
        const ImU32 colour = ImGui::ColorConvertFloat4ToU32({d.colour.x, d.colour.y, d.colour.z, .9f});
        if (d.kind == Drawn::Kind::Dot) { dot_at(d.a, colour, px(d.size)); continue; }
        line_to(d.a, d.b, colour, px(d.size));
        if (d.kind == Drawn::Kind::Arrow) {
            const Vec3 way = d.b - d.a, side = cross(unit(way), {0, 1, 0}) * (length(way) * .28f), neck = d.a + way * .62f;
            line_to(d.b, neck + side, colour, px(d.size));
            line_to(d.b, neck - side, colour, px(d.size));
        }
    }
    if (feet_) for (int k = 0; k < 2; ++k) if (game_->feet().holds(k)) dot_at(places_[s.bone(k ? "ball_r" : "ball_l")], k ? kRight : kLeft, px(4));
}

void MovesRoom::middle(ImVec2 at, ImVec2 size, float bar) {
    toolbar(at, size.x, bar);
    const bool strip = mode_ == Mode::Clip && ready();
    const ImVec2 lo{at.x, at.y + bar}, hi{at.x + size.x, at.y + size.y - (strip ? bar : 0)};
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    column("moves", lo, {hi.x - lo.x, hi.y - lo.y}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!ready()) {
        const auto wide = ImGui::CalcTextSize(status_.c_str());
        GetWindowDrawList()->AddText({(lo.x + hi.x - wide.x) / 2, (lo.y + hi.y) / 2}, kDim, status_.c_str());
        ImGui::End();
        return;
    }
    const int w = std::max(16, static_cast<int>(hi.x - lo.x)), h = std::max(16, static_cast<int>(hi.y - lo.y));
    ImGui::SetCursorScreenPos(lo);
    ImGui::InvisibleButton("view", {hi.x - lo.x, hi.y - lo.y}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto& io = ImGui::GetIO();
    if (mode_ == Mode::Clip) {
        if (ImGui::IsItemActive()) { yaw_ -= io.MouseDelta.x * .008f; pitch_ = std::clamp(pitch_ + io.MouseDelta.y * .008f, -.12f, 1.5f); }
        if (ImGui::IsItemHovered() && io.MouseWheel != 0) away_ = std::clamp(away_ * std::pow(.88f, io.MouseWheel), 1.2f, 16.f);
        clip_scene(w, h);
    } else {
        if (ImGui::IsItemClicked()) hold_mouse(true);
        if (held_) { wheel_ += io.MouseWheel; ImGui::SetMouseCursor(ImGuiMouseCursor_None); }
        game_scene(w, h);
    }
    auto* draw = GetWindowDrawList();
    draw->AddImage(reinterpret_cast<ImTextureID>(picture_), lo, hi);
    draw->PushClipRect(lo, hi, true);
    overlay(eye_, lo, hi);
    if (mode_ == Mode::Game) {
        const auto say = [&](const std::string& text, float y, ImU32 colour) {
            const float wrap = (hi.x - lo.x) * .8f;
            const auto wide = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
            const ImVec2 to{(lo.x + hi.x - wide.x) / 2, y};
            draw->AddRectFilled({to.x - px(12), to.y - px(8)}, {to.x + wide.x + px(12), to.y + wide.y + px(8)}, IM_COL32(20, 20, 22, 215), px(5));
            draw->AddText(nullptr, 0, to, colour, text.c_str(), nullptr, wrap);
        };
        if (!game_->error().empty()) say(game_->error(), lo.y + px(20), kWarn);
        if (!held_ && window_) say("Click to play.  Esc gives the mouse back.", hi.y - px(52), kText);
    }
    draw->PopClipRect();
    ImGui::End();
    if (strip) bottom({at.x, hi.y}, size.x, bar);
}

void MovesRoom::toolbar(ImVec2 at, float width, float height) {
    column("moves toolbar", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY((height - ImGui::GetFrameHeight()) / 2);
    GetWindowDrawList()->AddLine({at.x, at.y + height - 1}, {at.x + width, at.y + height - 1}, kLine);
    static const char* const modes[] = {"clip", "game"};
    if (const int to = segments("mode", modes, 2, static_cast<int>(mode_)); to >= 0) { mode_ = static_cast<Mode>(to); if (mode_ == Mode::Clip) hold_mouse(false); }
    ImGui::SameLine(0, px(18));
    if (mode_ == Mode::Clip) {
        static const char* const ways[] = {"in place", "root motion"};
        if (const int to = segments("ways", ways, 2, on_its_way_); to >= 0) { on_its_way_ = to == 1; at_ = 0; }
        ImGui::SameLine(0, px(18));
        static const char* const sides[] = {"front", "quarter", "side", "back", "above"};
        if (const int side = segments("side", sides, 5, -1); side >= 0) {
            yaw_ = std::array{0.f, .7f, kRound / 4, kRound / 2, 0.f}[side];
            pitch_ = side == 4 ? 1.45f : .12f;
        }
        ImGui::SameLine(0, px(18));
        if (on_its_way_) { if (toggle("follow", follow_)) follow_ = !follow_; ImGui::SameLine(0, px(3)); if (toggle("way", way_)) way_ = !way_; ImGui::SameLine(0, px(3)); }
    }
    if (toggle("feet", feet_)) feet_ = !feet_;
    ImGui::SameLine(0, px(3));
    if (toggle("skeleton", bones_)) bones_ = !bones_;
    ImGui::End();
}

void MovesRoom::bottom(ImVec2 at, float width, float height) {
    column("moves bottom", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    GetWindowDrawList()->AddLine(at, {at.x + width, at.y}, kLine);
    ImGui::SetCursorPosY((height - ImGui::GetFrameHeight()) / 2);
    const auto& clip = library_->moves.clips[clip_];
    if (ImGui::Button(playing_ ? "pause" : "play", {px(58), 0}) || (ImGui::IsKeyPressed(ImGuiKey_Space, false) && !ImGui::GetIO().WantTextInput)) playing_ = !playing_;
    ImGui::SameLine();
    static const char* const speeds[] = {"25%", "50%", "100%"};
    static constexpr float values[] = {.25f, .5f, 1};
    if (const int s = segments("speed", speeds, 3, speed_ == .25f ? 0 : speed_ == .5f ? 1 : 2); s >= 0) speed_ = values[s];
    ImGui::SameLine();
    float seconds = (clip.loop ? std::fmod(at_, static_cast<float>(clip.frames)) : at_) / kMotionRate;
    char shown[48];
    std::snprintf(shown, sizeof shown, "%.2f / %.2f s", seconds, clip.seconds());
    ImGui::SetNextItemWidth(-px(4));
    if (ImGui::SliderFloat("##time", &seconds, 0, clip.seconds(), shown)) { at_ = std::min(seconds * kMotionRate, clip.frames - 1.f); playing_ = false; }
    ImGui::End();
}

// ---- the right column

void MovesRoom::line(const char* name, const std::string& value) {
    ImGui::TextDisabled("%s", name);
    ImGui::SameLine(px(130));
    ImGui::TextWrapped("%s", value.c_str());
}

void MovesRoom::track(const ClipInfo& clip, ImVec2 size) {   // the feet that carry and the speed of the root, over the clip
    const auto lo = ImGui::GetCursorScreenPos();
    auto* draw = GetWindowDrawList();
    const auto& m = library_->moves;
    const float row = px(11);
    for (int k = 0; k < 2; ++k) {
        const float y = lo.y + k * (row + px(4));
        draw->AddRectFilled({lo.x, y}, {lo.x + size.x, y + row}, kRaised, px(2));
        for (int f = 0, from = -1; f <= clip.frames; ++f) {
            const bool on = f < clip.frames && m.carries(clip.first + f, k);
            if (on && from < 0) from = f;
            if (!on && from >= 0) { draw->AddRectFilled({lo.x + size.x * from / clip.frames, y}, {lo.x + size.x * f / clip.frames, y + row}, k ? kRight : kLeft, px(2)); from = -1; }
        }
    }
    const float top = lo.y + 2 * (row + px(4)) + px(4), tall = size.y - (top - lo.y);
    draw->AddRectFilled({lo.x, top}, {lo.x + size.x, top + tall}, kRaised, px(2));
    std::vector<float> speed;
    float most = 1;
    for (int f = 0; f + 1 < clip.frames; f += 2) {
        const Root a = m.root(clip.first + std::max(0, f - 2)), b = m.root(clip.first + std::min(clip.frames - 1, f + 2));
        speed.push_back(std::hypot(b.x - a.x, b.z - a.z) * kMotionRate / (std::min(clip.frames - 1, f + 2) - std::max(0, f - 2)));
        most = std::max(most, speed.back() * 1.15f);
    }
    std::vector<ImVec2> points;
    for (std::size_t i = 0; i < speed.size(); ++i) points.push_back({lo.x + size.x * i / std::max<std::size_t>(1, speed.size() - 1), top + tall * (1 - speed[i] / most)});
    draw->AddPolyline(points.data(), static_cast<int>(points.size()), kAccent, px(1.5f));
    const float now = lo.x + size.x * (clip.loop ? std::fmod(at_, static_cast<float>(clip.frames)) : at_) / clip.frames;
    draw->AddLine({now, lo.y - px(2)}, {now, lo.y + size.y}, kText, px(1));
    ImGui::Dummy(size);
}

void MovesRoom::clip_data() {
    const auto& c = library_->moves.clips[clip_];
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextWrapped("%s", c.title.c_str());
    ImGui::PopFont();
    std::string path;
    for (const auto& p : c.path) path += (path.empty() ? "" : " / ") + p;
    ImGui::TextDisabled("%s", path.c_str());
    ImGui::Spacing();
    line("Name", c.id);
    line("Length", text_of("%.2f s", c.seconds()) + text_of(", %.0f frames at 60", c.frames));
    line("Kind", c.loop ? "loop" : "once");
    if (c.way > .05f) { line("Speed", text_of("%.2f m/s", c.speed)); line("Way", text_of(c.loop ? "%.2f m a round" : "%.2f m", c.way)); }
    if (std::abs(c.turn) >= 1) line("Turn", text_of("%.0f degrees", std::abs(c.turn)) + (c.turn > 0 ? " to the left" : " to the right"));
    line("Feet slide", text_of("%.1f cm/s while they carry", c.slip));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextColored(ImColor(kLeft), "left foot");
    ImGui::SameLine();
    ImGui::TextColored(ImColor(kRight), "right foot");
    ImGui::SameLine();
    ImGui::TextColored(ImColor(kAccent), "speed");
    track(c, {ImGui::GetContentRegionAvail().x, px(96)});
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    line("Skeleton", "Unreal Mannequin, names and axes; 87 bones");
    line("Taken from", c.take);
    if (const auto credit = library_->moves.credit.find(c.source); credit != library_->moves.credit.end()) line("Source", credit->second);
}

void MovesRoom::game_data() {
    auto& g = *game_;
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextUnformatted("Controller");
    ImGui::PopFont();
    ImGui::TextDisabled("Races/Animations/Play/player.lua");
    if (ImGui::Button("open the script")) ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + (folder_ / "Play/player.lua").wstring() + L"\"").c_str(), nullptr, SW_SHOW);
    ImGui::SameLine();
    if (ImGui::Button("start again")) g.restart();
    ImGui::Spacing();
    const bool changed = g.changed();
    ImGui::BeginDisabled(!changed);
    if (ImGui::Button("keep these values")) g.keep();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("as in the script")) g.back_to_usual();
    ImGui::Spacing();
    std::string group;
    bool open = false;
    for (auto& t : g.tunables()) {
        if (t.group != group) {
            group = t.group;
            ImGui::PushFont(bold(), 0);
            open = ImGui::CollapsingHeader(group.c_str(), group == "Movement" || group == "Speed" || group == "Answer" ? ImGuiTreeNodeFlags_DefaultOpen : 0);
            ImGui::PopFont();
        }
        if (!open) continue;
        ImGui::PushID(t.name.c_str());
        const bool other = t.value != t.usual;
        if (t.kind == Tunable::Kind::Switch) {
            bool on = t.value != 0;
            if (ImGui::Checkbox(t.title.c_str(), &on)) t.value = on;
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, other ? kAccent : kDim);
            ImGui::TextUnformatted(t.title.c_str());
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(-1);
            if (t.kind == Tunable::Kind::Choice) {
                if (ImGui::BeginCombo("##value", t.choices[static_cast<std::size_t>(t.value)].c_str())) {
                    for (std::size_t i = 0; i < t.choices.size(); ++i) if (ImGui::Selectable(t.choices[i].c_str(), i == static_cast<std::size_t>(t.value))) t.value = static_cast<double>(i);
                    ImGui::EndCombo();
                }
            } else {
                float v = static_cast<float>(t.value);
                if (ImGui::SliderFloat("##value", &v, static_cast<float>(t.least), static_cast<float>(t.most), "%.2f")) t.value = v;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) t.value = t.usual;
            }
        }
        ImGui::PopID();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    for (const auto& [name, value] : g.facts()) line(name.c_str(), value);
    line("script", text_of("%.2f ms a picture", g.lua_ms()));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextDisabled("%s", g.help().c_str());
}

void MovesRoom::data(ImVec2 at, ImVec2 size) {
    column("moves data", at, size);
    GetWindowDrawList()->AddLine(at, {at.x, at.y + size.y}, kLine);
    if (ready()) mode_ == Mode::Clip ? clip_data() : game_data();
    ImGui::End();
}

// ---- without a window

Picture MovesRoom::film(const std::string& keys, int count, int width, int height, std::string& report) {
    if (!ready()) throw std::runtime_error(status_);
    show_game();
    if (!game_->error().empty()) throw std::runtime_error(game_->error());
    struct Part { Input input; float seconds, mouse; };
    std::vector<Part> parts;
    float all = 0;
    std::istringstream in(keys);
    for (std::string text; std::getline(in, text, ',');) {
        std::istringstream one(text);
        Part p{};
        std::string names;
        if (!(one >> names >> p.seconds) || p.seconds <= 0) throw std::runtime_error("--keys: \"w 1.5, w+d 1, - 2\" with a third number for the mouse, in degrees a second");
        one >> p.mouse;
        std::istringstream each(names);
        for (std::string k; std::getline(each, k, '+');) if (k != "-") p.input.down.insert(k);
        all += p.seconds;
        parts.push_back(std::move(p));
    }
    const int total = std::max(1, static_cast<int>(all * kMotionRate));
    Picture sheet;
    sheet.width = width * count;
    sheet.height = height;
    sheet.rgba.resize(std::size_t(sheet.width) * height * 4);
    const auto& s = library_->skeleton;
    std::vector<Vec3> before, speed;
    double slide = 0, worst_slide = 0, jerk = 0, apart = 0, slow = 0, whole = 0;
    int carried = 0, hard = 0, skims = 0, changes = 0, tick = 0, taken = 0, last = -1;
    std::string worst_at, slid_at, list;
    for (const auto& p : parts) {
        Input input = p.input;
        for (int i = 0; i < static_cast<int>(p.seconds * kMotionRate); ++i, ++tick) {
            input.turn_x = p.mouse / 57.29578f / kMotionRate / .0022f;
            game_->tick(input, 1 / kMotionRate);
            if (!game_->error().empty()) throw std::runtime_error(game_->error());
            slow = std::max(slow, game_->lua_ms());
            whole += game_->lua_ms();
            const auto& now = game_->places();
            const int frame = game_->animator().frame();
            const bool jumped = last >= 0 && (frame < last || frame > last + 4);
            changes += jumped;
            last = frame;
            if (!before.empty()) {
                for (int k = 0; k < 2; ++k) {
                    const int ball = s.bone(k ? "ball_r" : "ball_l");
                    if (now[ball].y - game_->at().y > s.rest_place[ball].y + .015f) continue;   // what is seen on the ground, whatever the clip says
                    const double v = std::hypot(now[ball].x - before[ball].x, now[ball].z - before[ball].z) * kMotionRate * 100;
                    if (v > 250) { ++skims; continue; }   // it swings through, close to the ground
                    slide += v; ++carried;
                    if (v > worst_slide) { worst_slide = v; slid_at = text_of(k ? "right at %.2f s" : "left at %.2f s", tick / kMotionRate) + (game_->animator().carries(k) ? ", carries" : ", free") + (game_->feet().holds(k) ? ", held" : ""); }
                }
                std::vector<Vec3> v(now.size());
                for (std::size_t b = 0; b < now.size(); ++b) v[b] = (now[b] - before[b]) * kMotionRate;
                if (!speed.empty()) {
                    double most = 0;
                    for (const int b : s.moving) {
                        const double a = length(v[b] - speed[b]) * kMotionRate;
                        most = std::max(most, a);
                        if (a > jerk) { jerk = a; worst_at = s.names[b] + text_of(" at %.2f s", tick / kMotionRate); }
                    }
                    hard += most > 300;
                }
                speed = std::move(v);
            }
            before = now;
            for (const auto& [name, value] : game_->facts()) if (name.starts_with("body from")) apart = std::max(apart, std::stod(value));
            if (jumped) list += text_of("%.2f s ", tick / kMotionRate) + library_->moves.spans[std::max(0, library_->moves.span_of(frame))].take + "; ";
            if (taken < count && tick >= (taken + 1) * total / count - 1) {
                game_scene(width, height);
                const auto one = renderer_->read_back(arena_->drawn());
                for (int y = 0; y < height; ++y) std::copy_n(one.rgba.begin() + std::ptrdiff_t(y) * width * 4, width * 4, sheet.rgba.begin() + (std::ptrdiff_t(y) * sheet.width + std::ptrdiff_t(taken) * width) * 4);
                ++taken;
            }
        }
    }
    char text[640];
    std::snprintf(text, sizeof text, "%.1f s, %d changes of clip; feet on the ground slide %.1f cm/s, at most %.0f, %s; %d ticks a foot skims; %d jolts over 300 m/s2, hardest %.0f, %s; body from controller at most %.0f cm; a tick %.2f ms, at most %.2f; ends at %.2f %.2f %.2f\n",
                  tick / kMotionRate, changes, carried ? slide / carried : 0., worst_slide, slid_at.c_str(), skims, hard, jerk, worst_at.c_str(), apart, whole / std::max(1, tick), slow, game_->at().x, game_->at().y, game_->at().z);
    report = text + list;
    return sheet;
}

}  // namespace catalog
