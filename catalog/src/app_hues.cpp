// The hues of the open model and of the mount of the riding ground: a row for each area, the palette under them, and what is remembered.
#include "app.hpp"
#include "icons.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cmath>

using ImGui::GetWindowDrawList;

namespace catalog {

const HueTable& App::hue_table() {
    if (hue_table_) return *hue_table_;
    hue_table_ = std::make_unique<HueTable>();
    hues_wrong_.clear();
    try {
        const bool own = !dye_instead_.empty() && std::filesystem::exists(dye_instead_ / "hues.json");
        const auto folder = own ? dye_instead_ : root_ / "SmartMaterials" / "Hues";
        hues_there_ = std::filesystem::exists(folder);
        *hue_table_ = read_hues(folder);
        renderer_.hues().take(renderer_, *hue_table_);
    } catch (const std::exception& e) {
        *hue_table_ = {};
        hues_wrong_ = std::string(e.what()) + ". Everything is shown as painted.";
    }
    return *hue_table_;
}

void App::read_areas(Hued& thing, const std::filesystem::path& folder) {
    const auto file = (dye_instead_.empty() ? folder : dye_instead_) / "dye.json";
    std::error_code gone;
    const auto time = std::filesystem::last_write_time(file, gone);
    if (file == thing.file && time == thing.time) return;
    thing.file = file;
    thing.time = time;
    thing.sheet = {};
    thing.wrong.clear();
    if (gone) return;
    try { thing.sheet = read_dye(file); }
    catch (const std::exception& e) { thing.wrong = e.what(); }
}

// Which rows the open model has: of what is worn, as painted now.
void App::hue_model() {
    hued_.rows.clear();
    const auto* model = renderer_.model();
    if (model && !in_scene() && !in_hologram() && !on_own_file() && !entry_id_.starts_with("Environments/")) {
        read_areas(hued_, root_ / wide(entry_id_) / "Docs" / "dye");
        auto piece = piece_.substr(0, piece_.find('@'));
        if (const auto at = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.id == entry_id_; });
            at != library_->entries.end() && !at->models.empty() && at->models.front().piece == piece) piece.clear();   // the creature itself, whatever its first model is called
        hued_.id = entry_id_ + (piece.empty() ? "" : "/" + piece) + (shown_.variant.empty() ? "" : "@" + shown_.variant);
        hued_.variant = shown_.variant;
        std::vector<DyePart> parts(model->materials.size());
        std::vector<char> known(parts.size());
        for (const auto& d : model->draws) {
            if (d.material < 0 || static_cast<std::size_t>(d.material) >= parts.size() || known[d.material]) continue;
            const Object* o = d.object >= 0 && static_cast<std::size_t>(d.object) < model->objects.size() ? &model->objects[d.object] : nullptr;
            if (o && !o->choice.empty() && worn(o->choice) != o->label) continue;
            const auto& m = model->materials[d.material];
            known[d.material] = 1;
            parts[d.material] = {m.name, o ? o->choice : "", o ? o->label : "", m.middle, .2126f * m.color.x + .7152f * m.color.y + .0722f * m.color.z};
        }
        hued_.rows = dye_rows(parts, hued_.sheet, hued_.variant);
    }
    hued_.laid.reset();
    lay_hues(hued_);
}

// The same for the mount of the riding ground: one memory with the creature on its own page.
void App::hue_mount() {
    ridden_.rows.clear();
    const auto* parts = moves_ ? moves_->mount_parts() : nullptr;
    if (parts) {
        const auto [name, coat] = moves_->mount_name();
        const auto at = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.name == name && e.id.starts_with("Creatures/"); });
        const auto id = at == library_->entries.end() ? "Creatures/Mounts/" + name : at->id;
        read_areas(ridden_, root_ / wide(id) / "Docs" / "dye");
        ridden_.id = id + (coat.empty() ? "" : "@" + coat);
        ridden_.variant = coat;
        const auto on = moves_->mount_worn();
        std::vector<DyePart> all(parts->size());
        for (std::size_t i = 0; i < all.size(); ++i) {
            const auto& p = (*parts)[i];
            if (!p.choice.empty()) if (const auto w = on.find(p.choice); w == on.end() || w->second != p.label) continue;
            all[i] = {p.material, p.choice, p.label, p.middle, .2126f * p.tint[0] + .7152f * p.tint[1] + .0722f * p.tint[2]};
        }
        ridden_.rows = dye_rows(all, ridden_.sheet, ridden_.variant);
        if (!hues_told_.empty()) {
            const auto told = std::exchange(hues_told_, {});
            if (const auto wrong = take_hues(ridden_, told); !wrong.empty()) hues_wrong_ = wrong;
        }
    }
    ridden_.laid.reset();
    lay_hues(ridden_);
}

void App::lay_hues(Hued& thing) {
    if (aside_.on) return;   // laid when the model is on the card again
    const bool ride = &thing == &ridden_;
    std::map<std::string, int> hues;
    if (const auto at = hues_.find(thing.id); at != hues_.end() && !thing.rows.empty()) hues = at->second;
    if (hover_ > 0 && picking_ == &thing) for (const auto& row : picked_) hues[row] = hover_;
    if (thing.laid && *thing.laid == hues) return;
    const bool first = !thing.laid;
    std::vector<Dyeing> dyes;
    if (!hues.empty()) {
        const auto& table = hue_table();
        std::erase_if(hues, [&](const auto& one) { return !table.find(one.second); });
        dyes = dyeings(ride ? moves_->mount_parts()->size() : renderer_.model()->materials.size(), thing.rows, hues);
    }
    thing.laid = hues;
    const auto lay = [&](const std::vector<Dyeing>& all) { ride ? moves_->dye(all) : renderer_.dye(all); };
    try {
        if (!ride || moves_) lay(dyes);
        if (!first) thing.wrong.clear();
    } catch (const std::exception& e) {
        thing.wrong = std::string(e.what()) + ". It is shown as painted.";
        lay({});
    }
    if (!ride) ++view_.dyed;
    wake();
}

int App::hue_of(const Hued& thing, const DyeRow& row) const {
    const auto at = hues_.find(thing.id);
    if (at == hues_.end()) return 0;
    const auto one = at->second.find(row.kept());
    return one == at->second.end() ? 0 : one->second;
}

void App::set_hue(Hued& thing, const std::vector<std::string>& rows, int number) {
    auto& mine = hues_[thing.id];
    for (const auto& row : rows) {
        if (number > 0) mine[row] = number;
        else mine.erase(row);
    }
    if (mine.empty()) hues_.erase(thing.id);
    if (number > 0) {
        std::erase(last_hues_, number);
        last_hues_.insert(last_hues_.begin(), number);
        if (last_hues_.size() > 16) last_hues_.resize(16);
    }
    lay_hues(thing);
    keep();
}

// "Saddle.leather=214,Coat=37"; "all" is every row, 0 the paint.
std::string App::take_hues(Hued& thing, const std::string& told) {
    if (thing.rows.empty()) return "There is nothing here that takes a hue.";
    std::string all;
    for (const auto& row : thing.rows) all += (all.empty() ? "" : ", ") + row.key();
    for (std::size_t from = 0; from < told.size();) {
        const auto to = std::min(told.find(',', from), told.size());
        const auto one = told.substr(from, to - from);
        from = to + 1;
        const auto cut = one.find('=');
        const auto digits = cut == std::string::npos ? std::string() : one.substr(cut + 1);
        if (digits.empty() || digits.size() > 4 || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); })) return "--hue wants area=number, as in Saddle.leather=214.";
        const int number = std::stoi(digits);
        if (number && !hue_table().find(number)) return hues_wrong_.empty() ? "There is no hue " + digits + "." : hues_wrong_;
        const auto name = one.substr(0, cut);
        std::vector<std::string> rows;
        for (const auto& row : thing.rows) if (same_hue_word(row.key(), name) || same_hue_word(name, "all")) rows.push_back(row.kept());
        if (rows.empty()) for (const auto& row : thing.rows) if (same_hue_word(row.name, name)) rows.push_back(row.kept());
        if (rows.empty()) return "There is no area " + name + " here. There is: " + all + ".";
        set_hue(thing, rows, number);
    }
    return {};
}

std::string App::set_hues(const std::string& told) {
    if (in_moves()) {   // the mount may still have to be read
        hues_told_ = told;
        if (moves_ && moves_->mount_parts()) hue_mount();
        return hues_wrong_;
    }
    if (model_changed_) list_pieces();
    return take_hues(hued_, told);
}

void App::use_areas(const std::filesystem::path& folder) {
    dye_instead_ = folder;
    hue_table_.reset();
    if (renderer_.model()) hue_model();
}

void App::pick_hue(const std::string& name) {
    auto& thing = in_moves() ? ridden_ : hued_;
    for (const auto& row : thing.rows)
        if (name == "all" || same_hue_word(row.key(), name)) { picking_ = &thing; picked_ = {row.kept()}; picked_name_ = row.group.empty() ? row.name : row.group + ", " + row.name; hues_seen_ = true; return; }   // no picture was drawn yet, and tend_hues would close it
}

// Before the interface: a hue that was only looked at goes when the palette is not under the mouse any more.
void App::tend_hues() {
    if (picking_ && !hues_seen_) { picking_ = nullptr; picked_.clear(); }
    if (hover_ && !hues_seen_) {
        hover_ = 0;
        if (moves_ && ridden_.laid) lay_hues(ridden_);
        if (renderer_.model() && hued_.laid) lay_hues(hued_);
    }
    hues_seen_ = false;
}

static void swatch(ImDrawList* draw, const Hue& hue, ImVec2 lo, ImVec2 hi) {   // as it goes from its shadow to its light
    const auto ink = [](const std::array<std::uint8_t, 3>& c) { return IM_COL32(c[0], c[1], c[2], 255); };
    const float half = std::floor((lo.y + hi.y) / 2);
    const ImU32 light = ink(hue.light), body = ink(hue.swatch), dark = ink(hue.dark);
    draw->AddRectFilledMultiColor(lo, {hi.x, half}, light, light, body, body);
    draw->AddRectFilledMultiColor({lo.x, half}, hi, body, body, dark, dark);
}

void App::hue_section(Hued& thing) {
    if (thing.rows.empty() && thing.wrong.empty()) return;
    const auto& table = hue_table();
    if (!section("hues", "Colours")) return;
    hues_seen_ = true;
    const auto warn = [](const std::string& text) {
        ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
    };
    if (!thing.wrong.empty()) warn(thing.wrong);
    if (table.hues.empty()) return warn(hues_wrong_);
    if (thing.rows.empty()) return;
    const bool here = picking_ == &thing;
    std::vector<std::string> all, set;
    for (const auto& row : thing.rows) { all.push_back(row.kept()); if (!row.group.empty()) set.push_back(row.kept()); }
    const bool tack = !set.empty() && set.size() < all.size();
    if (!tack) set = all;
    const auto choose = [&](const std::vector<std::string>& rows, const std::string& name) {
        if (here && picked_ == rows) { picking_ = nullptr; picked_.clear(); }   // a second click closes it
        else picking_ = &thing, picked_ = rows, picked_name_ = name;
        wake();
    };
    const float gap = px(6), wide_here = ImGui::GetContentRegionAvail().x, half = std::floor((wide_here - gap) / 2);
    const bool dyed = std::any_of(thing.rows.begin(), thing.rows.end(), [&](const DyeRow& r) { return hue_of(thing, r) > 0; });
    ImGui::BeginDisabled(!dyed);
    if (ImGui::Button("all as painted", {half, 0})) set_hue(thing, all, 0);
    ImGui::EndDisabled();
    ImGui::SameLine(0, gap);
    if (ImGui::Button(tack ? "one for the tack" : "one for all", {half, 0})) choose(set, tack ? "the whole tack" : "all areas");
    ImGui::SetItemTooltip(tack ? "one hue on everything that it wears" : "one hue on every area");

    const float height = ImGui::GetTextLineHeight() + px(9), edge = height - px(6);
    auto* draw = GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
    std::string group;
    for (const auto& row : thing.rows) {
        if (row.group != group) {
            group = row.group;
            ImGui::Dummy({1, px(3)});
            ImGui::TextDisabled("%s", clipped(row.worn.empty() ? group : group + "  \xc2\xb7  " + row.worn, wide_here).c_str());
        }
        const int number = hue_of(thing, row);
        const auto* hue = table.find(number);
        const auto kept = row.kept();
        const bool chosen = here && std::find(picked_.begin(), picked_.end(), kept) != picked_.end();
        const auto lo = ImGui::GetCursorScreenPos();
        const float back = hue ? height : 0;   // the way back to the paint, at the end
        ImGui::PushID(kept.c_str());
        if (ImGui::InvisibleButton("row", {wide_here - back, height})) choose({kept}, group.empty() ? row.name : group + ", " + row.name);
        const bool over = ImGui::IsItemHovered();
        if (chosen || over) draw->AddRectFilled(lo, {lo.x + wide_here, lo.y + height}, chosen ? kSelected : kHover, px(4));
        const ImVec2 box{lo.x + px(4), lo.y + px(3)}, end{box.x + edge, box.y + edge};
        if (hue) swatch(draw, *hue, box, end);
        else draw->AddLine({box.x + px(3), end.y - px(3)}, {end.x - px(3), box.y + px(3)}, kFaint, px(1.2f));
        draw->AddRect(box, end, kEmpty);
        const float y = lo.y + (height - ImGui::GetTextLineHeight()) / 2, x = end.x + px(8), room = lo.x + wide_here - back - px(6) - x;
        const auto name = clipped(row.name, room * .45f);
        draw->AddText({x, y}, kText, name.c_str());
        const auto told = clipped(hue ? hue->name : "as painted", room - ImGui::CalcTextSize(name.c_str()).x - px(10));
        draw->AddText({x + room - ImGui::CalcTextSize(told.c_str()).x, y}, hue ? kText : kFaint, told.c_str());
        if (hue) {
            ImGui::SameLine(0, 0);
            const auto at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("back", {back, height})) set_hue(thing, {kept}, 0);
            const ImU32 ink = ImGui::IsItemHovered() ? kAccent : kDim;
            ImGui::SetItemTooltip("as painted");
            const ImVec2 m{at.x + back / 2, at.y + height / 2};
            const float r = px(3.5f);
            draw->AddLine({m.x - r, m.y - r}, {m.x + r, m.y + r}, ink, px(1.3f));
            draw->AddLine({m.x - r, m.y + r}, {m.x + r, m.y - r}, ink, px(1.3f));
        }
        ImGui::PopID();
    }
    ImGui::PopStyleVar();
    if (dyed && picking_ != &thing) {
        ImGui::Dummy({1, px(4)});
        ImGui::PushStyleColor(ImGuiCol_Text, kFaint);
        ImGui::TextWrapped("The screenshots keep the painted colours.");
        ImGui::PopStyleColor();
    }
    if (picking_ == &thing) hue_palette(thing, table);
    ImGui::Dummy({1, px(4)});
}

void App::hue_palette(Hued& thing, const HueTable& table) {
    int now = 0;   // what all the chosen rows have
    bool same = true;
    for (const auto& row : thing.rows) if (std::find(picked_.begin(), picked_.end(), row.kept()) != picked_.end()) { const int one = hue_of(thing, row); if (now && one != now) same = false; now = one; }
    if (!same) now = 0;
    ImGui::Dummy({1, px(4)});
    const auto top = ImGui::GetCursorScreenPos();
    const float all_wide = ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(clipped("A hue for " + picked_name_, all_wide - px(24)).c_str());
    ImGui::SetCursorScreenPos({top.x + all_wide - px(18), top.y - px(2)});
    if (ImGui::InvisibleButton("close palette", {px(18), px(18)})) { picking_ = nullptr; picked_.clear(); }
    const ImU32 ink = ImGui::IsItemHovered() ? kAccent : kDim;
    const ImVec2 m{top.x + all_wide - px(9), top.y + px(7)};
    GetWindowDrawList()->AddLine({m.x - px(4), m.y - px(4)}, {m.x + px(4), m.y + px(4)}, ink, px(1.4f));
    GetWindowDrawList()->AddLine({m.x - px(4), m.y + px(4)}, {m.x + px(4), m.y - px(4)}, ink, px(1.4f));

    const float gap = px(6), half = std::floor((all_wide - gap) / 2);
    char text[64]{};
    hue_find_.copy(text, sizeof text - 1);
    ImGui::SetNextItemWidth(half);
    if (ImGui::InputTextWithHint("##find hue", "name or number", text, sizeof text)) hue_find_ = text;
    ImGui::SameLine(0, gap);
    ImGui::SetNextItemWidth(half);
    const auto family = std::find_if(table.families.begin(), table.families.end(), [&](const HueFamily& f) { return f.id == hue_family_; });
    if (ImGui::BeginCombo("##family", family == table.families.end() ? "all families" : family->name.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable("all families", family == table.families.end())) hue_family_.clear();
        for (const auto& f : table.families) if (ImGui::Selectable(f.name.c_str(), f.id == hue_family_)) hue_family_ = f.id;
        ImGui::EndCombo();
    }

    int over = 0;
    const int across = std::max(6, static_cast<int>((all_wide - px(12)) / px(25)));
    const float side = std::floor((all_wide - px(12)) / static_cast<float>(across));
    const auto cell = [&](const Hue& hue, int place) {
        if (place % across) ImGui::SameLine(0, 0);
        ImGui::PushID(hue.number);
        const auto lo = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("hue", {side, side})) set_hue(thing, picked_, hue.number);
        const bool on = ImGui::IsItemHovered();
        ImGui::PopID();
        if (on) over = hue.number;
        if (!ImGui::IsItemVisible()) return;
        auto* draw = GetWindowDrawList();
        const ImVec2 a{lo.x + px(1), lo.y + px(1)}, b{lo.x + side - px(1), lo.y + side - px(1)};
        swatch(draw, hue, a, b);
        if (on || hue.number == now) draw->AddRect(a, b, kAccent, 0, px(on ? 2.f : 1.5f));
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    if (!last_hues_.empty()) {
        ImGui::PushID("last");
        const auto last = last_hues_;
        int place = 0;
        for (const int number : last) if (const auto* hue = table.find(number); hue && place < across) cell(*hue, place++);
        ImGui::PopID();
        ImGui::Dummy({1, px(5)});
    }
    ImGui::PopStyleVar();
    const auto told = ImGui::GetCursorScreenPos();   // the name of what is under the mouse, above the grid: a tip would lie over the model
    ImGui::Dummy({1, ImGui::GetTextLineHeight()});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::BeginChild("palette", {0, std::max(px(200), ImGui::GetContentRegionAvail().y - px(8))}, ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    std::string low = hue_find_;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool by_number = !low.empty() && std::all_of(low.begin(), low.end(), [](unsigned char c) { return std::isdigit(c); });
    const auto wanted = [&](const Hue& h) {
        if (!hue_family_.empty() && h.family != hue_family_) return false;
        if (low.empty()) return true;
        if (by_number) return std::to_string(h.number).starts_with(low);
        auto name = h.name;
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return name.find(low) != std::string::npos;
    };
    int shown = 0;
    for (const auto& f : table.families) {
        int place = 0;
        for (const auto& hue : table.hues) if (hue.family == f.id && wanted(hue)) {
            if (!place) {
                if (shown) ImGui::Dummy({1, px(4)});
                ImGui::TextDisabled("%s", f.name.c_str());
                ImGui::Dummy({1, px(2)});
            }
            cell(hue, place++);
            ++shown;
        }
    }
    if (!shown) ImGui::TextDisabled("No hue is called so.");
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (const auto* hue = table.find(over ? over : now)) GetWindowDrawList()->AddText(told, over ? kText : kDim, clipped(std::to_string(hue->number) + "  " + hue->name, all_wide).c_str());
    else GetWindowDrawList()->AddText(told, kFaint, same ? "as painted" : "several hues");
    if (over != hover_) {
        hover_ = over;
        lay_hues(thing);
    }
}

}  // namespace catalog
