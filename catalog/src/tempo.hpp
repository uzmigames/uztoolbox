// Where the time of the drawing thread goes: what each turn of the window's loop took, part by part, and how evenly its pictures came. It is kept only where somebody asks for it (--hidden-run).
#pragma once
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>
#include <vector>

namespace catalog {

class Tempo {
public:
    enum Part { Wait, Loads, Work, List, Helpers, Interface, Model, Present, kParts };   // Wait: nothing to do. Loads: what was read beside the drawing takes its place. Helpers: the rest of poll()
    static constexpr const char* kNames[kParts] = {"wait", "loads", "work", "list", "helpers", "interface", "model", "present"};

    class In {   // a part, as long as this lives; a part within a part is counted once
    public:
        In(Tempo& tempo, Part part) : tempo_(tempo), before_(tempo.enter(part)) {}
        ~In() { tempo_.enter(before_); }
        In(const In&) = delete;
        In& operator=(const In&) = delete;

    private:
        Tempo& tempo_;
        Part before_;
    };

    bool kept = false;

    Part enter(Part part) {
        if (kept) {
            const auto now = Clock::now();
            turn_[part_] += since(from_, now);
            from_ = now;
        }
        return std::exchange(part_, part);
    }
    void turned(bool drew, bool moves) {   // the end of a turn of the loop; moves: the next picture is due as soon as the pace allows
        if (!kept) return;
        enter(part_);
        const auto now = Clock::now();
        if (drew) {
            if (moves_) gaps_.push_back(since(shown_, now));
            shown_ = now;
        }
        if (drew || !moves) moves_ = moves;
        if (busy(turn_) > 0) turns_.push_back(turn_);
        turn_ = {};
    }
    void begin() {   // what came before is not counted
        kept = true;
        turns_.clear();
        gaps_.clear();
        turn_ = {};
        from_ = Clock::now();
        moves_ = false;
    }
    nlohmann::json report() const {
        std::vector<float> all;
        for (const auto& t : turns_) all.push_back(busy(t));
        nlohmann::json out{{"turns", turns_.size()}, {"turn_ms", spread(all)}, {"gap_ms", spread(gaps_)}, {"turns_over_8_ms", std::count_if(all.begin(), all.end(), [](float ms) { return ms > 8; })}};
        for (int p = Wait + 1; p < kParts; ++p) {
            std::vector<float> part;
            for (const auto& t : turns_) part.push_back(t[p]);
            out["parts_ms"][kNames[p]] = spread(part);
        }
        if (const auto longest = std::max_element(turns_.begin(), turns_.end(), [](const Turn& a, const Turn& b) { return busy(a) < busy(b); }); longest != turns_.end())
            for (int p = Wait + 1; p < kParts; ++p) out["longest_turn_ms"][kNames[p]] = (*longest)[p];
        return out;
    }

private:
    using Clock = std::chrono::steady_clock;
    using Turn = std::array<float, kParts>;
    static float since(Clock::time_point from, Clock::time_point to) { return std::chrono::duration<float, std::milli>(to - from).count(); }
    static float busy(const Turn& t) {
        float sum = 0;
        for (int p = Wait + 1; p < kParts; ++p) sum += t[p];
        return sum;
    }
    static nlohmann::json spread(std::vector<float> v) {
        if (v.empty()) return {{"count", 0}};
        std::sort(v.begin(), v.end());
        return {{"count", v.size()}, {"middle", v[v.size() / 2]}, {"p99", v[std::min(v.size() - 1, v.size() * 99 / 100)]}, {"longest", v.back()}};
    }

    Part part_ = Wait;
    Clock::time_point from_ = Clock::now(), shown_{};
    Turn turn_{};
    std::vector<Turn> turns_;
    std::vector<float> gaps_;   // from one picture to the next, while something moves
    bool moves_ = false;
};

}  // namespace catalog
