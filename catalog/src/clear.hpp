#pragma once
// Where the thing that is looked at stands beside the pictures in the lower right corner (told upside down, as if it were the upper one): none of it is covered, from whatever side it is seen.
// It is found for the whole turn at once, so nothing moves while it turns.
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace catalog {

struct Seen2 { float x, y; };   // pixels: how far from the axis it turns about, and from the top of the window

struct Corner {                 // pixels
    float width;                // of the window; the axis is in its middle
    float right, top, left;     // the row begins at the right and may go as far as the left
    float large_x, large_y, small_x, small_y, gap;
    float told_x, told_y;       // the text under the large one
    float margin;
};

struct Clear {
    static constexpr int kSteps = 5;          // of a small picture that becomes the large one
    static constexpr float kLeast = .9f;      // of its size it keeps
    float shift = 0, scale = 1, picture = 1;  // to the left; its size; the size of the large picture
    std::array<float, kSteps> left{};         // so far to the left a picture may lie, from as high as the small ones to as high as the large one
    bool free = true;                         // else it is so near that no place is left
    static float at(float low, float high, int step) { return low + (high - low) * static_cast<float>(step) / (kSteps - 1); }
    float limit(float grown) const {
        const float f = std::clamp(grown, 0.f, 1.f) * (kSteps - 1);
        const int i = std::min(static_cast<int>(f), kSteps - 2);
        return left[i] + (left[i + 1] - left[i]) * (f - static_cast<float>(i));
    }
};

// seen: its outline over the whole turn. foot: the height that stays where it is when it gets smaller. disc: half of what it stands on, 0 without one.
inline Clear clear_of(const std::vector<Seen2>& seen, float foot, float disc, const Corner& c) {
    const float middle = c.width / 2;
    float widest = 0;
    for (const auto& p : seen) widest = std::max(widest, p.x);
    const auto reach = [&](float scale, float bottom) {   // of what is higher than this
        float x = 0;
        for (const auto& p : seen) if (foot + (p.y - foot) * scale < bottom + c.margin) x = std::max(x, p.x * scale);
        return x;
    };
    Clear best;
    float least = 1e9f;
    for (float scale = 1; scale > Clear::kLeast - .001f; scale -= .02f) {
        const float room = std::max(0.f, middle - widest * scale - c.margin), beside_small = reach(scale, c.top + c.small_y);
        for (float picture = 1; picture > .599f; picture -= .1f) {
            const float x = c.large_x * picture, bottom = c.top + c.large_y * picture, under = std::max(x, c.told_x);
            const float needs = std::max({0.f, reach(scale, bottom) - (c.right - x - c.margin - middle), reach(scale, bottom + c.told_y) - (c.right - under - c.margin - middle)});
            for (float more = 0; more < 5; ++more) {     // a little further, and there is a place for a small one
                const float shift = std::min(needs + more * c.small_x * .5f, room);
                const float over = std::max(0.f, needs - room);
                const float small = std::clamp((c.right - x - c.gap - std::max(c.left, middle - shift + beside_small + c.margin)) / (c.small_x + c.gap), 0.f, 2.f);
                const float cost = shift / c.width * .6f + (1 - scale) * 1.5f + (1 - picture) * .5f + (2 - std::floor(small)) * .05f +
                                   std::max(0.f, disc * scale + shift - middle) / c.width * 3 + over * 10;
                if (cost < least - 1e-5f) least = cost, best.shift = shift, best.scale = scale, best.picture = picture, best.free = over <= 0;
            }
        }
    }
    for (int i = 0; i < Clear::kSteps; ++i) best.left[i] = std::max(c.left, seen.empty() ? 0.f : middle - best.shift + reach(best.scale, c.top + Clear::at(c.small_y, c.large_y * best.picture, i)) + c.margin);
    return best;
}

}
