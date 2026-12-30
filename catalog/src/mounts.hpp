// The mounts that are ready to ride, as Races/Animations/Play/mounts.json tells them.
#pragma once
#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog {

struct Mount {
    struct Coat {
        std::string name, picture;   // the picture counts from the root of the project
        std::string saddle;          // a full skin with a saddle of its own: no other goes with it
        std::map<std::string, std::array<std::string, 3>> maps;   // colour, normal and orm by material, below Play/; what is missing stays as the figure has it
    };
    std::string name, picture;
    std::string figure;              // Play/<figure>.glb and .json
    std::string riding;              // the pairs of its rider, below Races/Animations; empty: Riding/riding.json
    bool bare = false;               // his rider has clips for the bare back: the saddle that he wears at first can be taken off
    std::vector<Coat> coats;         // the first is the one of the file
};
std::vector<Mount> read_mounts(const std::filesystem::path& file);   // throws std::runtime_error

struct Ride {   // what was chosen, by name; what is not there any more gives way to the first
    std::string mount, coat;
    std::map<std::string, std::string> worn;   // "saddle" -> "Pack"
    bool operator==(const Ride&) const = default;
};

}  // namespace catalog
