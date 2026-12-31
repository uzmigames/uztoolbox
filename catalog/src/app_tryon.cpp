// The tab Items: the mannequin, man or woman, with pieces out of files of their own. The choice is an Outfit; dressed, it is a model like any other, so its clips, modes and data need nothing of their own.
#include "app.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <utility>

namespace catalog {

// The files it is made of, and when each was written: a list that changes none of them leaves it alone.
std::string App::try_state() const {
    const auto stamp = [&](const std::string& path) {
        std::error_code none;
        return path + '|' + std::to_string(std::filesystem::last_write_time(root_ / wide(path), none).time_since_epoch().count()) + '\n';
    };
    const auto body = find(*library_, std::string(kMannequins) + '/' + outfit_.body);
    std::string all = body.model ? stamp(body.model->glb) : std::string();
    for (const auto& f : dressing(outfit_, *library_).files) all += stamp(f.path);
    return all;
}

void App::dress(bool keep) {
    const auto body = find(*library_, std::string(kMannequins) + '/' + outfit_.body);
    try_state_ = try_state();
    try_notes_ = dressing(outfit_, *library_).notes;
    Entry entry;
    entry.id = entry.name = kTryOn;
    entry.family = outfit_.body == "Male" ? "man" : "woman";
    entry.area = kAreas[4];
    Listed model;
    model.piece = outfit_.body;
    model.name = entry.family;
    if (body.model) {
        model.glb = body.model->glb;
        model.painted = body.model->painted;
    } else {
        try_notes_ = {"The mannequins are not in the list."};
    }
    entry.models = {model};
    show(entry, model, keep);
}

void App::show_try(bool on) {
    if (on == try_on_ && (!on || entry_id_ == kTryOn)) return;
    fall::note(on ? "tries pieces on" : "the sets");
    try_on_ = on;
    if (on) adjust_ = false;
    if (on) {
        area_ = kAreas[4];
        dress(false);
    } else {
        open_area_.clear();   // what stands there is not of the list
        area_.clear();
        show_area(kAreas[4]);
        if (entry_id_ == kTryOn) clear_card();
    }
    keep();
}

void App::wear_outfit(Outfit outfit) {
    if (try_on_ && entry_id_ == kTryOn && outfit == outfit_) return;
    outfit_ = std::move(outfit);
    if (!try_on_ || entry_id_ != kTryOn) {
        show_try(true);
        return;
    }
    dress(true);
    keep();
}

std::string App::try_on(const std::string& told) {
    auto outfit = outfit_;
    auto wrong = change(outfit, *library_, told);
    if (wrong.empty()) wear_outfit(std::move(outfit));
    return wrong;
}

void App::try_column() {
    static const char* const bodies[] = {"man", "woman"};
    auto outfit = outfit_;
    if (const int to = segments("body", bodies, 2, outfit_.body == "Female"); to >= 0) outfit.body = to ? "Female" : "Male";
    ImGui::Spacing();
    const auto all = wearables(*library_);
    const auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", text);
        ImGui::SameLine(px(76));
        ImGui::SetNextItemWidth(-1);
    };
    if (all.empty()) {
        ImGui::TextWrapped("No piece can be worn yet.");
    } else {
        const auto whole = set_worn(outfit_, *library_);
        const auto of_set = std::find_if(all.begin(), all.end(), [&](const Wearable& w) { return w.entry->id == whole; });
        label("set");
        if (ImGui::BeginCombo("##set", of_set != all.end() ? of_set->entry->name.c_str() : outfit_.worn.empty() ? "none" : "mixed", ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("none", outfit_.worn.empty())) wear_set(outfit, *library_, "");
            const Entry* before = nullptr;
            for (const auto& w : all) {
                if (std::exchange(before, w.entry) == w.entry) continue;
                ImGui::PushID(w.entry->id.c_str());
                if (ImGui::Selectable(w.entry->name.c_str(), w.entry->id == whole)) wear_set(outfit, *library_, w.entry->id);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::Spacing();
        const auto slot_row = [&](const char* slot) {
            const auto there = wearables(*library_, slot);
            const auto now = worn_in(outfit_, *library_, slot);
            const bool under = taken(outfit_, *library_, slot);
            ImGui::PushID(slot);
            label(slot);
            ImGui::BeginDisabled(there.empty() || under);
            const auto shown = under ? std::string("under the skin") : now.model ? now.title() : std::string("none");
            if (ImGui::BeginCombo("##piece", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable("none", !now.model)) outfit.worn.erase(slot);
                for (const auto& w : there) {
                    ImGui::PushID(w.id().c_str());
                    if (ImGui::Selectable(w.title().c_str(), w.model == now.model)) outfit.worn[slot] = w.id();
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        };
        if (!wearables(*library_, kSkinSlot).empty()) slot_row(kSkinSlot);
        for (const auto* slot : kSlots) slot_row(slot);
    }
    for (const auto& note : try_notes_) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", note.c_str());
    }
    if (outfit != outfit_) wear_outfit(std::move(outfit));
}

}  // namespace catalog
