#include "uzasset/uv_pack.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

namespace uzasset::uv {
namespace {

using Word = std::uint64_t;
using Point = std::array<double, 2>;
using Corners = std::array<Point, 3>;

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr double kPointGrid = 256.0;     // points this close (1/256 texel) are one
constexpr double kOverlapDepth = 0.01;   // texels
constexpr double kSearchStep = 1.003;    // the search for the scale ends here
constexpr int kStrategies = 4;           // two orders, two ways to choose the place

// Runs fn(0) .. fn(count - 1), each once, on at most `threads` threads with the caller; the order is free.
template <class Function>
void run_parallel(unsigned threads, std::size_t count, const Function& fn) {
    std::atomic<std::size_t> next{0};
    std::exception_ptr failure;
    std::mutex lock;
    const auto work = [&] {
        try {
            for (std::size_t i; (i = next.fetch_add(1)) < count;) fn(i);
        } catch (...) {
            const std::scoped_lock hold(lock);
            if (!failure) failure = std::current_exception();
            next = count;
        }
    };
    {
        std::vector<std::jthread> others;
        const std::size_t extra = std::min<std::size_t>(threads, count);
        for (std::size_t i = 1; i < extra; ++i) {
            try {
                others.emplace_back(work);
            } catch (const std::system_error&) {
                break;  // no thread to have: the caller does the rest
            }
        }
        work();
    }
    if (failure) std::rethrow_exception(failure);
}

// ---- What moves together ----

class Groups {
public:
    explicit Groups(std::size_t n) : parent_(n) { std::iota(parent_.begin(), parent_.end(), 0u); }
    std::uint32_t find(std::uint32_t i) {
        while (parent_[i] != i) i = parent_[i] = parent_[parent_[i]];
        return i;
    }
    void join(std::uint32_t a, std::uint32_t b) {
        a = find(a);
        b = find(b);
        if (a != b) parent_[std::max(a, b)] = std::min(a, b);
    }

private:
    std::vector<std::uint32_t> parent_;
};

// How deep two triangles lie in each other, in texels: the smallest overlap over the normals of their edges.
// 0 or less: they touch or are apart.
double overlap_depth(const Corners& a, const Corners& b) {
    double depth = kInfinity;
    for (const Corners* t : {&a, &b})
        for (int i = 0; i < 3; ++i) {
            const Point& p = (*t)[i];
            const Point& q = (*t)[(i + 1) % 3];
            const double length = std::hypot(q[0] - p[0], q[1] - p[1]);
            if (length < 1e-9) continue;
            const double nx = -(q[1] - p[1]) / length, ny = (q[0] - p[0]) / length;
            double low_a = kInfinity, high_a = -kInfinity, low_b = kInfinity, high_b = -kInfinity;
            for (int k = 0; k < 3; ++k) {
                const double da = (a[k][0] - p[0]) * nx + (a[k][1] - p[1]) * ny;
                const double db = (b[k][0] - p[0]) * nx + (b[k][1] - p[1]) * ny;
                low_a = std::min(low_a, da);
                high_a = std::max(high_a, da);
                low_b = std::min(low_b, db);
                high_b = std::max(high_b, db);
            }
            depth = std::min(depth, std::min(high_a, high_b) - std::max(low_a, low_b));
            if (depth < -1.0) return depth;
        }
    return depth;
}

struct Box {
    double x0{kInfinity}, y0{kInfinity}, x1{-kInfinity}, y1{-kInfinity};
    void add(const Point& p) {
        x0 = std::min(x0, p[0]);
        y0 = std::min(y0, p[1]);
        x1 = std::max(x1, p[0]);
        y1 = std::max(y1, p[1]);
    }
};

Box box_of(const Corners& t) {
    Box b;
    for (const Point& p : t) b.add(p);
    return b;
}

// A triangle whose height is too small for an overlap: it has no area to speak of.
bool is_thin(const Corners& t) {
    double longest = 0.0;
    for (int i = 0; i < 3; ++i)
        longest = std::max(longest, std::hypot(t[(i + 1) % 3][0] - t[i][0], t[(i + 1) % 3][1] - t[i][1]));
    const double twice = std::abs((t[1][0] - t[0][0]) * (t[2][1] - t[0][1]) - (t[2][0] - t[0][0]) * (t[1][1] - t[0][1]));
    return !(twice > longest * 2.0 * kOverlapDepth);
}

void join_points(std::span<const PackTriangle> triangles, Groups& groups) {
    struct Key {
        std::uint32_t source;
        std::int64_t x, y;
        std::uint32_t triangle;
        auto place() const { return std::tie(source, x, y); }
    };
    std::vector<Key> keys;
    keys.reserve(triangles.size() * 3);
    for (std::uint32_t t = 0; t < triangles.size(); ++t)
        for (const Point& p : triangles[t].uv)
            keys.push_back({triangles[t].source, std::llround(p[0] * kPointGrid), std::llround(p[1] * kPointGrid), t});
    std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
        return std::tie(a.source, a.x, a.y, a.triangle) < std::tie(b.source, b.x, b.y, b.triangle);
    });
    std::size_t kept = 0;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (kept && keys[kept - 1].place() == keys[i].place()) groups.join(keys[kept - 1].triangle, keys[i].triangle);
        else keys[kept++] = keys[i];
    }
    keys.resize(kept);
    // Two sides of a rounding line are still one point.
    for (const Key& key : keys)
        for (const auto& [dx, dy] : {std::pair{0, 1}, std::pair{1, -1}, std::pair{1, 0}, std::pair{1, 1}}) {
            const Key other{key.source, key.x + dx, key.y + dy, 0};
            const auto it = std::lower_bound(keys.begin(), keys.end(), other,
                                             [](const Key& a, const Key& b) { return a.place() < b.place(); });
            if (it != keys.end() && it->place() == other.place()) groups.join(key.triangle, it->triangle);
        }
}

void join_overlaps(std::span<const PackTriangle> triangles, Groups& groups) {
    std::vector<Box> boxes(triangles.size());
    std::vector<char> thin(triangles.size());
    double extent = 0.0;
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        boxes[t] = box_of(triangles[t].uv);
        thin[t] = is_thin(triangles[t].uv);
        extent += std::max(boxes[t].x1 - boxes[t].x0, boxes[t].y1 - boxes[t].y0);
    }
    // Bins as large as the mean triangle, larger when big triangles would fill too many of them.
    double bin = std::max(1.0, extent / static_cast<double>(triangles.size()));
    const auto first_bin = [&](double v) { return static_cast<std::int64_t>(std::floor((v - kOverlapDepth) / bin)); };
    const auto last_bin = [&](double v) { return static_cast<std::int64_t>(std::floor((v + kOverlapDepth) / bin)); };
    for (;; bin *= 2.0) {
        double entries = 0.0;
        for (const Box& b : boxes)
            entries += static_cast<double>(last_bin(b.x1) - first_bin(b.x0) + 1) * static_cast<double>(last_bin(b.y1) - first_bin(b.y0) + 1);
        if (entries <= 16.0 * static_cast<double>(triangles.size()) + 1e6) break;
    }
    struct Entry {
        std::uint32_t source;
        std::int64_t y, x;
        std::uint32_t triangle;
    };
    std::vector<Entry> entries;
    for (std::uint32_t t = 0; t < triangles.size(); ++t)
        for (std::int64_t y = first_bin(boxes[t].y0); y <= last_bin(boxes[t].y1); ++y)
            for (std::int64_t x = first_bin(boxes[t].x0); x <= last_bin(boxes[t].x1); ++x) entries.push_back({triangles[t].source, y, x, t});
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return std::tie(a.source, a.y, a.x, a.triangle) < std::tie(b.source, b.y, b.x, b.triangle);
    });
    const auto each_bin = [&](const auto& fn) {
        for (std::size_t i = 0; i < entries.size();) {
            std::size_t end = i + 1;
            while (end < entries.size() && std::tie(entries[end].source, entries[end].y, entries[end].x) ==
                                               std::tie(entries[i].source, entries[i].y, entries[i].x))
                ++end;
            const std::uint32_t root = groups.find(entries[i].triangle);
            bool one = true;
            for (std::size_t k = i + 1; k < end && one; ++k) one = groups.find(entries[k].triangle) == root;
            if (!one) fn(i, end);
            i = end;
        }
    };
    const auto apart = [&](const Box& a, const Box& b, double slack) {
        return a.x1 + slack < b.x0 || b.x1 + slack < a.x0 || a.y1 + slack < b.y0 || b.y1 + slack < a.y0;
    };
    each_bin([&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            const std::uint32_t a = entries[i].triangle;
            if (thin[a]) continue;
            for (std::size_t k = i + 1; k < end; ++k) {
                const std::uint32_t b = entries[k].triangle;
                if (thin[b] || apart(boxes[a], boxes[b], 0.0) || groups.find(a) == groups.find(b)) continue;
                if (overlap_depth(triangles[a].uv, triangles[b].uv) > kOverlapDepth) groups.join(a, b);
            }
        }
    });
    // A group with nothing but thin triangles goes with the first other one it lies on, so that it needs no place.
    std::vector<char> has_area(triangles.size());
    for (std::uint32_t t = 0; t < triangles.size(); ++t)
        if (!thin[t]) has_area[groups.find(t)] = 1;
    each_bin([&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            const std::uint32_t a = entries[i].triangle;
            if (has_area[groups.find(a)]) continue;
            for (std::size_t k = begin; k < end; ++k) {
                const std::uint32_t b = entries[k].triangle;
                if (thin[b] || apart(boxes[a], boxes[b], kOverlapDepth)) continue;
                if (overlap_depth(triangles[a].uv, triangles[b].uv) < -kOverlapDepth) continue;
                groups.join(a, b);
                has_area[groups.find(a)] = 1;
                break;
            }
        }
    });
}

// ---- Shapes on cells ----

struct Bits {
    int w{}, h{}, words{};
    std::vector<Word> data;
    Bits() = default;
    Bits(int width, int height) : w(width), h(height), words((width + 63) / 64), data(static_cast<std::size_t>(words) * height) {}
    Word* row(int y) { return data.data() + static_cast<std::size_t>(y) * words; }
    const Word* row(int y) const { return data.data() + static_cast<std::size_t>(y) * words; }
    std::size_t count() const {
        std::size_t n = 0;
        for (const Word v : data) n += static_cast<std::size_t>(std::popcount(v));
        return n;
    }
};

void set_run(Word* row, int begin, int end) {
    const int a = begin / 64, b = (end - 1) / 64;
    const Word first = ~Word{0} << (begin % 64), last = ~Word{0} >> (63 - (end - 1) % 64);
    if (a == b) {
        row[a] |= first & last;
        return;
    }
    row[a] |= first;
    for (int i = a + 1; i < b; ++i) row[i] = ~Word{0};
    row[b] |= last;
}

// Sets every cell that the triangle touches; corners in cells, inside the grid. Each row cuts the triangle to its band.
void raster(Bits& g, const Corners& t) {
    const Box box = box_of(t);
    const int y0 = std::clamp(static_cast<int>(std::floor(box.y0)), 0, g.h - 1);
    const int y1 = std::clamp(static_cast<int>(std::ceil(box.y1)) - 1, y0, g.h - 1);
    for (int y = y0; y <= y1; ++y) {
        double low = kInfinity, high = -kInfinity;
        const auto add = [&](double x) {
            low = std::min(low, x);
            high = std::max(high, x);
        };
        for (int i = 0; i < 3; ++i) {
            const Point& p = t[i];
            const Point& q = t[(i + 1) % 3];
            if (p[1] >= y && p[1] <= y + 1) add(p[0]);
            for (const double line : {static_cast<double>(y), y + 1.0})
                if ((p[1] < line) != (q[1] < line)) add(p[0] + (q[0] - p[0]) * ((line - p[1]) / (q[1] - p[1])));
        }
        if (!(low <= high)) continue;
        const int x0 = std::clamp(static_cast<int>(std::floor(low)), 0, g.w - 1);
        set_run(g.row(y), x0, std::clamp(static_cast<int>(std::ceil(high)), x0 + 1, g.w));
    }
}

struct Run {
    int row, begin, end;
};

// A shape in one of its four turns.
struct Mask {
    Bits bits;
    std::vector<Run> runs;    // longest first: they rule out the most places
    std::vector<int> widest;  // of every row
};

Mask mask_of(Bits bits) {
    Mask m;
    m.widest.resize(bits.h);
    for (int y = 0; y < bits.h; ++y) {
        const Word* row = bits.row(y);
        for (int x = 0; x < bits.w;) {
            const Word here = row[x / 64] >> (x % 64);
            if (!here) {
                x = (x / 64 + 1) * 64;
                continue;
            }
            x += std::countr_zero(here);
            int end = x;
            while (end < bits.w) {
                const Word gap = ~row[end / 64] >> (end % 64);
                if (gap) {
                    end += std::countr_zero(gap);
                    break;
                }
                end = (end / 64 + 1) * 64;
            }
            end = std::min(end, bits.w);
            m.runs.push_back({y, x, end});
            m.widest[y] = std::max(m.widest[y], end - x);
            x = end;
        }
    }
    std::stable_sort(m.runs.begin(), m.runs.end(), [](const Run& a, const Run& b) { return a.end - a.begin > b.end - b.begin; });
    m.bits = std::move(bits);
    return m;
}

Bits turned(const Mask& m, int quarter) {
    const Bits& b = m.bits;
    Bits out = quarter % 2 ? Bits(b.h, b.w) : Bits(b.w, b.h);
    for (const Run& r : m.runs)
        for (int x = r.begin; x < r.end; ++x) {
            const int nx = quarter == 1 ? b.h - 1 - r.row : quarter == 2 ? b.w - 1 - x : r.row;
            const int ny = quarter == 1 ? x : quarter == 2 ? b.h - 1 - r.row : b.w - 1 - x;
            out.row(ny)[nx / 64] |= Word{1} << (nx % 64);
        }
    return out;
}

struct Shape {
    std::array<Mask, 4> turns;
    Point low{};  // the corner of the mask in scaled old texels
    double scale{};
    std::size_t cells{};
};

struct Place {
    int quarter{}, x{}, y{};
};

// The free cells of the sheet. `taken` holds the placed shapes with the gutter around them.
class Sheet {
public:
    Sheet(int cells, int cell, std::uint32_t gutter) : n_(cells), taken_(cells, cells), free_run_(cells, cells) {
        const int border = static_cast<int>((gutter / 2 + gutter % 2 + cell - 1) / cell);
        for (int y = 0; y < n_; ++y) {
            if (y < border || y >= n_ - border) set_run(taken_.row(y), 0, n_);
            else if (border) {
                set_run(taken_.row(y), 0, border);
                set_run(taken_.row(y), n_ - border, n_);
            }
            measure(y);
        }
        // The disc of the gutter: how far a cell reaches to both sides in the row dy away.
        for (int dy = 0;; ++dy) {
            const double down = std::max(dy - 1, 0) * static_cast<double>(cell);
            if (dy && !(down < gutter)) break;
            int reach = -1;
            while (std::hypot(std::max(reach, 0) * static_cast<double>(cell), down) < gutter) ++reach;
            reach_.push_back(std::max(reach, 0));
        }
        scratch_.resize(static_cast<std::size_t>(taken_.words) + 1);
        blocked_.resize(taken_.words);
    }

    // The lowest place of the shape, then the leftmost; only rows whose top edge stays under `limit`.
    bool find(const Mask& m, int limit, int& out_x, int& out_y) {
        const int last_x = n_ - m.bits.w;
        const int last_y = std::min(n_, limit) - m.bits.h;
        if (last_x < 0) return false;
        for (int y = 0; y <= last_y; ++y) {
            bool wide = true;
            for (int r = 0; r < m.bits.h && wide; ++r) wide = m.widest[r] <= free_run_[y + r];
            if (!wide) continue;
            const int x = first_free(m, y, last_x);
            if (x < 0) continue;
            out_x = x;
            out_y = y;
            return true;
        }
        return false;
    }

    void put(const Mask& m, int x, int y) {
        for (const Run& r : m.runs)
            for (int dy = -static_cast<int>(reach_.size()) + 1; dy < static_cast<int>(reach_.size()); ++dy) {
                const int row = y + r.row + dy;
                if (row < 0 || row >= n_) continue;
                const int reach = reach_[std::abs(dy)];
                set_run(taken_.row(row), std::max(0, x + r.begin - reach), std::min(n_, x + r.end + reach));
            }
        const int reach = static_cast<int>(reach_.size()) - 1;
        for (int row = std::max(0, y - reach); row < std::min(n_, y + m.bits.h + reach); ++row) measure(row);
    }

    std::size_t free_cells() const { return static_cast<std::size_t>(n_) * n_ - taken_.count(); }

private:
    void measure(int y) {
        const Word* row = taken_.row(y);
        int longest = 0, run = 0;
        for (int x = 0; x < n_;) {
            const int left = 64 - x % 64;
            const Word here = row[x / 64] >> (x % 64);
            const int zeros = here ? std::countr_zero(here) : left;
            run += std::min(zeros, left);
            longest = std::max(longest, run);
            if (zeros >= left) {
                x += left;
                continue;
            }
            run = 0;
            x += zeros;
            const Word gap = ~(here >> zeros);
            x += std::min(gap ? std::countr_zero(gap) : 64, 64 - x % 64);
        }
        free_run_[y] = std::min(longest, n_);
    }

    // A bit of blocked_ is a start of the shape that meets a taken cell. A run of length L meets one from x when one of
    // L neighbours in the row is taken: the row OR itself moved, doubled until L is reached.
    int first_free(const Mask& m, int y, int last_x) {
        const int words = taken_.words;
        int low = 0, high = last_x / 64;  // words that still hold a free start
        std::fill(blocked_.begin(), blocked_.begin() + high + 1, Word{0});
        if (last_x % 64 != 63) blocked_[high] = ~Word{0} << (last_x % 64 + 1);
        for (const Run& r : m.runs) {
            const Word* row = taken_.row(y + r.row);
            const int length = r.end - r.begin;
            const int count = std::min(words, high + (r.end + 63) / 64 + 1) - low;
            std::copy(row + low, row + low + count, scratch_.begin());
            for (int have = 1; have < length;) {
                const int step = std::min(have, length - have);
                or_moved(count, step);
                have += step;
            }
            const int shift = r.begin / 64, bit = r.begin % 64;
            for (int i = low; i <= high; ++i) {
                const int at = i - low + shift;
                Word v = at < count ? scratch_[at] >> bit : 0;
                if (bit && at + 1 < count) v |= scratch_[at + 1] << (64 - bit);
                blocked_[i] |= v;
            }
            while (low <= high && blocked_[low] == ~Word{0}) ++low;
            while (low <= high && blocked_[high] == ~Word{0}) --high;
            if (low > high) return -1;
        }
        return low * 64 + std::countr_one(blocked_[low]);
    }

    void or_moved(int count, int step) {
        const int shift = step / 64, bit = step % 64;
        for (int i = 0; i + shift < count; ++i) {
            Word v = scratch_[i + shift] >> bit;
            if (bit && i + shift + 1 < count) v |= scratch_[i + shift + 1] << (64 - bit);
            scratch_[i] |= v;
        }
    }

    int n_;
    Bits taken_;
    std::vector<int> free_run_;  // the longest free run of every row
    std::vector<int> reach_;
    std::vector<Word> scratch_, blocked_;
};

// ---- The search ----

struct Cluster {
    std::uint32_t source{};
    std::vector<std::uint32_t> triangles;
    Box box;
};

class Packer {
public:
    Packer(std::span<const PackTriangle> triangles, const std::vector<Cluster>& clusters, const PackOptions& options, unsigned threads)
        : triangles_(triangles), clusters_(clusters), gutter_(options.gutter), threads_(threads),
          cell_(options.sheet <= 2048 ? 1 : 2), n_(static_cast<int>(options.sheet) / cell_), shapes_(clusters.size()) {}

    // Tries all clusters at these scales; true when one of the strategies finds a place for each.
    bool fits(const std::vector<double>& source_scale, std::vector<PackPlacement>& placement) {
        for (const Cluster& c : clusters_) {
            const double s = source_scale[c.source] / cell_;
            if ((c.box.x1 - c.box.x0) * s > n_ || (c.box.y1 - c.box.y0) * s > n_) return false;
        }
        run_parallel(threads_, clusters_.size(), [&](std::size_t i) { shapes_[i] = shape_of(clusters_[i], source_scale[clusters_[i].source]); });
        std::size_t cells = 0;
        for (const Shape& s : shapes_) cells += s.cells;
        if (cells > Sheet(n_, cell_, gutter_).free_cells()) return false;
        std::array<std::vector<Place>, kStrategies> places;
        std::atomic<int> best{kStrategies};  // the lowest strategy that fits: a higher one need not go on
        run_parallel(threads_, kStrategies, [&](std::size_t i) {
            const int strategy = static_cast<int>(i);
            if (!place_all(strategy, best, places[i])) return;
            for (int seen = best; strategy < seen && !best.compare_exchange_weak(seen, strategy);) {}
        });
        if (best == kStrategies) return false;
        placement.resize(clusters_.size());
        for (std::size_t i = 0; i < clusters_.size(); ++i) placement[i] = placement_of(shapes_[i], places[static_cast<std::size_t>(best.load())][i]);
        return true;
    }

private:
    Shape shape_of(const Cluster& c, double scale) const {
        Shape s;
        s.scale = scale;
        s.low = {c.box.x0 * scale, c.box.y0 * scale};
        if (scale == 1.0) s.low = {std::floor(s.low[0]), std::floor(s.low[1])};
        const auto cells = [&](double high, double low) { return std::max(1, static_cast<int>(std::ceil((high * scale - low) / cell_))); };
        Bits bits(cells(c.box.x1, s.low[0]), cells(c.box.y1, s.low[1]));
        for (const std::uint32_t t : c.triangles) {
            Corners q;
            for (int k = 0; k < 3; ++k)
                for (int a = 0; a < 2; ++a) q[k][a] = (triangles_[t].uv[k][a] * scale - s.low[a]) / cell_;
            raster(bits, q);
        }
        s.cells = bits.count();
        s.turns[0] = mask_of(std::move(bits));
        for (int quarter = 1; quarter < 4; ++quarter) s.turns[quarter] = mask_of(turned(s.turns[0], quarter));
        return s;
    }

    bool place_all(int strategy, const std::atomic<int>& best, std::vector<Place>& places) const {
        std::vector<std::uint32_t> order(shapes_.size());
        std::iota(order.begin(), order.end(), 0u);
        const auto size = [&](std::uint32_t i) {
            const Bits& b = shapes_[i].turns[0].bits;
            return strategy % 2 ? std::pair<std::size_t, std::size_t>(std::max(b.w, b.h), shapes_[i].cells)
                                : std::pair<std::size_t, std::size_t>(shapes_[i].cells, std::max(b.w, b.h));
        };
        std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return size(a) > size(b); });
        const bool by_top = strategy < 2;
        Sheet sheet(n_, cell_, gutter_);
        places.assign(shapes_.size(), {});
        for (const std::uint32_t i : order) {
            if (best < strategy) return false;
            const Shape& s = shapes_[i];
            Place found;
            std::array<int, 3> found_rank{};
            bool any = false;
            for (int quarter = 0; quarter < 4; ++quarter) {
                const Mask& m = s.turns[quarter];
                int limit = n_, x = 0, y = 0;
                if (any) limit = by_top ? found_rank[0] : std::min(n_, found.y + m.bits.h);
                if (!sheet.find(m, limit, x, y)) continue;
                const std::array<int, 3> rank = by_top ? std::array{y + m.bits.h, y, x} : std::array{y, x, m.bits.h};
                if (any && !(rank < found_rank)) continue;
                any = true;
                found_rank = rank;
                found = {quarter, x, y};
            }
            if (!any) return false;
            sheet.put(s.turns[found.quarter], found.x, found.y);
            places[i] = found;
        }
        return true;
    }

    PackPlacement placement_of(const Shape& s, const Place& p) const {
        const double w = s.turns[0].bits.w * static_cast<double>(cell_), h = s.turns[0].bits.h * static_cast<double>(cell_);
        Point low = s.low;  // the lower corner of the turned mask
        if (p.quarter == 1) low = {-(s.low[1] + h), s.low[0]};
        if (p.quarter == 2) low = {-(s.low[0] + w), -(s.low[1] + h)};
        if (p.quarter == 3) low = {s.low[1], -(s.low[0] + w)};
        return {s.scale, p.quarter, p.x * static_cast<double>(cell_) - low[0], p.y * static_cast<double>(cell_) - low[1]};
    }

    std::span<const PackTriangle> triangles_;
    const std::vector<Cluster>& clusters_;
    std::uint32_t gutter_;
    unsigned threads_;
    int cell_, n_;
    std::vector<Shape> shapes_;
};

Point moved(const Point& p, const PackPlacement& m) {
    const double x = p[0] * m.scale, y = p[1] * m.scale;
    switch (m.quarter_turns) {
    case 1: return {-y + m.dx, x + m.dy};
    case 2: return {-x + m.dx, -y + m.dy};
    case 3: return {y + m.dx, -x + m.dy};
    default: return {x + m.dx, y + m.dy};
    }
}

} // namespace

PackResult pack_clusters(std::span<const PackTriangle> triangles, std::span<const PackSource> sources, const PackOptions& options) {
    const auto start = std::chrono::steady_clock::now();
    if (options.sheet < 64 || options.sheet > 16384 || options.sheet % 2)
        throw std::invalid_argument("the sheet must be an even number of texels within 64..16384");
    if (options.gutter > options.sheet / 4) throw std::invalid_argument("the gutter must be at most a quarter of the sheet");
    if (triangles.empty()) throw std::invalid_argument("there are no triangles to pack");
    if (triangles.size() > std::numeric_limits<std::uint32_t>::max() / 4) throw std::invalid_argument("too many triangles to pack");
    std::vector<char> used(sources.size());
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        if (triangles[t].source >= sources.size()) throw std::invalid_argument("triangle " + std::to_string(t) + " names a source that is not there");
        used[triangles[t].source] = 1;
        for (const Point& p : triangles[t].uv)
            if (!(std::abs(p[0]) <= 1e8 && std::abs(p[1]) <= 1e8))
                throw std::invalid_argument("triangle " + std::to_string(t) + " has a UV that is not finite or too far away");
    }
    for (std::size_t s = 0; s < sources.size(); ++s)
        if (used[s] && !(sources[s].texels_per_cm > 0.0 && std::isfinite(sources[s].texels_per_cm) && sources[s].weight > 0.0 &&
                         std::isfinite(sources[s].weight)))
            throw std::invalid_argument("source " + std::to_string(s) + " needs a positive density and weight");

    Groups groups(triangles.size());
    join_points(triangles, groups);
    join_overlaps(triangles, groups);
    PackResult result;
    result.cluster_of_triangle.resize(triangles.size());
    std::vector<Cluster> clusters;
    for (std::uint32_t t = 0; t < triangles.size(); ++t) {
        const std::uint32_t root = groups.find(t);  // the lowest triangle of the group, so it comes first
        if (root == t) {
            result.cluster_of_triangle[t] = static_cast<std::uint32_t>(clusters.size());
            clusters.push_back({triangles[t].source, {}, {}});
        }
        Cluster& c = clusters[result.cluster_of_triangle[t] = result.cluster_of_triangle[root]];
        c.triangles.push_back(t);
        for (const Point& p : triangles[t].uv) c.box.add(p);
    }

    const unsigned machine = std::max(1u, std::thread::hardware_concurrency());
    Packer packer(triangles, clusters, options, options.threads ? options.threads : machine);
    const auto scales = [&](double k) {
        std::vector<double> r(sources.size());
        for (std::size_t s = 0; s < sources.size(); ++s)
            if (used[s]) r[s] = std::min(k * sources[s].weight / sources[s].texels_per_cm, 1.0);
        return r;
    };
    double full = 0.0;  // from here on every source has all its texels
    for (std::size_t s = 0; s < sources.size(); ++s)
        if (used[s]) full = std::max(full, sources[s].texels_per_cm / sources[s].weight);
    double low = full, high = full * kSearchStep;
    while (!packer.fits(scales(low), result.placement)) {
        high = low;
        low *= 0.7;
        if (low < full * 1e-4)
            throw std::runtime_error("the UV does not fit: " + std::to_string(clusters.size()) + " clusters with a gutter of " +
                                     std::to_string(options.gutter) + " texels need more than a sheet of " + std::to_string(options.sheet));
    }
    std::vector<PackPlacement> trial;
    while (low < full && high > low * kSearchStep) {
        const double middle = std::sqrt(low * high);
        if (packer.fits(scales(middle), trial)) {
            low = middle;
            result.placement.swap(trial);
        } else {
            high = middle;
        }
    }
    result.source_scale = scales(low);

    Bits texels(static_cast<int>(options.sheet), static_cast<int>(options.sheet));
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        Corners q = triangles[t].uv;
        for (Point& p : q) p = moved(p, result.placement[result.cluster_of_triangle[t]]);
        raster(texels, q);
    }
    result.fill = static_cast<double>(texels.count()) / (static_cast<double>(options.sheet) * options.sheet);
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}

} // namespace uzasset::uv
