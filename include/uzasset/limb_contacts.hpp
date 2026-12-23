#pragma once
// How deep the limbs of a posed creature sit inside its trunk, its head and each other: the measure behind
// Contacts.depths of Assets3D's Pipeline/rig/limb_contacts.py. Its test there holds the numbers recorded from the Python
// version this one replaced: they depend on the order of the formulas. One object serves one mesh;
// depths() is called once per pose and uses one thread.
#include <array>
#include <cstdint>
#include <vector>

namespace uzasset::rig {

struct LimbContactsMesh {
    int vertices{0};
    std::vector<double> rest;                      // vertices * 3
    std::vector<std::int32_t> triangles;           // faces * 3, a closed skin whose faces point out
    std::vector<std::vector<std::int32_t>> limbs;  // the free vertices of each limb
    std::vector<std::int32_t> solid;               // the vertices of what no limb may enter
    std::vector<std::int32_t> part;                // per face: 0 joint or seam, 1..limbs a limb, above that a body part
    double skin{0};                                // a point is asked for this far above its own skin
    double cell{0};                                // side of a cell of the ray grid
};

struct LimbPoint {
    std::int32_t vertex{0};
    std::int32_t limb{0};  // 1..limbs
};

struct LimbDepth {
    std::int32_t vertex{0};
    std::int32_t limb{0};
    std::int32_t part{0};           // whose surface the vertex went through
    std::array<double, 3> way{};    // the shortest way out
};

struct LimbDepths {
    std::vector<LimbPoint> near_points;  // vertices close enough to be asked for, limb by limb
    std::vector<LimbDepth> inside;       // grouped by limb and part, vertices in the order of near_points
};

class LimbContacts {
public:
    // Throws std::invalid_argument for an index out of range or a size that does not fit.
    explicit LimbContacts(LimbContactsMesh mesh);
    // pose: vertices * 3 coordinates. Throws std::invalid_argument when one of them is no number.
    LimbDepths depths(const double* pose);
    int vertices() const { return mesh_.vertices; }
    std::size_t limb_vertices() const;
    int limbs() const { return static_cast<int>(mesh_.limbs.size()); }

private:
    struct Node {
        std::array<double, 3> low{}, high{};
        std::int32_t first{0}, count{0};  // a leaf when count > 0
        std::int32_t right{0};            // the left child is the next node
    };
    // Boxes over the face centres of one kind. The order is that of the rest pose; each pose only renews the boxes.
    struct Tree {
        std::vector<std::int32_t> faces;
        std::vector<std::int32_t> order;  // positions in faces
        std::vector<Node> nodes;
        std::vector<double> centre;       // by position in faces
    };

    void build(Tree& tree) const;
    void centres(Tree& tree, const double* pose) const;
    void renew(Tree& tree) const;
    int nearest_faces(const Tree& tree, const double* point, std::array<std::int32_t, 8>& found) const;
    void votes(int axis, const std::vector<double>& points, const double* pose, std::vector<std::int32_t>& out) const;

    LimbContactsMesh mesh_;
    std::vector<std::int32_t> kind_;           // per face: its limb, 0 for the body without its free limbs
    std::vector<std::int32_t> corner_start_;   // per vertex, into corners_
    std::vector<std::int32_t> corners_;        // the faces at a vertex, ascending
    std::vector<Tree> trees_;                  // by kind
    std::vector<double> low_, high_;           // per face, of the current pose
};

}  // namespace uzasset::rig
