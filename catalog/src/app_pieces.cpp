// The pieces of the open model, over its picture: an eye for each, a click hides it or shows it again.
#include "app.hpp"
#include "icons.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cmath>

using ImGui::GetWindowDrawList;

namespace catalog {

const PieceChoice& App::piece_choice() const {
    static const PieceChoice all;
    const auto at = choices_.find(open_id());
    return at == choices_.end() ? all : at->second;
}

bool App::shows_piece(const Piece& piece) const { return piece_choice().shows(piece, pieces_); }

void App::list_pieces() {
    pieces_.clear();
    if (renderer_.model() && !in_scene()) pieces_ = pieces_of(*renderer_.model(), entry_id_.empty() ? PieceTable{} : read_pieces(root_ / wide(entry_id_) / "Docs" / "pieces.json"));
    view_.hidden = {};
    for (const auto& p : pieces_) if (!shows_piece(p)) for (const auto d : p.draws) view_.hidden.set(d);
    wardrobe_.clear();
    if (!renderer_.model()) return hue_model();
    wardrobe_ = choices_of(*renderer_.model());
    if (renderer_.wear(worn_here())) ++view_.worn;
    hue_model();
    if (in_adjust()) read_fit();
}

Worn App::worn_here() const {
    Worn out;
    for (const auto& c : wardrobe_) if (const auto at = worn_.find(entry_id_ + "/" + c.name); at != worn_.end()) out[c.name] = at->second;
    return out;
}

std::string App::worn(const std::string& choice) const { return renderer_.model() ? worn_of(*renderer_.model(), choice, worn_here()) : std::string(); }

std::string App::wear(const std::string& choice, const std::string& label) {
    if (model_changed_) list_pieces();
    const auto at = std::find_if(wardrobe_.begin(), wardrobe_.end(), [&](const WornOne& c) { return same_piece(c.name, choice); });
    if (at == wardrobe_.end()) return "There is no choice of " + choice + " here.";
    std::string all;
    const auto found = std::find_if(at->options.begin(), at->options.end(), [&](const Option& o) { all += o.label + ", "; return same_piece(o.label, label); });
    if (!label.empty() && found == at->options.end()) return "There is no " + choice + " " + label + " here. There is: " + all + "none.";
    worn_[entry_id_ + "/" + at->name] = label.empty() ? std::string() : found->label;
    if (renderer_.wear(worn_here())) ++view_.worn;   // another picture of the same model: neither the camera nor the clip hears of it
    hue_model();
    keep();
    wake();
    return {};
}

void App::choose_pieces(PieceChoice choice) {
    if (choice == PieceChoice{}) choices_.erase(open_id());
    else choices_[open_id()] = std::move(choice);
    list_pieces();
    wake();
}

std::string App::hide_pieces(const std::vector<std::string>& names, const std::string& only) {
    list_pieces();
    PieceChoice choice;
    std::string wrong;
    const auto named = [&](const std::string& name) {
        const auto at = std::find_if(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return same_piece(p.name, name); });
        if (at != pieces_.end()) return at->name;
        std::string all;
        for (const auto& p : pieces_) all += (all.empty() ? "" : ", ") + p.name;
        if (wrong.empty()) wrong = "There is no piece " + name + " here. There is: " + (all.empty() ? "nothing to hide" : all) + ".";
        return std::string();
    };
    if (!only.empty()) choice.only = named(only);
    for (const auto& n : names)
        if (const auto name = named(n); !name.empty()) {
            if (std::any_of(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return p.always && p.name == name; })) { if (wrong.empty()) wrong = name + " always stays: it is the base garment."; }
            else choice.hidden.insert(name);
        }
    choose_pieces(std::move(choice));
    return wrong;
}

void App::press_piece(const std::string& name, bool twice, bool alone) {   // twice: the second click of two, the first of which has already hidden or shown it
    auto choice = twice ? before_click_ : piece_choice();
    before_click_ = choice;
    if (twice || alone) {
        const bool was = same_piece(choice.only, name);
        choice = {};
        if (!was) choice.only = name;
        return choose_pieces(std::move(choice));
    }
    if (!choice.only.empty()) {   // what is seen now is what the next click starts from
        choice.hidden.clear();
        for (const auto& p : pieces_) if (!shows_piece(p)) choice.hidden.insert(p.name);
        choice.only.clear();
    }
    if (!std::erase_if(choice.hidden, [&](const std::string& h) { return same_piece(h, name); })) choice.hidden.insert(name);
    choose_pieces(std::move(choice));
}

void App::pieces_switch() {
    if (icon_switch({Icon::Pieces, "pieces", "What the model is made of, each to hide or to show."}, pieces_open_)) pieces_open_ = !pieces_open_;
}

void App::count_pieces(std::string& triangles, std::string& vertices) const {
    if (view_.hidden.none()) return;
    std::size_t seen = 0, gone = 0;
    for (const auto& p : pieces_) shows_piece(p) ? seen += p.triangles : ++gone;
    for (const auto& c : wardrobe_) for (const auto& o : c.options) if (o.label == worn(c.name)) seen += o.triangles;
    triangles = thousands(static_cast<std::int64_t>(seen)) + " of " + thousands(static_cast<std::int64_t>(renderer_.model()->triangles())) + " triangles";
    vertices = std::to_string(gone) + " of " + std::to_string(pieces_.size()) + " pieces hidden";
}

void App::piece_list(ImVec2 at, ImVec2 size) {
    if (!has_pieces() || !pieces_open_ || in_render() || in_effect() || !renderer_.model()) return;
    const float edge = px(10), beside = px(kGrip + 6), pad = px(8), eye = px(20), row = ImGui::GetTextLineHeight() + px(9), head = row;
    float name = ImGui::CalcTextSize("pieces").x, count = 0;
    for (const auto& p : pieces_) {
        name = std::max(name, ImGui::CalcTextSize(p.name.c_str()).x);
        count = std::max(count, ImGui::CalcTextSize(shortened(static_cast<std::int64_t>(p.triangles)).c_str()).x);
    }
    const float width = std::min(pad * 2 + eye + px(8) + name + px(16) + count, size.x * .5f), high = std::min(head + row * pieces_.size() + pad, size.y - edge * 2 - std::max(px(90), tiles_high_));
    if (width < px(90) || high < head + row) return;
    const ImVec2 back = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({at.x + beside, at.y + edge});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 200));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, px(4));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    over_picture_.push_back({{at.x + beside, at.y + edge}, {at.x + beside + width, at.y + edge + high}});
    ImGui::BeginChild("pieces", {width, high}, ImGuiChildFlags_AlwaysUseWindowPadding);
    auto* draw = GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const auto mark = [&](Icon icon, ImVec2 lo, ImU32 ink) { draw_icon(draw, icon, {std::floor(lo.x + pad), std::floor(lo.y + (row - eye) / 2)}, scale_, ink); };
    {
        const auto lo = ImGui::GetCursorScreenPos();
        const bool all = view_.hidden.none();
        if (ImGui::InvisibleButton("show all", {width, head}) && !all) choose_pieces({});
        const bool over = !all && ImGui::IsItemHovered();
        if (over) draw->AddRectFilled(lo, {lo.x + width, lo.y + head}, kRaised);
        if (!all) {
            mark(Icon::Shown, lo, kAccent);
            ImGui::SetItemTooltip("Shows all pieces again.");
        }
        draw->AddText({lo.x + pad + eye + px(8), lo.y + (row - line) / 2}, all ? kDim : kAccent, all ? "pieces" : "show all");
        draw->AddLine({lo.x, lo.y + head - 1}, {lo.x + width, lo.y + head - 1}, kLine);
        all_at_ = {lo.x + width / 2, lo.y + head / 2};
    }
    std::string pressed;
    bool twice = false;
    piece_at_.assign(pieces_.size(), {});
    for (std::size_t i = 0; i < pieces_.size(); ++i) {
        const auto& p = pieces_[i];
        const auto lo = ImGui::GetCursorScreenPos();
        const bool seen = shows_piece(p);
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("piece", {width, row});
        ImGui::PopID();
        piece_at_[i] = {lo.x + width / 2, lo.y + row / 2};
        if (p.always) ImGui::SetItemTooltip("The base garment always stays.");
        else {
            if (ImGui::IsItemClicked()) {
                pressed = p.name;
                twice = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && same_piece(clicked_, p.name);
            }
            if (ImGui::IsItemHovered()) draw->AddRectFilled(lo, {lo.x + width, lo.y + row}, kRaised);
            ImGui::SetItemTooltip("A click hides it or shows it.\nA double click, or Alt and a click: it alone, and again: all of them.");
            mark(seen ? Icon::Shown : Icon::Hidden, lo, seen ? kText : kDim);
        }
        const auto many = shortened(static_cast<std::int64_t>(p.triangles));
        const float tail = ImGui::CalcTextSize(many.c_str()).x;
        draw->AddText({lo.x + pad + eye + px(8), lo.y + (row - line) / 2}, seen ? kText : kDim, clipped(p.name, width - pad * 2 - eye - px(16) - tail).c_str());
        draw->AddText({lo.x + width - pad - tail, lo.y + (row - line) / 2}, kDim, many.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(back);
    if (!pressed.empty()) {
        press_piece(pressed, twice, ImGui::GetIO().KeyAlt);
        clicked_ = twice ? std::string() : pressed;   // a third click is a first one again
    }
}

// One tile for each, with its picture and its short name, and one for none of them; the worn one is framed.
void App::wear_tiles(ImVec2 at, ImVec2 size) {
    tile_at_.clear();
    tiles_high_ = 0;
    if (wardrobe_.empty() || in_render() || in_effect() || in_scene() || !renderer_.model()) return;
    std::vector<TileRow> rows;
    for (const auto& c : wardrobe_) {
        const auto now = worn(c.name);
        if (c.options.size() == 1 && c.options[0].picture.empty() && now == c.options[0].label && now == worn_of(*renderer_.model(), c.name, {})) continue;   // nothing to choose: it is worn as it comes (the loose mane of a horse); what brings a picture for its tile, a saddle, can be taken off
        rows.push_back({c.name, &c.options, now, true, locked(*renderer_.model(), c.name, worn_here())});
    }
    if (rows.empty()) return;
    if (const auto taken = tile_rows(rows, at, size, px(full_ ? 48 : 10))) wear(rows[taken->first].name, taken->second);
}

// In the riding ground: the mount, its colour and its saddle.
void App::ride_tiles(ImVec2 at, ImVec2 size) {
    tile_at_.clear();
    tiles_high_ = 0;
    const auto rows = moves_->rows();
    if (rows.empty()) return;
    if (const auto taken = tile_rows(rows, at, size, px(10))) {
        moves_->pick(rows[taken->first].name, taken->second);
        keep();
    }
}

// The body and what it holds, small and in the panel: the figure stays free.
void App::hand_tiles() {
    hand_tile_at_.clear();
    const auto rows = moves_->hand_rows();
    if (rows.empty()) return;
    ImGui::PushFont(bold(), 0);
    const bool open = ImGui::CollapsingHeader("Body and weapons", ImGuiTreeNodeFlags_DefaultOpen);
    ImGui::PopFont();
    if (!open) return ImGui::Spacing();
    const float side = px(44), gap = px(4), line = ImGui::GetTextLineHeight();
    auto* draw = GetWindowDrawList();
    std::optional<std::pair<std::string, std::string>> taken;
    for (const auto& c : rows) {
        const bool words = std::ranges::all_of(*c.options, [](const Option& o) { return o.picture.empty(); });
        ImGui::TextDisabled("%s", c.name.c_str());
        if (!words) { ImGui::SameLine(px(70)); ImGui::TextUnformatted(c.now.empty() ? "none" : c.now.c_str()); }
        const auto origin = ImGui::GetCursorScreenPos();
        const float wide = ImGui::GetContentRegionAvail().x, high = words ? line + px(8) : side;
        float x = 0, y = 0;
        ImGui::PushID(c.name.c_str());
        for (std::size_t i = 0; i < c.options->size() + c.none; ++i) {
            const bool none = i == c.options->size();
            const std::string label = none ? std::string() : (*c.options)[i].label;
            const float w = words ? std::max(side, ImGui::CalcTextSize(none ? "none" : label.c_str()).x + px(16)) : side;
            if (x > 0 && x + w > wide) x = 0, y += high + gap;
            const ImVec2 lo{origin.x + x, origin.y + y}, hi{lo.x + w, lo.y + high};
            x += w + gap;
            ImGui::SetCursorScreenPos(lo);
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::InvisibleButton("tile", {w, high}) && label != c.now) taken.emplace(c.name, label);
            ImGui::PopID();
            const bool over = ImGui::IsItemHovered(), on = label == c.now;
            if (over && !words) ImGui::SetTooltip("%s", none ? "none" : label.c_str());
            draw->AddRectFilled(lo, hi, over ? kHover : kRaised, px(4));
            const auto* t = none || words || (*c.options)[i].picture.empty() ? nullptr : thumbnail(Shot{.name = label, .path = (*c.options)[i].picture}, 256);
            if (t && t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
            else {
                const auto name = clipped(none ? "none" : label, w - px(4));
                draw->AddText({std::floor((lo.x + hi.x - ImGui::CalcTextSize(name.c_str()).x) / 2), std::floor((lo.y + hi.y - line) / 2)}, on ? kAccent : over ? kText : kDim, name.c_str());
            }
            draw->AddRect(lo, hi, on ? kAccent : over ? kDim : kLine, px(4), on ? px(2) : 1.f);
            hand_tile_at_.push_back({lo, hi});
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos({origin.x, origin.y + y + high + px(6)});
        ImGui::Dummy({0, 0});
    }
    ImGui::Separator();
    ImGui::Spacing();
    if (taken) {
        moves_->pick(taken->first, taken->second);
        keep();
    }
}

std::optional<std::pair<std::size_t, std::string>> App::tile_rows(const std::vector<TileRow>& rows, ImVec2 at, ImVec2 size, float foot) {
    const float beside = px(kGrip + 6), side = px(80), gap = px(6), line = ImGui::GetTextLineHeight(), strip = line + px(4);
    const float head = rows.size() > 1 ? line + px(4) : 0;   // the word of the choice, where there are several
    const int most = static_cast<int>((size.x - beside * 2 + gap) / (side + gap));
    if (most < 1 || size.y < side + foot + px(60)) return {};
    int across = 1;
    float all = 0;
    for (const auto& c : rows) {
        const int n = static_cast<int>(c.options->size()) + c.none;
        across = std::max(across, std::min(n, most));
        all += head + static_cast<float>((n + most - 1) / most) * (side + gap);
    }
    all -= gap;
    const float high = std::min(all, size.y - foot - px(50));
    const ImVec2 back = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos({std::floor(at.x + beside), std::floor(at.y + size.y - foot - high)});
    ImGui::PushStyleColor(ImGuiCol_ChildBg, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::BeginChild("tiles", {static_cast<float>(across) * (side + gap) - gap + (high < all ? ImGui::GetStyle().ScrollbarSize : 0.f), high});
    over_picture_.push_back({ImGui::GetWindowPos(), {ImGui::GetWindowPos().x + ImGui::GetWindowSize().x, ImGui::GetWindowPos().y + high}});
    auto* draw = GetWindowDrawList();
    const auto origin = ImGui::GetCursorScreenPos();
    std::optional<std::pair<std::size_t, std::string>> taken;
    float y = 0;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const auto& c = rows[row];
        if (head > 0) draw->AddText({origin.x, origin.y + y}, kDim, c.name.c_str());
        y += head;
        const int n = static_cast<int>(c.options->size()) + c.none;
        ImGui::PushID(c.name.c_str());
        if (c.locked) ImGui::BeginDisabled();
        for (int i = 0; i < n; ++i) {
            const bool none = i == static_cast<int>(c.options->size());
            const std::string label = none ? std::string() : (*c.options)[i].label;
            const ImVec2 lo{origin.x + static_cast<float>(i % most) * (side + gap), origin.y + y + static_cast<float>(i / most) * (side + gap)}, hi{lo.x + side, lo.y + side};
            ImGui::SetCursorScreenPos(lo);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("tile", {side, side}) && label != c.now) taken.emplace(row, label);
            ImGui::PopID();
            const bool over = ImGui::IsItemHovered(), on = !c.locked && label == c.now;
            draw->AddRectFilled(lo, hi, over ? kHover : kRaised, px(4));
            const auto* t = none || (*c.options)[i].picture.empty() ? nullptr : thumbnail(Shot{.name = label, .path = (*c.options)[i].picture}, 256);
            if (t && t->texture.picture) picture(draw, t->texture, lo, hi, {0, 0}, {1, 1}, {1, 1, 1, 1});
            else if (none) {
                const ImVec2 middle{(lo.x + hi.x) / 2, (lo.y + hi.y - strip) / 2};
                const float r = px(13), d = r * .7071f;
                draw->AddCircle(middle, r, kDim, 0, px(1.5f));
                draw->AddLine({middle.x - d, middle.y + d}, {middle.x + d, middle.y - d}, kDim, px(1.5f));
            }
            draw->AddRectFilled({lo.x, hi.y - strip}, hi, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 200), px(4), ImDrawFlags_RoundBottom);
            const auto name = clipped(none ? "No " + c.name : label, side - px(6));
            draw->AddText({std::floor((lo.x + hi.x - ImGui::CalcTextSize(name.c_str()).x) / 2), std::floor(hi.y - strip + px(2))}, on ? kAccent : over ? kText : kDim, name.c_str());
            draw->AddRect(lo, hi, on ? kAccent : over ? kDim : kLine, px(4), on ? px(2) : 1.f);
            if (c.locked) draw->AddRectFilled(lo, hi, (kBack & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 170), px(4));
            tile_at_.push_back({lo, hi});
        }
        if (c.locked) ImGui::EndDisabled();
        ImGui::PopID();
        y += static_cast<float>((n + most - 1) / most) * (side + gap);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(back);
    tiles_high_ = high + foot;
    tiles_wide_ = beside + static_cast<float>(across) * (side + gap);
    return taken;
}

}  // namespace catalog
