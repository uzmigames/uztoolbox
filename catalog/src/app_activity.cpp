// The bar of activities at the left edge, and the side bar it opens: the list of an area, or everything that is being made now.
#include "app.hpp"
#include "icons.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>

using namespace ImGui;

namespace catalog {
namespace {

constexpr Icon kAreaIcons[] = {Icon::Creatures, Icon::Players, Icon::Maps, Icon::Effects, Icon::Items};   // as kAreas
static_assert(std::size(kAreaIcons) == std::size(kAreas));

// A large picture, with a count over its corner. here: what is open belongs to it, though the side bar shows something else.
bool activity(Icon icon, const std::string& name, const char* more, bool on, bool here, std::size_t count, float wide) {
    const float scale = GetStyle().FontScaleDpi, side = std::round(34 * scale);
    SetCursorPosX(std::round((wide - side) / 2));
    PushID(name_of(icon));
    PushStyleColor(ImGuiCol_Button, on ? kSelected : IM_COL32_BLACK_TRANS);
    const bool pressed = Button("##activity", {side, side});
    PopStyleColor();
    PopID();
    const auto lo = GetItemRectMin(), hi = GetItemRectMax();
    const float drawn = 20 * scale;
    auto* draw = GetWindowDrawList();
    draw_icon(draw, icon, {std::floor((lo.x + hi.x - drawn) / 2), std::floor((lo.y + hi.y - drawn) / 2)}, scale, on ? kAccent : here || IsItemHovered() ? kText : kFaint);
    if (IsItemHovered(ImGuiHoveredFlags_ForTooltip) && BeginTooltip()) {
        TextUnformatted(name.c_str());
        TextDisabled("%s", more);
        EndTooltip();
    }
    if (count) {
        const auto text = count > 99 ? std::string("99+") : std::to_string(count);
        PushFont(nullptr, 12);
        const auto size = CalcTextSize(text.c_str());
        const ImVec2 to{hi.x + std::round(3 * scale), hi.y + std::round(2 * scale)}, from{to.x - std::max(size.x + 8 * scale, 16 * scale), to.y - 16 * scale};
        draw->AddRectFilled(from, to, kBlue, 8 * scale);
        draw->AddText({std::round((from.x + to.x - size.x) / 2), std::round((from.y + to.y - size.y) / 2)}, kBehind, text.c_str());
        PopFont();
    }
    return pressed;
}

double seconds_now() { return static_cast<double>(std::time(nullptr)); }

constexpr const char* kNothing = "Nada para ver agora.";

// A piece of text over as many lines as it needs; returns how high it is. draw null: it is only measured.
float paragraph(ImDrawList* draw, ImVec2 at, float room, ImU32 ink, const std::string& text) {
    if (text.empty()) return 0;
    if (draw) draw->AddText(nullptr, 0, at, ink, text.c_str(), nullptr, room);
    return CalcTextSize(text.c_str(), nullptr, false, room).y;
}

void heading(const char* name, std::size_t count) {
    Dummy({1, GetStyle().FontScaleDpi * 3});
    PushFont(bold(), 0);
    TextColored(ImColor(kText), "%s", name);
    PopFont();
    if (!count) return;
    SameLine(0, GetStyle().FontScaleDpi * 7);
    TextDisabled("%zu", count);
}

}  // namespace

std::string clock_of(double time, const char* as) {
    char text[16] = "";
    const auto t = static_cast<std::time_t>(time);
    std::tm local{};
    if (!localtime_s(&local, &t)) std::strftime(text, sizeof text, as, &local);
    return text;
}

void App::activity_bar(ImVec2 at, ImVec2 size) {
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(6)});
    column("activities", at, size, ImGuiWindowFlags_NoScrollWithMouse);
    SetCursorPosY(px(6));
    for (std::size_t i = 0; i < std::size(kAreas); ++i) {
        const bool here = area_ == kAreas[i], on = here && sides_.list && side_ == Beside::Area;
        const auto count = std::to_string(arranged(kAreas[i]).size()) + (!narrowed(kAreas[i]) ? " in the list" : " match the filter") + (on ? "\nAgain, or Ctrl+B: closes the side bar" : "\nCtrl+B: closes and opens the side bar");
        if (activity(kAreaIcons[i], kAreas[i], count.c_str(), on, here, 0, size.x)) {
            if (on) show_sides(false, sides_.panel);
            else {
                side_ = Beside::Area;
                show_sides(true, sides_.panel);
                show_area(kAreas[i]);
            }
            keep();
        }
    }
    const float y = GetCursorScreenPos().y + px(2);
    GetWindowDrawList()->AddLine({at.x + px(12), y}, {at.x + size.x - px(12), y}, kLine);
    SetCursorPosY(GetCursorPosY() + px(10));
    const auto working = static_cast<std::size_t>(std::count_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return !j.waiting; }));
    const bool on = work_shown();
    if (activity(Icon::Work, "At work", (count_of(jobs_) + (on ? "\nAgain, or Ctrl+B: closes the side bar" : "\nCtrl+B: closes and opens the side bar")).c_str(), on, false, working, size.x)) show_beside(Beside::Work);
    const auto wait = to_see_.size();
    if (activity(Icon::ToSee, "Para ver", ((wait ? std::to_string(wait) + (wait == 1 ? " espera por você" : " esperam por você") : std::string(kNothing)) + (to_see_shown() ? "\nDe novo, ou Ctrl+B: fecha a barra" : "\nCtrl+B: fecha e abre a barra")).c_str(), to_see_shown(), false, wait, size.x)) show_beside(Beside::ToSee);
    End();
    PopStyleVar(2);
}

void App::show_beside(Beside side) {
    const bool on = !(sides_.list && side_ == side);   // off: the side bar closes, as with every activity that is pressed again
    if (on) side_ = side;
    show_sides(on, sides_.panel);
}

void App::side_bar(ImVec2 at, ImVec2 size, float bar) {   // its name, and how much it holds, over what it shows
    PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    column("side", at, {size.x, bar}, ImGuiWindowFlags_NoScrollWithMouse);
    PopStyleVar();
    auto* draw = GetWindowDrawList();
    const auto name = side_ == Beside::Work ? std::string("At work") : side_ == Beside::ToSee ? std::string("Para ver") : area_;
    const auto count = side_ == Beside::Work ? std::string() : std::to_string(side_ == Beside::ToSee ? to_see_.size() : arranged(area_).size());
    PushFont(bold(), 0);
    const auto wide = CalcTextSize(name.c_str());
    const float x = at.x + px(12), y = std::round(at.y + (bar - wide.y) / 2);
    draw->AddText({x, y}, kText, name.c_str());
    PopFont();
    PushFont(nullptr, GetStyle().FontSizeBase * .82f);
    draw->AddText({x + wide.x + px(8), std::round(y + (wide.y - GetTextLineHeight()) * .8f)}, kFaint, count.c_str());
    PopFont();
    End();
    const ImVec2 under{at.x, at.y + bar}, rest{size.x, size.y - bar};
    side_ == Beside::Work ? work_column(under, rest) : side_ == Beside::ToSee ? see_column(under, rest) : list_column(under, rest);
}

// Every job on lines of its own, what waits for its turn after what is worked on, and under them what was finished last. A click goes there.
void App::work_column(ImVec2 at, ImVec2 size) {
    column("work", at, size);
    BeginChild("rows");   // the scroll bar is its
    const double now = seconds_now();
    const auto name_of_item = [&](const std::string& item) {
        const auto found = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.id == item; });
        return found != library_->entries.end() ? found->name : item.empty() ? std::string("another project") : item.substr(item.find_last_of('/') + 1);
    };
    const float little = GetStyle().FontSizeBase * .82f, pad = px(8), sign = px(20);
    std::optional<Job> wanted;
    // One card: a sign, a name, a word at its right end, then lines that go on as long as they need.
    const auto card = [&](int id, int state, const std::string& name, const std::string& tail, ImU32 tail_ink, const std::string& text, const std::string& note, float share, bool open) {
        const auto lo = GetCursorScreenPos();
        const float wide = GetContentRegionAvail().x, room = wide - pad * 2 - sign, line = GetTextLineHeight();
        PushFont(nullptr, little);
        const float said = paragraph(nullptr, {}, room, 0, text), noted = paragraph(nullptr, {}, room, 0, note), tail_wide = CalcTextSize(tail.c_str()).x;
        PopFont();
        const float high = pad * 1.5f + line + said + (noted > 0 ? noted + px(1) : 0) + (share > 0 ? px(7) : 0);
        PushID(id);
        const bool pressed = InvisibleButton("card", {wide, high}), over = IsItemHovered();
        PopID();
        if (!IsItemVisible()) return pressed;
        auto* draw = GetWindowDrawList();
        if (open || over) draw->AddRectFilled(lo, {lo.x + wide, lo.y + high}, open ? kSelected : kHover, px(5));
        const float x = lo.x + pad + sign;
        float y = lo.y + pad * .75f;
        if (state < 2) work_sign(draw, {lo.x + pad + px(5), y + line / 2}, px(5), state == 1);
        else draw_icon(draw, Icon::Done, {lo.x + pad - px(2), y + (line - px(14)) / 2}, scale_ * .7f, tail_ink);
        draw->AddText({x, y}, kText, clipped(name, room - tail_wide - px(8)).c_str());
        PushFont(nullptr, little);
        draw->AddText({lo.x + wide - pad - tail_wide, std::round(y + (line - GetTextLineHeight()) * .7f)}, tail_ink, tail.c_str());
        y += line;
        y += paragraph(draw, {x, y}, room, state == 1 ? kDim : kText, text);
        if (noted > 0) y += px(1) + paragraph(draw, {x, y + px(1)}, room, kFaint, note);
        if (share > 0) share_bar(draw, {x, y + px(3)}, room, px(2), share);
        PopFont();
        return pressed;
    };
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(3)});
    const auto waiting = static_cast<std::size_t>(std::count_if(jobs_.begin(), jobs_.end(), [](const Job& j) { return j.waiting; }));
    int id = 0;
    for (const bool waits : {false, true}) {
        if (const auto count = waits ? waiting : jobs_.size() - waiting; count) heading(waits ? "Waiting" : "Working", count);
        else continue;
        for (const auto& job : jobs_) {
            if (job.waiting != waits) continue;
            std::string text = job.what, note = (waits ? "waits since " : "since ") + clock_of(job.since);
            const auto step = job.step.empty() ? std::string() : step_title(job.step), pieces = pieces_of(job);
            if (!step.empty() || !pieces.empty()) text = step + (step.empty() || pieces.empty() ? "" : ": ") + pieces + (text.empty() ? "" : "\n" + text);
            if (job.about >= 60) note += "  \xc2\xb7  usually " + std::to_string(std::lround(job.about / 60)) + " min";
            if (card(id++, waits, name_of_item(job.item), waits ? "waiting" : elapsed(now - job.since), waits ? kFaint : kBlue, text, note, waits ? 0 : share_of(job, now), !job.item.empty() && job.item == entry_id_)) wanted = job;
        }
    }
    if (jobs_.empty()) {
        Dummy({1, px(4)});
        TextDisabled("Nothing is being made now.");
    }
    if (!changes_.empty()) {
        heading("Finished last", 0);
        for (const auto& c : changes_)
            if (card(id++, 2, name_of_item(c.item), clock_of(c.time), now - c.time < 60 ? kDoneText : kFaint, (c.piece.empty() ? "" : c.piece + ": ") + c.text, "", 0, false)) {
                wanted.emplace();
                wanted->item = c.item;
                if (!c.piece.empty()) wanted->pieces = {c.piece};
            }
    }
    PopStyleVar();
    EndChild();
    End();
    if (wanted) go_to_job(*wanted);
}

// ---- "Para ver": what became ready and waits for the owner's word (the files of Pipeline/panel/to_see.py)

void App::take_to_see(std::vector<ToSee> found) {
    if (pretends_) return;
    std::erase_if(found, [&](const ToSee& i) { return answered_.contains({i.key, i.version}); });
    if (found == to_see_) return;
    to_see_ = std::move(found);
    if (std::none_of(to_see_.begin(), to_see_.end(), [&](const ToSee& i) { return i.key == redo_ && i.version == redo_version_; })) redo_.clear();   // a newer version: the reason was about the one before it
    wake();
}

void App::say(const ToSee& item, bool accepted) {
    try {
        answer(cache_ / "to_see", item, accepted, accepted ? "" : why_, seconds_now());
    } catch (const std::exception& e) {   // it stays in the list
        status_ = e.what();
        return;
    }
    answered_.insert({item.key, item.version});
    redo_.clear();
    std::erase_if(to_see_, [key = item.key](const ToSee& i) { return i.key == key; });
    wake();
}

// A picture, the name and the hour, what to look at, and under them the two buttons. A click on the upper part opens it.
void App::see_column(ImVec2 at, ImVec2 size) {
    column("to see", at, size);
    BeginChild("rows");
    presses_.clear();
    const float little = GetStyle().FontSizeBase * .82f, pad = px(8), side = px(64);
    const auto stood = [&](const ToSee& item, const char* what) { presses_.push_back({item.key, what, GetItemRectMin(), GetItemRectMax()}); };
    std::optional<ToSee> wanted, said;
    bool accepted = false;
    if (to_see_.empty()) {
        Dummy({1, px(4)});
        TextDisabled("%s", kNothing);
    }
    PushStyleVar(ImGuiStyleVar_ItemSpacing, {px(6), px(5)});
    for (const auto& item : to_see_) {
        PushID(item.key.c_str());
        const auto lo = GetCursorScreenPos();
        const float wide = GetContentRegionAvail().x, room = wide - side - pad * 3;
        const auto time = (clock_of(item.ready, "%d/%m") == clock_of(seconds_now(), "%d/%m") ? "" : clock_of(item.ready, "%d/%m ")) + clock_of(item.ready);
        const float named = paragraph(nullptr, {}, room, 0, item.title);
        PushFont(nullptr, little);
        const float words = item.look.empty() ? 0 : paragraph(nullptr, {}, wide - pad * 2, 0, item.look), high = pad + std::max(side, named + GetTextLineHeight()) + (words > 0 ? px(5) + words : 0) + px(3);
        PopFont();
        if (InvisibleButton("open", {wide, high})) wanted = item;
        stood(item, "open");
        if (IsItemVisible()) {
            auto* draw = GetWindowDrawList();
            if (IsItemHovered() || IsItemActive()) draw->AddRectFilled(lo, {lo.x + wide, lo.y + high}, kHover, px(5));
            const ImVec2 from{lo.x + pad, lo.y + pad};
            const auto* t = item.picture.empty() ? nullptr : thumbnail(Shot{.name = item.title, .path = item.picture}, 256);
            draw->AddRectFilled(from, {from.x + side, from.y + side}, kRaised, px(4));
            if (t && t->texture.picture) {   // whole, in the middle of its square
                const float w = static_cast<float>(std::max(1, t->texture.width)), h = static_cast<float>(std::max(1, t->texture.height)), k = side / std::max(w, h);
                const ImVec2 corner{std::floor(from.x + (side - w * k) / 2), std::floor(from.y + (side - h * k) / 2)};
                picture(draw, t->texture, corner, {corner.x + std::round(w * k), corner.y + std::round(h * k)}, {0, 0}, {1, 1}, {1, 1, 1, 1});
            }
            const float x = from.x + side + pad;
            paragraph(draw, {x, from.y}, room, kText, item.title);
            PushFont(nullptr, little);
            draw->AddText({x, from.y + named}, kFaint, time.c_str());
            if (words > 0) paragraph(draw, {from.x, lo.y + high - words - px(3)}, wide - pad * 2, kDim, item.look);
            PopFont();
        }
        const float half = std::floor((wide - pad * 2 - px(6)) / 2);
        const bool writes = redo_ == item.key;
        SetCursorPosX(GetCursorPosX() + pad);
        if (Button("aceito", {half, 0})) {
            said = item;
            accepted = true;
        }
        stood(item, "aceito");
        SameLine();
        PushStyleColor(ImGuiCol_Button, writes ? ImColor(kSelected).Value : GetStyleColorVec4(ImGuiCol_Button));
        if (Button("refazer", {half, 0})) {
            if (writes) redo_.clear();
            else {
                redo_ = item.key;
                redo_version_ = item.version;
                why_.clear();
                to_write_ = true;
            }
        }
        PopStyleColor();
        stood(item, "refazer");
        if (writes) {
            const float send = CalcTextSize("enviar").x + GetStyle().FramePadding.x * 2;
            char text[400];
            text[why_.copy(text, sizeof text - 1)] = 0;
            SetCursorPosX(GetCursorPosX() + pad);
            SetNextItemWidth(wide - pad * 2 - px(6) - send);
            if (std::exchange(to_write_, false)) SetKeyboardFocusHere();
            const bool enter = InputTextWithHint("##why", "o que refazer?", text, sizeof text, ImGuiInputTextFlags_EnterReturnsTrue);
            why_ = text;
            stood(item, "why");
            SameLine();
            const bool ready = why_.find_first_not_of(' ') != std::string::npos;   // without a word nobody knows what to redo
            BeginDisabled(!ready);
            const bool sent = Button("enviar");
            EndDisabled();
            stood(item, "enviar");
            if (ready && (enter || sent)) said = item;
        }
        Dummy({1, px(3)});
        const auto y = GetCursorScreenPos().y - px(3);
        GetWindowDrawList()->AddLine({lo.x + pad, y}, {lo.x + wide - pad, y}, kLine);
        PopID();
    }
    PopStyleVar();
    EndChild();
    End();
    if (said) say(*said, accepted);
    if (wanted) {
        to_open_ = std::move(wanted);
        wake();
    }
}

}  // namespace catalog
