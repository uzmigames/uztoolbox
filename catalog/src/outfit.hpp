#pragma once
// What the mannequin of the tab Items wears: a piece for each slot, out of any set, each from a file of its own made for its body. No window, no card.
#include "library.hpp"

#include <map>
#include <string>
#include <vector>

namespace catalog {

inline constexpr const char* kTryOn = "Try on", *kAdjust = "Adjust";   // stands in place of an entry of the list while the mannequin is dressed
inline constexpr const char* kMannequins = "Races/Mannequins";
inline constexpr const char* kSkinSlot = "skin";   // a full-body skin: it takes every slot but shield and weapon

struct Outfit {
    std::string body = "Male";                 // or Female: a model of kMannequins
    std::map<std::string, std::string> worn;   // slot: "<entry>/<piece>". What is not in the list is kept, and not worn
    bool operator==(const Outfit&) const = default;
};
struct Wearable {
    const Entry* entry = nullptr;
    const Listed* model = nullptr;
    std::string id() const { return entry->id + '/' + model->piece; }
    std::string title() const { return model->set.empty() || model->set == model->name ? model->name : model->name + ", " + model->set; }
};
std::vector<Wearable> wearables(const Library& library, const std::string& slot = "");   // of one slot, empty: of all; in the order of the list
Wearable worn_in(const Outfit& outfit, const Library& library, const std::string& slot);   // {} when nothing is chosen there, or it is not in the list
bool taken(const Outfit& outfit, const Library& library, const std::string& slot);         // by the full-body skin that is worn
void wear_set(Outfit& outfit, const Library& library, const std::string& entry);           // the first piece of it for each slot, and nothing else; empty: nothing at all
std::string set_worn(const Outfit& outfit, const Library& library);                        // the entry whose pieces are worn as wear_set puts them on; empty: none, or a mixture
// "man,set=Moon Knight,helmet=,chest=<entry>/<piece>", from left to right. What is wrong with it, or nothing.
std::string change(Outfit& outfit, const Library& library, const std::string& told);

struct WornFile { std::string name, path; };   // path: as seen from the project
struct Dressing { std::vector<WornFile> files; std::vector<std::string> notes; };
Dressing dressing(const Outfit& outfit, const Library& library);

}  // namespace catalog
