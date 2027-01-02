// Each tick of the game as a line of numbers, for Races/Animations/Project/game_moves.py: what the clip asks, where feet, hips, chest and hands are, the ground under the soles, and the pieces in the hands.
#pragma once
#include "play.hpp"

#include <filesystem>
#include <fstream>
#include <vector>

namespace catalog {

class GameTrace {   // metres and degrees, y up
public:
    GameTrace(const std::filesystem::path& file, const Library3& library, std::string body, std::vector<const Arm*> pieces);
    void tick(const Game& game, float time);
private:
    std::ofstream out_;
    const Library3* library_;
    std::string body_;
    std::vector<const Arm*> pieces_;
};

}  // namespace catalog
