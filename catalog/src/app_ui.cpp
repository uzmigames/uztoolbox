// The interface: the tabs across the top; below them the layout of the former web viewer - the list on the left, the model in the
// middle, its data on the right.
#include "app.hpp"
#include "vfx.hpp"
#include "icons.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <utility>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr const char* kDot = "  \xc2\xb7  ";

ImU32 step_color(const Step& s) {
    if (s.done()) return kAccent;
    if (s.state == "redo" || s.state == "late" || s.state == "stopped") return kWarn;
    return s.state == "working" || s.state == "review" ? kText : kEmpty;
}

std::string painted_of(const std::vector<Coat>& materials) {   // 2 of 7 materials
    const auto done = std::count_if(materials.begin(), materials.end(), [](const Coat& m) { return m.state == "done"; });
    return std::to_string(done) + " of " + std::to_string(materials.size()) + " materials";
}

std::string step_time(const Step& s) {   // how long it took, or for how long it has been open
    if (s.start <= 0) return {};
    const double end = s.end > 0 ? s.end : s.done() ? 0 : static_cast<double>(std::time(nullptr));
    return end - s.start >= 60 ? lasted(end - s.start) : std::string();   // less: work done elsewhere and handed in at once
}

// How far a piece of a map is: a disc that fills as it goes through its steps, green once it is finished.
void state_mark(ImDrawList* draw, ImVec2 middle, float radius, const Counted& piece) {
    const bool finished = piece.share >= 1;
    if (finished) draw->AddCircleFilled(middle, radius, kDoneText);
    else if (piece.share > 0) {
        const float top = -IM_PI / 2;
        draw->PathLineTo(middle);
        draw->PathArcTo(middle, radius, top, top + 2 * IM_PI * piece.share);
        draw->PathFillConcave(kAccent);
    }
    if (!finished) draw->AddCircle(middle, radius, kAccent, 0, std::max(1.f, radius * .22f));
}

float round_now() {   // 0 to 1 again and again: how far a sign has come on its way round, by the clock and not by the picture
    constexpr double kRound = 1.6;   // seconds
    return static_cast<float>(std::fmod(ImGui::GetTime(), kRound) / kRound);
}

}  // namespace

// Something is being made: a ring with a light that goes round. What waits for its turn stands still, dim.
void work_sign(ImDrawList* draw, ImVec2 middle, float radius, bool waiting) {
    const float thick = std::max(1.f, radius * .34f);
    draw->AddCircle(middle, radius, kEmpty, 0, thick);
    if (waiting) { draw->AddCircleFilled(middle, radius * .32f, kDim); return; }
    const float from = round_now() * 2 * IM_PI;
    draw->PathArcTo(middle, radius, from, from + IM_PI * .7f);
    draw->PathStroke(kBlue, thick * 1.3f);
}

// Ordered, and not there yet: a small projector whose light looks for it. Over its picture, where it has one, only the light.
static void ordered_tile(ImDrawList* draw, ImVec2 lo, ImVec2 hi, bool pictured) {
    const float side = hi.x - lo.x, middle = (lo.x + hi.x) / 2, foot = hi.y - side * .2f, width = side * .3f, round = round_now();
    const float up = lo.y + side * .1f + (side * .7f) * (.5f + .5f * std::cos(round * 2 * IM_PI));   // down and up again
    draw->PushClipRect(lo, hi, true);
    if (!pictured) {
        draw->AddQuadFilled({middle - width * .5f, foot}, {middle + width * .5f, foot}, {middle + width, lo.y + side * .1f}, {middle - width, lo.y + side * .1f}, IM_COL32(255, 150, 60, 26));
        draw->AddEllipse({middle, foot}, {width, width * .32f}, IM_COL32(255, 150, 60, 235), 0, 0, std::max(1.f, side * .03f));
        draw->AddEllipseFilled({middle, foot}, {width * .5f, width * .16f}, IM_COL32(255, 196, 130, 150));
    }
    const float reach = pictured ? side / 2 : width * (.62f + .38f * (foot - up) / (side * .7f));
    draw->AddRectFilledMultiColor({middle - reach, up - side * .12f}, {middle + reach, up}, IM_COL32(255, 150, 60, 0), IM_COL32(255, 150, 60, 0), IM_COL32(255, 150, 60, 70), IM_COL32(255, 150, 60, 70));
    draw->AddLine({middle - reach, up}, {middle + reach, up}, IM_COL32(255, 206, 150, 230), std::max(1.f, side * .025f));
    draw->PopClipRect();
    draw->AddRect(lo, hi, IM_COL32(255, 150, 60, 90), side * .07f);
}

void share_bar(ImDrawList* draw, ImVec2 lo, float width, float height, float share) {
    if (share <= 0) return;
    draw->AddRectFilled(lo, {lo.x + width, lo.y + height}, kEmpty, height / 2);
    draw->AddRectFilled(lo, {lo.x + width * share, lo.y + height}, kBlue, height / 2);
}

namespace {

double seconds_now() { return static_cast<double>(std::time(nullptr)); }

std::string when(double time) {
    char text[48] = "";
    const auto t = static_cast<std::time_t>(time);
    std::tm local{};
    if (t && !localtime_s(&local, &t)) std::strftime(text, sizeof text, "%d %b, %H:%M", &local);
    return text;
}

// The small green sign of a delivered creature, its right end at `right`; returns how wide it is.
float finished_badge(ImDrawList* draw, float right, float top, float line) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * .74f);
    const auto text = ImGui::CalcTextSize("finished");
    const float edge = std::round(text.y * .42f), width = text.x + edge * 2, y = std::round(top + (line - text.y) / 2);
    draw->AddRectFilled({right - width, y - 1}, {right, y + text.y + 1}, kDone, text.y);
    draw->AddText({right - width + edge, y}, kDoneText, "finished");
    ImGui::PopFont();
    return width;
}

// The sign of something at work, in the place of the green one or beside it.
float work_badge(ImDrawList* draw, float right, float top, float line, bool waiting) {
    const char* const said = waiting ? "waiting" : "at work";
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * .74f);
    const auto text = ImGui::CalcTextSize(said);
    const float edge = std::round(text.y * .42f), sign = text.y * .34f, width = text.x + edge * 2.6f + sign * 2, y = std::round(top + (line - text.y) / 2);
    draw->AddRectFilled({right - width, y - 1}, {right, y + text.y + 1}, waiting ? kRaised : kSelected, text.y);
    work_sign(draw, {right - width + edge + sign, y + text.y / 2}, sign, waiting);
    draw->AddText({right - text.x - edge, y}, waiting ? kDim : kBlue, said);
    ImGui::PopFont();
    return width;
}

const char* const kKinds[] = {"colour", "normal", "rough/metal", "occlusion", "glow", "height"};
constexpr unsigned kFlags[] = {MapColor, MapNormal, MapOrm, MapAo, MapGlow, MapHeight};

}  // namespace

void App::nothing_here(ImVec2 at, ImVec2 size) {
    static const std::map<std::string, const char*> about{
        {"Creatures", "The creatures, by biome."}, {"Players", "What is made for the players."}, {"Maps", "Levels, props, items, rocks, terrain and vegetation, by biome."},
        {"VFX", "The visual effects of biomes, spells, bosses and attacks."},
        {"Items", "Sets, weapons, full-body skins and single pieces, with every part on its own."}};
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kBack);
    column("nothing", at, size);
    ImGui::PopStyleColor();
    const std::string lines[] = {area_ + ": nothing here yet", about.at(area_)};
    float y = std::round(at.y + size.y / 2 - ImGui::GetTextLineHeight());
    for (const auto& line : lines) {
        GetWindowDrawList()->AddText({std::round(at.x + (size.x - ImGui::CalcTextSize(line.c_str()).x) / 2), y}, &line == lines ? kText : kDim, line.c_str());
        y += ImGui::GetTextLineHeight() + px(6);
    }
    ImGui::End();
}

// ---- left

const App::Tile* App::tile(const Entry& entry, const Listed& model) {
    const auto file = tile_file(model);
    if (file.empty()) return nullptr;
    auto [at, fresh] = tiles_.try_emplace(file.string());
    if (fresh || (at->second.old && !at->second.loading)) {
        at->second.loading = true;
        at->second.old = false;
        pictures_->post([this, file, key = file.string()]() -> Worker::Apply {
            std::error_code none;
            const auto time = std::filesystem::last_write_time(file, none);
            std::shared_ptr<Picture> read;
            try { if (!none) read = std::make_shared<Picture>(read_picture(file, 128)); } catch (const std::exception&) {}
            return [this, key, read, time, found = !none] {
                auto& t = tiles_[key];
                t.loading = false;
                t.time = found ? time : std::filesystem::file_time_type{};
                if (read) t.texture = renderer_.upload(*read, Texel::Color, true);
                else t.texture = {};
            };
        });
    }
    auto& last = faces_[entry.id + '/' + model.piece];
    if (at->second.texture.picture && last != at->first) {
        tiles_.erase(last);
        last = at->first;
    }
    const auto before = at->second.texture.picture ? tiles_.end() : tiles_.find(last);
    return before == tiles_.end() ? &at->second : &before->second;
}

// The title of a group; a click closes or opens it. Returns whether its rows are hidden: a filter looks into every group.
bool App::group_title(const std::string& group, const std::vector<const Entry*>& shown) {
    const auto facts = std::to_string(std::count_if(shown.begin(), shown.end(), [&](const Entry* e) { return e->group == group; }));
    const auto key = area_ + '/' + group;
    const bool closed = folded(key) && !narrowed(area_);
    ImGui::Dummy({1, px(3)});
    const auto at = ImGui::GetCursorScreenPos();
    const ImVec2 size{ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight()};
    ImGui::PushID(group.c_str());
    if (ImGui::InvisibleButton("group", size) && !narrowed(area_)) fold(key, !closed);
    ImGui::PopID();
    auto* draw = GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight(), y = std::round(at.y + (size.y - line) / 2), pad = px(5);
    draw->AddRectFilled(at, {at.x + size.x, at.y + size.y}, ImGui::IsItemHovered() ? kLine : kRaised, px(4));
    ImGui::RenderArrow(draw, {at.x + pad, y + line * .14f}, kDim, closed ? ImGuiDir_Right : ImGuiDir_Down, .72f);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * .82f);
    const auto tail = ImGui::CalcTextSize(facts.c_str());
    draw->AddText({at.x + size.x - pad - tail.x, std::round(at.y + (size.y - tail.y) / 2)}, kDim, facts.c_str());
    ImGui::PopFont();
    if (closed) {   // what is at work behind a closed title is seen on it
        bool work = false, wait = false;
        for (const auto* e : shown) if (e->group == group) for (const auto* j : jobs_of(*e)) (j->waiting ? wait : work) = true;
        if (work || wait) work_sign(draw, {at.x + size.x - pad - tail.x - px(12), at.y + size.y / 2}, px(4.5f), !work);
    }
    ImGui::PushFont(bold(), 0);
    const float x = at.x + pad + line;
    draw->AddText({x, y}, kAccent, clipped(group, at.x + size.x - pad * 2 - tail.x - x).c_str());
    ImGui::PopFont();
    return closed;
}

bool App::row(const Entry& entry, const Listed& model, bool sub, bool selected) {
    const float side = px(sub ? 34.f : 52.f), pad = px(5), indent = sub ? px(16) : 0;
    const auto at = ImGui::GetCursorScreenPos();
    const auto work = sub ? Progress{} : progress(entry);
    const ImVec2 size{ImGui::GetContentRegionAvail().x, side + pad * 2 + (work.now ? px(7) : 0)};
    ImGui::PushID(sub ? model.piece.c_str() : "whole");
    const bool pressed = ImGui::InvisibleButton("row", size);
    ImGui::PopID();
    if (!ImGui::IsItemVisible()) return pressed;
    auto* draw = GetWindowDrawList();
    const ImVec2 end{at.x + size.x, at.y + size.y};
    if (selected || ImGui::IsItemHovered()) draw->AddRectFilled(at, end, selected ? kSelected : kRaised, px(4));
    const ImVec2 lo{at.x + pad + indent, at.y + pad}, hi{lo.x + side, lo.y + side};
    const auto* face = &model;   // a scene says little in a small square: the picture of its level does
    if (!sub && entry.scenery)
        for (const auto& m : entry.models) if (!m.picture.empty()) { face = &m; break; }
    const auto* t = tile(entry, *face);
    if (t && t->texture.picture) draw->AddImageRounded(texture_of_frame(t->texture.picture.get()), lo, hi, {0, 0}, {1, 1}, face->loading ? IM_COL32(150, 132, 112, 255) : IM_COL32_WHITE, px(3));
    else draw->AddRectFilled(lo, hi, face->loading ? IM_COL32(20, 18, 17, 255) : IM_COL32(0x3f, 0x40, 0x44, 255), px(3));
    if (face->loading) {
        ordered_tile(draw, lo, hi, t && t->texture.picture);
        ordered_seen_ = true;
    }
    const float x = hi.x + px(9), room = end.x - x - pad, line = ImGui::GetTextLineHeight();
    if (sub) {
        const auto count = model.triangles ? shortened(model.triangles) : model.steps.empty() ? std::string() : model.steps[current_step(model)].name;
        float tail = ImGui::CalcTextSize(count.c_str()).x;
        for (const auto* j : jobs_of(entry))   // it is built again, or one of its pieces is being made
            if (!j->waiting && (j->model == model.piece || makes(*j, model.piece) || std::any_of(model.scene.begin(), model.scene.end(), [&](const Counted& o) { return !o.state.empty() && makes(*j, o.name); }))) {
                work_sign(draw, {end.x - pad - tail - px(12), lo.y + side / 2}, px(4.5f), false);
                draw->AddText({x, lo.y + (side - line) / 2}, kText, clipped(model.name, room - tail - px(26)).c_str());
                draw->AddText({end.x - pad - tail, lo.y + (side - line) / 2}, kDim, count.c_str());
                return pressed;
            }
        draw->AddText({x, lo.y + (side - line) / 2}, selected ? kText : kDim, clipped(model.name, room - tail - px(6)).c_str());
        draw->AddText({end.x - pad - tail, lo.y + (side - line) / 2}, kDim, count.c_str());
        return pressed;
    }
    std::int64_t clips = 0;
    std::size_t variants = 0;
    for (const auto& m : entry.models) { clips = std::max(clips, m.clips); variants += !m.variant.empty(); }
    std::string holds;   // what the scenes of an environment show: 36 rooms, 88 pieces, 48 props
    std::vector<std::pair<std::string, std::size_t>> units;
    for (const auto& m : entry.models) {
        if (m.scene.empty()) continue;
        const auto known = std::find_if(units.begin(), units.end(), [&](const auto& u) { return u.first == m.unit; });
        if (known == units.end()) units.push_back({m.unit, m.scene.size()});
        else known->second += m.scene.size();
    }
    for (const auto& [unit, count] : units) holds += (holds.empty() ? "" : kDot) + std::to_string(count) + " " + unit;
    std::string facts = !holds.empty() ? holds : model.slot == "set" && entry.models.size() > 1 ? std::to_string(entry.models.size() - 1) + (entry.models.size() > 2 ? " parts" : " part")
                      : entry.scenery ? std::to_string(entry.models.size() - 1) + " props"
                      : entry.models.size() - variants > 1 ? std::to_string(entry.models.size() - variants) + " models"
                      : model.triangles ? shortened(model.triangles) + " tris" : "being prepared";
    if (clips) facts += "  \xc2\xb7  " + std::to_string(clips) + " anims";
    if (variants) facts += "  \xc2\xb7  " + std::to_string(variants) + (variants > 1 ? " variants" : " variant");
    const bool map_paints = entry.scenery && std::any_of(model.steps.begin(), model.steps.end(), [](const Step& s) { return s.id == "paint" && !s.done(); });
    if (work.now && (!model.painted || being_painted(model) || map_paints)) {   // until it is painted: where it is
        const auto& made = work.now->materials;
        facts = work.now->name + kDot + (made.empty() ? std::string(state_title(work.now->state)) : painted_of(made));
    }
    std::string origin = entry.family + "  \xc2\xb7  " + ago(entry.time, static_cast<double>(std::time(nullptr)));
    auto at_work = jobs_of(entry);
    std::stable_partition(at_work.begin(), at_work.end(), [](const Job* j) { return !j->waiting && !j->pieces.empty(); });
    const bool busy = std::any_of(at_work.begin(), at_work.end(), [](const Job* j) { return !j->waiting; });
    if (!at_work.empty()) facts = line_of(*at_work.front(), seconds_now());   // what is being made, and since when; a second job takes the line above it
    if (at_work.size() > 1) {
        origin = std::move(facts);
        facts = line_of(*at_work[1], seconds_now());
        if (at_work.size() > 2) facts = "+" + std::to_string(at_work.size() - 1) + kDot + facts;
    }
    const float little = ImGui::GetStyle().FontSizeBase * .82f;
    float badge = finished(entry) ? finished_badge(draw, end.x - pad, lo.y - px(1), line) + px(6) : 0;
    if (!at_work.empty()) badge += work_badge(draw, end.x - pad - badge, lo.y - px(1), line, !busy) + px(6);
    draw->AddText({x, lo.y - px(1)}, kText, clipped(entry.name, room - badge).c_str());
    ImGui::PushFont(nullptr, little);
    draw->AddText({x, lo.y + line}, at_work.size() > 1 && busy ? kText : kDim, clipped(origin, room).c_str());
    draw->AddText({x, lo.y + line + ImGui::GetTextLineHeight() * .98f}, busy && !(at_work.size() > 1 && at_work[1]->waiting) ? kText : kDim, clipped(facts, room).c_str());
    ImGui::PopFont();
    if (work.now) {   // one piece of the bar for each step
        const float gap = px(2), piece = (room - gap * (work.total - 1)) / work.total, y = end.y - px(8);
        float left = x;
        for (const auto& m : entry.models) {
            if (!m.variant.empty()) continue;
            for (const auto& s : m.steps) {
                draw->AddRectFilled({left, y}, {left + piece, y + px(4)}, s.share > 0 ? kEmpty : step_color(s), px(1.5f));
                if (s.share > 0) draw->AddRectFilled({left, y}, {left + std::max(px(2), piece * s.share), y + px(4)}, kAccent, px(1.5f));   // as many of its pieces as have passed it
                if (std::any_of(at_work.begin(), at_work.end(), [&](const Job* j) { return !j->waiting && step_of(m, j->step) == static_cast<int>(&s - m.steps.data()); })) {   // the step in work: a light runs through it
                    const float light = piece * .3f, end_ = left + (piece + light) * round_now(), from = std::max(left, end_ - light), to = std::min(left + piece, end_);   // it comes in at the left end and goes out at the right one
                    if (to > from) draw->AddRectFilled({from, y - px(1)}, {to, y + px(5)}, kText, px(2));
                }
                left += piece + gap;
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%d of %d steps done", work.done, work.total);
    }
    return pressed;
}

void App::list_column(ImVec2 at, ImVec2 size) {
    column("list", at, size);
    if (area_ == kAreas[1]) {   // the players: what they are, and how they move
        static const char* const kinds[] = {"characters", "animations"};
        if (const int to = segments("kind", kinds, 2, moves_on_); to >= 0) show_moves(to == 1);
        ImGui::Spacing();
        if (moves_on_ && aside_.on) {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s", "The clips are here again when the catalogue takes the card back.");
            ImGui::PopTextWrapPos();
            ImGui::End();
            return;
        }
        if (moves_on_) {
            const auto was = std::pair{MovesRoom::chosen, MovesRoom::everything};
            moves().list(size.x);
            if (!(was == std::pair{MovesRoom::chosen, MovesRoom::everything})) keep();   // a clip takes its weapon along
            ImGui::End();
            return;
        }
    }
    if (area_ == kAreas[4]) {   // the sets as they are, and on the mannequin
        static const char* const kinds[] = {"sets", "try on", "adjust"};
        if (const int to = segments("kind", kinds, 3, adjust_ ? 2 : try_on_); to == 2) {
            const auto all = adjustable();
            show_adjust(!tailoring_.set.empty() || all.empty() ? tailoring_.set : all.front());
        } else if (to >= 0) {
            if (to == 0) leave_adjust();
            adjust_ = false;
            show_try(to == 1);
        }
        ImGui::Spacing();
        if (adjust_) {
            adjust_column();
            ImGui::End();
            return;
        }
        if (try_on_) {
            try_column();
            ImGui::End();
            return;
        }
    }
    char text[128];
    const auto length = filter_.copy(text, sizeof text - 1);
    text[length] = 0;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - px(122));
    if (ImGui::InputTextWithHint("##filter", area_ == kAreas[4] ? "filter (name, kind)" : "filter (name, biome)", text, sizeof text)) filter_ = text;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    static const char* const orders[] = {"newest", "name", "animations", "triangles"};
    int order = static_cast<int>(order_);
    if (ImGui::Combo("##order", &order, orders, 4)) order_ = static_cast<Order>(order);
    const std::string slot = area_ == kAreas[4] ? slot_ : std::string();   // of Items: the parts for one place of the body, out of every set
    if (area_ == kAreas[4]) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##slot", slot_.empty() ? "every slot" : slot_.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("every slot", slot_.empty())) slot_.clear();
            for (const auto* s : kSlots) if (ImGui::Selectable(s, slot_ == s)) slot_ = s;
            ImGui::EndCombo();
        }
    }
    const bool imports = area_.starts_with("Creatures");
    ImGui::BeginChild("rows", {0, imports ? -ImGui::GetFrameHeightWithSpacing() : 0});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(1)});
    const auto& shown = arranged(area_);
    std::string wanted;
    const Entry* before = nullptr;
    const bool grouped = !library_->groups.empty();
    bool closed = false;
    for (const auto* e : shown) {
        if (grouped && (!before || before->group != e->group)) closed = group_title(e->group, shown);
        before = e;
        if (closed) continue;
        ImGui::PushID(e->id.c_str());
        const bool open = e->id == entry_id_, many = e->models.size() > 1;
        if (row(*e, e->models.front(), false, open && !many)) wanted = e->id;
        if (many && (open || !slot.empty()))
            for (const auto& m : e->models) if ((slot.empty() || m.slot == slot) && row(*e, m, true, open && m.piece == piece_)) wanted = e->id + '/' + m.piece;
        ImGui::PopID();
    }
    if (shown.empty()) ImGui::TextDisabled(library_->entries.empty() ? "The list is being made." : !narrowed(area_) ? "Nothing here yet." : "Nothing matches the filter.");
    ImGui::PopStyleVar();
    ImGui::EndChild();
    if (imports) {
        if (ImGui::Button("Import package", {-1, 0})) import_package();
        ImGui::SetItemTooltip("a model with all its originals, out of one file");
    }
    ImGui::End();
    if (!wanted.empty() && wanted != (piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_)) open(wanted);
}

// ---- middle

void App::toolbar(ImVec2 at, float width, float height) {
    const BarStyle style;
    column("toolbar", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY(std::floor((height - ImGui::GetFrameHeight()) / 2));
    GetWindowDrawList()->AddLine({at.x, at.y + height - 1}, {at.x + width, at.y + height - 1}, kLine);
    const bool called = has_hologram(), seen = !shown_.glb.empty() || effect_;
    if ((!shown_.steps.empty() && (seen || called)) || photographed()) {
        std::vector<Tab> tabs;
        std::vector<const char*> names;
        if (called) { tabs.push_back(Tab::Model); names.push_back("hologram"); }   // the first of them: what it stands for is told by its place
        if (seen || photographed()) { tabs.push_back(Tab::Model); names.push_back(effect_ ? "effect" : shown_.sketch ? "sketch" : "model"); }
        if (!shown_.steps.empty()) { tabs.push_back(Tab::Process); names.push_back("process"); }
        if (shown_.staged) { tabs.push_back(Tab::Screenshots); names.push_back("screenshots"); }
        if (photographed()) { tabs.push_back(Tab::Render); names.push_back("render"); }
        const auto on = called && in_hologram() ? 0 : std::find(tabs.begin() + called, tabs.end(), in_screenshots() ? Tab::Screenshots : in_render() ? Tab::Render : in_process() ? Tab::Process : Tab::Model) - tabs.begin();
        if (const int t = segments("tab", names.data(), static_cast<int>(names.size()), static_cast<int>(on)); t >= 0) called && !t ? call_hologram(true) : show_tab(tabs[t]);
        ImGui::SameLine(0, px(18));
    }
    if (in_effect()) {
        say(effect_->loop() > 0 ? "goes round without an end" : "happens once, and comes again after a pause", kDim);
        ImGui::End();
        return;
    }
    if (in_render()) {
        render_bar();
        ImGui::End();
        return;
    }
    if (in_screenshots()) {
        lens_bar();
        ImGui::End();
        return;
    }
    if (in_process()) {
        const auto& s = shown_.steps[step_];
        std::string facts = state_title(s.state);
        if (s.attempt > 1) facts += kDot + ("attempt " + std::to_string(s.attempt));
        if (const auto time = step_time(s); !time.empty()) facts += kDot + time;
        if (!s.materials.empty()) facts += kDot + painted_of(s.materials);
        const auto fresh = [&](const char* what) { return std::count_if(s.materials.begin(), s.materials.end(), [&](const Coat& m) { return m.fresh == what; }); };
        for (const auto& m : s.materials) if (m.state == "now") facts += kDot + ("painting " + m.name);
        if (const auto n = fresh("exporting")) facts += kDot + ("exporting " + std::to_string(n) + " new to the model");
        else if (const auto k = fresh("painted")) facts += kDot + std::to_string(k) + " new, not on the model yet";
        if (s.live && !s.pictures.empty() && !on_model()) facts += kDot + std::string("pictures of the work still going on");
        for (const auto& j : jobs_) if (j.item == entry_id_ && !j.waiting && step_of(shown_, j.step) == step_) facts += kDot + (j.what + ", " + elapsed(seconds_now() - j.since));
        say(s.name + ": " + facts, kDim);
        const bool parts = on_model() && has_pieces();
        if (parts) pieces_switch();
        if (on_model() && live_work()) {
            if (parts) ImGui::SameLine(0, px(4));
            work_switch();
        }
        ImGui::End();
        return;
    }
    ImGui::BeginDisabled(!renderer_.model() || arriving());
    std::vector<Mode> modes{Mode::Textured, Mode::Clay, Mode::Wire};
    std::vector<Choice> shown{{Icon::Textured, "textured", "The model in its paint, in the studio."}, {Icon::Clay, "clay", "The form alone, without its paint."}, {Icon::Wire, "wire", "Its triangles."}};
    if (!in_scene()) { modes.push_back(Mode::Uv); shown.push_back({Icon::Uv, "UV", "How the maps lie on it, laid flat."}); }
    if (can_render()) { modes.push_back(Mode::Render); shown.push_back({Icon::Render, "render", "Out of doors, with a sun and a sky."}); }
    if (can_film()) { modes.push_back(Mode::Cinematic); shown.push_back({Icon::Cinematic, "cinematic", "Large soft lamps, as for a portrait. At rest it gets softer still."}); }
    static constexpr Choice sides[] = {{Icon::Front, "front"}, {Icon::Quarter, "three quarters"}, {Icon::Side, "side"}, {Icon::Back, "back"}};
    const float apart = px(12), together = px(3);   // between two groups; within one
    const auto on = std::find(modes.begin(), modes.end(), mode()) - modes.begin();
    if (const int m = icon_segments("mode", shown.data(), static_cast<int>(shown.size()), static_cast<int>(on)); m >= 0) show_mode(modes[m]);
    ImGui::SameLine(0, apart);
    if (const int s = icon_segments("side", sides, 4, -1); s >= 0) {
        show_side(static_cast<Side>(s));
        touch_work();
    }
    bool first = true;   // of the switches
    const auto beside = [&] { ImGui::SameLine(0, first ? apart : together); first = false; };
    if (mode() == Mode::Render) {   // its light; bones and grid belong to the studio
        static constexpr Choice weathers[] = {{Icon::Sun, "sun"}, {Icon::Evening, "evening"}, {Icon::Overcast, "overcast"}};   // as Weather
        ImGui::SameLine(0, apart);
        if (const int w = icon_segments("weather", weathers, 3, static_cast<int>(view_.weather)); w >= 0) view_.weather = static_cast<Weather>(w);
        ImGui::SameLine(0, px(8));
        ImGui::SetNextItemWidth(px(110));
        ImGui::SliderFloat("##sun", &view_.sun, -180, 180, "%.0f\xc2\xb0", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Turns the sun round the model.");
    } else if (mode() != Mode::Cinematic) {
        if (renderer_.model() && !renderer_.model()->clips.empty()) {
            beside();
            if (icon_switch({Icon::Skeleton, "skeleton"}, view_.skeleton)) view_.skeleton = !view_.skeleton;
        }
        beside();
        if (icon_switch({Icon::Grid, "grid"}, view_.grid)) view_.grid = !view_.grid;
    }
    if (can_stand()) {
        beside();
        if (icon_switch({Icon::Person, "person", "Somebody of 1.80 m beside the model, and how large it is."}, person_.on)) show_person(!person_.on);
    }
    if (can_carry()) {
        beside();
        const auto& name = shown_.effects.front().name;
        if (icon_switch({Icon::Effects, "effects", name.empty() ? "The effect that belongs to this model." : name.c_str()}, carried_.on)) show_effects(!carried_.on);
    }
    if (mode() == Mode::Cinematic) {
        beside();
        film_switch();
    }
    if (has_pieces()) {
        beside();
        pieces_switch();
    }
    if (live_work()) {
        beside();
        work_switch();
    }
    if (renderer_.cloth()) {
        beside();
        if (icon_switch({Icon::Cloth, "cloth", "Off: the cloth hangs on the bones of the clip, as in a far level of detail."}, view_.cloth)) view_.cloth = !view_.cloth;
        ImGui::SameLine(0, together);
        ImGui::SetNextItemWidth(px(110));
        ImGui::BeginDisabled(!view_.cloth);
        ImGui::SliderFloat("##wind", &view_.wind, 0, 12, "wind %.0f m/s", ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0, px(14));
    ImGui::SetNextItemWidth(std::min(px(150), ImGui::GetContentRegionAvail().x));
    if (ImGui::BeginCombo("##upscale", kUpscales[upscale_].title)) {
        for (int i = 0; i < static_cast<int>(std::size(kUpscales)); ++i) {
            const auto percent = std::to_string(std::lround(kUpscales[i].scale * 100)) + "%";
            if (ImGui::Selectable(kUpscales[i].title, i == upscale_)) set_upscale(i);
            ImGui::SameLine(px(130));
            ImGui::TextDisabled("%s", percent.c_str());
        }
        ImGui::Separator();
        if (bool on = steps_aside_; ImGui::Checkbox("step aside for a high", &on)) let_aside(on);
        ImGui::SetItemTooltip("While a high is generated nothing is drawn here, and the memory of the card is given to it.");
        ImGui::EndCombo();
    } else ImGui::SetItemTooltip("AMD FSR 1: what moves is drawn smaller and brought to full size, which is lighter for the video card.\nAt rest the model is drawn once in full resolution.");
    ImGui::End();
}

void App::picture(ImDrawList* draw, const Texture& texture, ImVec2 lo, ImVec2 hi, ImVec2 uv0, ImVec2 uv1, DirectX::XMFLOAT4 mask) {
    struct Data { Renderer* renderer; gpu::View* view; DirectX::XMFLOAT4 mask; };
    const Data data{&renderer_, texture.picture.get(), mask};
    draw->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
        const auto& d = *static_cast<const Data*>(cmd->UserCallbackData);
        d.renderer->begin_picture_ui(d.view, d.mask);
    }, const_cast<Data*>(&data), sizeof data);
    draw->AddImage(texture_of_frame(texture.picture.get()), lo, hi, uv0, uv1);
    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState);
}

// A picture that fits its place: the wheel zooms at the cursor, a drag moves it, a click goes between whole and real pixels.
void App::pan_picture(const char* id, ImVec2 at, ImVec2 size, const Texture& texture, PanView& pan, DirectX::XMFLOAT4 mask) {
    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton(id, size);
    const auto& io = ImGui::GetIO();
    const float fit = std::min(size.x / texture.width, size.y / texture.height);
    const ImVec2 middle{at.x + size.x / 2, at.y + size.y / 2};
    const auto zoom_to = [&](float zoom) {   // the point under the cursor stays there
        const ImVec2 off{io.MousePos.x - middle.x, io.MousePos.y - middle.y};
        const float before = fit * pan.zoom, after = fit * zoom;
        pan.centre.x += off.x / texture.width * (1 / before - 1 / after);
        pan.centre.y += off.y / texture.height * (1 / before - 1 / after);
        pan.zoom = zoom;
    };
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) zoom_to(std::clamp(pan.zoom * std::pow(1.15f, io.MouseWheel), 1.f, 40.f));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0)) {
        pan.centre.x -= io.MouseDelta.x / (fit * pan.zoom * texture.width);
        pan.centre.y -= io.MouseDelta.y / (fit * pan.zoom * texture.height);
    } else if (ImGui::IsItemDeactivated() && io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold) {
        zoom_to(pan.zoom > 1.001f ? 1.f : std::max(1.001f, 1 / fit));
    }
    for (int axis = 0; axis < 2; ++axis) {   // the picture never leaves its place
        const float shown = (axis ? size.y : size.x) / (fit * pan.zoom * (axis ? texture.height : texture.width));
        auto& c = axis ? pan.centre.y : pan.centre.x;
        c = shown >= 1 ? .5f : std::clamp(c, shown / 2, 1 - shown / 2);
    }
    const float w = texture.width * fit * pan.zoom, h = texture.height * fit * pan.zoom;
    const ImVec2 lo{std::round(middle.x - pan.centre.x * w), std::round(middle.y - pan.centre.y * h)}, hi{lo.x + std::round(w), lo.y + std::round(h)};
    auto* draw = GetWindowDrawList();
    draw->PushClipRect(at, {at.x + size.x, at.y + size.y}, true);
    picture(draw, texture, lo, hi, {0, 0}, {1, 1}, mask);
    draw->PopClipRect();
}

void App::hold_camera(ImVec2 size) {
    const auto& io = ImGui::GetIO();
    auto& c = view_.camera;
    const float aspect = size.x / size.y;
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
        c.yaw = std::remainder(c.yaw - io.MouseDelta.x * 2 * DirectX::XM_PI / size.y, 2 * DirectX::XM_PI);
        c.pitch = std::clamp(c.pitch + io.MouseDelta.y * 2 * DirectX::XM_PI / size.y, -1.56f, 1.56f);
    } else if (ImGui::IsItemActive()) {
        const float unit = c.extent(aspect) * 2 / size.y, x = -io.MouseDelta.x * unit, y = io.MouseDelta.y * unit;
        c.target.x += std::cos(c.yaw) * x - std::sin(c.yaw) * std::sin(c.pitch) * y;
        c.target.y += std::cos(c.pitch) * y;
        c.target.z += -std::sin(c.yaw) * x - std::cos(c.yaw) * std::sin(c.pitch) * y;
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) c.zoom = std::clamp(c.zoom * std::pow(1.1f, io.MouseWheel), .1f, 60.f);
}

void App::middle(ImVec2 at, ImVec2 size) {
    if (size.x < 8 || size.y < 8) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kBack);
    column("view", at, size, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (aside_.on) {
        aside_view(at, size);
        ImGui::End();
        return;
    }
    if (in_hologram()) {
        hologram_view(at, size);
        if (reel_shown()) reel(at, size);
        ImGui::End();
        return;
    }
    if (opening_ && another_ && !effect_ && !shown_.effect.empty() && tab_ == Tab::Model) {   // an effect: nothing else is on the card, and its steps would only flash by
        wake();
        arrival(at, size);
        ImGui::End();
        return;
    }
    if (in_screenshots() || (in_process() && !on_model())) {
        in_screenshots() ? screenshots_view(at, size) : process_view(at, size);
        ImGui::End();
        return;
    }
    if (opening_ && another_) wake();   // the sign comes, and turns, by itself
    if (arriving()) {
        arrival(at, size);
        ImGui::End();
        return;
    }
    if (in_render()) render_view(at, size);
    else if (in_effect()) effect_view(at, size);
    else if (renderer_.model()) {
        film_part(at, size);
        ImGui::SetNextItemAllowOverlap();   // the levels of detail lie on it
        ImGui::InvisibleButton("model", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const auto& io = ImGui::GetIO();
        if (view_.mode == Mode::Uv) {
            const float side = std::max(64.f, std::min(size.x, size.y) - 30) * view_.uv_zoom;
            if (ImGui::IsItemActive()) { view_.uv_centre.x -= io.MouseDelta.x / side; view_.uv_centre.y -= io.MouseDelta.y / side; }
            if (ImGui::IsItemHovered() && io.MouseWheel != 0) {
                const float zoom = std::clamp(view_.uv_zoom * std::pow(1.15f, io.MouseWheel), 1.f, 40.f), k = 1 / side - 1 / (side * zoom / view_.uv_zoom);
                view_.uv_centre.x += (io.MousePos.x - at.x - size.x / 2) * k;
                view_.uv_centre.y += (io.MousePos.y - at.y - size.y / 2) * k;
                view_.uv_zoom = zoom;
            }
            if (view_.uv_zoom <= 1) view_.uv_centre = {.5f, .5f};
        } else {
            if (!in_adjust() || !adjust_mouse(at, size)) hold_camera(size);
            if ((ImGui::IsItemActive() && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) || (ImGui::IsItemHovered() && io.MouseWheel != 0)) touch_work();
        }
        view_.maps = MapAll & ~maps_off_;
        if (model_changed_) list_pieces();
        View now = view_;
        now.mode = mode();
        renderer_.stand(now);
        view_.camera = now.camera;   // what is pointed at and where the names stand is asked of it
        if (in_scene()) pick_object(at, size);
        now.only = view_.only;       // a click has chosen another object: it is drawn from where it is seen now
        now.camera = view_.camera;
        now.mode = mode();
        renderer_.stand(now);
        const bool row = reel_shown();
        if (row) stand_beside(now, size);
        else atelier_.placed = false;
        draw_model(now, at, size, ImGui::IsItemActive());
        if (in_scene()) object_names(at, size);
        if (in_adjust()) chosen_box(at, size);
        counts(at, size.x);
        work_caption(at, size);
        if (row) reel(at, size);
        paint_bar(at, size);
    } else if (whole_.picture) {
        const float edge = px(14);
        pan_picture("whole", {at.x + edge, at.y + edge}, {size.x - edge * 2, size.y - edge * 2}, whole_, whole_pan_, {1, 1, 1, 1});
    }
    if (const auto told = full_ ? messages() : std::vector<Cell>{}; !told.empty()) {   // there is no line at the foot then: over the picture, at its foot
        const auto text = clipped(told[0].text, size.x - px(40));
        const auto wide = ImGui::CalcTextSize(text.c_str());
        const ImVec2 lo{at.x + px(10), at.y + size.y - px(18) - wide.y};
        GetWindowDrawList()->AddRectFilled(lo, {lo.x + wide.x + px(16), lo.y + wide.y + px(8)}, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 190), px(4));
        GetWindowDrawList()->AddText({lo.x + px(8), lo.y + px(4)}, told[0].ink, text.c_str());
    }
    wear_tiles(at, size);
    piece_list(at, size);
    ImGui::End();
}

// Another model is being read: its small picture, its name and a sign that turns, in place of the last model.
void App::arrival(ImVec2 at, ImVec2 size) {
    auto* draw = GetWindowDrawList();
    const auto found = find(*library_, open_id());
    const auto* face = found.model ? tile(*found.entry, *found.model) : nullptr;
    const float side = std::min(px(128), std::min(size.x, size.y) * .4f), line = ImGui::GetTextLineHeight(), radius = px(8);
    const float x = std::round(at.x + size.x / 2);
    float y = std::round(at.y + (size.y - side - line * 2 - px(24)) / 2);
    if (face && face->texture.picture) draw->AddImageRounded(texture_of_frame(face->texture.picture.get()), {x - side / 2, y}, {x + side / 2, y + side}, {0, 0}, {1, 1}, IM_COL32(255, 255, 255, 150), px(6));
    else draw->AddRectFilled({x - side / 2, y}, {x + side / 2, y + side}, kRaised, px(6));
    y += side + px(14);
    ImGui::PushFont(bold(), 0);
    const auto name = clipped(shown_name_ + (several_ ? kDot + shown_.name : std::string()), size.x - px(40));
    draw->AddText({std::round(x - ImGui::CalcTextSize(name.c_str()).x / 2), y}, kText, name.c_str());
    ImGui::PopFont();
    y += line + px(10);
    const char* words = "loading\xe2\x80\xa6";
    const float wide = radius * 2 + px(8) + ImGui::CalcTextSize(words).x, left = std::round(x - wide / 2);
    work_sign(draw, {left + radius, y + line / 2}, radius, false);
    draw->AddText({left + radius * 2 + px(8), y}, kDim, words);
}

// The model with its effect. When that one cannot be drawn, the model alone, and why.
gpu::View* App::draw_carried(const View& now, int w, int h, float scale) {
    auto* const other = std::exchange(renderer_.effect, carried_.live.get());   // the command line may have put one there
    try {
        auto* const done = renderer_.draw(now, w, h, scale);
        renderer_.effect = other;
        return done;
    } catch (const std::runtime_error& e) {
        renderer_.effect = other;
        carried_.live.reset();   // not asked for again until it is another one
        status_ = "The effect of this model does not play: " + std::string(e.what());
        return renderer_.draw(now, w, h, scale);
    }
}

void App::draw_model(const View& asked, ImVec2 at, ImVec2 size, bool in_hand) {
    View now = asked;
    const ImVec2 drawn = film_size(size), to{at.x + std::floor(size.x), at.y + std::floor(size.y)};
    const int w = static_cast<int>(drawn.x), h = static_cast<int>(drawn.y);
    if (renderer_.away()) {   // the next model is on its way to the card
        if (still_view(at, size)) return;
        if (drawn_ && !model_changed_) GetWindowDrawList()->AddImage(texture_of_frame(drawn_), at, to);
        return;
    }
    aside_.still = {};
    const bool swings = [&] { const Tempo::In part(tempo_, Tempo::Cloth); return renderer_.move_cloth(now, passed_, animating() ? speed : 0); }();
    const bool moved = !(now == drawn_view_), resized = w != drawn_width_ || h != drawn_height_;
    const bool solid = now.mode != Mode::Wire && now.mode != Mode::Uv;   // lines one pixel wide are not worth enlarging
    const bool held = drawn_scale_ < 1 && in_hand;   // a hand that rests for a moment is still turning the model
    const float scale = solid && !model_changed_ && !resized && (moved || held) && !filming() ? kUpscales[upscale_].scale : 1;   // a film is always drawn in full
    renderer_.studio_step = 1;   // at rest a round of its lamps is added to a portrait with every picture, until it is as soft as it gets
    renderer_.studio_moves = light_paint() || moved || held;
    if (model_changed_) warm_ = 4;   // the first pictures bring the maps to the card: their time says nothing about the model
    const bool carried = carries();
    if (warm_ > 0 || moved || resized || scale != drawn_scale_ || renderer_.unfinished() || carried || carried != carried_.drawn) {   // else the last picture still holds
        const Tempo::In part(tempo_, Tempo::Model);
        carried_.drawn = carried;
        try {
            drawn_ = carried ? draw_carried(now, w, h, scale) : renderer_.draw(now, w, h, scale);
        } catch (const std::runtime_error&) {   // the card is full, a generator may be at work on it: the studio needs much less
            if (now.mode != Mode::Render && now.mode != Mode::Cinematic) throw;
            renderer_.leave_day();
            if (in_render()) {
                tab_ = Tab::Model;
                now = view_;
            } else show_mode(Mode::Textured);
            now.mode = mode();
            renderer_.stand(now);
            status_ = asked.mode == Mode::Render ? "The video card has no room for the render mode now." : "The video card has no room for the cinematic mode now.";
            drawn_ = renderer_.draw(now, w, h, scale);
        }
        drawn_scale_ = scale;
        if (renderer_.unfinished()) wake();   // out of doors a view at rest gets better over some pictures
        if (scale < 1 && !animating()) wake();   // the next picture finds out whether it still moves; a clip brings its own
        drawn_view_ = now;
        drawn_width_ = w;
        drawn_height_ = h;
        model_changed_ = false;
        if (warm_ > 0 && warm_--) wake();
    }
    if (swings && !animating()) wake(2);   // the clip stands, the cloth not yet
    film_picture();
    GetWindowDrawList()->AddImage(texture_of_frame(drawn_), at, to);
    if (person_.on && can_stand()) person(now, at, {to.x - at.x, to.y - at.y});
}

// The middle is the last thing used here: its hover and its clicks are those of the scene.
void App::pick_object(ImVec2 at, ImVec2 size) {
    const auto& io = ImGui::GetIO();
    const bool still = io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold;
    const bool clicked = ImGui::IsItemDeactivated() && ImGui::IsMouseReleased(0) && still;
    int under = -1;
    if (clicked || (view_.only < 0 && ImGui::IsItemHovered() && !ImGui::IsItemActive())) {   // of a piece alone only a click matters: it may have millions of triangles
        DirectX::XMVECTOR from, direction;
        view_.camera.ray((io.MousePos.x - at.x) / size.x, (io.MousePos.y - at.y) / size.y, size.x / size.y, from, direction);
        under = hit(*renderer_.model(), from, direction, view_.only);
    }
    if (clicked && (under < 0) != (view_.only < 0)) show_object(under);   // an object alone, or beside it: all of them again
    else if (view_.only >= 0 && !covered() && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) show_object(-1);
    else {
        const int now = view_.only >= 0 ? -1 : under >= 0 ? under : listed_;
        if (now != pointed_) wake();   // the list on the right shows it too
        pointed_ = now;
        if (now >= 0 && now == under) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
}

void App::object_names(ImVec2 at, ImVec2 size) {
    const auto& model = *renderer_.model();
    const auto& c = view_.camera;
    auto* draw = GetWindowDrawList();
    if (view_.only >= 0) {
        ImGui::SetCursorScreenPos({at.x + px(10), at.y + px(10)});
        if (ImGui::Button(("\xe2\x86\x90 all " + shown_.unit).c_str())) { show_object(-1); return; }
        if (const auto of = object_counts(alone_); !of.looks.empty()) {
            const auto* wanted = look();
            std::vector<const char*> names;
            int on = -1;
            for (const auto& l : of.looks) {
                if (wanted && l.name == wanted->name) on = static_cast<int>(names.size());
                names.push_back(l.name.c_str());
            }
            const int looks = static_cast<int>(names.size());
            if (can_render()) names.push_back("Render");
            if (mode() == Mode::Render) on = looks;
            if (mode() == Mode::Cinematic) on = static_cast<int>(names.size());
            names.push_back("Cinematic");
            ImGui::SameLine(0, px(12));
            if (const int l = segments("look", names.data(), static_cast<int>(names.size()), on); l >= 0) show_look(names[l]);
        }
        ImGui::SameLine(0, px(12));
        ImGui::AlignTextToFramePadding();
        ImGui::PushFont(bold(), 0);
        ImGui::TextUnformatted(object_name(alone_).c_str());
        ImGui::PopFont();
        const auto* wanted = look();
        if (bringing()) say(object_name(alone_) + (wanted && making_ == wanted->key() && maker_.running() ? ": its file is being made\xe2\x80\xa6" : ": it is coming\xe2\x80\xa6"), kText);
        return;
    }
    say(coming_.empty() ? std::to_string(model.objects.size()) + " " + shown_.unit + kDot + "click one to see it alone" : "the other " + shown_.unit + " are coming\xe2\x80\xa6", kDim);
    const float aspect = size.x / size.y;
    const auto place = [&](float x, float y, float z) { const auto p = c.place({x, y, z}, aspect); return ImVec2{at.x + p.x * size.x, at.y + p.y * size.y}; };
    const float toward_x = std::sin(c.yaw), toward_z = std::cos(c.yaw);
    std::vector<std::pair<float, int>> order;   // the one pointed at, then the nearest: a name that would cover another one is left out
    for (int i = 0; i < static_cast<int>(model.objects.size()); ++i) {
        const auto& b = model.objects[i].box;
        const auto* job = job_on(object_name(i));
        order.push_back({i == pointed_ ? 1e9f : fresh_change(object_name(i)) ? 1e8f : job && !job->waiting ? 1e7f : (b.lo.x + b.hi.x) / 2 * toward_x + (b.lo.z + b.hi.z) / 2 * toward_z, i});
    }
    std::sort(order.rbegin(), order.rend());
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * .76f);
    std::vector<ImRect> taken;
    for (const auto& [near_, i] : order) {
        const auto& b = model.objects[i].box;
        const float x = (b.lo.x + b.hi.x) / 2, z = (b.lo.z + b.hi.z) / 2;
        const auto foot = place(x + toward_x * (b.hi.x - b.lo.x) / 2, b.lo.y, z + toward_z * (b.hi.z - b.lo.z) / 2);
        const auto* job = job_on(object_name(i));
        const auto* change = fresh_change(object_name(i));   // it has just passed a step: said for some seconds
        const auto name = change ? object_name(i) + ": " + change->text : object_name(i);
        const auto text = ImGui::CalcTextSize(name.c_str());
        const auto of = object_counts(i);
        const float mark = of.state.empty() && !job ? 0 : text.y;   // the step it is in, or that it is being made, before its name
        const ImVec2 lo{std::round(foot.x - (text.x + mark) / 2 - px(4)), std::round(foot.y + px(1))}, hi{lo.x + text.x + mark + px(8), lo.y + text.y + px(2)};
        const ImRect mine(lo, hi);
        if (std::any_of(taken.begin(), taken.end(), [&](const ImRect& r) { return r.Overlaps(mine); })) continue;
        taken.push_back(mine);
        const bool on = i == pointed_;
        draw->AddRectFilled(lo, hi, change ? kDoneText : on ? kAccent : (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 170), px(3));
        if (mark > 0) {
            const ImVec2 middle{lo.x + px(3) + mark * .4f, (lo.y + hi.y) / 2};
            if (on || change) draw->AddCircleFilled(middle, mark * .42f, kBack);
            if (job) work_sign(draw, middle, mark * (job->waiting ? .22f : .32f), job->waiting);
            else state_mark(draw, middle, mark * .3f, of);
        }
        draw->AddText({lo.x + px(4) + mark, lo.y + px(1)}, on || change ? IM_COL32(0x26, 0x24, 0x1e, 255) : kText, name.c_str());
    }
    ImGui::PopFont();
    if (pointed_ < 0) return;
    const auto& b = model.objects[pointed_].box;
    ImVec2 lo{1e9f, 1e9f}, hi{-1e9f, -1e9f};
    for (int k = 0; k < 8; ++k) {
        const auto p = place(k & 1 ? b.hi.x : b.lo.x, k & 2 ? b.hi.y : b.lo.y, k & 4 ? b.hi.z : b.lo.z);
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
    }
    draw->AddRect(lo, hi, (kAccent & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 150), px(4), px(1.5f));
}

void App::work_switch() {
    if (icon_switch({Icon::Follow, "follow the work", "The camera goes to the part that is being adjusted (blue), to one after the other when there are several.\nMove it yourself and it waits half a minute."}, work_.on))
        follow_work(!work_.on);
}

void App::work_caption(ImVec2 at, ImVec2 size) {   // to be read from another screen
    if (view_.mode == Mode::Uv || !work_.on || !live_work() || work_.at.empty()) return;   // the part that is being adjusted; what a session shows is said at the foot
    const std::string &title = work_.at, &said = work_.note;
    const int of = work_.of;
    const float edge = px(10), pad = px(10), most = size.x - edge * 2 - pad * 2;
    if (most < px(60)) return;
    const auto line = [&](ImFont* font, float height, const std::string& text, float room) {   // cut to the room, and its size
        ImGui::PushFont(font, height);
        const auto cut = clipped(text, room);
        const auto takes = ImGui::CalcTextSize(cut.c_str());
        ImGui::PopFont();
        return std::pair{cut, takes};
    };
    const float base = ImGui::GetStyle().FontSizeBase;
    const auto [count, tiny] = line(nullptr, base * 1.1f, of > 1 ? std::to_string(work_.number) + " of " + std::to_string(of) : "", most);
    const float beside = of > 1 ? tiny.x + px(12) : 0;
    const auto [name, big] = line(bold(), base * 1.9f, title, most - beside);
    const auto [note, small_] = line(nullptr, base * 1.3f, said, most);
    const float below = said.empty() ? 0 : small_.y + px(2);
    const ImVec2 lo{at.x + edge, at.y + size.y - edge - pad * 1.4f - big.y - below}, hi{lo.x + std::max(big.x + beside, said.empty() ? 0.f : small_.x) + pad * 2, at.y + size.y - edge};
    auto* draw = GetWindowDrawList();
    draw->AddRectFilled(lo, hi, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 190), px(4));
    ImGui::PushFont(bold(), base * 1.9f);
    draw->AddText({lo.x + pad, lo.y + pad * .7f}, kText, name.c_str());
    ImGui::PopFont();
    if (of > 1) {
        ImGui::PushFont(nullptr, base * 1.1f);
        draw->AddText({lo.x + pad + big.x + px(12), lo.y + pad * .7f + (big.y - tiny.y) * .8f}, kDim, count.c_str());
        ImGui::PopFont();
    }
    if (said.empty()) return;
    ImGui::PushFont(nullptr, base * 1.3f);
    draw->AddText({lo.x + pad, lo.y + pad * .7f + big.y + px(2)}, kDim, note.c_str());
    ImGui::PopFont();
}

void App::counts(ImVec2 at, float width) {
    const auto& model = *renderer_.model();
    const bool drawing = moving() || frames_ > 1;   // the last picture before a rest says so: nothing is drawn after it
    std::vector<std::string> lines;
    const bool alone = view_.only >= 0, own = alone && on_own_file();   // its own file: nothing was left out, and it may be another state than the one of the scene
    const auto of = alone ? object_counts(view_.only) : Counted{"", shown_.triangles, shown_.vertices, {}};
    const auto here = static_cast<std::int64_t>(alone ? model.objects[view_.only].triangles : model.triangles());
    const bool some = !alone && !wardrobe_.empty();   // the index counts all saddles of the file, not the one that is worn
    std::size_t worn_points = 0;
    for (const auto& o : model.objects) if (o.choice.empty() || worn(o.choice) == o.label) worn_points += o.points;
    lines.push_back(thousands(some || level_ || own || !of.triangles ? here : of.triangles) + " triangles");
    if (!some && !level_ && !own && shown_.reduced && here < of.triangles) lines.back() += " (" + shortened(here) + " on screen)";
    lines.push_back(thousands(some ? static_cast<std::int64_t>(worn_points) : level_ ? static_cast<std::int64_t>(level_points_) : own ? static_cast<std::int64_t>(own_points_) : of.vertices ? of.vertices : static_cast<std::int64_t>(model.vertices.size())) + " vertices");
    count_pieces(lines[0], lines[1]);
    lines.push_back(!drawing ? "idle" : pace_ > 0 ? std::to_string(std::lround(pace_)) + " fps" : "\xe2\x80\xa6 fps");
    if (const double ms = renderer_.frame_ms(); ms > 0) {
        char text[24];
        std::snprintf(text, sizeof text, "%.2f ms", ms);
        lines.back() += kDot + std::string(text);
    }
    if (drawing && upscaled()) lines.back() = "FSR" + (kDot + lines.back());
    counted_ = std::move(lines);   // written at the foot of the window
    if (shown_.lods.empty()) return;
    std::vector<std::string> names;
    std::vector<const char*> labels;
    for (std::size_t i = 0; i <= shown_.lods.size(); ++i) names.push_back("LOD" + std::to_string(i));
    float across = static_cast<float>(names.size() - 1);
    for (const auto& n : names) {
        labels.push_back(n.c_str());
        across += ImGui::CalcTextSize(n.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
    }
    const ImVec2 lods{at.x + width - px(10) - across, at.y + px(10)};
    GetWindowDrawList()->AddRectFilled({lods.x - px(2), lods.y - px(2)}, {lods.x + across + px(2), lods.y + ImGui::GetFrameHeight() + px(2)}, kPanel, px(6));   // over the model
    over_picture_.push_back({lods, {lods.x + across, lods.y + ImGui::GetFrameHeight()}});
    ImGui::SetCursorScreenPos(lods);
    if (const int l = segments("lod", labels.data(), static_cast<int>(labels.size()), level_); l >= 0) show_level(l);
}

// ---- the steps of a model that is being made

const App::Tile* App::thumbnail(const Shot& shot, int side) {
    auto [at, fresh] = shots_.try_emplace((root_ / wide(shot.path)).string());
    if (fresh || (at->second.old && !at->second.loading)) {
        at->second.loading = true;
        at->second.old = false;
        pictures_->post([this, side, request = shots_load_.load(), key = at->first, file = root_ / wide(shot.path)]() -> Worker::Apply {
            if (shots_load_ != request) return {};
            std::error_code none;
            const auto time = std::filesystem::last_write_time(file, none);
            std::shared_ptr<Picture> read;
            try { if (!none) read = std::make_shared<Picture>(read_picture(file, side, Cut::Whole)); } catch (const std::exception&) {}
            return [this, request, key, read, time, found = !none] {
                if (shots_load_ != request) return;
                auto& t = shots_[key];
                t.loading = false;
                t.time = found ? time : std::filesystem::file_time_type{};
                if (read) t.texture = renderer_.upload(*read, Texel::Data, true);
                else t.texture = {};
            };
        });
    }
    return &at->second;
}

void App::process_view(ImVec2 at, ImVec2 size) {
    auto* draw = GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    int from = step_;   // the step the work is in has nothing to show yet: what came before it is shown, and said
    if (step_ == current_step(shown_)) while (from > 0 && shown_.steps[from].pictures.empty()) --from;
    const auto& step = shown_.steps[from];
    const int count = static_cast<int>(step.pictures.size());
    if (!count || from != step_) {
        const auto& now = shown_.steps[step_];
        std::string text = now.state == "waiting" || now.state == "next" ? "This step has not begun." : now.done() ? "This step has no picture to show." : "There is no picture of this step yet.";
        if (count) text += " Below: " + step.name + ".";
        const auto t = ImGui::CalcTextSize(text.c_str());
        draw->AddText({at.x + (size.x - t.x) / 2, count ? at.y + px(8) : at.y + (size.y - t.y) / 2}, kDim, text.c_str());
        if (!count) return;
        at.y += line + px(6);
        size.y -= line + px(6);
    }
    gallery(at, size, step.pictures);
}

// Every picture at once, as large as they fit: the middle never scrolls.
void App::gallery(ImVec2 at, ImVec2 size, const std::vector<Shot>& pictures) {
    auto* draw = GetWindowDrawList();
    const int count = static_cast<int>(pictures.size());
    const float edge = px(14), gap = px(12), caption = ImGui::GetTextLineHeight() + px(5);
    const ImVec2 room{size.x - edge * 2, size.y - edge * 2};
    const auto cell = [&](int columns) {
        const int rows = (count + columns - 1) / columns;
        return ImVec2{(room.x - gap * (columns - 1)) / columns, (room.y - gap * (rows - 1)) / rows - caption};
    };
    const auto fitted = [](const Shot& s, ImVec2 into) {
        const float w = static_cast<float>(std::max(1, s.width)), h = static_cast<float>(std::max(1, s.height)), k = std::min(into.x / w, into.y / h);
        return ImVec2{std::floor(w * k), std::floor(h * k)};
    };
    int columns = 1;
    float best = 0;
    for (int c = 1; c <= count; ++c) {
        const auto place = cell(c);
        if (place.x < 1 || place.y < 1) continue;
        float area = 0;
        for (const auto& s : pictures) { const auto f = fitted(s, place); area += f.x * f.y; }
        if (area > best) { best = area; columns = c; }
    }
    const auto place = cell(columns);
    if (place.x < 1 || place.y < 1) return;
    for (int i = 0; i < count; ++i) {
        const auto& s = pictures[i];
        const int line_of = i / columns, in_line = std::min(columns, count - line_of * columns);   // a short last line stands in the middle
        const float start = at.x + edge + (room.x - in_line * place.x - (in_line - 1) * gap) / 2;
        const auto f = fitted(s, place);
        const ImVec2 lo{std::floor(start + (i % columns) * (place.x + gap) + (place.x - f.x) / 2), std::floor(at.y + edge + line_of * (place.y + caption + gap) + (place.y - f.y) / 2)}, hi{lo.x + f.x, lo.y + f.y};
        ImGui::PushID(i);
        ImGui::SetCursorScreenPos(lo);
        if (ImGui::InvisibleButton("shot", {std::max(1.f, f.x), std::max(1.f, f.y)})) open_shot(s);
        const bool over = ImGui::IsItemHovered();
        ImGui::PopID();
        const auto* t = thumbnail(s, count < 3 ? 2048 : 1024);
        if (t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
        else draw->AddRectFilled(lo, hi, kRaised);
        draw->AddRect(lo, hi, over ? kAccent : kLine);
        const auto name = clipped(s.name, place.x);
        draw->AddText({std::floor((lo.x + hi.x - ImGui::CalcTextSize(name.c_str()).x) / 2), hi.y + px(3)}, over ? kText : kDim, name.c_str());
    }
}

void App::clip_bar(ImVec2 at, float width, float height) {
    const BarStyle style;
    column("clips", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY(std::ceil((height - ImGui::GetFrameHeight()) / 2));
    const auto& clips = renderer_.model()->clips;
    const auto start = [&](int i) { view_.clip = i; view_.time = 0; playing = true; };
    const float length = clips[std::max(0, view_.clip)].duration;
    const bool tight = width < px(620);   // the time comes first: the speed, and how loud it is, wait for more room
    ImGui::SetNextItemWidth(tight ? std::clamp(width * .34f, px(90), px(210)) : px(210));
    if (ImGui::BeginCombo("##clip", view_.clip >= 0 ? clips[view_.clip].name.c_str() : "", ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < static_cast<int>(clips.size()); ++i) {
            if (ImGui::Selectable(clips[i].name.c_str(), i == view_.clip)) start(i);
            if (i == view_.clip && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(.5f);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (icon_button(playing ? Choice{Icon::Pause, "pause"} : Choice{Icon::Play, "play"})) playing = !playing;
    ImGui::SameLine(0, px(12));
    if (!tight) {
        icon_mark({Icon::Speed, "speed of the clip"});
        ImGui::SameLine();
        ImGui::SetNextItemWidth(px(84));
        ImGui::SliderFloat("##speed", &speed, .05f, 2, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
        ImGui::SameLine();
        const float after = ImGui::GetCursorPosX() + ImGui::CalcTextSize("0.00x").x + px(12);   // the number beside the handle, never under it
        ImGui::Text("%.2fx", speed);
        ImGui::SameLine(after);
    }
    const std::string open = view_.clip >= 0 ? clips[view_.clip].name : "";
    if (!sounds_.empty()) {
        const bool on = sounds_.volume() > 0;
        const char* problem = sounds_.problem().empty() ? nullptr : sounds_.problem().c_str();
        if (icon_button(on ? Choice{Icon::Sound, "sound", problem} : Choice{Icon::Muted, "muted", problem})) { set_volume(on ? 0 : louder_); keep(); }
        if (!tight) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(px(70));
            float volume = sounds_.volume();
            if (ImGui::SliderFloat("##volume", &volume, 0, 1, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) set_volume(volume);
            if (ImGui::IsItemDeactivatedAfterEdit()) keep();
        }
        ImGui::SameLine(0, px(12));
    }
    char clock[48];
    std::snprintf(clock, sizeof clock, "%.2f / %.2f s", view_.time, length);
    const float room = px(108);
    ImGui::SetNextItemWidth(std::max(px(60), ImGui::GetContentRegionAvail().x - room));
    if (ImGui::SliderFloat("##time", &view_.time, 0, length, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) playing = false;
    const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    const float side = px(2) + ImGui::GetStyle().GrabMinSize / 2;   // where the middle of the handle is at either end
    for (const auto& cue : sounds_.of(open))   // a mark where each sound begins
        for (const auto& take : cue.takes) {
            const float x = lo.x + side + (hi.x - lo.x - side * 2) * std::min(1.f, take.start / std::max(length, .001f));
            GetWindowDrawList()->AddLine({x, hi.y - px(6)}, {x, hi.y - px(1)}, kAccent, px(1.5f));
        }
    ImGui::SameLine();
    ImGui::SetCursorPosX(width - px(8) - ImGui::CalcTextSize(clock).x);
    ImGui::TextDisabled("%s", clock);
    ImGui::End();
}

// ---- right

void App::data_column(ImVec2 at, ImVec2 size) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("data", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (shown_name_.empty()) { ImGui::End(); return; }
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.25f);
    const auto name_at = ImGui::GetCursorScreenPos();
    const float name_line = ImGui::GetTextLineHeight(), name_room = ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(shown_name_.c_str());
    ImGui::PopFont();
    if (finished_) finished_badge(GetWindowDrawList(), name_at.x + name_room, name_at.y, name_line);
    if (!shown_.label.empty()) ImGui::SetItemTooltip("%s", shown_.label.c_str());
    const auto about = (several_ ? shown_.name + kDot : std::string()) + shown_family_ + (shown_.time > 0 ? kDot + when(shown_.time) : std::string());
    if (entry_id_.starts_with("Creatures/") && !in_render()) {   // at the end of this line, so that nothing below it moves
        const float all = ImGui::GetContentRegionAvail().x, from = ImGui::GetCursorPosX(), wide = ImGui::CalcTextSize("Export package").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::TextDisabled("%s", clipped(about, all - wide - px(8)).c_str());
        ImGui::SameLine(from + all - wide);
        if (ImGui::SmallButton("Export package")) export_package();
        ImGui::SetItemTooltip("the model with all its originals, in one file");
    } else ImGui::TextDisabled("%s", about.c_str());
    if (!shown_.slot.empty()) {   // a piece of equipment: where it is worn, over what, and of which set
        std::string worn_as = shown_.slot;
        if (!shown_.layer.empty()) worn_as += kDot + shown_.layer + " layer";
        if (!shown_.set.empty() && shown_.set != shown_.name) worn_as += kDot + ("of " + shown_.set);
        ImGui::TextUnformatted(worn_as.c_str());
    }
    if (!shown_.words.empty()) ImGui::TextWrapped("%s", shown_.words.c_str());
    if (in_process() || in_screenshots() || in_render() || in_effect()) {
        in_render() ? render_column() : in_process() || in_effect() ? process_column() : screenshots_column();
        ImGui::End();
        return;
    }

    const auto* model = arriving() ? nullptr : renderer_.model();   // the numbers of the last one do not belong to this name
    if (model) {
        paint_section();
        hue_section(hued_);
        const bool scene = in_scene(), alone = view_.only >= 0, own = alone && on_own_file();
        const auto of = alone ? object_counts(view_.only) : Counted{"", shown_.triangles, shown_.vertices, {}};
        const std::size_t here = alone ? model->objects[view_.only].triangles : model->triangles();
        if (section("model", alone ? of.name : scene ? "Scene" : "Model") && ImGui::BeginTable("numbers", 2, ImGuiTableFlags_BordersInnerH)) {
            const auto line = [&](const char* name, const std::string& value) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", name);
                ImGui::TableNextColumn();
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value.c_str()).x));
                ImGui::TextUnformatted(value.c_str());
            };
            const auto count = [](std::int64_t source, std::size_t here) { return source ? source : static_cast<std::int64_t>(here); };
            const auto cm = [](float a, float b) { return std::to_string(std::lround((b - a) * 100)); };
            const auto& b = alone ? model->objects[view_.only].box : model->box;
            if (level_) line("level of detail", "LOD" + std::to_string(level_));
            if (!of.state.empty()) line("step", of.state);
            const bool some = !alone && !wardrobe_.empty();
            std::size_t worn_points = 0;
            for (const auto& o : model->objects) if (o.choice.empty() || worn(o.choice) == o.label) worn_points += o.points;
            line("triangles", thousands(count(some || level_ || own ? 0 : of.triangles, here)));
            line("vertices", thousands(some ? static_cast<std::int64_t>(worn_points) : level_ ? static_cast<std::int64_t>(level_points_) : own ? static_cast<std::int64_t>(own_points_) : count(of.vertices, model->vertices.size())));
            const auto& own_size = shown_.size;   // of what is worn, without the body it stands on
            const bool told = !alone && own_size[0] > 0;
            const auto across = [&](int i, float lo, float hi) { return told ? std::to_string(std::lround(own_size[i])) : cm(lo, hi); };
            if (!scene || alone) line("size (W \xc3\x97 D \xc3\x97 H)", across(0, b.lo.x, b.hi.x) + " \xc3\x97 " + across(1, b.lo.z, b.hi.z) + " \xc3\x97 " + across(2, b.lo.y, b.hi.y) + " cm");
            if (shown_.objects > 1 && !alone) line(scene ? shown_.unit.c_str() : "objects", thousands(shown_.objects));
            if (!scene && !in_hologram()) line("materials", thousands(count(shown_.materials, model->materials.size() - 1)));
            if (model->bones()) line("bones", thousands(count(shown_.bones, model->bones())));
            if (!model->clips.empty()) line("animations", thousands(static_cast<std::int64_t>(model->clips.size())));
            if (shown_.reduced && !level_ && !own && static_cast<std::int64_t>(here) < of.triangles) line("on screen", "reduced to " + shortened(static_cast<std::int64_t>(here)));
            ImGui::EndTable();
        }
        if (!alone && !shown_.photo.path.empty() && section("photo", model->photo ? "Photograph" : "In the game")) photo(shown_.photo);   // the one of a single object is below its name in the list
        const bool textures = !(in_hologram() && shown_.textures.empty()) && section("textures", scene ? "Maps" : "Textures");
        if (!textures) {}
        else if (own && !renderer_.maps()) ImGui::TextDisabled("This look has none.");
        else if (shown_.textures.empty() && !scene && !renderer_.maps()) ImGui::TextDisabled("Not painted yet.");   // a file that is not in the list has no set of pictures told, but may wear maps
        else {
            float x = 0;
            for (int i = 0; i < IM_ARRAYSIZE(kKinds); ++i) {
                if (!(renderer_.maps() & kFlags[i])) continue;
                const float width = ImGui::GetFrameHeight() + ImGui::CalcTextSize(kKinds[i]).x + ImGui::GetStyle().ItemInnerSpacing.x;
                if (x > 0 && x + width < ImGui::GetContentRegionAvail().x) ImGui::SameLine(0, px(12));
                else x = 0;
                x += width + px(12);
                bool on = !(maps_off_ & kFlags[i]);
                if (ImGui::Checkbox(kKinds[i], &on)) maps_off_ ^= kFlags[i];
            }
        }
        const float gap = px(6), side = std::floor((ImGui::GetContentRegionAvail().x - gap * 2) / 3);
        for (const auto& set : shown_.textures) {
            if (!textures || (shown_.textures.size() > 1 && !section("textures/" + set.name, set.name, shown_.textures.size() > 4 && &set != &shown_.textures.front()))) continue;
            ImGui::PushID(set.name.c_str());
            int column = 0;
            for (const auto& map : set.maps) {
                if (column++ % 3) ImGui::SameLine(0, gap);
                ImGui::BeginGroup();
                const auto lo = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton(map.kind.c_str(), {side, side})) open_texture(map.kind, 0, set.name);
                const ImVec2 hi{lo.x + side, lo.y + side};
                auto* draw = GetWindowDrawList();
                draw->AddRectFilled(lo, hi, IM_COL32(0, 0, 0, 255));
                DirectX::XMFLOAT4 mask;   // the copy already on the card: nothing more to load
                if (const auto* copy = renderer_.map_picture(map.kind, set.name, mask); copy && ImGui::IsItemVisible()) picture(draw, *copy, lo, hi, {0, 0}, {1, 1}, mask);
                draw->AddRect(lo, hi, ImGui::IsItemHovered() ? kAccent : kLine);
                const char* name = map_title(map.kind);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (side - ImGui::CalcTextSize(name).x) / 2));
                ImGui::TextDisabled("%s", name);
                ImGui::EndGroup();
            }
            ImGui::PopID();
        }
        if (scene && section("objects", static_cast<char>(std::toupper(static_cast<unsigned char>(shown_.unit[0]))) + shown_.unit.substr(1))) object_list();
        if (!model->clips.empty() && section("animations", "Animations")) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
            ImGuiListClipper rows;
            const float height = ImGui::GetTextLineHeight() + px(7);
            rows.Begin(static_cast<int>(model->clips.size()), height);
            while (rows.Step())
                for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
                    ImGui::PushID(i);
                    const auto lo = ImGui::GetCursorScreenPos();
                    const ImVec2 span{ImGui::GetContentRegionAvail().x, height};
                    if (ImGui::InvisibleButton("clip", span)) { view_.clip = i; view_.time = 0; playing = true; }
                    auto* draw = GetWindowDrawList();
                    if (i == view_.clip || ImGui::IsItemHovered()) draw->AddRectFilled(lo, {lo.x + span.x, lo.y + span.y}, i == view_.clip ? kSelected : kRaised);
                    draw->AddLine({lo.x, lo.y + span.y - 1}, {lo.x + span.x, lo.y + span.y - 1}, kLine);
                    char length[24];
                    std::snprintf(length, sizeof length, "%.1f s", model->clips[i].duration);
                    const float tail = ImGui::CalcTextSize(length).x;
                    const auto& cues = sounds_.of(model->clips[i].name);
                    const float note = cues.empty() ? 0 : px(16);   // it has sounds; which ones: under the mouse
                    draw->AddText({lo.x + px(4), lo.y + px(3)}, kText, clipped(model->clips[i].name, span.x - tail - note - px(16)).c_str());
                    if (note > 0) {
                        const ImVec2 head{lo.x + span.x - tail - note, lo.y + height * .66f};   // a musical note: the font has none
                        draw->AddCircleFilled(head, px(2.8f), kAccent);
                        draw->AddLine({head.x + px(2.2f), head.y}, {head.x + px(2.2f), head.y - px(9)}, kAccent, px(1.3f));
                        draw->AddLine({head.x + px(2.2f), head.y - px(9)}, {head.x + px(5.5f), head.y - px(6)}, kAccent, px(1.3f));
                        if (ImGui::BeginItemTooltip()) {
                            for (const auto& cue : cues) ImGui::Text(cue.loop ? "%s, all along" : "%s at %.2f s", cue.sound.c_str(), cue.takes.front().start);
                            ImGui::EndTooltip();
                        }
                    }
                    draw->AddText({lo.x + span.x - tail - px(4), lo.y + px(3)}, kDim, length);
                    ImGui::PopID();
                }
            ImGui::PopStyleVar();
        }
    } else if (whole_.picture) {
        ImGui::Dummy({1, px(6)});
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", ("Render only, " + std::to_string(whole_.width) + " \xc3\x97 " + std::to_string(whole_.height) + ". There is no 3D preview of it yet.").c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

void App::photo(const Shot& shot) {
    const float width = ImGui::GetContentRegionAvail().x, height = std::floor(width * std::max(1, shot.height) / std::max(1, shot.width));
    const auto lo = ImGui::GetCursorScreenPos();
    const ImVec2 hi{lo.x + width, lo.y + height};
    if (ImGui::InvisibleButton("photo", {width, height})) open_shot(shot);
    auto* draw = GetWindowDrawList();
    const auto* t = thumbnail(shot, 1024);
    if (t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
    else draw->AddRectFilled(lo, hi, kRaised);
    draw->AddRect(lo, hi, ImGui::IsItemHovered() ? kAccent : kLine);
}

// The pictures of one piece, two beside each other, each with its name; a click opens one.
void App::piece_pictures(const std::vector<Shot>& pictures) {
    const float gap = px(6), side = std::floor((ImGui::GetContentRegionAvail().x - gap) / 2), title = ImGui::GetTextLineHeight() + px(4);
    auto* draw = GetWindowDrawList();
    for (std::size_t i = 0; i < pictures.size(); i += 2) {
        const auto at = ImGui::GetCursorScreenPos();
        float tall = 0;
        for (std::size_t k = i; k < std::min(i + 2, pictures.size()); ++k) {
            const auto& s = pictures[k];
            const float height = std::floor(side * std::clamp(static_cast<float>(std::max(1, s.height)) / std::max(1, s.width), .3f, 1.f));
            const float wide_ = std::min(side, std::floor(height * std::max(1, s.width) / std::max(1, s.height)));
            const ImVec2 lo{at.x + (k - i) * (side + gap) + std::floor((side - wide_) / 2), at.y + gap}, hi{lo.x + wide_, lo.y + height};
            ImGui::PushID(s.path.c_str());
            ImGui::SetCursorScreenPos(lo);
            if (ImGui::InvisibleButton("piece", {wide_, height})) open_shot(s);
            const bool over = ImGui::IsItemHovered();
            ImGui::PopID();
            const auto* t = thumbnail(s, 512);
            if (t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
            else draw->AddRectFilled(lo, hi, kRaised);
            draw->AddRect(lo, hi, over ? kAccent : kLine);
            draw->AddText({std::floor((lo.x + hi.x - ImGui::CalcTextSize(s.name.c_str()).x) / 2), hi.y + px(2)}, over ? kText : kDim, s.name.c_str());
            tall = std::max(tall, height);
        }
        ImGui::SetCursorScreenPos(at);
        ImGui::Dummy({side * 2 + gap, gap + tall + title});
    }
}

// The objects by name: the one under the mouse is shown in the scene, a click leaves it alone there.
void App::object_list() {
    const auto& model = *renderer_.model();
    std::vector<int> order(model.objects.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return object_name(a) < object_name(b); });
    const float numbers = ImGui::CalcTextSize("888.8k").x + px(10);   // the steps stand below each other
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
    const float height = ImGui::GetTextLineHeight() + px(7);
    auto* draw = GetWindowDrawList();
    int chosen = alone_, under = -1;
    for (const int i : order) {
        const auto lo = ImGui::GetCursorScreenPos();
        const ImVec2 span{ImGui::GetContentRegionAvail().x, height};
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("object", span)) chosen = i;
        ImGui::PopID();
        if (ImGui::IsItemHovered()) under = i;
        if (i == alone_ || i == pointed_ || i == under) draw->AddRectFilled(lo, {lo.x + span.x, lo.y + span.y}, i == alone_ ? kSelected : kRaised);
        draw->AddLine({lo.x, lo.y + span.y - 1}, {lo.x + span.x, lo.y + span.y - 1}, kLine);
        auto of = object_counts(i);
        const auto* job = job_on(object_name(i));
        if (fresh_change(object_name(i))) draw->AddRectFilled(lo, {lo.x + span.x, lo.y + span.y - 1}, kDone);
        if (job && !job->waiting) {
            of.state = step_title(job->step) + " " + elapsed(seconds_now() - job->since);
            share_bar(draw, {lo.x, lo.y + span.y - px(2)}, span.x, px(2), share_of(*job, seconds_now()));
        }
        const auto count = shortened(of.triangles);
        const float tail = ImGui::CalcTextSize(count.c_str()).x;
        const float mark = of.state.empty() ? 0 : px(18), said = of.state.empty() ? tail : numbers + ImGui::CalcTextSize(of.state.c_str()).x;
        if (mark > 0) {
            if (job) work_sign(draw, {lo.x + px(10), lo.y + height / 2}, px(job->waiting ? 3.5f : 5.f), job->waiting);
            else state_mark(draw, {lo.x + px(10), lo.y + height / 2}, px(5), of);
            draw->AddText({lo.x + span.x - said - px(4), lo.y + px(3)}, job && !job->waiting ? kAccent : of.share >= 1 ? kDoneText : kDim, of.state.c_str());
        }
        draw->AddText({lo.x + px(4) + mark, lo.y + px(3)}, kText, clipped(object_name(i), span.x - said - mark - px(16)).c_str());
        draw->AddText({lo.x + span.x - tail - px(4), lo.y + px(3)}, kDim, count.c_str());
        if (i != alone_) continue;
        if (!of.photo.path.empty()) photo(of.photo);
        piece_pictures(of.pictures);
        const float top = ImGui::GetWindowPos().y, end = ImGui::GetCursorScreenPos().y;
        if (reveal_ && (lo.y < top || end > top + ImGui::GetWindowHeight())) ImGui::SetScrollFromPosY((lo.y + end) / 2 - top, .5f);
    }
    ImGui::PopStyleVar();
    reveal_ = false;
    listed_ = under;
    if (chosen != alone_) show_object(chosen);
}

void App::process_column() {
    const auto title = [](const std::string& text, const std::string& tail) { heading_bar(text, tail); };
    const int count = static_cast<int>(shown_.steps.size());
    const auto done = std::count_if(shown_.steps.begin(), shown_.steps.end(), [](const Step& s) { return s.done(); });
    title("Steps", std::to_string(done) + " of " + std::to_string(count) + " done");
    auto* draw = GetWindowDrawList();
    const float height = ImGui::GetTextLineHeight() + px(11), dot = px(4.5f);
    int wanted = step_;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
    for (int i = 0; i < count; ++i) {
        const auto& s = shown_.steps[i];
        const auto lo = ImGui::GetCursorScreenPos();
        const ImVec2 span{ImGui::GetContentRegionAvail().x, height};
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("step", span)) wanted = i;
        ImGui::PopID();
        if (i == step_ || ImGui::IsItemHovered()) draw->AddRectFilled(lo, {lo.x + span.x, lo.y + span.y}, i == step_ ? kSelected : kRaised, px(4));
        const ImVec2 middle{lo.x + px(14), lo.y + height / 2};
        const ImU32 color = step_color(s);
        if (i) draw->AddLine({middle.x, lo.y}, {middle.x, middle.y - dot - px(2)}, s.done() ? kAccent : kEmpty, px(1.5f));
        if (i + 1 < count) draw->AddLine({middle.x, middle.y + dot + px(2)}, {middle.x, lo.y + height}, shown_.steps[i + 1].done() ? kAccent : kEmpty, px(1.5f));
        const auto job = std::find_if(jobs_.begin(), jobs_.end(), [&](const Job& j) { return j.item == entry_id_ && step_of(shown_, j.step) == i; });   // what is worked on comes first
        if (job != jobs_.end()) work_sign(draw, middle, dot * 1.2f, job->waiting);
        else if (s.done()) draw->AddCircleFilled(middle, dot, color);
        else draw->AddCircle(middle, dot, color, 0, px(1.8f));
        const std::string tail = job != jobs_.end() ? (job->waiting ? "in the queue" : "at work, " + elapsed(seconds_now() - job->since)) : s.done() ? when(s.end) : s.state == "waiting" ? "" : state_title(s.state);
        const float room = ImGui::CalcTextSize(tail.c_str()).x, y = lo.y + (height - ImGui::GetTextLineHeight()) / 2;
        draw->AddText({lo.x + px(30), y}, s.state == "waiting" ? kDim : kText, clipped(s.name, span.x - room - px(46)).c_str());
        draw->AddText({lo.x + span.x - room - px(6), y}, job != jobs_.end() && !job->waiting ? kAccent : color == kWarn ? kWarn : kDim, tail.c_str());
    }
    ImGui::PopStyleVar();
    if (wanted != step_) {
        show_step(wanted);
        if (in_effect() || in_hologram()) show_tab(Tab::Process);   // its pictures
    }
    const auto of_this = std::count_if(jobs_.begin(), jobs_.end(), [&](const Job& j) { return j.item == entry_id_; });
    if (of_this) title("At work now", "");
    for (const auto& j : jobs_) {   // what it is, for which pieces, and how long already
        if (j.item != entry_id_) continue;
        const auto lo = ImGui::GetCursorScreenPos();
        const float span = ImGui::GetContentRegionAvail().x, line = ImGui::GetTextLineHeight();
        const auto time = elapsed(seconds_now() - j.since);
        const float tail = ImGui::CalcTextSize(time.c_str()).x;
        const std::string whose = j.pieces.empty() ? "" : (j.step.empty() ? "" : step_title(j.step) + ": ") + pieces_of(j);
        ImGui::Dummy({span, line * (whose.empty() ? 1 : 2) + px(9)});
        work_sign(draw, {lo.x + px(14), lo.y + px(3) + line / 2}, dot * 1.2f, j.waiting);
        draw->AddText({lo.x + px(30), lo.y + px(3)}, j.waiting ? kDim : kText, clipped(j.what, span - tail - px(46)).c_str());
        draw->AddText({lo.x + span - tail - px(6), lo.y + px(3)}, j.waiting ? kDim : kAccent, time.c_str());
        if (!whose.empty()) draw->AddText({lo.x + px(30), lo.y + px(3) + line}, kDim, clipped(whose, span - px(36)).c_str());
        share_bar(draw, {lo.x + px(30), ImGui::GetItemRectMax().y - px(3)}, span - px(36), px(2), share_of(j, seconds_now()));
    }
    int told = 0;
    for (const auto& c : changes_) {
        if (c.item != entry_id_ || told == 6) continue;
        if (!told++) title("Last changes", "");
        const auto text = (c.piece.empty() ? shown_name_ : c.piece) + ": " + c.text, time = clock_of(c.time);
        ImGui::TextUnformatted(text.c_str());
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(time.c_str()).x));
        ImGui::TextDisabled("%s", time.c_str());
    }
    const auto& s = shown_.steps[step_];
    title(s.name, state_title(s.state));
    if (ImGui::BeginTable("facts", 2, ImGuiTableFlags_BordersInnerH)) {
        const auto line = [&](const char* name, const std::string& value) {
            if (value.empty()) return;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", name);
            ImGui::TableNextColumn();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value.c_str()).x));
            ImGui::TextUnformatted(value.c_str());
        };
        line("attempt", s.attempt > 0 ? std::to_string(s.attempt) : "");
        line("started", when(s.start));
        line("finished", s.done() ? when(s.end) : "");
        line(s.done() ? "took" : "open for", step_time(s));
        ImGui::EndTable();
    }
    if (!s.materials.empty()) {
        title("Materials", painted_of(s.materials));
        const float row = ImGui::GetTextLineHeight() + px(5);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
        for (const auto& m : s.materials) {
            const auto lo = ImGui::GetCursorScreenPos();
            const float span = ImGui::GetContentRegionAvail().x, y = lo.y + (row - ImGui::GetTextLineHeight()) / 2;
            const bool painted = m.state == "done", now = m.state == "now";
            const std::string tail = now ? "painting now" : m.fresh == "exporting" ? "exporting" : !m.fresh.empty() ? "new, not shown yet" : painted ? "painted" : "";
            const float room = ImGui::CalcTextSize(tail.c_str()).x;
            ImGui::Dummy({span, row});
            if (now) draw->AddRectFilled(lo, {lo.x + span, lo.y + row}, kSelected, px(4));
            if (painted) draw->AddCircleFilled({lo.x + px(14), lo.y + row / 2}, dot, kAccent);
            else draw->AddCircle({lo.x + px(14), lo.y + row / 2}, dot, now ? kText : kEmpty, 0, px(1.8f));
            draw->AddText({lo.x + px(30), y}, painted || now ? kText : kDim, clipped(m.name, span - room - px(46)).c_str());
            draw->AddText({lo.x + span - room - px(6), y}, now || !m.fresh.empty() ? kAccent : kDim, tail.c_str());
        }
        ImGui::PopStyleVar();
    }
    if (!s.why.empty()) {
        ImGui::Dummy({1, px(2)});
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", s.why.c_str());
        ImGui::PopTextWrapPos();
    }
}

// ---- texture window

void App::texture_window() {
    const auto screen = ImGui::GetIO().DisplaySize;
    DirectX::XMFLOAT4 mask{1, 1, 1, 1};
    const bool map = !source_file_.kind.empty();   // else a picture of a step
    const Texture* copy = map ? renderer_.map_picture(source_file_.kind, source_set_, mask) : nullptr;   // until the source file is read
    if (const auto at = shots_.find((root_ / wide(source_file_.path)).string()); !map && at != shots_.end() && at->second.texture.picture) copy = &at->second.texture;
    const Texture* shown = source_ready_ ? &source_ : copy;
    if (source_ready_) mask = {1, 1, 1, 1};
    if (channel_ > 0) mask = {channel_ == 1 ? 1.f : 0.f, channel_ == 2 ? 1.f : 0.f, channel_ == 3 ? 1.f : 0.f, mask.w};
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(screen);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0x1b, 0x1c, 0x1e, 255));
    ImGui::Begin("texture", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    if (ImGui::IsWindowAppearing()) ImGui::SetWindowFocus();
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(bold(), 0);
    ImGui::TextUnformatted(source_title_.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", (shown_name_ + "  \xc2\xb7  " + source_file_.size + (source_ready_ ? "" : "  \xc2\xb7  reading the source file\xe2\x80\xa6")).c_str());
    static const char* const channels[] = {"rgb", "r", "g", "b"};
    const float close = px(64), segment = px(150);
    ImGui::SameLine(std::max(px(420), screen.x - close - segment - px(24)));
    if (map) { if (const int c = segments("channel", channels, 4, channel_); c >= 0) channel_ = c; }
    else ImGui::Dummy({1, 1});
    ImGui::SameLine(screen.x - close - px(8));
    const bool leave = ImGui::Button("close", {close, 0}) || ImGui::IsKeyPressed(ImGuiKey_Escape);
    const auto at = ImGui::GetCursorScreenPos();
    if (shown) pan_picture("source", at, {screen.x - px(16), screen.y - at.y - px(8)}, *shown, source_pan_, mask);
    ImGui::End();
    if (leave) {   // ui() lets the texture go in the next frame: this one still draws it
        window_open_ = source_ready_ = false;
        ++source_load_;
        wake();
    }
}

}  // namespace catalog
