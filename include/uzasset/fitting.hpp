#pragma once
// One mesh of a piece of equipment on every body. A fitting body (the same points and triangles laid on every body) carries the piece:
// tie() holds every point of the piece on near places of the fitting body it was made on; shape() gives the piece for another body.
// Points, triangles and their order never change. Metres; the method does not depend on which way is up. docs/fitting.md
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace uzasset::fitting {

using Vec = std::array<double, 3>;
using Mat = std::array<double, 9>;  // rows
using Triangle = std::array<std::uint32_t, 3>;

// The k nearest of some points, the nearest first.
class Points {
public:
    explicit Points(std::vector<Vec> points);
    void nearest(const Vec& at, std::size_t k, std::vector<std::uint32_t>& index, std::vector<double>& distance) const;
    std::size_t size() const { return points_.size(); }

private:
    struct Node {
        std::uint32_t first{}, last{}, right{};  // the left child follows its parent; right 0: a leaf
        int axis{};
        double cut{};
    };
    std::uint32_t build(std::uint32_t first, std::uint32_t last);
    std::vector<Vec> points_;
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
};

struct Place {
    Vec at{}, normal{};
    double distance{};  // below 0: inside
};

// Nearest place on a mesh, among the 24 triangles whose middles are nearest; the normal runs smoothly over the triangle.
// Triangles on the same three corners that face opposite ways (a flap without thickness) are left out: they have no outside, and which
// side a point is on would hang on the last digit of its place.
class Surface {
public:
    Surface(std::vector<Vec> points, std::vector<Triangle> triangles);
    Place nearest(const Vec& at) const;
    std::size_t left_out() const { return left_out_; }

private:
    std::size_t left_out_{};
    std::vector<Vec> points_, normals_;
    std::vector<Triangle> triangles_;
    Points middles_;
};

struct Piece {
    std::vector<Vec> points;
    std::vector<Triangle> triangles;
    std::vector<int> group;        // -1 soft; 0, 1, ...: the stiff part a point belongs to, which moves, turns and grows as one
    std::vector<double> stiffness;  // 0 to 1, for the points of no group: a strap between two stiff parts
    int groups() const;             // checks the sizes and that no number is left out
};

struct Ties {
    std::uint32_t near{};               // places for each point
    std::vector<std::uint32_t> places;  // points of the fitting body, near for each point of the piece
    std::vector<double> shares;         // of them, 1 for each point of the piece
};

// allowed: which points of the fitting body may carry the piece; empty: all.
Ties tie(const std::vector<Vec>& piece, const std::vector<Vec>& body, const std::vector<Triangle>& triangles, const std::vector<std::uint8_t>& allowed, std::uint32_t near = 40, unsigned threads = 2);

struct ShapeOptions {
    double clear{.006};       // metres kept from the skin
    double over{.007};        // metres a stiff part keeps from the layer below
    double over_soft{.003};   // and a soft point
    unsigned threads{2};
};

struct GroupFit {
    double found{}, scale{};  // the scale of the first fit, and after it was brought clear
    double bend{};            // greatest distance of a point from the stiff copy of the piece, metres
    bool clear{};             // less than 0.2 % of its points nearer than asked
};

struct Shape {
    std::vector<Vec> points;
    std::vector<GroupFit> groups;
    std::vector<std::vector<double>> mix;  // for each point of a strap (in the order of the piece) the share of each group; empty for all others
    std::vector<double> skin, under;       // distance of each point; below 0: inside. under: empty without a layer
    std::vector<double> stretch;           // length of each edge beside the made piece, edges of no length left out
};

// made, wanted: the points of the fitting body on the body the piece was made on and on the one asked for.
Shape shape(const Piece& piece, const Ties& ties, const std::vector<Vec>& made, const std::vector<Vec>& wanted, const std::vector<Triangle>& triangles, const Surface& skin, const Surface* under, const ShapeOptions& options);

// For each point the shortest turn from its normal on one shape to that on the other.
std::vector<Mat> turns(const std::vector<Vec>& from, const std::vector<Vec>& to, const std::vector<Triangle>& triangles);

// Move, turn and one scale that bring a nearest to b.
struct Similar {
    Mat turn{};  // with the scale in it
    Vec move{};
    double scale{1};
    Vec operator()(const Vec& p) const;
};
Similar similar(const std::vector<Vec>& a, const std::vector<Vec>& b, bool scale = true);

} // namespace uzasset::fitting
