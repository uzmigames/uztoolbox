// The blocks of the window, what pulls and closes them, and the line at the foot. What is in the side bar of the activities: app_activity.cpp.
#include "agent/panel.h"
#include "app.hpp"
#include "icons.hpp"
#include "recorder.hpp"
#include "ui_parts.hpp"
#include "version.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <numbers>

using namespace ImGui;

namespace catalog {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// What is outside of a rounded corner gets the colour behind the blocks: a window of Dear ImGui, or a picture in it, has none of its own there.
void corner(ImDrawList* draw, ImVec2 at, float x, float y, float radius) {
    const float start = x > 0 ? (y > 0 ? kPi : kPi * .5f) : (y > 0 ? kPi * 1.5f : 0);
    draw->PathLineTo(at);
    draw->PathArcTo({at.x + x * radius, at.y + y * radius}, radius, start + kPi * .5f, start);
    draw->PathFillConcave(kBehind);
}

void block_edge(ImDrawList* draw, ImVec2 lo, ImVec2 hi, float radius) {
    for (const float x : {1.f, -1.f}) for (const float y : {1.f, -1.f}) corner(draw, {x > 0 ? lo.x : hi.x, y > 0 ? lo.y : hi.y}, x, y, radius);
    draw->AddRect(lo, hi, kEdge, radius);
}

constexpr ImGuiWindowFlags kLoose = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground;

void begin_loose(const char* name, ImVec2 at, ImVec2 size, ImGuiWindowFlags more = 0) {   // over the blocks, which never come to the front
    SetNextWindowPos(at);
    SetNextWindowSize(size);
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    Begin(name, nullptr, kLoose | more);
    PopStyleVar(3);
}

}  // namespace

Frame frame_of(ImVec2 screen, float scale, const Sides& sides, float bar, int has_below, bool has_panel) {
    const auto px = [&](float x) { return std::round(x * scale); };
    const float gap = px(kGap), foot = px(kStatusHigh), high = std::max(1.f, screen.y - foot);
    Frame f;
    f.status = {{0, high}, {screen.x, foot}};
    f.activity = {{gap, 0}, {px(kActivityWide), high}};
    float left = f.activity.end().x, right = screen.x - gap;
    const float least = px(360);   // of the model: a small window makes the sides narrower first
    const bool panel = has_panel && sides.panel;
    float list = sides.list ? px(std::clamp(sides.list_wide, kNarrowest, kWidest)) : 0, data = panel ? px(std::clamp(sides.panel_wide, kNarrowest, kWidest)) : 0;
    const float grip = px(kGrip);
    if (!sides.list) {
        f.list_grip = {{left, 0}, {grip, high}};
        left += grip;
    }
    if (has_panel && !panel) {
        f.panel_grip = {{right - grip, 0}, {grip, high}};
        right -= grip + gap;
    }
    const float over = list + data + least + gap * (panel ? 2 : 1) - (right - left);
    if (over > 0) {
        const float all = std::max(1.f, list + data), keep = std::max(0.f, all - over) / all;
        if (list > 0) list = std::max(px(180), std::floor(list * keep));
        if (data > 0) data = std::max(px(180), std::floor(data * keep));
    }
    if (list > 0) f.list = {{left, 0}, {list, high}};
    left += list + gap;
    if (data > 0) f.panel = {{right - data, 0}, {data, high}};
    right -= data > 0 ? data + gap : 0;
    float below = has_below && sides.below ? bar : 0;
    if (below > 0 && has_below > 1) below += px(std::clamp(sides.below_high, 0.f, std::max(0.f, std::min(kHighest, (high - bar) / scale - 260))));
    const float wide = std::max(px(120), right - left);
    if (below > 0) f.below = {{left, high - below}, {wide, below}};
    f.model = {{left, 0}, {wide, high - (below > 0 ? below + gap : 0)}};
    const float tall = std::min(px(kGripHigh), f.model.size.y), middle = std::round((f.model.size.y - tall) / 2);
    if (sides.list) f.list_grip = {{f.model.at.x, middle}, {grip, tall}};
    if (panel) f.panel_grip = {{f.model.end().x - grip, middle}, {grip, tall}};
    return f;
}

void share_foot(std::vector<Cell>& cells, float room, float apart) {
    std::vector<Cell*> served;
    for (auto& c : cells) { c.wide = 0; served.push_back(&c); }
    std::stable_sort(served.begin(), served.end(), [](const Cell* a, const Cell* b) { return a->rank < b->rank; });
    float used = 0;
    for (auto* c : served) {
        const float least = c->least > 0 ? std::min(c->least, c->whole) : c->whole, takes = least + (used > 0 ? apart : 0);
        if (least <= 0 || used + takes > room) continue;
        c->wide = least;
        used += takes;
    }
    for (auto* c : served) {
        if (c->wide <= 0) continue;
        const float more = std::floor(std::min(c->whole - c->wide, room - used));
        if (more <= 0) continue;
        c->wide += more;
        used += more;
    }
}

// Claude has the window (owner 2026-12-27: "uma borda e com um bedge igual a extensao de chorme do claude faz"): a line round the window with a glow inwards that breathes, and a badge. It takes no click.
void App::control_sign(float seconds) {
    const bool on = controlled();
    if (!on && control_shown_ <= 0) return;
    if (control_shown_ <= 0) control_breath_ = 0;
    const float step = seconds > 0 ? std::min(seconds, .05f) / .35f : 1;   // a picture has it whole
    control_shown_ = std::clamp(control_shown_ + (on ? step : -step), 0.f, 1.f);
    control_breath_ += seconds;
    if (control_shown_ <= 0) return;
    const auto ink = [&](ImU32 colour, float alpha) { return (colour & ~IM_COL32_A_MASK) | static_cast<ImU32>(std::lround(255 * std::clamp(alpha, 0.f, 1.f) * control_shown_)) << IM_COL32_A_SHIFT; };
    constexpr ImU32 warm = IM_COL32(217, 119, 87, 255), dark = IM_COL32(38, 30, 27, 255), light = IM_COL32(250, 240, 235, 255);
    const float breath = .5f + .5f * std::sin(control_breath_ * 2 * kPi / 2.8f);
    auto* draw = GetForegroundDrawList();
    const auto screen = GetIO().DisplaySize;

    // rings from the edge inwards, rounder the deeper they lie, each weaker than the one before
    constexpr int kRings = 10, kArc = 6, kRound = 4 * (kArc + 1);
    const float deep = std::min(px(46), std::min(screen.x, screen.y) * .12f), strong = .34f + .2f * breath;
    const auto white = GetFontTexUvWhitePixel();
    const auto first = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
    draw->PrimReserve(kRings * kRound * 6, (kRings + 1) * kRound);
    for (int ring = 0; ring <= kRings; ++ring) {
        const float way = static_cast<float>(ring) / kRings, in = deep * way, round = in * .9f;
        const ImU32 colour = ink(warm, strong * (1 - way) * (1 - way));
        for (int corner = 0; corner < 4; ++corner) {
            const ImVec2 middle{corner == 0 || corner == 3 ? in + round : screen.x - in - round, corner < 2 ? in + round : screen.y - in - round};
            for (int i = 0; i <= kArc; ++i) {
                const float turn = kPi + kPi / 2 * (static_cast<float>(corner) + static_cast<float>(i) / kArc);
                draw->PrimWriteVtx({middle.x + round * std::cos(turn), middle.y + round * std::sin(turn)}, white, colour);
            }
        }
    }
    for (int ring = 0; ring < kRings; ++ring)
        for (int i = 0; i < kRound; ++i)
            for (const int v : {i, (i + 1) % kRound, (i + 1) % kRound + kRound, i, (i + 1) % kRound + kRound, i + kRound}) draw->PrimWriteIdx(static_cast<ImDrawIdx>(first + ring * kRound + v));
    const float line = std::max(2.f, std::round(px(3)));   // on whole points, so that it is sharp
    for (const auto& [x, y, to_x, to_y] : {std::array{0.f, 0.f, screen.x, line}, {0.f, screen.y - line, screen.x, screen.y}, {0.f, line, line, screen.y - line}, {screen.x - line, line, screen.x, screen.y - line}})
        draw->AddRectFilled({x, y}, {to_x, to_y}, ink(warm, .86f + .14f * breath));

    const char* const said = "Claude est\xc3\xa1 controlando";
    PushFont(bold(), 0);
    const auto text = CalcTextSize(said);
    const float high = std::round(text.y + px(14)), mark = std::round(text.y * .5f), wide = std::round(px(14) + mark * 2 + px(8) + text.x + px(16));
    const Block room = full_ && in_render() ? Block{{0, line + px(8)}, screen} : badge_room_;
    const float gap = px(8), first_x = room.lo.x + gap, last_x = std::max(first_x, room.hi.x - gap - wide), middle = std::clamp((room.lo.x + room.hi.x - wide) / 2, first_x, last_x);
    ImVec2 lo{middle, room.lo.y};
    const auto free_at = [&](float x, float y) {
        return x >= first_x && x <= last_x && std::ranges::none_of(over_picture_, [&](const Block& b) { return x < b.hi.x + gap && x + wide > b.lo.x - gap && y < b.hi.y + gap && y + high > b.lo.y - gap; });
    };
    float off = std::numeric_limits<float>::max();
    for (float y = room.lo.y; off == std::numeric_limits<float>::max() && y + high < room.hi.y; y += px(4)) {   // the highest place where nothing stands, as near the middle as there is one
        const auto look = [&](float x) { if (free_at(x, y) && std::abs(x - middle) < off) { off = std::abs(x - middle); lo = {x, y}; } };
        look(middle);
        for (const auto& b : over_picture_) { look(b.hi.x + gap); look(b.lo.x - gap - wide); }
    }
    lo = {std::round(lo.x), std::round(lo.y)};
    const ImVec2 hi{lo.x + wide, lo.y + high};
    for (int i = 3; i > 0; --i) draw->AddRectFilled({lo.x - px(2.f * i), lo.y - px(2.f * i)}, {hi.x + px(2.f * i), hi.y + px(2.f * i)}, ink(warm, .05f + .05f * breath), high);
    draw->AddRectFilled(lo, hi, ink(dark, .95f), high / 2);
    draw->AddRect(lo, hi, ink(warm, .95f), high / 2, std::max(1.f, px(1.5f)));
    const ImVec2 sun{lo.x + px(14) + mark, (lo.y + hi.y) / 2};
    for (int i = 0; i < 10; ++i) {   // rays, one long, one shorter
        const float turn = kPi * 2 * static_cast<float>(i) / 10 - kPi / 2, reach = mark * (i % 2 ? .8f : 1.f);
        draw->AddLine({sun.x + std::cos(turn) * mark * .18f, sun.y + std::sin(turn) * mark * .18f}, {sun.x + std::cos(turn) * reach, sun.y + std::sin(turn) * reach}, ink(warm, 1), std::max(1.2f, px(1.7f)));
    }
    draw->AddText({sun.x + mark + px(8), std::round((lo.y + hi.y - text.y) / 2)}, ink(light, 1), said);
    PopFont();
}

void App::ui() {
    if (stage_ && !(in_screenshots() && in_area())) leave_set();   // its memory is given back
    if (keeping_ > 0 && --keeping_ == 0) keep_picture();
    else if (keeping_) wake();
    const bool render = in_render() && in_area() && !in_moves();
    if (!render) {
        full_ = comparing_ = false;
        keeping_ = 0;
        compared_ = {};
        compared_file_.clear();
    }
    if (!window_open_ && source_.texture) {
        source_ = {};
        renderer_.context()->reset();
        renderer_.context()->flush();
    }
    if (!(renderer_.model() && in_area() && !in_screenshots() && (!in_process() || on_model())) && renderer_.leave_day()) model_changed_ = true;   // so are the shadows of a model that is not looked at
    const auto screen = GetIO().DisplaySize;
    side_keys();
    tend_film();
    tend_hues();
    counted_.clear();
    said_.clear();
    over_picture_.clear();
    const float bar = std::round(GetFrameHeight() + px(12));
    if (render && full_) {   // nothing but the picture, and the controls over it
        if (sides_.panel) {
            const float wide = std::round(px(sides_.panel_wide));
            PushStyleColor(ImGuiCol_WindowBg, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 205));
            BeginDisabled(aside_.on);
            data_column({screen.x - wide, 0}, {wide, screen.y});
            EndDisabled();
            PopStyleColor();
        }
        middle({0, 0}, screen);
        if (window_open_) texture_window();
        else if (package_shown_) package_window();
        return;
    }
    GetBackgroundDrawList()->AddRectFilled({0, 0}, screen, kBehind);
    const Sides sides = sides_;   // of this picture; a click changes the next one
    const float beside = agent_wide();
    bool clips = false;
    const auto divided = [&] {
        clips = renderer_.model() && !in_process() && !in_screenshots() && !renderer_.model()->clips.empty();
        has_below_ = !in_moves() && in_area() && (clips || in_effect());
        has_panel_ = in_moves() || in_area();
        if (!beside) return frame_of(screen, scale_, sides, bar, has_below_ ? 1 + clips : 0, has_panel_);
        const float room = screen.x - beside - std::round(px(kGap));
        if (room < px(900)) has_panel_ = false;   // the model needs the place
        auto left = sides;
        if (room < px(620)) left.list = false;
        auto part = frame_of({room, screen.y}, scale_, left, bar, has_below_ ? 1 + clips : 0, has_panel_);
        part.status.size.x = screen.x;
        return part;
    };
    Frame f = divided();
    activity_bar(f.activity.at, f.activity.size);
    if (f.list.there()) side_bar(f.list.at, f.list.size, bar);
    BeginDisabled(aside_.on);   // it can be read; what it does needs the card
    if (f.panel.there() && !in_moves() && in_area()) data_column(f.panel.at, f.panel.size);
    EndDisabled();
    f = divided();   // a click there may have taken the model away
    badge_room_ = {{f.model.at.x, f.model.at.y + bar + px(8)}, f.model.end()};
    if (aside_.on && in_moves()) {
        middle(f.model.at, f.model.size);
    } else if (in_moves()) {
        moves().middle(f.model.at, f.model.size, bar);
        if (f.panel.there()) moves().data(f.panel.at, f.panel.size, [this] { hue_section(ridden_); });
    } else if (!in_area()) {
        nothing_here(f.model.at, f.model.size);
    } else {
        const Pane tools{f.model.at, {f.model.size.x - layout_buttons_wide(), bar}}, end{{tools.end().x, tools.at.y}, {f.model.size.x - tools.size.x, bar}};
        column("end of the toolbar", end.at, end.size, ImGuiWindowFlags_NoScrollWithMouse);   // under the three buttons
        GetWindowDrawList()->AddLine({end.at.x, end.end().y - 1}, {end.end().x, end.end().y - 1}, kLine);
        End();
        BeginDisabled(aside_.on);
        toolbar(tools.at, tools.size.x, bar);
        EndDisabled();
        if (!covered()) bar_ends("toolbar", tools);
        middle({f.model.at.x, f.model.at.y + bar}, {f.model.size.x, f.model.size.y - bar});
        clips = clips && renderer_.model();
        clips = clips && !arriving();   // the clips of the last model
        BeginDisabled(aside_.on);
        if (f.below.there() && (clips || in_effect())) clips ? clip_bar(f.below.at, f.below.size.x, bar) : effect_bar(f.below.at, f.below.size.x, bar);
        if (clips && f.below.size.y > bar) clip_names({f.below.at.x, f.below.at.y + bar}, {f.below.size.x, f.below.size.y - bar});
        EndDisabled();
    }
    status_bar(f.status.at, f.status.size);
    if (covered()) {
        window_open_ ? texture_window() : package_window();
        return;
    }
    block_frames(f);
    if (beside) agent_column({screen.x - beside, 0}, {beside, f.activity.size.y});
    layout_buttons(f.model, bar);
    if (f.list.there()) pull_edge(true, f);
    if (f.panel.there()) pull_edge(false, f);
    if (f.below.there() && clips) pull_below(f, bar);
    grip(true, f);
    if (f.panel_grip.there()) grip(false, f);
}

void App::side_keys() {
    const auto& io = GetIO();
    if (!covered() && !io.KeyCtrl && !io.KeyAlt) {
        if (IsKeyPressed(ImGuiKey_F7, false)) ask_picture(io.KeyShift);
        if (!full_ && !io.KeyShift && IsKeyPressed(ImGuiKey_F6, false)) show_agent(!agent_open_);
    }
    if (full_ || covered() || io.KeyShift) return;
    if (io.KeyCtrl) {   // as in VS Code and in the editor of the engine
        if (IsKeyPressed(ImGuiKey_Z) && in_adjust() && !tailoring_.held && !io.WantTextInput && !io.KeyAlt) undo_move();
        if (IsKeyPressed(ImGuiKey_B, false)) io.KeyAlt ? show_sides(sides_.list, !sides_.panel) : show_sides(!sides_.list, sides_.panel);
        if (IsKeyPressed(ImGuiKey_J, false) && !io.KeyAlt) show_below(!sides_.below);
        return;
    }
    if (io.KeyAlt) return;
    if (IsKeyPressed(ImGuiKey_F2, false)) show_sides(!sides_.list, sides_.panel);
    if (IsKeyPressed(ImGuiKey_F3, false)) show_sides(sides_.list, !sides_.panel);
    if (IsKeyPressed(ImGuiKey_F4, false)) show_sides(!(sides_.list || sides_.panel), !(sides_.list || sides_.panel));
}

void App::show_below(bool below) {
    if (below == sides_.below) return;
    sides_.below = below;
    keep();
    wake();
}

float App::agent_wide() const {
    if (!agent_open_) return 0;
    const float screen = GetIO().DisplaySize.x;
    return std::min(std::round(px(agent_wide_)), std::max(px(320), std::round(screen - px(560))));
}

void App::agent_column(ImVec2 at, ImVec2 size) {
    agent().draw(at, size, scale_);
    const float gap = std::round(px(kGap)), reach = std::round(px(2));
    begin_loose("frame of the assistant", at, size, ImGuiWindowFlags_NoInputs);
    block_edge(GetWindowDrawList(), at, {at.x + size.x, at.y + size.y}, px(kCorner));
    End();
    begin_loose("edge of the assistant", {at.x - gap - reach, 0}, {gap + reach * 2, size.y});
    InvisibleButton("edge", {gap + reach * 2, size.y});
    const bool held = IsItemActive();
    if (held || IsItemHovered()) {
        SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const float middle = std::floor(at.x - gap / 2);
        GetWindowDrawList()->AddRectFilled({middle - px(1), px(kCorner)}, {middle + px(1), size.y - px(kCorner)}, held ? kAccent : kPulled, px(1));
    }
    if (held && GetIO().MouseDelta.x != 0) {
        agent_wide_ = std::clamp((at.x + size.x - GetIO().MousePos.x - gap / 2) / scale_, 320.f, 900.f);
        wake();
    }
    if (IsItemHovered() && IsMouseDoubleClicked(ImGuiMouseButton_Left)) { agent_wide_ = 420; wake(); }
    if (IsItemDeactivated()) keep();
    End();
}

void App::block_frames(const Frame& f) {
    begin_loose("frames", {0, 0}, GetIO().DisplaySize, ImGuiWindowFlags_NoInputs);
    auto* draw = GetWindowDrawList();
    const float radius = px(kCorner);
    const auto& beside = f.list.there() ? f.list : f.list_grip;   // one block with the bar of the activities
    draw->AddLine({beside.at.x, 0}, {beside.at.x, beside.end().y}, kEdge);
    block_edge(draw, f.activity.at, beside.end(), radius);
    for (const auto* b : {&f.model, &f.below, &f.panel}) if (b->there()) block_edge(draw, b->at, b->end(), radius);
    End();
}

void App::bar_ends(const char* name, const Pane& bar) {
    auto* row = FindWindowByName(name);
    if (!row || row->ScrollMax.x <= 0) return;
    const float step = px(120), wide = std::round(px(22));
    if (IsMouseHoveringRect(bar.at, bar.end(), false) && GetIO().MouseWheel != 0 && !IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) SetScrollX(row, std::clamp(row->Scroll.x - GetIO().MouseWheel * step, 0.f, row->ScrollMax.x));
    for (const bool right : {false, true}) {
        if (right ? row->Scroll.x >= row->ScrollMax.x : row->Scroll.x <= 0) continue;   // nothing more there
        const ImVec2 lo{right ? bar.end().x - wide : bar.at.x, bar.at.y};
        begin_loose(right ? "more to the right" : "more to the left", lo, {wide, bar.size.y - 1});
        if (InvisibleButton("more", {wide, bar.size.y - 1})) { SetScrollX(row, std::clamp(row->Scroll.x + (right ? step : -step), 0.f, row->ScrollMax.x)); wake(); }
        auto* draw = GetWindowDrawList();
        draw->AddRectFilled({lo.x, lo.y + px(4)}, {lo.x + wide, lo.y + bar.size.y - px(4)}, IsItemHovered() ? kSelected : kRaised, px(4));
        const float x = std::round(lo.x + wide / 2), y = std::round(lo.y + bar.size.y / 2), r = px(4), way = right ? 1.f : -1.f;
        draw->PathLineTo({x - way * r / 2, y - r});
        draw->PathLineTo({x + way * r / 2, y});
        draw->PathLineTo({x - way * r / 2, y + r});
        draw->PathStroke(kText, px(1.4f));
        SetItemTooltip("more buttons; the wheel moves them too");
        End();
    }
}

float App::layout_buttons_wide() const { return std::round(px(32)) * 4 + px(6) + px(12); }

// The three buttons of VS Code and the one of the assistant at the right end of the row over the model.
void App::layout_buttons(const Pane& model, float bar) {
    const BarStyle style;
    const float wide = std::round(px(32)) * 4 + px(6), high = GetFrameHeight();
    begin_loose("layout", {std::floor(model.end().x - wide - px(6)), std::floor(model.at.y + (bar - high) / 2)}, {wide, high});
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(2), 0});
    if (icon_switch({Icon::SideBar, "side bar", "Ctrl+B or F2"}, sides_.list)) show_sides(!sides_.list, sides_.panel);
    SameLine();
    BeginDisabled(!has_below_);
    if (icon_switch({Icon::Below, "clips and time", "Ctrl+J"}, has_below_ && sides_.below)) show_below(!sides_.below);
    EndDisabled();
    SameLine();
    BeginDisabled(!has_panel_);
    if (icon_switch({Icon::Details, "details", "Ctrl+Alt+B or F3. Both sides: F4"}, has_panel_ && sides_.panel)) show_sides(sides_.list, !sides_.panel);
    EndDisabled();
    SameLine();
    if (icon_switch({Icon::Assistant, "assistant", "F6"}, agent_open_)) show_agent(!agent_open_);
    PopStyleVar();
    End();
}

// The arrow of a side points to where that goes. Open: a small button over the edge of the model, at half height, where no control lies. Closed: a strip, all of it the button.
void App::grip(bool of_list, const Frame& f) {
    const auto& at = of_list ? f.list_grip : f.panel_grip;
    const bool open = of_list ? f.list.there() : f.panel.there();
    begin_loose(of_list ? "grip of the list" : "grip of the data", at.at, at.size);
    const bool pressed = InvisibleButton("grip", at.size), over = IsItemHovered();
    SetItemTooltip("%s the %s side: %s. Both sides: F4.", open ? "Closes" : "Opens", of_list ? "left" : "right", of_list ? "F2" : "F3");
    auto* draw = GetWindowDrawList();
    const float radius = px(open ? 5.f : kCorner);
    const auto round = of_list ? ImDrawFlags_RoundRight : open ? ImDrawFlags_RoundLeft : ImDrawFlags_RoundAll;
    draw->AddRectFilled(at.at, at.end(), over ? kSelected : open ? kRaised : kPanel, radius, round);
    if (!open) draw->AddRect(at.at, at.end(), kEdge, radius, round);
    const float half = GetFontSize() * .8f / 2;
    RenderArrow(draw, {(at.at.x + at.end().x) / 2 - half, (at.at.y + at.end().y) / 2 - half}, over ? kAccent : kDim, of_list == open ? ImGuiDir_Left : ImGuiDir_Right, .8f);
    End();
    if (pressed) show_sides(of_list ? !sides_.list : sides_.list, of_list ? sides_.panel : !sides_.panel);
}

// The space between two blocks: it is pulled, and a double click gives the width back.
void App::pull_edge(bool of_list, const Frame& f) {
    const auto& block = of_list ? f.list : f.panel;
    const float gap = std::round(px(kGap)), reach = std::round(px(2));   // a little over both edges, or it is hard to hit
    const float from = of_list ? block.end().x : block.at.x - gap;
    begin_loose(of_list ? "edge of the list" : "edge of the data", {from - reach, 0}, {gap + reach * 2, block.size.y});
    InvisibleButton("edge", {gap + reach * 2, block.size.y});
    const bool held = IsItemActive();
    if (held || IsItemHovered()) {
        SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const float middle = std::floor(from + gap / 2);
        GetWindowDrawList()->AddRectFilled({middle - px(1), px(kCorner)}, {middle + px(1), block.size.y - px(kCorner)}, held ? kAccent : kPulled, px(1));
    }
    float& wide = of_list ? sides_.list_wide : sides_.panel_wide;
    if (held && GetIO().MouseDelta.x != 0) {
        const float x = GetIO().MousePos.x;
        float want = (of_list ? x - gap / 2 - block.at.x : block.end().x - x - gap / 2) / scale_;
        const float room = (f.list.size.x + f.panel.size.x) / scale_;
        if (f.list.there() && f.panel.there() && block.size.x + 1 < wide * scale_ && want < room)   // a small window shares out what there is: the share that puts the edge under the mouse
            want = (of_list ? sides_.panel_wide : sides_.list_wide) * want / (room - want);
        wide = std::clamp(want, kNarrowest, kWidest);
        wake();
    }
    if (IsItemHovered() && IsMouseDoubleClicked(ImGuiMouseButton_Left)) { wide = of_list ? kListWide : kPanelWide; wake(); }
    if (IsItemDeactivated()) keep();
    End();
}

// The same over the block below: pulled up it shows all clips by their names; a double click opens and closes that.
void App::pull_below(const Frame& f, float bar) {
    const float gap = std::round(px(kGap)), reach = std::round(px(2)), from = f.below.at.y - gap;
    begin_loose("edge of the clips", {f.below.at.x, from - reach}, {f.below.size.x, gap + reach * 2});
    InvisibleButton("edge", {f.below.size.x, gap + reach * 2});
    const bool held = IsItemActive();
    if (held || IsItemHovered()) {
        SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        const float middle = std::floor(from + gap / 2);
        GetWindowDrawList()->AddRectFilled({f.below.at.x + px(kCorner), middle - px(1)}, {f.below.end().x - px(kCorner), middle + px(1)}, held ? kAccent : kPulled, px(1));
    }
    if (held && GetIO().MouseDelta.y != 0) {
        const float high = (f.below.end().y - GetIO().MousePos.y - gap / 2 - bar) / scale_;
        sides_.below_high = high < 30 ? 0 : std::min(high, kHighest);   // too little for a line: only the row
        wake();
    }
    if (IsItemHovered() && IsMouseDoubleClicked(ImGuiMouseButton_Left)) { sides_.below_high = sides_.below_high > 0 ? 0.f : 150.f; wake(); }
    if (IsItemDeactivated()) keep();
    End();
}

void App::clip_names(ImVec2 at, ImVec2 size) {   // of the open model, in columns; a click plays one
    column("clip names", at, size);
    const auto& clips = renderer_.model()->clips;
    float widest = px(120);
    for (const auto& c : clips) widest = std::max(widest, CalcTextSize(c.name.c_str()).x + px(24));
    if (BeginTable("names", std::clamp(static_cast<int>(GetContentRegionAvail().x / widest), 1, 12), ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < static_cast<int>(clips.size()); ++i) {
            TableNextColumn();
            PushID(i);
            if (Selectable(clips[i].name.c_str(), i == view_.clip)) { view_.clip = i; view_.time = 0; playing = true; }
            PopID();
        }
        EndTable();
    }
    End();
}

// A part of the details under a grey bar, as in the editor of the engine: a click closes and opens it, for every model. True: it is open.
bool App::section(const std::string& key, const std::string& text, bool closed_first) {
    const auto kept = "details/" + key + (closed_first ? " open" : "");   // kept is what differs from how it starts
    const bool closed = folded(kept) != closed_first;
    if (heading_bar(text, {}, closed ? 0 : 1)) fold(kept, closed == closed_first);
    return !closed;
}

// ---- the foot

std::vector<Cell> App::messages() {
    std::vector<Cell> out;
    const auto add = [&](std::string text, ImU32 ink) -> Cell& {
        std::replace(text.begin(), text.end(), '\n', ' ');
        out.push_back({.name = "message", .text = std::move(text), .rank = 2, .least = px(180), .ink = ink});
        return out.back();
    };
    if (fell_) {   // the last time, until it was read
        auto& c = add("The catalogue fell on " + fell_->when + ": " + fell_->what + (fell_->where.empty() ? "" : "  \xc2\xb7  " + fell_->where), kWarn);
        c.buttons = {{"open the log", [this] { open_file(fell_->log); }},
                     {"ok", [this] { fall::seen(fell_->log); fell_.reset(); wake(); }}};
    }
    if (hues_there_ && !hues_wrong_.empty()) add(hues_wrong_, kWarn);
    if (!status_.empty()) add(status_, opening_ ? kText : kWarn);
    if (full_ && packages_->step() != PackageDesk::Step::Closed && !package_shown_) out.push_back(package_cell());
    if (!film_note_.empty()) {
        auto& c = add(film_note_, film_kept_.empty() ? kWarn : kDoneText);
        if (!film_kept_.empty()) c.buttons = {{"open the folder", [this] { show_in_folder(film_kept_); }}};
    } else if (film_ && !filming()) add("the film is being kept\xe2\x80\xa6", kText);
    if (keeping_) add("the picture is being made in 4K\xe2\x80\xa6", kText);
    if (aimed_ && !aiming_ && !aimed_->words.empty()) add(aimed_->words + (aimed_->note.empty() ? "" : "  \xc2\xb7  " + aimed_->note), kAccent);   // what a session shows (Pipeline/panel/show.py)
    if (builder_.running() && building_key_ == shown_.key && !shown_.key.empty()) add("a new version is being prepared\xe2\x80\xa6", kText);
    for (const auto& [text, ink] : said_) add(text, ink);
    return out;
}

// Whatever the window has to say, from the left: what is at work now, a film that is being taken, the message, the jobs; at the right end what was finished last, the numbers of the model, the version.
void App::status_bar(ImVec2 at, ImVec2 size) {
    PushStyleColor(ImGuiCol_WindowBg, kBehind);
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    PushStyleVar(ImGuiStyleVar_WindowMinSize, {1, 1});
    column("status", at, size, ImGuiWindowFlags_NoScrollWithMouse);
    PopStyleVar(2);
    PopStyleColor();
    PushFont(nullptr, GetStyle().FontSizeBase * .86f);
    auto* draw = GetWindowDrawList();
    const double now = static_cast<double>(std::time(nullptr));
    const auto name_of_item = [&](const std::string& item) {
        const auto found = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.id == item; });
        return found != library_->entries.end() ? found->name : item.substr(item.find_last_of('/') + 1);
    };
    const auto joined = [](std::string text, const std::string& more) { return text.empty() ? more : text + (more.empty() ? "" : "\n" + more); };

    std::vector<Cell> cells;
    std::string all;
    std::vector<Cell> jobs;
    const auto working = std::count_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return !j.waiting; });
    for (const auto& job : jobs_) {
        const auto name = name_of_item(job.item), text = (name.empty() ? "" : name + ": ") + line_of(job, now);
        if (all.size() < 1500) all = joined(all, text);
        if (jobs.size() == 3 || (job.waiting && (working || !jobs.empty()))) continue;   // what waits is only counted, while something else is at work
        std::string tip = job.pieces.empty() ? "" : job.what;
        if (job.pieces.size() > 1) for (const auto& p : job.pieces) if (tip.size() < 400) tip += "\n" + p;
        jobs.push_back({.name = "job", .text = text, .tip = joined(tip, "since " + clock_of(job.since)), .rank = jobs.empty() ? 4 : 7 + static_cast<int>(jobs.size()), .least = px(110), .ink = job.waiting ? kDim : kText,
                        .share = job.waiting ? 0 : share_of(job, now), .press = [this, job] { go_to_job(job); }});
    }
    cells.push_back({.name = "work", .text = count_of(jobs_), .tip = all, .ink = turning() ? kText : kDim, .sign = jobs_.empty() ? 0 : turning() ? 1 : 2, .press = [this] { show_beside(Beside::Work); }});
    if (filming()) {
        const int seconds = static_cast<int>(film_->seconds());
        char time[16];
        std::snprintf(time, sizeof time, "%d:%02d", seconds / 60, seconds % 60);
        cells.push_back({.name = "film", .text = time, .tip = "a film is being taken; F9 ends it", .rank = 1, .ink = kText, .sign = 3, .press = [this] { end_film(); }});
    }
    if (packages_->step() != PackageDesk::Step::Closed && !package_shown_) cells.push_back(package_cell());
    if (auto told = messages(); !told.empty()) {   // the first; the others under the mouse
        for (std::size_t i = 1; i < told.size(); ++i) told[0].tip = joined(told[0].tip, told[i].text);
        cells.push_back(std::move(told[0]));
    }
    for (auto& j : jobs) cells.push_back(std::move(j));
    if (!changes_.empty()) {
        const auto told = [&](const Change& c) { return name_of_item(c.item) + (c.piece.empty() ? "" : ", " + c.piece) + ": " + c.text + ", " + clock_of(c.time); };
        std::string others;
        for (std::size_t i = 1; i < changes_.size(); ++i) others = joined(others, told(changes_[i]));
        const auto& last = changes_.front();
        cells.push_back({.name = "finished", .text = told(last), .tip = others, .rank = 7, .right = true, .least = px(110), .ink = now - last.time < 60 ? kDoneText : kDim, .press = [this, last] {
            Job job;
            job.item = last.item;
            if (!last.piece.empty()) job.pieces = {last.piece};
            go_to_job(job);
        }});
    }
    for (std::size_t i = 0; i < counted_.size(); ++i) {
        const bool pace = i + 1 == counted_.size();
        cells.push_back({.name = pace ? "pace" : "count", .text = counted_[i], .rank = pace ? 3 : 5 + static_cast<int>(i), .right = true, .ink = kDim});
        if (pace) cells.back().tip = "fps: pictures a second, never more than " + std::to_string(kFps) + ", to keep the PC light.\nms: what the video card needs for one picture. This is the number to compare levels by.\nFSR: it moves, so it is drawn smaller and brought to full size.";
    }
    cells.push_back({.name = "version", .text = std::string("UzCatalog ") + CATALOG_VERSION, .rank = 12, .right = true, .ink = kDim});

    const float edge = px(14), apart = px(20), sign = px(16), pad = px(7), line = GetTextLineHeight(), y = std::round(at.y + (size.y - line) / 2);
    const auto behind = [&](const Cell& c) { float w = 0; for (const auto& b : c.buttons) w += px(8) + pad * 2 + CalcTextSize(b.first.c_str()).x; return w; };
    for (auto& c : cells) {
        c.whole = std::ceil((c.sign ? sign : 0) + CalcTextSize(c.text.c_str()).x + behind(c));
        if (c.least > 0) c.least += behind(c);
    }
    share_foot(cells, size.x - edge * 2, apart);
    float left = at.x + edge, right = at.x + size.x - edge;
    for (auto& c : cells) if (!c.right && c.wide > 0) { c.at = {left, at.y}; left += c.wide + apart; }
    for (auto c = cells.rbegin(); c != cells.rend(); ++c) if (c->right && c->wide > 0) { c->at = {right - c->wide, at.y}; right -= c->wide + apart; }
    std::function<void()> pressed;
    int id = 0;
    for (auto& c : cells) {
        PushID(id++);
        if (c.wide > 0) {
            const float buttons = behind(c), words = c.wide - buttons;
            SetCursorScreenPos(c.at);
            if (InvisibleButton("cell", {std::max(1.f, words), size.y}) && c.press) pressed = c.press;
            const bool over = IsItemHovered();
            float x = std::round(c.at.x);
            const float middle = at.y + size.y / 2;
            if (c.sign == 3) draw->AddCircleFilled({x + px(5), middle}, px(5), IM_COL32(0xe0, 0x3c, 0x31, 255));
            else if (c.sign) work_sign(draw, {x + px(5), middle}, px(5), c.sign == 2);
            if (c.sign) x += sign;
            c.drawn = clipped(c.text, words - (c.sign ? sign : 0) + 1);
            draw->AddText({x, y}, over && c.press ? kAccent : c.ink, c.drawn.c_str());
            if (c.share > 0) share_bar(draw, {x, at.y + size.y - px(4)}, words, px(2), c.share);
            if (over && (c.drawn != c.text || !c.tip.empty()) && BeginTooltip()) {
                PushTextWrapPos(px(560));
                if (c.drawn != c.text) TextUnformatted(c.text.c_str());
                if (!c.tip.empty()) TextUnformatted(c.tip.c_str());
                PopTextWrapPos();
                EndTooltip();
            }
            x = c.at.x + words;
            for (const auto& [name, act] : c.buttons) {
                const float wide = pad * 2 + CalcTextSize(name.c_str()).x;
                x += px(8);
                SetCursorScreenPos({x, at.y + px(3)});
                if (InvisibleButton(name.c_str(), {wide, size.y - px(6)})) pressed = act;
                draw->AddRectFilled({x, at.y + px(3)}, {x + wide, at.y + size.y - px(3)}, IsItemHovered() ? kSelected : kRaised, px(4));
                draw->AddText({x + pad, y}, kText, name.c_str());
                x += wide;
            }
        }
        PopID();
    }
    foot_ = std::move(cells);
    PopFont();
    End();
    if (pressed) pressed();
}

}  // namespace catalog
