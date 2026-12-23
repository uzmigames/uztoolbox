// What the catalogue lists: the index written by Pipeline/panel/portal.py, its filter, its order and its wording.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace catalog {

struct MapFile { std::string kind, path, size; };   // paths are relative to the project folder
struct TextureSet { std::string name; std::vector<MapFile> maps; };

struct Shot { std::string name, path; int width = 0, height = 0; };   // a picture worth seeing of a step

struct Step {   // of a creature that is being made, from its concept to its delivery
    std::string id, name, why;
    std::string state;       // done, working, review, redo, late, stopped, next, waiting
    int attempt = 0;
    double start = 0, end = 0;   // 0: not known
    bool live = false;       // the pictures are work the runner does not have yet
    std::vector<Shot> pictures;
    bool done() const { return state == "done"; }
};

struct Listed {   // one model
    std::string piece, name, label, glb, picture, key;
    std::string variant;     // another look of its piece, on the same mesh and clips ("<piece>@<variant>"); empty: the original
    double time = 0;
    bool stale = false;      // a newer version has to be built
    bool painted = false;    // it has a base colour
    std::int64_t triangles = 0, vertices = 0, objects = 0, materials = 0, bones = 0, clips = 0;
    bool reduced = false;    // the preview has fewer triangles than the model
    std::vector<TextureSet> textures;
    std::vector<Step> steps;             // empty: scenery, and lists written before the steps were in them
    std::vector<std::string> lods;       // GLB files of LOD1, LOD2...: this mesh with fewer triangles
};

struct Entry {   // a creature or an environment; the whole one is its first model
    std::string id, name, family;
    bool scenery = false;
    double time = 0;
    std::vector<Listed> models;
};

struct Library {
    std::vector<Entry> entries;
    std::vector<std::string> problems;
};

enum class Order { Newest, Name, Clips, Triangles };

Library read_library(const std::filesystem::path& index);   // throws std::runtime_error
// Entries whose name, family or model names contain every word; creatures before scenery.
std::vector<const Entry*> arrange(const Library& library, const std::string& filter, Order order);
// "<family>/<name>", "<id>" or "<id>/<piece>", with a variant's name in place of the piece too; empty: the newest creature. {nullptr, nullptr} when nothing matches.
struct Found { const Entry* entry = nullptr; const Listed* model = nullptr; };
Found find(const Library& library, const std::string& wanted);
bool same_mesh(const std::string& piece, const std::string& other);   // a piece and its variants

int current_step(const Listed& model);      // the first one that is not done, else the last; -1 without steps
struct Progress { int done = 0, total = 0; const Step* now = nullptr; };   // of every piece together; now: null when all is done
Progress progress(const Entry& entry);
const char* state_title(const std::string& state);
std::string lasted(double seconds);         // 2 h 38 min

std::string thousands(std::int64_t n);      // 120,000
std::string shortened(std::int64_t n);      // 120k
std::string ago(double time, double now);   // 5 min
const char* map_title(const std::string& kind);
std::filesystem::path wide(const std::string& utf8);

}  // namespace catalog
