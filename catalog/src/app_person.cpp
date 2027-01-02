// The person beside the open model: the switch in the row at the top, the room that is made, and what is written beside the two.
#include "app.hpp"
#include "fall.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace catalog {
namespace {

std::string metres(float m) {
    char text[32];
    std::snprintf(text, sizeof text, m < 1 ? "%.0f cm" : "%.2f m", m < 1 ? m * 100 : m);
    return text;
}

}  // namespace

bool App::can_stand() const { return renderer_.model() && !in_scene() && !in_effect() && view_.only < 0 && mode() != Mode::Uv; }

void App::show_person(bool on) {
    if (on == person_.on) return;
    person_.on = on;
    if (can_stand()) {
        if (on) person_.due = true;
        else view_.camera.zoom *= std::exchange(person_.back, 1.f);
    }
    keep();
    wake();
}

Box App::stands_beside() {
    const auto& m = *renderer_.model();
    if (person_.clip != view_.clip || std::memcmp(&person_.rest, &m.box, sizeof m.box) != 0) {
        person_.clip = view_.clip;
        person_.rest = person_.box = m.box;
        for (int i = 0; i < 4 && view_.clip >= 0; ++i) {   // to the side it may open its wings; the ground is where it stands at rest
            const Box b = pose_box(m, view_.clip, m.clips[view_.clip].duration * static_cast<float>(i) / 4);
            person_.box.lo.x = std::min(person_.box.lo.x, b.lo.x), person_.box.lo.z = std::min(person_.box.lo.z, b.lo.z);
            person_.box.hi.x = std::max(person_.box.hi.x, b.hi.x), person_.box.hi.z = std::max(person_.box.hi.z, b.hi.z);
        }
    }
    return person_.box;
}

void App::make_room(float aspect) {
    person_.due = false;
    if (!person_.who && !person_.failed) {
        try {
            person_.who = std::make_unique<Person>(renderer_, root_ / "Races/Animations/Play/person.glb");
        } catch (const std::exception& e) {
            person_.failed = true;
            status_ = "Nobody can stand beside the model: " + std::string(e.what());
            fall::note("person: %s", e.what());
        }
    }
    if (!person_.who) return;
    const float by = person_.who->room(view_.camera, stands_beside(), aspect);
    view_.camera.zoom /= by;
    person_.back *= by;
    wake();
}

void App::person(const View& now, ImVec2 at, ImVec2 size) {
    if (person_.due || !person_.who) make_room(size.x / size.y);
    if (!person_.who) return;
    const Box box = stands_beside();
    auto* seen = person_.who->draw(now.camera, box, static_cast<int>(size.x), static_cast<int>(size.y));
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(at, {at.x + size.x, at.y + size.y}, true);
    const float aspect = size.x / size.y;
    const auto foot = person_.who->beside(now.camera, box);
    const auto on_screen = [&](float up, float aside) {
        const auto p = now.camera.place({foot.x + std::cos(now.camera.yaw) * aside, foot.y + up, foot.z - std::sin(now.camera.yaw) * aside}, aspect);
        return ImVec2{at.x + p.x * size.x, at.y + p.y * size.y};
    };
    const ImVec2 low = on_screen(0, 0), high = on_screen(person_.who->height(), 0);
    const float wide = on_screen(0, .34f).x - low.x, flat = std::max(wide * std::abs(std::sin(now.camera.pitch)), wide * .06f);
    for (const float part : {1.f, .72f, .46f}) draw->AddEllipseFilled(low, {wide * part, flat * part}, IM_COL32(0, 0, 0, 34));   // what stands throws a shadow where it stands
    draw->AddImage(texture_of_frame(seen), at, {at.x + size.x, at.y + size.y});

    const auto write = [&](ImVec2 middle, const std::string& text, ImU32 ink) {
        const auto box_of = ImGui::CalcTextSize(text.c_str());
        const ImVec2 from{std::round(std::clamp(middle.x - box_of.x / 2, at.x + px(8), std::max(at.x + px(8), at.x + size.x - box_of.x - px(8)))), std::round(middle.y)};
        draw->AddText({from.x + 1, from.y + 1}, IM_COL32(0, 0, 0, 170), text.c_str());
        draw->AddText(from, ink, text.c_str());
        return box_of.y;
    };
    const float line = ImGui::GetTextLineHeight();
    write({high.x, high.y - line - px(6)}, metres(1.8f), kText);   // without the soles it is a few millimetres less
    const Box& m = person_.rest;
    float y = std::max(high.y - 3 * line - px(18), at.y + px(8));   // over the head: under the feet stand the small pictures of the steps
    y += write({high.x, y}, "Model " + metres(m.hi.y - m.lo.y) + " high", kText);
    write({high.x, y}, metres(m.hi.z - m.lo.z) + " long, " + metres(m.hi.x - m.lo.x) + " wide", kDim);
    draw->PopClipRect();
}

}  // namespace catalog
