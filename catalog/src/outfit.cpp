#include "outfit.hpp"

#include <algorithm>
#include <iterator>
#include <sstream>

namespace catalog {

std::vector<Wearable> wearables(const Library& library, const std::string& slot) {
    std::vector<Wearable> all;
    for (const auto& e : library.entries)
        for (const auto& m : e.models)
            if (e.area == kAreas[4] && !m.wear.empty() && (slot.empty() || m.slot == slot)) all.push_back({&e, &m});
    return all;
}

Wearable worn_in(const Outfit& outfit, const Library& library, const std::string& slot) {
    const auto chosen = outfit.worn.find(slot);
    if (chosen == outfit.worn.end()) return {};
    for (const auto& w : wearables(library, slot)) if (w.id() == chosen->second) return w;
    return {};
}

bool taken(const Outfit& outfit, const Library& library, const std::string& slot) {
    return slot != kSkinSlot && slot != "shield" && slot != "weapon" && worn_in(outfit, library, kSkinSlot).model;
}

void wear_set(Outfit& outfit, const Library& library, const std::string& entry) {
    outfit.worn.clear();
    if (entry.empty()) return;
    for (const auto& w : wearables(library)) if (w.entry->id == entry) outfit.worn.try_emplace(w.model->slot, w.id());
}

std::string set_worn(const Outfit& outfit, const Library& library) {
    std::string entry;
    Outfit now, whole;
    for (const auto& [slot, id] : outfit.worn)
        if (const auto w = worn_in(outfit, library, slot); w.model) {
            now.worn[slot] = id;
            if (entry.empty()) entry = w.entry->id;
        }
    wear_set(whole, library, entry);
    return now.worn == whole.worn ? entry : std::string();
}

std::string change(Outfit& outfit, const Library& library, const std::string& told) {
    std::istringstream parts(told);
    for (std::string part; std::getline(parts, part, ',');) {
        const auto cut = part.find('=');
        const auto slot = part.substr(0, cut), wanted = cut == std::string::npos ? std::string() : part.substr(cut + 1);
        if (cut == std::string::npos) {
            if (part != "man" && part != "woman") return "man or woman, set=<name>, or <slot>=<entry>/<piece>: not " + part;
            outfit.body = part == "man" ? "Male" : "Female";
        } else if (slot == "set") {
            const auto all = wearables(library);
            const auto w = std::find_if(all.begin(), all.end(), [&](const Wearable& one) { return one.entry->id == wanted || one.entry->name == wanted; });
            if (!wanted.empty() && w == all.end()) return "no set called " + wanted + " can be worn";
            wear_set(outfit, library, wanted.empty() ? wanted : w->entry->id);
        } else if (slot != kSkinSlot && std::none_of(std::begin(kSlots), std::end(kSlots), [&](const char* s) { return slot == s; })) {
            return "no slot called " + slot;
        } else if (wanted.empty()) {
            outfit.worn.erase(slot);
        } else {
            const auto all = wearables(library, slot);
            if (std::none_of(all.begin(), all.end(), [&](const Wearable& one) { return one.id() == wanted; })) return "no " + slot + " called " + wanted + " can be worn";
            outfit.worn[slot] = wanted;
        }
    }
    return {};
}

Dressing dressing(const Outfit& outfit, const Library& library) {
    Dressing out;
    for (const auto& [slot, id] : outfit.worn) {
        const auto w = worn_in(outfit, library, slot);
        if (!w.model || taken(outfit, library, slot)) continue;
        if (const auto file = w.model->wear.find(outfit.body); file != w.model->wear.end()) out.files.push_back({w.title(), file->second});
        else out.notes.push_back(w.title() + ": not made for the " + (outfit.body == "Male" ? "man" : "woman") + " yet.");
    }
    return out;
}

}  // namespace catalog
