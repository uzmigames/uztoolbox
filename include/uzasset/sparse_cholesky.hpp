#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace uzasset {

// A symmetric matrix, both halves and the diagonal, row by row with the columns in ascending order.
struct SparseSymmetric {
    std::vector<std::size_t> start;  // one more than rows
    std::vector<std::uint32_t> column;
    std::vector<double> value;
    std::size_t size() const { return start.empty() ? 0 : start.size() - 1; }
};

// The Cholesky factor of a positive definite matrix whose rows are points of a surface: nested dissection by place, then one dense front
// for every node of the tree. On one thread, the same bits every time.
class SparseCholesky {
public:
    // Throws std::invalid_argument when the factor would need more than `most_bytes`, before it takes them, and when the matrix is not positive definite.
    SparseCholesky(const SparseSymmetric& matrix, const std::vector<std::array<double, 3>>& places, std::size_t most_bytes);
    void solve(std::vector<std::array<double, 3>>& right) const;  // three right sides at once, in place
    std::size_t bytes() const { return bytes_; }

private:
    struct Node {
        std::uint32_t first{}, count{};    // its own rows in the new order
        int left{-1}, right{-1};           // the halves, earlier nodes
        std::vector<std::uint32_t> after;  // later rows that its front reaches, ascending
        std::vector<double> front;         // count columns of count + after.size() rows
    };
    int split(std::vector<std::uint32_t> rows, const SparseSymmetric& matrix, const std::vector<std::array<double, 3>>& places);
    void reach(const SparseSymmetric& matrix);
    void factor(const SparseSymmetric& matrix);

    std::vector<std::uint32_t> order_, rank_;  // new row: old one, and back
    std::vector<std::uint8_t> side_;           // while splitting
    std::vector<Node> nodes_;                  // children before their parent
    std::size_t bytes_{};
};

// x of matrix x = right by its factor, with one round more for what rounding left. mass: of every row, not more than the matrix gives it (x matrix x >= mass x x).
// Throws std::invalid_argument when what is left of the equations allows x to be off by more than `most` in the mean; `error` is made that bound if it is larger.
std::vector<std::array<double, 3>> solve_checked(const SparseCholesky& factor, const SparseSymmetric& matrix, const std::vector<double>& mass,
                                                 const std::vector<std::array<double, 3>>& right, double most, double& error);

} // namespace uzasset
