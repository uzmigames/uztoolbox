#include "uzasset/sparse_cholesky.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

namespace uzasset {
namespace {

constexpr std::size_t kLeaf = 64;    // so few points are not split again
constexpr std::size_t kPanel = 48;   // columns eliminated together
constexpr std::size_t kTile = 256;   // rows brought up to date together

// The first `own` columns of a dense symmetric front of `size` rows (lower half, column after column) become their factor, the rest what is left without them.
void eliminate(std::vector<double>& front, std::size_t size, std::size_t own) {
    double* const f = front.data();
    for (std::size_t from = 0; from < own; from += kPanel) {
        const std::size_t to = std::min(own, from + kPanel);
        for (std::size_t j = from; j < to; ++j) {
            double* const column = f + j * size;
            for (std::size_t p = from; p < j; ++p) {
                const double* const before = f + p * size;
                const double by = before[j];
                for (std::size_t i = j; i < size; ++i) column[i] -= by * before[i];
            }
            if (!(column[j] > 0) || !std::isfinite(column[j])) throw std::invalid_argument("the system is not positive definite: a shorter length, or a mesh without needles");
            const double scale = 1 / std::sqrt(column[j]);
            for (std::size_t i = j; i < size; ++i) column[i] *= scale;
        }
        for (std::size_t low = to; low < size; low += kTile) {
            const std::size_t high = std::min(size, low + kTile);
            for (std::size_t j = to; j < high; ++j) {
                double* const column = f + j * size;
                const std::size_t begin = std::max(low, j);
                std::size_t p = from;
                for (; p + 4 <= to; p += 4) {
                    const double *a = f + p * size, *b = a + size, *c = b + size, *d = c + size;
                    const double by_a = a[j], by_b = b[j], by_c = c[j], by_d = d[j];
                    for (std::size_t i = begin; i < high; ++i) column[i] -= by_a * a[i] + by_b * b[i] + by_c * c[i] + by_d * d[i];
                }
                for (; p < to; ++p) {
                    const double* const a = f + p * size;
                    const double by = a[j];
                    for (std::size_t i = begin; i < high; ++i) column[i] -= by * a[i];
                }
            }
        }
    }
}

} // namespace

SparseCholesky::SparseCholesky(const SparseSymmetric& matrix, const std::vector<std::array<double, 3>>& places, std::size_t most_bytes) {
    const std::size_t n = matrix.size();
    if (places.size() != n) throw std::invalid_argument("a place is needed for every row");
    if (!n) return;
    std::vector<std::uint32_t> rows(n);
    for (std::size_t i = 0; i < n; ++i) rows[i] = static_cast<std::uint32_t>(i);
    side_.assign(n, 0);
    order_.reserve(n);
    split(std::move(rows), matrix, places);
    side_ = {};
    rank_.resize(n);
    for (std::size_t i = 0; i < n; ++i) rank_[order_[i]] = static_cast<std::uint32_t>(i);
    reach(matrix);
    // What the factor takes, and the rests of fronts that wait for their parent, as factor() goes.
    std::size_t kept = 0, waiting = 0;
    for (const Node& node : nodes_) {
        const std::size_t own = node.count, rest = node.after.size();
        kept += own * (own + rest);
        bytes_ = std::max(bytes_, (kept + waiting + (own + rest) * (own + rest)) * sizeof(double));
        for (const int child : {node.left, node.right})
            if (child >= 0) waiting -= nodes_[static_cast<std::size_t>(child)].after.size() * nodes_[static_cast<std::size_t>(child)].after.size();
        waiting += rest * rest;
    }
    if (bytes_ > most_bytes)
        throw std::invalid_argument("the mesh is too large for one piece: " + std::to_string(n) + " points that move need " + std::to_string(bytes_ >> 20) + " MB and the limit is " +
                                    std::to_string(most_bytes >> 20) + " MB; smooth it region after region");
    factor(matrix);
}

// Rows in two halves at the middle of one axis and the strip between them, which comes last; the axis with the thinnest strip.
int SparseCholesky::split(std::vector<std::uint32_t> rows, const SparseSymmetric& matrix, const std::vector<std::array<double, 3>>& places) {
    Node node;
    std::vector<std::uint32_t> own;
    if (rows.size() > kLeaf) {
        std::vector<std::uint32_t> halves[2];
        std::size_t best = rows.size();
        const auto middle = static_cast<std::ptrdiff_t>(rows.size() / 2);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            std::nth_element(rows.begin(), rows.begin() + middle, rows.end(), [&](std::uint32_t a, std::uint32_t b) {
                return places[a][axis] != places[b][axis] ? places[a][axis] < places[b][axis] : a < b;
            });
            for (std::size_t i = 0; i < rows.size(); ++i) side_[rows[i]] = i < static_cast<std::size_t>(middle) ? 1 : 2;
            for (const std::uint8_t from : {std::uint8_t{1}, std::uint8_t{2}}) {
                const auto at_border = [&](std::uint32_t row) {
                    if (side_[row] != from) return false;
                    for (std::size_t k = matrix.start[row]; k < matrix.start[row + 1]; ++k)
                        if (side_[matrix.column[k]] == 3 - from) return true;
                    return false;
                };
                const auto strip = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), at_border));
                if (strip >= best) continue;
                best = strip;
                own.clear(), halves[0].clear(), halves[1].clear();
                for (const std::uint32_t row : rows) (at_border(row) ? own : halves[side_[row] - 1]).push_back(row);
            }
            for (const std::uint32_t row : rows) side_[row] = 0;
        }
        if (best < rows.size() / 2) {
            rows = {};
            if (!halves[0].empty()) node.left = split(std::move(halves[0]), matrix, places);
            if (!halves[1].empty()) node.right = split(std::move(halves[1]), matrix, places);
        } else own = std::move(rows);  // everything touches everything
    } else own = std::move(rows);
    std::sort(own.begin(), own.end());
    node.first = static_cast<std::uint32_t>(order_.size());
    node.count = static_cast<std::uint32_t>(own.size());
    order_.insert(order_.end(), own.begin(), own.end());
    nodes_.push_back(std::move(node));
    return static_cast<int>(nodes_.size()) - 1;
}

void SparseCholesky::reach(const SparseSymmetric& matrix) {
    for (Node& node : nodes_) {
        const std::uint32_t end = node.first + node.count;
        std::vector<std::uint32_t>& after = node.after;
        for (std::uint32_t i = node.first; i < end; ++i)
            for (std::size_t k = matrix.start[order_[i]]; k < matrix.start[order_[i] + 1]; ++k)
                if (const std::uint32_t r = rank_[matrix.column[k]]; r >= end) after.push_back(r);
        for (const int child : {node.left, node.right})
            if (child >= 0)
                std::copy_if(nodes_[static_cast<std::size_t>(child)].after.begin(), nodes_[static_cast<std::size_t>(child)].after.end(), std::back_inserter(after),
                             [&](std::uint32_t r) { return r >= end; });
        std::sort(after.begin(), after.end());
        after.erase(std::unique(after.begin(), after.end()), after.end());
        after.shrink_to_fit();
    }
}

void SparseCholesky::factor(const SparseSymmetric& matrix) {
    std::vector<std::vector<double>> rest(nodes_.size());  // what a child leaves for its parent, lower half
    std::vector<std::uint32_t> local(order_.size());
    for (std::size_t at = 0; at < nodes_.size(); ++at) {
        Node& node = nodes_[at];
        const std::size_t own = node.count, size = own + node.after.size();
        for (std::size_t i = 0; i < own; ++i) local[node.first + i] = static_cast<std::uint32_t>(i);
        for (std::size_t i = own; i < size; ++i) local[node.after[i - own]] = static_cast<std::uint32_t>(i);
        std::vector<double> front(size * size);
        for (std::size_t j = 0; j < own; ++j) {
            const std::uint32_t row = order_[node.first + j];
            for (std::size_t k = matrix.start[row]; k < matrix.start[row + 1]; ++k)
                if (const std::uint32_t r = rank_[matrix.column[k]]; r >= node.first + j) front[j * size + local[r]] += matrix.value[k];
        }
        for (const int child : {node.left, node.right}) {
            if (child < 0) continue;
            const std::vector<std::uint32_t>& rows = nodes_[static_cast<std::size_t>(child)].after;
            std::vector<double>& from = rest[static_cast<std::size_t>(child)];
            for (std::size_t j = 0; j < rows.size(); ++j)
                for (std::size_t i = j, column = local[rows[j]] * size; i < rows.size(); ++i) front[column + local[rows[i]]] += from[j * rows.size() + i];
            from = {};
        }
        eliminate(front, size, own);
        const std::size_t after = size - own;
        rest[at].resize(after * after);
        for (std::size_t j = 0; j < after; ++j)
            std::copy_n(front.data() + (own + j) * size + own + j, after - j, rest[at].data() + j * after + j);
        front.resize(own * size);
        front.shrink_to_fit();
        node.front = std::move(front);
    }
}

void SparseCholesky::solve(std::vector<std::array<double, 3>>& right) const {
    if (right.size() != order_.size()) throw std::invalid_argument("a right side is needed for every row");
    std::vector<std::array<double, 3>> x(right.size());
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = right[order_[i]];
    for (const Node& node : nodes_) {
        const std::size_t own = node.count, size = own + node.after.size();
        for (std::size_t j = 0; j < own; ++j) {
            const double* const column = node.front.data() + j * size;
            std::array<double, 3>& pivot = x[node.first + j];
            for (double& c : pivot) c /= column[j];
            for (std::size_t i = j + 1; i < size; ++i) {
                std::array<double, 3>& to = x[i < own ? node.first + i : node.after[i - own]];
                for (std::size_t c = 0; c < 3; ++c) to[c] -= column[i] * pivot[c];
            }
        }
    }
    for (std::size_t at = nodes_.size(); at-- > 0;) {
        const Node& node = nodes_[at];
        const std::size_t own = node.count, size = own + node.after.size();
        for (std::size_t j = own; j-- > 0;) {
            const double* const column = node.front.data() + j * size;
            std::array<double, 3> sum = x[node.first + j];
            for (std::size_t i = j + 1; i < size; ++i) {
                const std::array<double, 3>& from = x[i < own ? node.first + i : node.after[i - own]];
                for (std::size_t c = 0; c < 3; ++c) sum[c] -= column[i] * from[c];
            }
            for (std::size_t c = 0; c < 3; ++c) x[node.first + j][c] = sum[c] / column[j];
        }
    }
    for (std::size_t i = 0; i < x.size(); ++i) right[order_[i]] = x[i];
}

std::vector<std::array<double, 3>> solve_checked(const SparseCholesky& factor, const SparseSymmetric& matrix, const std::vector<double>& mass,
                                                 const std::vector<std::array<double, 3>>& right, double most, double& error) {
    std::vector<std::array<double, 3>> x = right, left;
    const auto rest = [&] {
        left = right;
        for (std::size_t i = 0; i < x.size(); ++i)
            for (std::size_t k = matrix.start[i]; k < matrix.start[i + 1]; ++k)
                for (std::size_t c = 0; c < 3; ++c) left[i][c] -= matrix.value[k] * x[matrix.column[k]][c];
    };
    factor.solve(x);
    rest();
    factor.solve(left);
    for (std::size_t i = 0; i < x.size(); ++i)
        for (std::size_t c = 0; c < 3; ++c) x[i][c] += left[i][c];
    // matrix >= mass, so the error e has e mass e <= left / mass x left.
    rest();
    double off = 0, whole = 0;
    for (std::size_t i = 0; i < x.size(); ++i) off += (left[i][0] * left[i][0] + left[i][1] * left[i][1] + left[i][2] * left[i][2]) / mass[i], whole += mass[i];
    off = whole > 0 ? std::sqrt(off / whole) : 0;
    if (!(off <= most)) throw std::invalid_argument("the solver did not find the answer, it may be off by " + std::to_string(off) + " m: a shorter length, or a mesh without needles");
    error = std::max(error, off);
    return x;
}

} // namespace uzasset
