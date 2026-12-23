// What the catalogue lists: the index written by Pipeline/panel/portal.py, its filter, its order and its wording.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace catalog {

struct MapFile { std::string kind, path, size; };   // paths are relative to the project folder
struct TextureSet { std::string name; std::vector<MapFile> maps; };

struct Listed {   // one model
    std::string piece, name, label, glb, picture, key;
    std::string variant;     // another look of its piece, on the same mesh and clips ("<piece>@<variant>"); empty: the original
    double time = 0;
    bool stale = false;      // a newer version has to be built
    bool painted = false;    // it has a base colour
    std::int64_t triangles = 0, vertices = 0, objects = 0, materials = 0, bones = 0, clips = 0;
    bool reduced = false;    // the preview has fewer triangles than the model
    std::vector<TextureSet> textures;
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

std::string thousands(std::int64_t n);      // 120,000
std::string shortened(std::int64_t n);      // 120k
std::string ago(double time, double now);   // 5 min
const char* map_title(const std::string& kind);
std::filesystem::path wide(const std::string& utf8);

}  // namespace catalog
