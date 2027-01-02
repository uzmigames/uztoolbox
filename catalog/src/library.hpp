// What the catalogue lists: the index written by Pipeline/panel/portal.py, its filter, its order and its wording.
#pragma once
#include "paint_live.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog {

inline constexpr const char* kAreas[] = {"Creatures", "Players", "Maps", "VFX", "Items"};   // the tabs, in their order
inline constexpr const char* kSlots[] = {"helmet", "chest", "gloves", "trousers", "boots", "cape", "shield", "weapon"};   // where the parts of the tab Items are worn

struct MapFile { std::string kind, path, size; };   // paths are relative to the project folder
struct TextureSet { std::string name; std::vector<MapFile> maps; };

struct Shot { std::string name, path; int width = 0, height = 0; };   // a picture worth seeing of a step

struct Photograph : Shot {    // a picture of the finished model on its own set
    std::string set;                   // the file of that set; empty: it was not made for the catalogue
    bool own = false, framed = false;  // taken here, from the view in lens: camera, target, millimetres, stop, focus, light
    std::array<float, 10> lens{};
    std::string state;                 // of one's own: waiting for its final picture, done, failed
};

struct Coat { std::string name, state, fresh; double since = 0; };   // of the paint that is being made: done, now, waiting; fresh: painted, exporting (not on the model yet)

struct Step {   // of a creature that is being made, from its concept to its delivery
    std::string id, name, why;
    std::string state;       // done, working, review, redo, late, stopped, next, waiting
    int attempt = 0;
    double start = 0, end = 0;   // 0: not known
    bool live = false;       // the pictures are work the runner does not have yet
    std::vector<Shot> pictures;
    std::vector<Coat> materials;   // only of the paint, while it is being made
    float share = 0;         // of a step that the pieces of a map go through one by one: how many have passed it, 0 to 1
    bool done() const { return state == "done"; }
};

struct Look {     // a piece of a map from a file of its own, for when it is looked at alone: its whole high, its low, its painted low
    std::string name, glb;   // the file may still have to be made
    double time = 0;         // of a delivered file, which keeps its name when it is made again
    std::string key() const { return glb + '@' + std::to_string(time); }
};

struct Counted {   // an object of a scene, as its source has it
    std::string name;
    std::int64_t triangles = 0, vertices = 0;
    Shot photo;                     // of it in the game
    std::string state;              // of a piece of a map: the step it is in; empty: it has none
    float share = 0;                // how far that is on its way, 1: finished
    std::vector<Shot> pictures;     // of the piece alone: its concept, its substances, its high, its render
    std::string folder;             // of the piece; its looks are made from what lies there
    std::vector<Look> looks;        // in the order of the work
    std::string look;               // the one to begin with: the state it is in
};

struct Playing {   // an effect that belongs to a model, out of the Docs/vfx.json of its folder
    std::string file, name;        // the .uzvc, from the root
    std::array<float, 3> at{};     // metres, in the space of the model
    double time = 0;               // of the file
    bool operator==(const Playing&) const = default;
};

struct Listed {   // one model
    std::string piece, name, label, glb, picture, key;
    std::string variant;     // another look of its piece, on the same mesh and clips ("<piece>@<variant>"); empty: the original
    double time = 0;
    bool stale = false;      // a newer version has to be built
    double after = 0;        // but not before this moment: a map is not made again for every file that is written
    bool painted = false;    // it has a base colour
    bool sketch = false;     // the pre-high of a creature: its volumes in flat colours, until there is a high
    bool loading = false;    // it is ordered: there is no model of it yet, a picture at most
    std::int64_t triangles = 0, vertices = 0, objects = 0, materials = 0, bones = 0, clips = 0;
    std::string effect;      // a .uzvc: an effect that is played in place of a model
    std::vector<Playing> effects;   // that play on the model; the window plays the first
    bool reduced = false;    // the preview has fewer triangles than the model
    std::array<float, 3> size{};   // cm, W D H: of the item itself when its preview stands on a body; else 0
    std::vector<TextureSet> textures;
    std::vector<Step> steps;             // empty: scenery, and lists written before the steps were in them
    std::vector<PaintFolder> paints;     // where its paint is being made (paint_live.hpp)
    std::vector<std::string> lods;       // GLB files of LOD1, LOD2...: this mesh with fewer triangles
    std::vector<Counted> scene;          // not empty: many objects side by side, each a node of the GLB with this name
    std::string unit = "props";          // what those objects are: props, pieces, rooms
    Shot photo;                          // of the whole scene in the game; no path: none
    bool seen_from = false;              // the scene has its own view: turned and raised by these angles, in radians
    float yaw = 0, pitch = 0;
    bool staged = false;     // it is finished and its biome has a map: it has a tab for its photographs, also while there are none
    std::vector<Photograph> photographs; // of the model on its own set, for the stores
    std::string slot, layer, set, words; // of a piece of equipment: one of kSlots (a whole one: set, skin), the layer it is, the set it belongs to, and what is said of it
    std::map<std::string, std::string> wear;   // the same piece with the weights of the mannequins, for each body (Male, Female) a file: what "try on" puts on them
};

struct Entry {   // a creature or an environment; the whole one is its first model
    std::string id, name, family, group;   // group: the biome it belongs to
    bool scenery = false;
    double time = 0;
    std::vector<Listed> models;
    std::string area;        // the tab it is in, one of kAreas
};

struct Library {
    std::vector<Entry> entries;
    std::vector<std::string> groups;     // in the order they are shown; empty: the list is not grouped
    std::vector<std::string> problems;
};

enum class Order { Newest, Name, Clips, Triangles };

Library read_library(const std::filesystem::path& index);   // throws std::runtime_error, as do its two halves:
std::string list_text(const std::filesystem::path& index);
Library library_of(const std::string& list);
// Entries of a tab (empty: of all) whose name, family, group or model names contain every word, with a slot only those that have a part for it; group by group, in each the creatures before scenery.
std::vector<const Entry*> arrange(const Library& library, const std::string& filter, Order order, const std::string& area = "", const std::string& slot = "");
// "<family>/<name>", "<id>" or "<id>/<piece>", with a variant's name in place of the piece too; empty: the newest creature. {nullptr, nullptr} when nothing matches.
struct Found { const Entry* entry = nullptr; const Listed* model = nullptr; };
// A live state that has no row of its own any more is the row it has gone into: "Mounts/Destrier/00-Body@live" finds "Mounts/Destrier/00-Body".
Found find(const Library& library, const std::string& wanted);
std::vector<std::string> folders_of(const Library& library);   // of the project, whose files the list is made of: the known ones, and that of every entry
bool same_mesh(const std::string& piece, const std::string& other);   // a piece and its variants

int current_step(const Listed& model);      // the first one that is not done, else the last; -1 without steps
bool being_painted(const Listed& model);    // its paint has begun and is not done, and there is a model to see it on
bool opens_on_model(const Listed& model);   // there is something to see in 3D; only what is still a drawing opens on its steps
struct Progress { int done = 0, total = 0; const Step* now = nullptr; };   // of every piece together; now: null when all is done
Progress progress(const Entry& entry);
bool finished(const Entry& entry);          // every step of every piece is done: it is delivered. A cloth that is made beside a delivered model does not count against it
bool finished(const std::vector<Step>& steps);   // the same of one piece; true without steps
const char* state_title(const std::string& state);
std::string lasted(double seconds);         // 2 h 38 min

std::string thousands(std::int64_t n);      // 120,000
std::string shortened(std::int64_t n);      // 120k
std::string ago(double time, double now);   // 5 min
const char* map_title(const std::string& kind);
std::filesystem::path wide(const std::string& utf8);

}  // namespace catalog
