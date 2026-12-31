// The pieces of a set as the owner moves them by hand ("try on" > ajustar): what he did to each, the places the machine found for them, and the lines of the set's Docs/scripts/pieces.json he owns.
// Everything is in the metres of the machine (up +Z, front -Y, his left +X), matrices for columns. No window and no card is needed.
#pragma once
#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace catalog::tailor {

using Three = std::array<double, 3>;

struct Matrix {
    double m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    bool operator==(const Matrix&) const = default;
};
Matrix operator*(const Matrix& a, const Matrix& b);
Matrix inverse(const Matrix& a);            // of a move, a turn and a scale
Three at(const Matrix& a, const Three& p);
Matrix mirrored(const Matrix& a);           // the same thing done to the piece of the other side

inline constexpr const char* kRight = "|right";   // the name of a node of the right side ends so
std::string piece_of(const std::string& node);    // "Tasset|right" and "Tasset" are the piece Tasset: both sides are moved alike
bool is_right(const std::string& node);

// What was done to a piece where the machine had put it. Only the matrix counts for the command; the numbers are for the hand.
struct ByHand {
    Three move{}, turn{};       // metres; degrees round X, then Y, then Z, through the centre
    double scale = 1, air = 0;  // air: millimetres looser (+) or tighter (-) than the machine would lay it
    int order = 0;              // before (+1) or behind (-1) its neighbour
    Three centre{};             // of the piece where the machine had put it
    nlohmann::json from;        // that place, word for word as the command wrote it; null for a soft piece, whose mesh is already where it is worn
    bool moved() const;         // it is held where it was put; else the machine still looks for its place
    bool empty() const { return !moved() && air == 0 && order == 0; }
    Matrix matrix() const;
    void turn_by(const Three& axis, double degrees);   // on top of how it stands
    bool operator==(const ByHand&) const = default;
};
using Hands = std::map<std::string, ByHand>;   // by the name of the piece

struct Fitted {                 // what the command laid out last: Temp/high/show/dressed.json
    std::map<std::string, nlohmann::json> places, held;
};
Fitted read_fitted(const std::filesystem::path& file);
Hands read_hands(const std::filesystem::path& pieces);
void write_hands(const std::filesystem::path& pieces, const Hands& hands);   // only the key "by_hand" of the file changes, every other letter of it stays; throws and leaves the file alone when that cannot be

ByHand fresh(const Fitted& fitted, const std::string& piece, const Three& centre_now);   // nothing done yet to a piece, whose box has its centre there now
Matrix shift(const Fitted& fitted, const std::string& piece, const ByHand* hand);        // from where its mesh was laid out to where the hand has it
std::string held_names(const Hands& hands);   // for --hold: "Helmet,Tasset"

Matrix to_glb(const Matrix& a);               // the same thing in a GLB, where up is +Y and the front +Z
Three to_glb(const Three& p);
Three from_glb(const Three& p);

}  // namespace catalog::tailor
