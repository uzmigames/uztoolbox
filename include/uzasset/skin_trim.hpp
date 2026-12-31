#pragma once
// A worn piece carries only the bones it uses: the joints with weight in any level of detail, their parents up to the
// root and the ones named to stay. Works on the GLB itself (JSON and byte ranges), never through a mesh importer, so
// points, order of triangles, weights, rest pose and inverse binds stay to the bit; only the joint numbers are new.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace uzasset::trim {

constexpr std::size_t kWarnBones = 240, kEngineBones = 256;  // UzEngine holds 256 bones in one skeleton
constexpr double kRestTolerance = 1e-5;                      // metres, and entries of a turn: 0.01 mm

struct Piece {
    std::string name;                           // name of the files written
    std::vector<std::filesystem::path> levels;  // the same piece in every level of detail, the finest first
    std::vector<std::string> nodes;             // names of its skinned mesh nodes; empty = every one of the file
    std::vector<std::string> keep;              // bones (or sockets) that stay without weight
};

using Matrix = std::array<double, 16>;  // column-major, as glTF stores it

struct Bone {
    std::string name, parent;  // parent: the nearest joint above it, "" for a root
    Matrix rest{};             // to the parent; of a root: in the scene
    Matrix inverse_bind{};
};

struct Level {
    std::filesystem::path source;
    std::uint64_t source_bytes{};
    std::string file;   // "<piece>.glb", "<piece>-LOD1.glb", ...
    std::string bytes;  // the new GLB
    std::size_t vertices{}, triangles{};
    std::size_t clips{}, tracks_before{}, tracks_after{};
    std::vector<std::string> clips_dropped;  // no track left
    std::vector<std::string> clips_shorter;  // the longest track went with its bone
};

struct Trimmed {
    std::string name;
    std::size_t bones_before{}, weighted{};
    std::vector<Bone> bones;           // of every level, in the order of the source
    std::vector<std::string> removed;
    std::vector<Level> levels;
};

// Throws std::invalid_argument for a file or a request that cannot be trimmed without a change of the piece.
Trimmed trim_piece(const Piece& piece);

// The one skeleton of several pieces, parents before children. Throws std::invalid_argument, with the name of the bone
// and of both pieces, when a name has another parent, another rest pose or another inverse bind.
std::vector<Bone> unite(const std::vector<Trimmed>& pieces);

} // namespace uzasset::trim
