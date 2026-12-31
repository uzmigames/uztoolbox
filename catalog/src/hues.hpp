// The hues (SmartMaterials/Hues): 1024 colours that somebody lays on the areas of a creature, its hair, its saddle. The formula is hue.hlsli; here are the list, the areas of a model and what goes to the card.
#pragma once
#include "renderer.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog {

constexpr int kHueSteps = 64, kHueRows = 4096;   // of hues.png: two rows a hue, at most these; what the file does not have stays empty

struct Hue {
    int number = 0;   // from 1; 0 is the paint as it is, and not in the list
    std::string name, family, kind;   // kind: plain, metal, rare
    std::array<std::uint8_t, 3> swatch{}, light{}, dark{};   // light and dark: a stop above and under the middle of the paint, out of its strip
};
struct HueFamily { std::string id, name; };
struct HueTable {
    std::vector<HueFamily> families;
    std::vector<Hue> hues;                // number n at n - 1
    std::vector<std::uint16_t> strips;    // kHueSteps x kHueRows, four halves each: linear colour and glow; what is added to rough and to metal
    const Hue* find(int number) const { return number > 0 && number <= static_cast<int>(hues.size()) ? &hues[number - 1] : nullptr; }
};
HueTable read_hues(const std::filesystem::path& folder);   // hues.json and hues.png; throws std::runtime_error in one line

struct DyeArea { std::string name; float middle = .18f; };   // middle: the light of the paint in the middle of the area
struct DyeMaterial { std::filesystem::path mask; std::vector<DyeArea> areas; };   // one area a channel of the mask
struct DyeSheet {   // Docs/dye/dye.json of a creature or a piece of equipment
    using Materials = std::map<std::string, DyeMaterial>;
    Materials materials;
    std::map<std::string, Materials> variants;   // a coat or skin with other maps
    bool empty() const { return materials.empty() && variants.empty(); }
    const DyeMaterial* find(const std::string& material, const std::string& variant) const;
};
DyeSheet read_dye(const std::filesystem::path& file);   // throws std::runtime_error in one line
bool may_dye(const std::string& material);   // without areas: not the eyes, teeth, claws, mouth and glass
bool same_hue_word(const std::string& a, const std::string& b);   // whatever the case, the spaces and the signs

// One row of the panel: an area, in every material that has it.
struct DyeRow {
    std::string group, name;   // "Saddle", "leather"; without a group: of the creature itself
    std::string worn;          // the saddle that is on: it keeps a hue of its own
    struct Place { int material = 0, channel = 0; float middle = 0; std::filesystem::path mask; };
    std::vector<Place> places;
    std::string key() const { return group.empty() ? name : group + "." + name; }
    std::string kept() const { return group.empty() ? name : group + " " + worn + "." + name; }
};
struct DyePart { std::string material, choice, label; float middle = 0, light = 1; };   // a material as it is shown. middle 0: it has no colour of its own to dye. light: of the tint that the file lays over the picture
std::vector<DyeRow> dye_rows(const std::vector<DyePart>& parts, const DyeSheet& sheet, const std::string& variant);

struct Dyeing { std::filesystem::path mask; std::array<unsigned, 4> hues{}; std::array<float, 4> middles{1, 1, 1, 1}; };   // of a material. No mask: all of it is the first area
std::vector<Dyeing> dyeings(std::size_t materials, const std::vector<DyeRow>& rows, const std::map<std::string, int>& hues);   // hues by DyeRow::kept(); empty when nothing is dyed

float linear_colour(std::uint8_t v);   // of a picture in sRGB
float middle_light(std::vector<float> light);   // of the paint at many places, linear; 0 without any

struct Dyed { gpu::View* mask = nullptr; std::array<unsigned, 4> hues{}; std::array<float, 4> middles{}; };
class HueCard {   // the strips and the masks on the card
public:
    void take(Renderer& renderer, const HueTable& table);
    std::vector<Dyed> lay(Renderer& renderer, const std::vector<Dyeing>& dyes);   // without a mask: that material as painted. Throws std::runtime_error when a mask cannot be read
    gpu::View* strips() const { return strips_.view; }
private:
    Texture strips_, whole_;
    std::map<std::filesystem::path, Texture> masks_;
};

}  // namespace catalog
